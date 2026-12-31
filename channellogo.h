/*
 * channellogo.h: Logos of the channels
 *
 * See the README file for copyright information and how to reach the author.
 */

#ifndef __VDRPILOT_CHANNELLOGO_H
#define __VDRPILOT_CHANNELLOGO_H

#include <chrono>
#include <map>
#include <mutex>
#include <string>

#define LOGO_DIRECTORY "/usr/share/vdr/channellogos"

// A directory with files named like the channels in lower case, for example
// "das erste hd.png", or like their ids. Skins use the same files.
//
// All functions may be called from several threads at the same time.
class ChannelLogos {
private:
  struct Logo {
    std::string file;
    std::string version; // changes with the file
  };
  std::mutex mutex;
  std::string directory;
  std::map<std::string, Logo> logos; // by name in lower case, without ".png"
  std::chrono::steady_clock::time_point readTime;
  bool isRead = false;
  void Read(void);
public:
  // To be called before the server starts. Without a directory there are no logos.
  void SetDirectory(const std::string &Directory);
  // Returns the address of the channel's logo on this server, or an empty string if
  // there is none. The name must be in the system's character set, like the file names.
  std::string Address(const std::string &Id, const std::string &Name);
  // Returns the file with this name, or an empty string. Only files Address() could have
  // returned are found, so nothing outside of the directory. IsCurrent is true if the
  // client has asked for the current version, which it may then keep.
  std::string File(const std::string &Name, const std::string &Version, bool &IsCurrent);
  };

#endif //__VDRPILOT_CHANNELLOGO_H
