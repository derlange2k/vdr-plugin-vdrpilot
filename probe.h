/*
 * probe.h: The picture and sound format of the current channel
 *
 * See the README file for copyright information and how to reach the author.
 */

#ifndef __VDRPILOT_PROBE_H
#define __VDRPILOT_PROBE_H

#include "session.h"

struct AudioFormat {
  int pid = 0;
  std::string codec, name;
  int channels = 0; // 0 if nothing has been sent on this track
  int sampleRate = 0;
  int kbps = 0;
};

struct ChannelFormat {
  bool complete = false;    // the following members are set
  std::string codec;        // of the picture, empty for a radio station
  int width = 0, height = 0;
  double hertz = 0;         // pictures per second, or half pictures if interlaced
  bool interlaced = false;
  int bits = 0;             // per color
  std::string aspect, hdr;
  int kbps = 0;             // of the picture
  std::vector<AudioFormat> audio;
  std::string error;        // why it isn't known
};

// Receives the current channel for some seconds, with a very low priority. Usually it is
// received anyway. The format may change with every programme, so this is repeated for as
// long as somebody asks.
class ChannelProbe {
private:
  SourceFactory &factory;
  std::mutex mutex; // protects the following members
  std::condition_variable changed;
  std::thread worker;
  std::string key;  // the channel 'format' belongs to
  ChannelFormat format;
  bool wanted = false;
  Clock::time_point time; // when 'format' has been found
  std::atomic<bool> stopping{ false };
  // Only used by the worker thread:
  TsBuffer *buffer = NULL;
  StreamSource *source = NULL;
  Clock::time_point deadline;
  static int ReadCallback(void *Opaque, uint8_t *Buf, int Size);
  void Work(void);
  void Receive(const std::string &Key, ChannelFormat &Format);
  void Read(ChannelFormat &Format);
public:
  explicit ChannelProbe(SourceFactory &Factory) :factory(Factory) {}
  ~ChannelProbe() { Stop(); }
  void Stop(void);
  // Never waits. The format is incomplete and has no error while it is being found out.
  ChannelFormat Get(const std::string &Key);
};

#endif //__VDRPILOT_PROBE_H
