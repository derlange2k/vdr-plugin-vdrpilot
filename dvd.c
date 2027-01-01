/*
 * dvd.c: Writing an image of a DVD-Video with dvdauthor and genisoimage
 *
 * See the README file for copyright information and how to reach the author.
 *
 * FFmpeg can neither write the navigation files of a DVD-Video (IFO) nor its file system (ISO 9660
 * together with UDF). The programs are started directly, without a shell.
 */

#include "dvd.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <algorithm>
#include <chrono>
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#include "pilotconfig.h"

extern char **environ;

#define SECOND 90000LL
#define TARGET_SIZE 4590000000LL     // leaves a reserve for the navigation files and inaccuracies
#define MAX_LENGTH (4 * 3600 * SECOND)
#define CHAPTER (300 * SECOND)
#define MAX_CHAPTERS 99

// --- Planning --------------------------------------------------------------

bool PlanDvd(int64_t Length, int64_t AudioRate, double Scale, DvdPlan &Plan, std::string &Error)
{
  if (Length <= 0 || Length > MAX_LENGTH) {
     Error = Length > 0 ? "longer than 4 hours, which is too much for one DVD" : "there is nothing to export";
     return false;
     }
  // Headers take about 2 %, and there are two sectors with navigation data per second:
  const double all = TARGET_SIZE * 8.0 * Scale * SECOND / Length;
  Plan.maxBitRate = std::min<int64_t>(9000000, 9600000 - AudioRate);
  Plan.bitRate = std::min<int64_t>(int64_t(all * 0.975) - AudioRate - 40000, std::min<int64_t>(8000000, Plan.maxBitRate * 9 / 10));
  Plan.width = Plan.bitRate < 2400000 ? 352 : 720;
  if (Plan.bitRate < 1000000) {
     Error = "too long for one DVD";
     return false;
     }
  return true;
}

std::vector<int64_t> DvdChapters(const std::vector<int64_t> &Parts)
{
  for (int64_t distance = CHAPTER; ; distance *= 2) {
      std::vector<int64_t> chapters;
      int64_t begin = 0;
      for (int64_t length : Parts) {
          // The last one shouldn't be much shorter than the others:
          for (int64_t t = 0; t == 0 || t + distance / 2 <= length; t += distance)
              chapters.push_back(begin + t);
          begin += length;
          }
      if (chapters.size() <= MAX_CHAPTERS || distance > MAX_LENGTH) {
         if (chapters.size() > MAX_CHAPTERS)
            chapters.resize(MAX_CHAPTERS);
         return chapters;
         }
      }
}

// --- Programs --------------------------------------------------------------

static std::string FindProgram(const std::string &Name)
{
  const char *p = getenv("PATH");
  std::string path = std::string(p ? p : "") + ":/usr/local/bin:/usr/bin:/bin";
  for (size_t begin = 0; begin < path.size(); ) {
      const size_t end = std::min(path.find(':', begin), path.size());
      const std::string file = path.substr(begin, end - begin) + "/" + Name;
      struct stat st;
      if (file[0] == '/' && end > begin && stat(file.c_str(), &st) == 0 && S_ISREG(st.st_mode) && access(file.c_str(), X_OK) == 0)
         return file;
      begin = end + 1;
      }
  return "";
}

std::string DvdProblem(void)
{
  std::string missing;
  for (const char *name : { "dvdauthor", "genisoimage" }) {
      if (FindProgram(name).empty())
         missing += std::string(missing.empty() ? "" : " and ") + name;
      }
  return missing.empty() ? "" : missing + " not installed";
}

// Everything except standard input and output. VDR's files and devices must not stay open in
// the program. Only calls that are allowed between fork() and execve().
static void CloseFiles(void)
{
#if defined(__linux__) && defined(SYS_close_range)
  if (syscall(SYS_close_range, 3U, ~0U, 0U) == 0)
     return;
#endif
  long max = sysconf(_SC_OPEN_MAX);
  for (int i = 3; i < (max > 0 && max < 65536 ? max : 65536); i++)
      close(i);
}

// Runs the program until it ends. Poll is called several times per second. Returns false if it
// failed or has been stopped, Error then contains the last thing it has said.
static bool RunProgram(const std::vector<std::string> &Arguments, const std::atomic<bool> &Stop, const std::function<void(void)> &Poll, std::string &Error)
{
  const std::string program = FindProgram(Arguments[0]);
  if (program.empty()) {
     Error = Arguments[0] + " not installed";
     return false;
     }
  // No memory may be allocated after fork(), so prepare everything before:
  std::vector<char *> args, env;
  for (const std::string &a : Arguments)
      args.push_back(const_cast<char *>(a.c_str()));
  args.push_back(NULL);
  for (char **e = environ; e && *e; e++) {
      if (strncmp(*e, "VIDEO_FORMAT=", 13) && strncmp(*e, "LC_ALL=", 7))
         env.push_back(*e);
      }
  static char Format[] = "VIDEO_FORMAT=PAL", Locale[] = "LC_ALL=C"; // dvdauthor wants to know the first one for the menu that doesn't exist
  env.push_back(Format);
  env.push_back(Locale);
  env.push_back(NULL);
  int out[2];
  if (pipe(out) != 0) {
     Error = std::string("can't create a pipe: ") + strerror(errno);
     return false;
     }
  fcntl(out[0], F_SETFD, FD_CLOEXEC);
  const pid_t pid = fork();
  if (pid < 0) {
     Error = "can't start " + program + ": " + strerror(errno);
     close(out[0]);
     close(out[1]);
     return false;
     }
  if (pid == 0) {
     const int null = open("/dev/null", O_RDONLY);
     dup2(null, STDIN_FILENO);
     dup2(out[1], STDOUT_FILENO);
     dup2(out[1], STDERR_FILENO);
     CloseFiles();
     sigset_t none;
     sigemptyset(&none);
     sigprocmask(SIG_SETMASK, &none, NULL);
     for (int s : { SIGPIPE, SIGINT, SIGTERM, SIGHUP, SIGCHLD })
         signal(s, SIG_DFL);
     execve(program.c_str(), args.data(), env.data());
     _exit(127);
     }
  close(out[1]);
  fcntl(out[0], F_SETFL, O_NONBLOCK);
  std::string text;
  auto read_all = [&] {
    char s[4096];
    ssize_t n;
    while ((n = read(out[0], s, sizeof(s))) > 0) {
          text.append(s, n);
          if (text.size() > 8192)
             text.erase(0, text.size() - 4096);
          }
    return n != 0; // false at the end
    };
  typedef std::chrono::steady_clock Clock;
  Clock::time_point stopped;
  bool stopping = false, killed = false, open = true;
  int status = 0;
  for (;;) {
      if (open) {
         struct pollfd p = { out[0], POLLIN, 0 };
         if (poll(&p, 1, 200) > 0)
            open = read_all();
         }
      else
         usleep(20000);
      const pid_t r = waitpid(pid, &status, WNOHANG);
      if (r == pid)
         break;
      if (r < 0 && errno != EINTR) {
         status = 0; // somebody else has asked for it, so the files have to tell whether it worked
         break;
         }
      if (Stop && !stopping) {
         kill(pid, SIGTERM);
         stopping = true;
         stopped = Clock::now();
         }
      if (stopping && !killed && Clock::now() - stopped > std::chrono::seconds(3)) {
         kill(pid, SIGKILL);
         killed = true;
         }
      Poll();
      }
  if (open)
     read_all();
  close(out[0]);
  if (Stop)
     return false;
  if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
     return true;
  // The last lines tell the reason:
  std::replace(text.begin(), text.end(), '\r', '\n');
  while (!text.empty() && isspace((unsigned char)text.back()))
        text.pop_back();
  size_t begin = text.size();
  for (int lines = 0; lines < 3 && begin != std::string::npos && begin > 0; lines++)
      begin = text.rfind('\n', begin - 1);
  text = text.substr(begin == std::string::npos ? 0 : begin);
  std::replace(text.begin(), text.end(), '\n', ' ');
  Error = Arguments[0] + (WIFSIGNALED(status) ? " was terminated by signal " + std::to_string(WTERMSIG(status)) : " failed with code " + std::to_string(WEXITSTATUS(status))) + ":" + (text.empty() || text[0] != ' ' ? " " : "") + text;
  return false;
}

// --- Files -----------------------------------------------------------------

static int64_t FileSize(const std::string &File)
{
  struct stat st;
  return stat(File.c_str(), &st) == 0 ? int64_t(st.st_size) : 0;
}

static void ForEachFile(const std::string &Directory, const std::function<void(const std::string &File)> &Action)
{
  std::vector<std::string> names;
  if (DIR *d = opendir(Directory.c_str())) {
     while (struct dirent *e = readdir(d)) {
           if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
              names.push_back(e->d_name);
           }
     closedir(d);
     }
  for (const std::string &n : names)
      Action(Directory + "/" + n);
}

void RemoveDirectory(const std::string &Directory)
{
  ForEachFile(Directory, [](const std::string &File) {
    struct stat st;
    if (lstat(File.c_str(), &st) == 0 && S_ISDIR(st.st_mode))
       RemoveDirectory(File);
    else
       unlink(File.c_str());
    });
  rmdir(Directory.c_str());
}

static bool WriteFile(const std::string &File, const std::string &Text)
{
  FILE *f = fopen(File.c_str(), "w");
  if (!f)
     return false;
  const bool ok = fwrite(Text.data(), 1, Text.size(), f) == Text.size();
  return fclose(f) == 0 && ok;
}

// --- Authoring -------------------------------------------------------------

// A DVD only knows the languages with two letters.
static std::string ShortLanguage(const std::string &Language)
{
  static const char *Codes[][2] = {
    { "deu", "de" }, { "ger", "de" }, { "eng", "en" }, { "fra", "fr" }, { "fre", "fr" }, { "ita", "it" }, { "spa", "es" }, { "nld", "nl" }, { "dut", "nl" },
    { "por", "pt" }, { "dan", "da" }, { "swe", "sv" }, { "nor", "no" }, { "fin", "fi" }, { "isl", "is" }, { "ice", "is" }, { "pol", "pl" }, { "ces", "cs" },
    { "cze", "cs" }, { "slk", "sk" }, { "slo", "sk" }, { "slv", "sl" }, { "hun", "hu" }, { "ron", "ro" }, { "rum", "ro" }, { "bul", "bg" }, { "hrv", "hr" },
    { "srp", "sr" }, { "ell", "el" }, { "gre", "el" }, { "tur", "tr" }, { "rus", "ru" }, { "ukr", "uk" }, { "ara", "ar" }, { "heb", "he" }, { "jpn", "ja" },
    { "zho", "zh" }, { "chi", "zh" }, { "kor", "ko" },
    };
  for (auto &c : Codes) {
      if (Language == c[0])
         return c[1];
      }
  return "";
}

static std::string ChapterTime(int64_t Time)
{
  const long long ms = Time / 90;
  char s[40];
  snprintf(s, sizeof(s), "%lld:%02lld:%02lld.%03lld", ms / 3600000, ms / 60000 % 60, ms / 1000 % 60, ms % 1000);
  return s;
}

static std::string Xml(const std::string &Text)
{
  std::string s;
  for (char c : Text)
      s += c == '&' ? "&amp;" : c == '<' ? "&lt;" : c == '>' ? "&gt;" : c == '"' ? "&quot;" : std::string(1, c);
  return s;
}

bool AuthorDvd(const DvdTitle &Title, const std::string &Directory, const std::string &Image, const std::atomic<bool> &Stop,
               const std::function<void(double Progress)> &Progress, std::string &Error)
{
  // There is no menu, so the film begins at once. A 4:3 TV set shows 16:9 with black bars.
  std::string xml = "<dvdauthor>\n <vmgm/>\n <titleset>\n  <titles>\n   <video format=\"pal\" aspect=\"" + std::string(Title.wide ? "16:9\" widescreen=\"nopanscan" : "4:3") + "\"/>\n";
  for (const std::string &l : Title.languages) {
      const std::string code = ShortLanguage(l);
      xml += "   <audio format=\"ac3\"" + (code.empty() ? "" : " lang=\"" + code + "\"") + "/>\n";
      }
  std::string chapters;
  for (int64_t c : Title.chapters)
      chapters += (chapters.empty() ? "" : ",") + ChapterTime(c);
  xml += "   <pgc>\n    <vob file=\"" + Xml(Title.video) + "\" chapters=\"" + chapters + "\"/>\n   </pgc>\n  </titles>\n </titleset>\n</dvdauthor>\n";
  const std::string control = Directory + "/dvd.xml", disc = Directory + "/disc";
  const double size = std::max<double>(1, FileSize(Title.video));
  if (!WriteFile(control, xml)) {
     Error = "can't write " + control + ": " + strerror(errno);
     return false;
     }
  auto written = [&] {
    int64_t sum = 0;
    ForEachFile(disc + "/VIDEO_TS", [&](const std::string &File) { sum += FileSize(File); });
    return sum;
    };
  if (!RunProgram({ "dvdauthor", "-o", disc, "-x", control }, Stop, [&] { Progress(std::min(1.0, written() / size) / 2); }, Error))
     return false;
  if (FileSize(disc + "/VIDEO_TS/VIDEO_TS.IFO") <= 0 || FileSize(disc + "/VIDEO_TS/VTS_01_0.IFO") <= 0 || written() < size * 0.95) {
     Error = "dvdauthor hasn't created a complete DVD";
     return false;
     }
  unlink(Title.video.c_str());
  const double all = written();
  if (!RunProgram({ "genisoimage", "-quiet", "-dvd-video", "-V", Title.label, "-o", Image, disc }, Stop, [&] { Progress(0.5 + std::min(1.0, FileSize(Image) / all) / 2); }, Error))
     return false;
  if (FileSize(Image) < all) {
     Error = "genisoimage hasn't created a complete image";
     return false;
     }
  return true;
}
