/*
 * avcompat.h: FFmpeg includes and helpers that hide differences between
 *             FFmpeg versions (4.4 and later)
 *
 * See the README file for copyright information and how to reach the author.
 */

#ifndef __VDRPILOT_AVCOMPAT_H
#define __VDRPILOT_AVCOMPAT_H

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavcodec/bsf.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavformat/avformat.h>
#include <libavutil/audio_fifo.h>
#include <libavutil/avutil.h>
#include <libavutil/channel_layout.h>
#include <libavutil/hwcontext.h>
#include <libavutil/mathematics.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libswresample/swresample.h>
}

#include <memory>
#include <stdint.h>
#include <string>

#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(57, 28, 100)
#define PILOT_CH_LAYOUT 1 // AVChannelLayout, FFmpeg 5.1 and later
#endif

#if LIBAVFORMAT_VERSION_MAJOR >= 61
typedef const uint8_t PilotWriteBuf;
#else
typedef uint8_t PilotWriteBuf;
#endif

struct AvDeleter {
  void operator()(AVFrame *p) const { av_frame_free(&p); }
  void operator()(AVPacket *p) const { av_packet_free(&p); }
  void operator()(AVCodecContext *p) const { avcodec_free_context(&p); }
  void operator()(AVFilterGraph *p) const { avfilter_graph_free(&p); }
  void operator()(SwrContext *p) const { swr_free(&p); }
  void operator()(AVAudioFifo *p) const { av_audio_fifo_free(p); }
  void operator()(AVBufferRef *p) const { av_buffer_unref(&p); }
  void operator()(AVBSFContext *p) const { av_bsf_free(&p); }
};

typedef std::unique_ptr<AVFrame, AvDeleter> FramePtr;
typedef std::unique_ptr<AVPacket, AvDeleter> PacketPtr;
typedef std::unique_ptr<AVCodecContext, AvDeleter> CodecPtr;
typedef std::unique_ptr<AVFilterGraph, AvDeleter> GraphPtr;
typedef std::unique_ptr<SwrContext, AvDeleter> SwrPtr;
typedef std::unique_ptr<AVAudioFifo, AvDeleter> FifoPtr;
typedef std::unique_ptr<AVBufferRef, AvDeleter> BufferPtr;
typedef std::unique_ptr<AVBSFContext, AvDeleter> FilterPtr;

inline std::string AvError(int Error)
{
  char s[AV_ERROR_MAX_STRING_SIZE] = "";
  av_strerror(Error, s, sizeof(s));
  return s;
}

// Do both fields of the picture show different moments?
inline bool IsInterlaced(const AVFrame *Frame, bool &TopFirst)
{
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(58, 7, 100)
  TopFirst = Frame->flags & AV_FRAME_FLAG_TOP_FIELD_FIRST;
  return Frame->flags & AV_FRAME_FLAG_INTERLACED;
#else
  TopFirst = Frame->top_field_first;
  return Frame->interlaced_frame;
#endif
}

inline void SetInterlaced(AVFrame *Frame, bool TopFirst)
{
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(58, 7, 100)
  Frame->flags |= AV_FRAME_FLAG_INTERLACED;
  Frame->flags = TopFirst ? Frame->flags | AV_FRAME_FLAG_TOP_FIELD_FIRST : Frame->flags & ~AV_FRAME_FLAG_TOP_FIELD_FIRST;
#else
  Frame->interlaced_frame = 1;
  Frame->top_field_first = TopFirst;
#endif
}

inline int FrameChannels(const AVFrame *Frame)
{
#ifdef PILOT_CH_LAYOUT
  return Frame->ch_layout.nb_channels;
#else
  return Frame->channels;
#endif
}

inline void SetChannels(AVFrame *Frame, int Channels)
{
#ifdef PILOT_CH_LAYOUT
  av_channel_layout_default(&Frame->ch_layout, Channels);
#else
  Frame->channels = Channels;
  Frame->channel_layout = av_get_default_channel_layout(Channels);
#endif
}

inline void SetChannels(AVCodecContext *Ctx, int Channels)
{
#ifdef PILOT_CH_LAYOUT
  av_channel_layout_default(&Ctx->ch_layout, Channels);
#else
  Ctx->channels = Channels;
  Ctx->channel_layout = av_get_default_channel_layout(Channels);
#endif
}

inline int ParameterChannels(const AVCodecParameters *Par)
{
#ifdef PILOT_CH_LAYOUT
  return Par->ch_layout.nb_channels;
#else
  return Par->channels;
#endif
}

// Creates a resampler from the format of the given frame to 2 or 6 channels.
inline SwrContext *NewResampler(const AVFrame *In, AVSampleFormat Format, int Rate, int Channels)
{
  SwrContext *swr = NULL;
#ifdef PILOT_CH_LAYOUT
  AVChannelLayout out = {};
  av_channel_layout_default(&out, Channels);
  AVChannelLayout in = {}; // av_channel_layout_copy() releases the previous contents
  if (In->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC)
     av_channel_layout_default(&in, In->ch_layout.nb_channels);
  else if (av_channel_layout_copy(&in, &In->ch_layout) < 0)
     return NULL;
  int r = swr_alloc_set_opts2(&swr, &out, Format, Rate, &in, AVSampleFormat(In->format), In->sample_rate, 0, NULL);
  av_channel_layout_uninit(&in);
  if (r < 0)
     return NULL;
#else
  int64_t in = In->channel_layout ? int64_t(In->channel_layout) : av_get_default_channel_layout(In->channels);
  swr = swr_alloc_set_opts(NULL, av_get_default_channel_layout(Channels), Format, Rate, in, AVSampleFormat(In->format), In->sample_rate, 0, NULL);
#endif
  if (swr && swr_init(swr) < 0)
     swr_free(&swr);
  return swr;
}

#endif //__VDRPILOT_AVCOMPAT_H
