/*
 * format.h: The picture size of recordings
 *
 * See the README file for copyright information and how to reach the author.
 */

#ifndef __VDRPILOT_FORMAT_H
#define __VDRPILOT_FORMAT_H

#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>

struct PictureSize {
  int width = 0; // 0 if there is no picture, for instance in a radio recording
  int height = 0;
};

// Reads the size from the beginning of the recording. Returns false if there is
// neither a picture nor a complete list of streams (yet).
bool ReadPictureSize(const std::string &Directory, PictureSize &Size);

// Reads the sizes in the background, because this may take a while for many
// recordings, and keeps them in a file.
class FormatCache {
private:
  struct Entry {
    PictureSize size;
    bool waiting = true;
    bool failed = false;
    std::chrono::steady_clock::time_point time;
  };
  std::mutex mutex;
  std::condition_variable changed;
  std::map<std::string, Entry> entries;
  std::deque<std::string> queue;
  std::thread thread;
  bool stop = false;
  std::string fileName;
  bool modified = false; // there are sizes that aren't in the file
  void Save(std::unique_lock<std::mutex> &Lock);
  void Action(void);
public:
  FormatCache(void) {}
  ~FormatCache();
  FormatCache(const FormatCache &) = delete;
  FormatCache &operator=(const FormatCache &) = delete;
  // Reads the sizes found earlier and saves new ones to this file from now on.
  void Load(const std::string &FileName);
  // Returns false if the size is still to be read. Never waits for a disk.
  bool Get(const std::string &Directory, PictureSize &Size);
};

#endif //__VDRPILOT_FORMAT_H
