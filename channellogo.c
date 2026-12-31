/*
 * channellogo.c: Logos of the channels
 *
 * See the README file for copyright information and how to reach the author.
 */

#include "channellogo.h"
#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include "pilotconfig.h"

#define READ_SECONDS  60               // new files are found after this time
#define MAX_LOGO_SIZE (2 * 1024 * 1024)

// Only ASCII letters, like the skins do. Others depend on the locale.
static std::string LowerAscii(std::string s)
{
  for (char &c : s) {
      if (c >= 'A' && c <= 'Z')
         c += 'a' - 'A';
      }
  return s;
}

static std::string UrlEncode(const std::string &s)
{
  std::string r;
  for (unsigned char c : s) {
      if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || strchr("-._~", c))
         r += char(c);
      else {
         char buffer[4];
         snprintf(buffer, sizeof(buffer), "%%%02X", c);
         r += buffer;
         }
      }
  return r;
}

void ChannelLogos::SetDirectory(const std::string &Directory)
{
  std::lock_guard<std::mutex> lock(mutex);
  directory = Directory;
  if (directory.empty())
     return;
  Read();
  if (!logos.empty())
     PilotLog(PLOG_INFO, "found %d channel logos in %s", int(logos.size()), directory.c_str());
  else
     PilotLog(PLOG_INFO, "no channel logos in %s", directory.c_str());
}

void ChannelLogos::Read(void)
{
  const auto now = std::chrono::steady_clock::now();
  if (directory.empty() || (isRead && now - readTime < std::chrono::seconds(READ_SECONDS)))
     return;
  isRead = true;
  readTime = now;
  logos.clear();
  DIR *d = opendir(directory.c_str());
  if (!d)
     return;
  while (struct dirent *e = readdir(d)) {
        const std::string file = e->d_name;
        const size_t length = file.size();
        if (length < 5 || file[0] == '.' || LowerAscii(file.substr(length - 4)) != ".png")
           continue;
        struct stat st; // of the file a link points to
        if (stat((directory + "/" + file).c_str(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size > MAX_LOGO_SIZE)
           continue;
        char version[48];
        snprintf(version, sizeof(version), "%llx-%llx", (unsigned long long)st.st_mtime, (unsigned long long)st.st_size);
        const std::string name = LowerAscii(file.substr(0, length - 4));
        Logo &logo = logos[name];
        // If the names only differ in case, take the one the skins use:
        if (logo.file.empty() || file == name + ".png") {
           logo.file = file;
           logo.version = version;
           }
        }
  closedir(d);
}

std::string ChannelLogos::Address(const std::string &Id, const std::string &Name)
{
  std::lock_guard<std::mutex> lock(mutex);
  Read();
  // The id is for names that can't be a file name, and to have another logo for just one channel:
  auto i = logos.find(LowerAscii(Id));
  if (i == logos.end())
     i = logos.find(LowerAscii(Name));
  return i != logos.end() ? "/logo/" + UrlEncode(i->first) + ".png?v=" + i->second.version : "";
}

std::string ChannelLogos::File(const std::string &Name, const std::string &Version, bool &IsCurrent)
{
  std::lock_guard<std::mutex> lock(mutex);
  Read();
  auto i = Name.size() > 4 && Name.compare(Name.size() - 4, 4, ".png") == 0 ? logos.find(Name.substr(0, Name.size() - 4)) : logos.end();
  if (i == logos.end())
     return "";
  IsCurrent = Version == i->second.version;
  return directory + "/" + i->second.file;
}
