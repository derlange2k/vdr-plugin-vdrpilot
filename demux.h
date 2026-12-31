/*
 * demux.h: Reading the packets of a recording with a continuous time line
 *
 * See the README file for copyright information and how to reach the author.
 */

#ifndef __VDRPILOT_DEMUX_H
#define __VDRPILOT_DEMUX_H

#include <atomic>
#include <functional>
#include "avcompat.h"
#include "recording.h"

// The time stamps of all packets are given in 90 kHz units from the beginning of the
// recording, as derived from VDR's index. Jumps after an interruption are removed.
class RecordingDemuxer {
private:
  RecordingReader &reader;
  const std::atomic<bool> &stop;
  AVFormatContext *input = NULL;
  AVIOContext *io = NULL;
  int video = -1;
  int64_t start = -1;     // time of the picture the reader has been positioned at
  int64_t offset = 0;
  int64_t last = AV_NOPTS_VALUE; // decoding time of the last picture, without offset
  static int ReadCallback(void *Opaque, uint8_t *Buf, int Size);
  void Close(void);
public:
  RecordingDemuxer(RecordingReader &Reader, const std::atomic<bool> &Stop) :reader(Reader), stop(Stop) {}
  ~RecordingDemuxer() { Close(); }
  RecordingDemuxer(const RecordingDemuxer &) = delete;
  RecordingDemuxer &operator=(const RecordingDemuxer &) = delete;
  // Begins at the last independent picture at or before the given time.
  bool Open(int64_t Time, std::string &Error);
  // Finds out the parameters of all streams, which takes some time.
  bool Probe(void);
  // Only returns packets of the first video stream and of all audio streams, beginning
  // with an independent picture.
  bool Read(AVPacket *Packet);
  const AVFormatContext *Input(void) const { return input; }
  const AVStream *Stream(const AVPacket *Packet) const { return input->streams[Packet->stream_index]; }
  bool IsVideo(const AVPacket *Packet) const { return Packet->stream_index == video; }
  int64_t Start(void) const { return start; }
};

// Decodes the packets of one stream of a RecordingDemuxer. The pictures and sound have
// the same time stamps as the packets.
// Copies a picture from the graphics card. Returns NULL if that fails.
FramePtr DownloadPicture(const AVFrame *Frame);

class StreamDecoder {
private:
  CodecPtr codec;
  std::shared_ptr<AVBufferRef> device;
  bool failed = false;
public:
  // With a device the pictures may stay on the graphics card, see DownloadPicture().
  explicit StreamDecoder(const std::shared_ptr<AVBufferRef> &Device = nullptr) :device(Device) {}
  typedef std::function<bool(FramePtr Frame)> Output; // returns false to stop
  const AVCodecContext *Codec(void) const { return codec.get(); }
  // Packet may be NULL at the end. Damaged data is skipped. Returns false if Output did.
  bool Decode(const AVStream *Stream, const AVPacket *Packet, const Output &Output, int Threads = 1);
};

#endif //__VDRPILOT_DEMUX_H
