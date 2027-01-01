/*
 * export.h: Converting recordings without commercials to MKV files and DVDs
 *
 * See the README file for copyright information and how to reach the author.
 */

#ifndef __VDRPILOT_EXPORT_H
#define __VDRPILOT_EXPORT_H

#include <atomic>
#include <condition_variable>
#include <list>
#include <memory>
#include <mutex>
#include <stdint.h>
#include <string>
#include <thread>
#include <time.h>
#include <vector>
#include "cutlist.h"

enum class ExportQuality { low, medium, high };
enum class ExportCodec { h264, h265 };
enum class ExportFormat { mkv, dvd };

// These return false if there is no such value. An empty name leaves it as it is.
bool ParseExportQuality(const std::string &Name, ExportQuality &Quality);
bool ParseExportCodec(const std::string &Name, ExportCodec &Codec);
bool ParseExportFormat(const std::string &Name, ExportFormat &Format);
bool ParseExportEncoder(const std::string &Name, bool &Hardware); // "software" or "hardware"

struct ExportRequest {
  int id = 0;                   // of the recording, only passed on to the clients
  std::string directory;        // of the recording
  double framesPerSecond = 25;
  time_t start = 0;             // of the recording, the client's key for it
  std::string title;            // from the programme guide, UTF-8
  CutRequest cut;
  ExportFormat format = ExportFormat::mkv;
  // Not for DVDs, which are always MPEG-2, with as much quality as there is space for:
  ExportQuality quality = ExportQuality::medium;
  ExportCodec codec = ExportCodec::h264;
  bool hardware = false;        // encode on the graphics card
};

// The name of the file without its extension, for instance
// "Tatort.German.720p.HDTV.x264-VDR" or "Tatort.German.PAL.DVDR-VDR".
struct ExportName {
  std::string title;
  time_t start = 0;
  bool withDate = false;        // to tell it from an existing file
  bool dual = false;            // a second language
  bool fullScreen = false;      // 4:3
  int height = 0;               // 576, 720, 1080 or 2160
  bool hdr = false;
  ExportCodec codec = ExportCodec::h264;
  bool dvd = false;             // instead of all the others
  std::string Get(void) const;
};

// Converts one recording after the other in the background, with the lowest priority.
class Exporter {
public:
  enum State { waiting, searching, converting, done, failed };
private:
  struct Job {
    int id = 0;
    ExportRequest request;
    State state = waiting;
    double progress = 0;        // of the present state, 0...1
    time_t stateSince = 0;
    CutMethod method = CutMethod::none;
    int commercials = 0;
    int64_t length = 0, removed = 0; // 90 kHz
    std::string file, code, error;
    int64_t size = 0;
    std::atomic<bool> stop{ false };
  };
  typedef std::shared_ptr<Job> JobPtr;
  struct Ability {
    bool hardware;
    ExportCodec codec;
    std::string problem;        // empty if it works
  };
  std::string directory, device;
  std::mutex probeMutex;        // protects the following member
  std::vector<Ability> abilities;
  std::vector<Ability> Abilities(void); // tests the encoders on first use
  mutable std::mutex mutex;     // protects the following members
  std::condition_variable changed;
  std::list<JobPtr> jobs;
  int lastId = 0;
  bool stopping = false;
  std::thread worker;
  void Work(void);
  void Run(Job &Job);
  bool Convert(Job &Job, const CutList &List, std::string &Error);
  bool ConvertDvd(Job &Job, const CutList &List, std::string &Error);
  void SetState(Job &Job, State State);
  std::string Json(const Job &Job) const;
public:
  ~Exporter() { Stop(); }
  void Stop(void);
  // Has to be called before anything else. Without a directory, exporting isn't possible.
  void SetDirectory(const std::string &Directory) { directory = Directory; }
  const std::string &Directory(void) const { return directory; }
  // The VAAPI render node, empty = automatic.
  void SetDevice(const std::string &Device) { device = Device; }
  // Finds out which encoders work. This may take some seconds, so better do it in advance.
  void Probe(void);
  // Returns the JSON object of the new export, or of the one that is already running for
  // this recording. Code and Error tell why it's not possible.
  std::string Add(const ExportRequest &Request, std::string &Code, std::string &Error);
  // Cancels an export or removes a finished one from the list. The file is kept.
  bool Remove(int Id);
  std::string ListJson(void);
  bool Busy(void) const;
  bool Uses(const std::string &Recording) const;
};

#endif //__VDRPILOT_EXPORT_H
