/*
 * pilot-test.c: Serves a TS file as if it were a live channel, without VDR
 *
 * See the README file for copyright information and how to reach the author.
 *
 * Usage: pilot-test [-p port] [-e encoder] [-f full frame rate 1|2] [-s segment seconds] [-x max sessions]
 *                   [-c seconds] [-l count] [-m] [-r directory] [-F frames per second] [-t pid] file.ts...
 *        pilot-test -r directory [-F frames per second] -E target directory [-T title]
 *                   [-q low|medium|high] [-C h264|h265] [-S software|hardware] [-O mkv|dvd] [-W]
 * -c simulates a channel that is encrypted for the first seconds, -l lets the
 * first streams lose their tuner after two seconds. -m shows a menu in the pictures
 * from /grab.jpg, SIGUSR1 switches to the next channel.
 * -r serves a VDR recording as /recording/1/index.m3u8, -F gives its frame rate.
 * -t gives the PID of the teletext in the files.
 * -E exports the recording without its commercials to an MKV file, or to a DVD's image with
 * -O dvd, and quits. -W keeps the whole recording.
 * The files are available as channels 1, 2, ... and are repeated endlessly.
 */

#include <arpa/inet.h>
#include <locale.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "../export.h"
#include "../http.h"

static volatile sig_atomic_t Quit = 0;
static int EncryptedSeconds = 0;
static std::atomic<int> LoseCount{ 0 };
static std::atomic<int> CurrentChannel{ 1 };
static bool ShowMenu = false;
static int TeletextPid = 0;

// Feeds a file at the speed given by its PCR.
class FileSource : public StreamSource {
private:
  std::string file;
  int onlyPid;
  std::thread thread;
  std::atomic<bool> stop{ false };
  bool lose = false;
  Clock::time_point created = Clock::now();
  void Feed(TsBuffer *Buffer)
  {
    uint8_t p[188];
    while (!stop) {
          FILE *f = fopen(file.c_str(), "rb");
          if (!f)
             return;
          int64_t first = -1;
          auto start = Clock::now();
          while (!stop && fread(p, 1, sizeof(p), f) == sizeof(p)) {
                if (p[3] & 0x20 && p[4] >= 7 && p[5] & 0x10) {
                   int64_t pcr = (int64_t(p[6]) << 25) | (p[7] << 17) | (p[8] << 9) | (p[9] << 1) | (p[10] >> 7);
                   if (first < 0)
                      first = pcr;
                   auto due = start + std::chrono::milliseconds((pcr - first) / 90);
                   while (!stop && Clock::now() < due)
                         std::this_thread::sleep_for(std::chrono::milliseconds(5));
                   }
                int pid = (p[1] & 0x1F) << 8 | p[2];
                if (pid >= 0x100 && pid < 0x1000 && Clock::now() - created < std::chrono::seconds(EncryptedSeconds))
                   p[3] |= 0x80;
                if (!onlyPid || pid == onlyPid)
                   Buffer->Put(p);
                }
          fclose(f);
          }
  }
public:
  explicit FileSource(const std::string &File, int OnlyPid = 0) :file(File), onlyPid(OnlyPid) { lose = LoseCount-- > 0; }
  ~FileSource() { stop = true; if (thread.joinable()) thread.join(); }
  bool Start(TsBuffer &Buffer, std::string &) override { thread = std::thread(&FileSource::Feed, this, &Buffer); return true; }
  bool Alive(void) override { return !lose || Clock::now() - created < std::chrono::seconds(2); }
};

class FileFactory : public SourceFactory {
public:
  std::vector<std::string> files;
  bool Resolve(const std::string &Channel, std::string &Key, std::string &Name) override
  {
    int n = atoi(Channel.c_str());
    if (n < 1 || n > int(files.size()))
       return false;
    Key = std::to_string(n);
    Name = files[n - 1];
    return true;
  }
  std::string Current(void) override { return std::to_string(CurrentChannel.load()); }
  std::unique_ptr<StreamSource> Create(const std::string &Key, int) override
  {
    return std::unique_ptr<StreamSource>(new FileSource(files[atoi(Key.c_str()) - 1]));
  }
  std::unique_ptr<StreamSource> CreateTeletext(const std::string &Key, int) override
  {
    return std::unique_ptr<StreamSource>(TeletextPid ? new FileSource(files[atoi(Key.c_str()) - 1], TeletextPid) : NULL);
  }
};

// Provides just one recording.
class TestApi : public Api {
public:
  RecordingFiles files;
  bool Allowed(uint32_t) override { return true; }
  ApiReply Handle(const ApiRequest &) override { return ApiReply::Error(404, "not_found", "not available in this test"); }
  ApiReply FindRecording(int Id, const ApiRequest &, RecordingFiles &Files) override
  {
    if (Id != 1 || files.directory.empty())
       return ApiReply::Error(404, "unknown_recording", "there is no such recording");
    Files = files;
    return ApiReply();
  }
  std::string Grab(int, int, int) override { return ""; }
};

// A half transparent box with an opaque frame and a pattern of single pixels.
static bool TestMenu(OsdImage &Osd)
{
  if (!ShowMenu)
     return false;
  Osd.screenWidth = 1920;
  Osd.screenHeight = 1080;
  Osd.left = 200;
  Osd.top = 150;
  Osd.width = 800;
  Osd.height = 600;
  Osd.argb.assign(Osd.width * Osd.height, 0x80000080);
  for (int y = 0; y < Osd.height; y++) {
      for (int x = 0; x < Osd.width; x++) {
          if (x < 10 || y < 10 || x >= Osd.width - 10 || y >= Osd.height - 10)
             Osd.argb[y * Osd.width + x] = 0xFFFFFFFF;
          else if (y < 60)
             Osd.argb[y * Osd.width + x] = 0xFFFF8000;
          else if (y >= 300 && y < 400 && (x + y) & 1)
             Osd.argb[y * Osd.width + x] = 0xFFFFFFFF;
          }
      }
  return true;
}

static int Export(const RecordingFiles &Files, const std::string &Directory, const std::string &Title, const std::string &Quality, const std::string &Codec, const std::string &Encoder, const std::string &Format, bool Whole)
{
  Exporter exporter;
  exporter.SetDirectory(Directory);
  ExportRequest request;
  request.directory = Files.directory;
  request.framesPerSecond = Files.framesPerSecond > 0 ? Files.framesPerSecond : 25;
  request.start = time(NULL);
  request.title = Title;
  request.cut.wholeRecording = Whole;
  if (!ParseExportQuality(Quality, request.quality) || !ParseExportCodec(Codec, request.codec) || !ParseExportEncoder(Encoder, request.hardware) || !ParseExportFormat(Format, request.format)) {
     fprintf(stderr, "unknown quality, codec, encoder or format\n");
     return 2;
     }
  std::string code, error;
  if (exporter.Add(request, code, error).empty()) {
     fprintf(stderr, "%s\n", error.c_str());
     return 1;
     }
  while (!Quit && exporter.Busy()) {
        usleep(500000);
        fprintf(stderr, "%s", exporter.ListJson().c_str());
        }
  const std::string list = exporter.ListJson();
  printf("%s", list.c_str());
  return list.find("\"done\"") == std::string::npos;
}

int main(int argc, char *argv[])
{
  setlocale(LC_ALL, ""); // like VDR, this affects the decimal separator
  PilotLogToStderr = true;
  PilotConfig config;
  FileFactory factory;
  TestApi api;
  ChannelLogos logos;
  std::string web, host, target, title = "Test", quality, codec, encoder, format;
  bool whole = false;
  int c;
  while ((c = getopt(argc, argv, "p:e:f:s:x:c:l:mr:F:w:H:t:E:T:q:C:S:L:O:W")) != -1) {
        switch (c) {
          case 'p': config.port = atoi(optarg); break;
          case 'e': config.encoder = optarg; break;
          case 'f': config.fullFrameRate = atoi(optarg); break;
          case 's': config.segmentSeconds = atoi(optarg); break;
          case 'x': config.maxSessions = atoi(optarg); break;
          case 'c': EncryptedSeconds = atoi(optarg); break;
          case 'r': api.files.directory = api.files.name = optarg; break;
          case 'F': api.files.framesPerSecond = atof(optarg); break;
          case 'L': logos.SetDirectory(optarg); break;
          case 'w': web = optarg; break;
          case 'H': host = optarg; break;
          case 'E': target = optarg; break;
          case 'T': title = optarg; break;
          case 'q': quality = optarg; break;
          case 'C': codec = optarg; break;
          case 'S': encoder = optarg; break;
          case 'O': format = optarg; break;
          case 'W': whole = true; break;
          case 't': TeletextPid = strtol(optarg, NULL, 0); break;
          case 'm': ShowMenu = true; break;
          case 'l': LoseCount = atoi(optarg); break;
          default: return 2;
          }
        }
  factory.files.assign(argv + optind, argv + argc);
  signal(SIGINT, [](int) { Quit = 1; });
  static int NumFiles = int(factory.files.size());
  signal(SIGUSR1, [](int) { CurrentChannel = CurrentChannel % NumFiles + 1; });
  signal(SIGTERM, [](int) { Quit = 1; });
  if (!target.empty())
     return Export(api.files, target, title, quality, codec, encoder, format, whole);
  SessionManager manager(factory);
  manager.SetConfig(config);
  if (!manager.Codecs()->Usable())
     return 1;
  manager.Start();
  PictureGrabber grabber(factory, TestMenu);
  HttpServer server(manager, grabber, [](uint32_t Address) { return Address == htonl(INADDR_LOOPBACK); }, &api);
  TeletextService teletext(factory);
  server.SetTeletext(&teletext);
  server.SetLogos(&logos);
  server.SetWebDirectory(web);
  server.AddHostName(host);
  if (!server.Start(config.port))
     return 1;
  while (!Quit)
        usleep(100000);
  grabber.Stop();
  teletext.Stop();
  manager.Stop();
  server.Stop();
  return 0;
}
