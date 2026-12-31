/*
 * format.h: The picture size and sound of recordings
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

struct RecordingFormat {
  int width = 0; // 0 if there is no picture, for instance in a radio recording
  int height = 0;
  bool dolby = false;     // there is a Dolby Digital (Plus) sound track
  bool dolbyPlus = false; // there is a Dolby Digital Plus (E-AC-3) sound track
};

// Reads the format from the beginning of the recording. Returns false if there is
// neither a picture nor a complete list of streams (yet).
bool ReadFormat(const std::string &Directory, RecordingFormat &Format);

// Reads the formats in the background, because this may take a while for many
// recordings, and keeps them in a file.
class FormatCache {
private:
  struct Entry {
    RecordingFormat format;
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
  bool modified = false; // there are formats that aren't in the file
  void Save(std::unique_lock<std::mutex> &Lock);
  void Action(void);
public:
  FormatCache(void) {}
  ~FormatCache();
  FormatCache(const FormatCache &) = delete;
  FormatCache &operator=(const FormatCache &) = delete;
  // Reads the formats found earlier and saves new ones to this file from now on.
  void Load(const std::string &FileName);
  // Returns false if the format is still to be read. Never waits for a disk.
  bool Get(const std::string &Directory, RecordingFormat &Format);
};

#endif //__VDRPILOT_FORMAT_H
