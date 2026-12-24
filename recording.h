/*
 * recording.h: Reading the files of a recording from any position
 *
 * See the README file for copyright information and how to reach the author.
 */

#ifndef __VDRPILOT_RECORDING_H
#define __VDRPILOT_RECORDING_H

#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>

// Reads the files 00001.ts, 00002.ts, ... in a recording's directory. The time of a
// picture is derived from its position in VDR's index file, because the time stamps in
// the stream may jump, for instance after an interruption.
class RecordingReader {
private:
  struct Entry {
    int64_t offset;
    uint16_t file;
    bool independent;
  };
  const std::string directory;
  const double framesPerSecond;
  std::vector<Entry> index;
  FILE *stream = NULL;
  int file = 0;
  bool OpenFile(int Number);
public:
  RecordingReader(const std::string &Directory, double FramesPerSecond);
  ~RecordingReader();
  RecordingReader(const RecordingReader &) = delete;
  RecordingReader &operator=(const RecordingReader &) = delete;
  // Loads the index as it is now, a recording that is still running gets longer later.
  bool Load(std::string &Error);
  size_t Frames(void) const { return index.size(); }
  int64_t Length(void) const; // 90 kHz
  // Goes to the last independent picture at or before the given time and returns
  // the time of this picture (90 kHz), or -1 if there is none.
  int64_t Seek(int64_t Time);
  // Returns the number of bytes read, or 0 at the end.
  int Read(uint8_t *Dest, int Size);
};

#endif //__VDRPILOT_RECORDING_H
