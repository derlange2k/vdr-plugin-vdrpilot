/*
 * demux.c: Reading the packets of a recording with a continuous time line
 *
 * See the README file for copyright information and how to reach the author.
 */

#include "demux.h"
#include <stdlib.h>
#include "pilotconfig.h"

#define SECOND 90000
#define PROBE_BYTES (30 * 1024 * 1024)

// --- RecordingDemuxer ------------------------------------------------------

int RecordingDemuxer::ReadCallback(void *Opaque, uint8_t *Buf, int Size)
{
  RecordingDemuxer *d = (RecordingDemuxer *)Opaque;
  int n = d->stop ? 0 : d->reader.Read(Buf, Size);
  return n > 0 ? n : AVERROR_EOF;
}

void RecordingDemuxer::Close(void)
{
  if (input)
     avformat_close_input(&input);
  if (io) {
     av_freep(&io->buffer);
     avio_context_free(&io);
     }
}

bool RecordingDemuxer::Open(int64_t Time, std::string &Error)
{
  Close();
  video = -1;
  offset = 0;
  last = AV_NOPTS_VALUE;
  start = reader.Seek(Time);
  if (start < 0) {
     Error = "can't read the recording";
     return false;
     }
  const int size = 188 * 256;
  io = avio_alloc_context((uint8_t *)av_malloc(size), size, 0, this, ReadCallback, NULL, NULL);
  input = avformat_alloc_context();
  input->pb = io;
  input->flags |= AVFMT_FLAG_CUSTOM_IO;
#if LIBAVFORMAT_VERSION_MAJOR >= 59
  const AVInputFormat *format = av_find_input_format("mpegts");
#else
  AVInputFormat *format = av_find_input_format("mpegts");
#endif
  int r = avformat_open_input(&input, NULL, format, NULL); // frees 'input' in case of an error
  if (r < 0)
     Error = "can't read the recording: " + AvError(r);
  return r >= 0;
}

bool RecordingDemuxer::Probe(void)
{
  input->probesize = PROBE_BYTES;
  input->max_analyze_duration = 5 * AV_TIME_BASE;
  return avformat_find_stream_info(input, NULL) >= 0;
}

bool RecordingDemuxer::Read(AVPacket *Packet)
{
  for (;;) {
      av_packet_unref(Packet);
      if (av_read_frame(input, Packet) < 0)
         return false;
      const AVStream *s = Stream(Packet);
      const AVMediaType type = s->codecpar->codec_type;
      if (s->codecpar->codec_id == AV_CODEC_ID_NONE || (type != AVMEDIA_TYPE_VIDEO && type != AVMEDIA_TYPE_AUDIO))
         continue;
      if (type == AVMEDIA_TYPE_VIDEO && video < 0)
         video = Packet->stream_index;
      if (type == AVMEDIA_TYPE_VIDEO && video != Packet->stream_index)
         continue;
      av_packet_rescale_ts(Packet, s->time_base, AVRational{ 1, SECOND });
      if (type == AVMEDIA_TYPE_VIDEO) {
         int64_t t = Packet->dts != AV_NOPTS_VALUE ? Packet->dts : Packet->pts;
         if (last == AV_NOPTS_VALUE) {
            if (!(Packet->flags & AV_PKT_FLAG_KEY) || Packet->pts == AV_NOPTS_VALUE)
               continue;
            offset = start - Packet->pts;
            }
         else if (t != AV_NOPTS_VALUE && llabs(t - last) > SECOND)
            offset -= t - last - SECOND / 25;
         if (t != AV_NOPTS_VALUE)
            last = t;
         }
      else if (last == AV_NOPTS_VALUE || Packet->pts == AV_NOPTS_VALUE)
         continue;
      // Sound from the other side of an interruption, whose time isn't known:
      else if (llabs(Packet->pts - last) > 5 * SECOND)
         continue;
      if (Packet->pts != AV_NOPTS_VALUE)
         Packet->pts += offset;
      if (Packet->dts != AV_NOPTS_VALUE)
         Packet->dts += offset;
      return true;
      }
}

// --- StreamDecoder ---------------------------------------------------------

FramePtr DownloadPicture(const AVFrame *Frame)
{
  FramePtr f(av_frame_alloc());
  if (!f || !Frame->hw_frames_ctx)
     return nullptr;
  f->format = reinterpret_cast<AVHWFramesContext *>(Frame->hw_frames_ctx->data)->sw_format;
  if (av_hwframe_transfer_data(f.get(), Frame, 0) < 0 || av_frame_copy_props(f.get(), Frame) < 0)
     return nullptr;
  return f;
}

// Takes the graphics card if it can decode this, otherwise the processor.
static AVPixelFormat SelectPixelFormat(AVCodecContext *Context, const AVPixelFormat *Formats)
{
  const AVHWDeviceType type = reinterpret_cast<AVHWDeviceContext *>(Context->hw_device_ctx->data)->type;
  for (int i = 0; const AVCodecHWConfig *c = avcodec_get_hw_config(Context->codec, i); i++) {
      if (c->device_type != type || !(c->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX))
         continue;
      for (const AVPixelFormat *f = Formats; *f != AV_PIX_FMT_NONE; f++) {
          if (*f == c->pix_fmt)
             return *f;
          }
      }
  return avcodec_default_get_format(Context, Formats);
}

bool StreamDecoder::Decode(const AVStream *Stream, const AVPacket *Packet, const Output &Output, int Threads)
{
  if (failed || (!codec && !Packet))
     return true;
  if (!codec) {
     const AVCodec *c = avcodec_find_decoder(Stream->codecpar->codec_id);
     codec.reset(c ? avcodec_alloc_context3(c) : NULL);
     if (codec) {
        avcodec_parameters_to_context(codec.get(), Stream->codecpar);
        codec->pkt_timebase = AVRational{ 1, SECOND };
        codec->thread_count = device ? 1 : Threads;
        if (device) {
           codec->hw_device_ctx = av_buffer_ref(device.get());
           codec->get_format = SelectPixelFormat;
           codec->extra_hw_frames = 4;
           }
        codec->log_level_offset = AV_LOG_DEBUG - AV_LOG_ERROR; // reception errors are not worth a message each
        }
     if (!codec || avcodec_open2(codec.get(), c, NULL) < 0) {
        PilotLog(PLOG_ERROR, "this FFmpeg can't decode %s", avcodec_get_name(Stream->codecpar->codec_id));
        failed = true;
        return true;
        }
     }
  int r = avcodec_send_packet(codec.get(), Packet);
  if (r < 0 && r != AVERROR(EAGAIN))
     return true;
  for (;;) {
      FramePtr frame(av_frame_alloc());
      if (avcodec_receive_frame(codec.get(), frame.get()) < 0)
         return true;
      frame->pts = frame->best_effort_timestamp;
      if (!Output(std::move(frame)))
         return false;
      }
}
