/*
 * cutlist.h: Finding the commercials in a recording
 *
 * See the README file for copyright information and how to reach the author.
 */

#ifndef __VDRPILOT_CUTLIST_H
#define __VDRPILOT_CUTLIST_H

#include <atomic>
#include <functional>
#include <string>
#include <vector>
#include "avcompat.h"
#include "recording.h"

struct TimeSpan { // 90 kHz, 'end' doesn't belong to it any more
  int64_t begin, end;
  int64_t Length(void) const { return end - begin; }
};

enum class CutMethod {
  none,  // nothing has been cut, except what comes before and after the programme
  marks, // VDR's editing marks
  logo   // the channel's logo
};

struct CutRequest {
  bool wholeRecording = false;  // keep everything
  bool ignoreMarks = false;     // these are left over from editing
  int64_t programmeBegin = -1;  // where the programme should be according to the programme
  int64_t programmeEnd = -1;    // guide, 90 kHz, or -1 if unknown
};

// What is common to most pictures of the parts to be kept.
struct PictureShape {
  int width = 0, height = 0;
  AVRational sar = { 1, 1 };
  AVColorSpace colorspace = AVCOL_SPC_UNSPECIFIED;
  double left = 0, top = 0, right = 0, bottom = 0; // black bars as a fraction of the size
};

struct CutList {
  CutMethod method = CutMethod::none;
  std::vector<TimeSpan> parts;  // to be kept, in chronological order
  int commercials = 0;          // number of breaks
  PictureShape shape;
  int64_t Length(void) const { int64_t l = 0; for (const TimeSpan &p : parts) l += p.Length(); return l; }
};

// Programmes show the channel's logo, commercials don't. The exact position of a cut is
// where the picture is black, the sound is silent or the scene changes. If the sound
// changes between 5.1 and stereo near a break, or a film's black bars
// disappear and come back, the cut is there. VDR's editing
// marks have priority if there are any. Progress gets values from 0 to 1.
bool FindCommercials(const std::string &Directory, double FramesPerSecond, const CutRequest &Request, const std::atomic<bool> &Stop,
                     const std::function<void(double Progress)> &Progress, CutList &List, std::string &Error);

// h:mm:ss.s for the log.
std::string RecordingTime(int64_t Time);

// Exported for tests:
std::vector<TimeSpan> ReadMarks(const std::string &Directory, double FramesPerSecond, int64_t Length);

#endif //__VDRPILOT_CUTLIST_H
