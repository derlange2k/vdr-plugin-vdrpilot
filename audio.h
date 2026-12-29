/*
 * audio.h: Converting one broadcast audio track to AAC or Dolby Digital
 *
 * See the README file for copyright information and how to reach the author.
 */

#ifndef __VDRPILOT_AUDIO_H
#define __VDRPILOT_AUDIO_H

#include <functional>
#include <string>
#include "avcompat.h"

class AudioTrack {
public:
  typedef std::function<void(AVPacket *Packet, const AVCodecContext *Encoder)> Output;
  enum { RATE = 48000 };
private:
  CodecPtr encoder;
  SwrPtr resampler;
  FifoPtr fifo;
  Output output;
  int inRate = 0, inFormat = -1, inChannels = 0;
  int channels = 2;
  int64_t tolerance; // smaller deviations of the time stamps are not corrected, in samples
  int64_t encoded; // samples handed to the encoder, this is the track's clock
  int64_t End(void) const { return encoded + av_audio_fifo_size(fifo.get()); }
  bool AddSilence(int64_t Samples);
  bool Encode(void);
public:
  AudioTrack(Output Output);
  // Start is the position of the first sample, in 90 kHz units. Tolerance is given in ms.
  bool Open(const std::string &EncoderName, int Kbps, int64_t Start, int Channels = 2, int Tolerance = 100);
  const AVCodecContext *Encoder(void) const { return encoder.get(); }
  // Frame->pts is the position in 90 kHz units, or AV_NOPTS_VALUE to append.
  bool Push(const AVFrame *Frame);
  // Makes sure there is sound (or silence) at least up to the given position,
  // because players stop if one of the renditions gets no more data.
  bool FillUntil(int64_t Position);
};

#endif //__VDRPILOT_AUDIO_H
