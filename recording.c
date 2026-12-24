/*
 * recording.c: Reading the files of a recording from any position
 *
 * See the README file for copyright information and how to reach the author.
 */

#include "recording.h"
#include <errno.h>
#include <string.h>
#include <sys/types.h>
#include <algorithm>

RecordingReader::RecordingReader(const std::string &Directory, double FramesPerSecond)
:directory(Directory)
,framesPerSecond(FramesPerSecond > 0 ? FramesPerSecond : 25)
{
}

RecordingReader::~RecordingReader()
{
  if (stream)
     fclose(stream);
}

// Each entry of the index file has 8 bytes (little endian): 40 bits offset, 7 bits
// reserved, 1 bit "independent" and 16 bits file number, see tIndexTs in VDR's recording.c.
bool RecordingReader::Load(std::string &Error)
{
  index.clear();
  FILE *f = fopen((directory + "/index").c_str(), "rbe");
  if (!f) {
     Error = std::string("can't read the recording's index: ") + strerror(errno);
     return false;
     }
  uint8_t b[8 * 1024];
  size_t n;
  while ((n = fread(b, 8, sizeof(b) / 8, f)) > 0) {
        for (const uint8_t *p = b; n > 0; n--, p += 8) {
            Entry e;
            e.offset = int64_t(p[0]) | int64_t(p[1]) << 8 | int64_t(p[2]) << 16 | int64_t(p[3]) << 24 | int64_t(p[4]) << 32;
            e.independent = p[5] & 0x80;
            e.file = uint16_t(p[6] | p[7] << 8);
            index.push_back(e);
            }
        }
  fclose(f);
  if (index.empty())
     Error = "the recording is empty";
  return !index.empty();
}

int64_t RecordingReader::Length(void) const
{
  return int64_t(index.size() * 90000.0 / framesPerSecond);
}

int64_t RecordingReader::Seek(int64_t Time)
{
  if (index.empty())
     return -1;
  size_t i = std::min(size_t(std::max<int64_t>(0, Time) * framesPerSecond / 90000 + 0.001), index.size() - 1);
  while (i > 0 && !index[i].independent)
        i--;
  if (!OpenFile(index[i].file) || fseeko(stream, off_t(index[i].offset), SEEK_SET) != 0)
     return -1;
  return int64_t(i * 90000.0 / framesPerSecond);
}

bool RecordingReader::OpenFile(int Number)
{
  if (stream)
     fclose(stream);
  char name[16];
  snprintf(name, sizeof(name), "/%05d.ts", Number);
  stream = fopen((directory + name).c_str(), "rbe");
  file = Number;
  return stream != NULL;
}

int RecordingReader::Read(uint8_t *Dest, int Size)
{
  while (stream) {
        size_t n = fread(Dest, 1, Size, stream);
        if (n > 0)
           return int(n);
        if (file >= index.back().file || !OpenFile(file + 1))
           break;
        }
  return 0;
}
