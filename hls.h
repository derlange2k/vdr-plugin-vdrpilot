/*
 * hls.h: HLS segments and playlists, all kept in memory
 *
 * See the README file for copyright information and how to reach the author.
 */

#ifndef __VDRPILOT_HLS_H
#define __VDRPILOT_HLS_H

#include <condition_variable>
#include <deque>
#include <mutex>
#include <vector>
#include "avcompat.h"
#include "pilotconfig.h"
#include "video.h"

typedef std::shared_ptr<const std::vector<uint8_t>> SegmentData;

// One video quality level or one audio track. Written by the transcoder
// thread, read by the HTTP threads.
class Rendition {
public:
  const bool isVideo;
  const std::string uri;    // "v0", "a1", ...
  VideoVariant video = {};
  std::string name;         // audio only, as shown in the player's menu
  std::string language;     // audio only, e.g. "de", may be empty
private:
  struct Segment {
    int64_t sequence;
    int64_t start;          // 90 kHz
    double duration;
    SegmentData data;
  };
  const int segmentSeconds;
  const int windowSeconds;
  std::mutex &mutex;        // protects 'segments', 'codecs'
  std::condition_variable &changed;
  std::deque<Segment> segments;
  std::string codecs;
  // Only used by the transcoder thread:
  AVFormatContext *muxer = NULL;
  std::shared_ptr<std::vector<uint8_t>> current;
  int64_t sequence = -1;
  int64_t segmentStart = 0;
  static int WriteCallback(void *Opaque, PilotWriteBuf *Buf, int Size);
  void CloseMuxer(void);
  bool OpenMuxer(const AVCodecContext *Encoder);
  void FinishSegment(int64_t End);
public:
  Rendition(bool IsVideo, const std::string &Uri, const PilotConfig &Config, std::mutex &Mutex, std::condition_variable &Changed);
  ~Rendition();
  Rendition(const Rendition &) = delete;
  Rendition &operator=(const Rendition &) = delete;
  bool Write(AVPacket *Packet, const AVCodecContext *Encoder);
  void Finish(int64_t End); // completes the last segment
  // The caller must hold the mutex for all of these:
  void Clear(void) { segments.clear(); }
  void Reset(void); // for starting again at another position, transcoder thread only
  bool Ready(size_t Segments = 1) const { return segments.size() >= Segments; }
  const std::string &Codecs(void) const { return codecs; }
  int64_t LastSequence(void) const { return segments.empty() ? -1 : segments.back().sequence; }
  SegmentData Find(int64_t Sequence) const;
  std::string Playlist(time_t StartTime) const;
};

#endif //__VDRPILOT_HLS_H
