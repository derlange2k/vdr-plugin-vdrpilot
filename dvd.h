/*
 * dvd.h: Writing an image of a DVD-Video with dvdauthor and genisoimage
 *
 * See the README file for copyright information and how to reach the author.
 */

#ifndef __VDRPILOT_DVD_H
#define __VDRPILOT_DVD_H

#include <atomic>
#include <functional>
#include <stdint.h>
#include <string>
#include <vector>

#define DVD_CAPACITY 4700372992LL    // bytes of a DVD+R with a single layer, a DVD-R has a little more
#define DVD_MAX_AUDIO_RATE 448000    // of Dolby Digital
#define DVD_VIDEO_BUFFER 1835008     // bits
#define DVD_MUX_RATE 10080000        // bits per second

// The bit rate that fills a DVD.
struct DvdPlan {
  int width = 720;
  int64_t bitRate = 0, maxBitRate = 0; // of the picture
};

// Length in 90 kHz units, AudioRate is the sum of all sound tracks. Scale reduces the size if
// a previous attempt was too large. Returns false if the recording is too long.
bool PlanDvd(int64_t Length, int64_t AudioRate, double Scale, DvdPlan &Plan, std::string &Error);

// Chapters begin with each part and then every 5 minutes. Takes the parts' lengths, and returns
// positions in the result. 90 kHz.
std::vector<int64_t> DvdChapters(const std::vector<int64_t> &Parts);

// Tells which program is missing, or returns an empty string.
std::string DvdProblem(void);

struct DvdTitle {
  std::string video;                  // the file with the MPEG program stream
  std::string label;                  // name of the disc
  bool wide = true;                   // 16:9 instead of 4:3
  std::vector<std::string> languages; // of the sound tracks, ISO 639-2
  std::vector<int64_t> chapters;      // 90 kHz
};

// Creates the image in the given directory, which also gets the temporary files. Deletes the
// video as soon as it isn't needed any more, because all of them together are large.
bool AuthorDvd(const DvdTitle &Title, const std::string &Directory, const std::string &Image, const std::atomic<bool> &Stop,
               const std::function<void(double Progress)> &Progress, std::string &Error);

// Deletes a directory with all of its contents. Doesn't follow links.
void RemoveDirectory(const std::string &Directory);

#endif //__VDRPILOT_DVD_H
