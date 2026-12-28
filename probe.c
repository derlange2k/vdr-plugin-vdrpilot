/*
 * probe.c: The picture and sound format of the current channel
 *
 * See the README file for copyright information and how to reach the author.
 */

#include "probe.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define PROBE_PRIORITY  -98 // below everything else
#define PROBE_SECONDS   10
#define SCRAMBLED_SECONDS 25 // decryption may take a while to start
#define MEASURE_SECONDS 2   // for the bit rate
#define KEEP_SECONDS    60
#define RETRY_SECONDS   20  // after an error

static std::string CodecName(AVCodecID Id)
{
  switch (Id) {
    case AV_CODEC_ID_H264:       return "H.264";
    case AV_CODEC_ID_HEVC:       return "HEVC";
    case AV_CODEC_ID_MPEG2VIDEO: return "MPEG-2";
    case AV_CODEC_ID_MP1:
    case AV_CODEC_ID_MP2:
    case AV_CODEC_ID_MP3:        return "MPEG Audio";
    case AV_CODEC_ID_AC3:        return "Dolby Digital";
    case AV_CODEC_ID_EAC3:       return "Dolby Digital Plus";
    case AV_CODEC_ID_AAC:
    case AV_CODEC_ID_AAC_LATM:   return "AAC";
    case AV_CODEC_ID_DTS:        return "DTS";
    default:                     return avcodec_get_name(Id);
    }
}

static std::string AspectRatio(const AVCodecParameters *Par, AVRational Sar)
{
  if (Par->width <= 0 || Par->height <= 0)
     return "";
  double Ratio = double(Par->width) / Par->height * (Sar.num > 0 && Sar.den > 0 ? av_q2d(Sar) : 1);
  if (fabs(Ratio - 16.0 / 9) < 0.06) // 720 columns also contain a margin
     return "16:9";
  if (fabs(Ratio - 4.0 / 3) < 0.06)
     return "4:3";
  return Decimal(Ratio, 2) + ":1";
}

static int Channels(const AVCodecParameters *Par)
{
#ifdef PILOT_CH_LAYOUT
  return Par->ch_layout.nb_channels;
#else
  return Par->channels;
#endif
}

static void SetPicture(ChannelFormat &Format, AVFormatContext *Input, AVStream *Stream)
{
  const AVCodecParameters *Par = Stream->codecpar;
  Format.codec = CodecName(Par->codec_id);
  Format.width = Par->width;
  Format.height = Par->height;
  Format.interlaced = Par->field_order != AV_FIELD_UNKNOWN && Par->field_order != AV_FIELD_PROGRESSIVE;
  AVRational Rate = av_guess_frame_rate(Input, Stream, NULL);
  double Fps = Rate.num > 0 && Rate.den > 0 ? av_q2d(Rate) : 0;
  // Two fields are one picture, but FFmpeg sometimes counts the fields:
  if (Format.interlaced && Fps < 40)
     Fps *= 2;
  if (Fps < 121) // otherwise it's just the clock of the stream
     Format.hertz = Fps;
  if (const AVPixFmtDescriptor *d = av_pix_fmt_desc_get(AVPixelFormat(Par->format)))
     Format.bits = d->comp[0].depth;
  Format.aspect = AspectRatio(Par, av_guess_sample_aspect_ratio(Input, Stream, NULL));
  Format.hdr = Par->color_trc == AVCOL_TRC_ARIB_STD_B67 ? "HLG" : Par->color_trc == AVCOL_TRC_SMPTE2084 ? "HDR10" : "";
}

int ChannelProbe::ReadCallback(void *Opaque, uint8_t *Buf, int Size)
{
  ChannelProbe *p = (ChannelProbe *)Opaque;
  while (!p->stopping && p->source->Alive()) {
        auto Limit = p->deadline;
        if (p->buffer->MostlyScrambled())
           Limit += std::chrono::seconds(SCRAMBLED_SECONDS - PROBE_SECONDS);
        if (Clock::now() > Limit)
           break;
        int n = p->buffer->Get(Buf, Size, 200);
        if (n > 0)
           return n;
        }
  return AVERROR_EOF;
}

void ChannelProbe::Read(ChannelFormat &Format)
{
  const int size = 188 * 64;
  AVIOContext *io = avio_alloc_context((uint8_t *)av_malloc(size), size, 0, this, ReadCallback, NULL, NULL);
  AVFormatContext *input = avformat_alloc_context();
  input->pb = io;
  input->flags |= AVFMT_FLAG_CUSTOM_IO;
  input->probesize = 10 * 1000 * 1000;
  input->max_analyze_duration = 3 * AV_TIME_BASE; // some tracks never send anything
#if LIBAVFORMAT_VERSION_MAJOR >= 59
  const AVInputFormat *format = av_find_input_format("mpegts");
#else
  AVInputFormat *format = av_find_input_format("mpegts");
#endif
  if (avformat_open_input(&input, NULL, format, NULL) >= 0) { // frees 'input' in case of an error
     if (avformat_find_stream_info(input, NULL) >= 0) {
        int video = -1;
        for (unsigned i = 0; i < input->nb_streams; i++) {
            AVStream *s = input->streams[i];
            const AVCodecParameters *par = s->codecpar;
            if (par->codec_type == AVMEDIA_TYPE_VIDEO && video < 0) {
               video = int(i);
               SetPicture(Format, input, s);
               }
            else if (par->codec_type == AVMEDIA_TYPE_AUDIO) {
               AudioFormat a;
               a.pid = s->id;
               a.codec = CodecName(par->codec_id);
               std::string language;
               const AVDictionaryEntry *e = av_dict_get(s->metadata, "language", NULL, 0);
               AudioName(e ? e->value : NULL, AV_CODEC_ID_NONE, int(Format.audio.size()), a.name, language);
               a.channels = Channels(par);
               a.sampleRate = par->sample_rate;
               a.kbps = int(par->bit_rate / 1000);
               Format.audio.push_back(a);
               }
            }
        Format.complete = video >= 0 ? Format.width > 0 : !Format.audio.empty();
        // The bit rate of the picture isn't part of the stream:
        int64_t first = AV_NOPTS_VALUE, last = 0, bytes = 0;
        PacketPtr packet(av_packet_alloc());
        for ( ; video >= 0 && av_read_frame(input, packet.get()) >= 0; av_packet_unref(packet.get())) {
            if (packet->stream_index != video || packet->dts == AV_NOPTS_VALUE)
               continue;
            if (first == AV_NOPTS_VALUE)
               first = packet->dts;
            last = packet->dts;
            double seconds = (last - first) * av_q2d(input->streams[video]->time_base);
            if (seconds < 0 || seconds > 60)
               break; // the clock has changed
            if (seconds >= MEASURE_SECONDS) {
               Format.kbps = int(bytes * 8 / seconds / 1000);
               break;
               }
            bytes += packet->size;
            }
        }
     avformat_close_input(&input);
     }
  av_freep(&io->buffer);
  avio_context_free(&io);
}

void ChannelProbe::Receive(const std::string &Key, ChannelFormat &Format)
{
  TsBuffer b(40000);
  std::unique_ptr<StreamSource> s = factory.Create(Key, PROBE_PRIORITY);
  std::string Error;
  if (!s->Start(b, Error)) {
     PilotLog(PLOG_DEBUG, "can't find out the format: %s", Error.c_str());
     Format.error = "no_tuner";
     return;
     }
  buffer = &b;
  source = s.get();
  deadline = Clock::now() + std::chrono::seconds(PROBE_SECONDS);
  Read(Format);
  if (!Format.complete)
     Format.error = b.MostlyScrambled() ? "encrypted" : "no_signal";
  source = NULL;
  buffer = NULL;
  b.Close();
}

void ChannelProbe::Work(void)
{
  std::unique_lock<std::mutex> lock(mutex);
  for (;;) {
      changed.wait(lock, [this] { return stopping || wanted; });
      if (stopping)
         return;
      const std::string k = key;
      lock.unlock();
      ChannelFormat f;
      Receive(k, f);
      lock.lock();
      if (k != key)
         continue; // VDR has switched to another channel meanwhile
      // A single failure is no reason to forget the format, e.g. if all tuners are in use:
      if (f.complete || !format.complete)
         format = f;
      time = Clock::now();
      wanted = false;
      }
}

void ChannelProbe::Stop(void)
{
  {
    std::lock_guard<std::mutex> lock(mutex);
    stopping = true;
    changed.notify_all();
  }
  if (worker.joinable())
     worker.join();
}

ChannelFormat ChannelProbe::Get(const std::string &Key)
{
  std::lock_guard<std::mutex> lock(mutex);
  if (stopping)
     return ChannelFormat();
  if (Key != key) {
     key = Key;
     format = ChannelFormat();
     wanted = true;
     }
  else if (!wanted && Clock::now() - time > std::chrono::seconds(format.complete ? KEEP_SECONDS : RETRY_SECONDS))
     wanted = true;
  if (wanted && !worker.joinable())
     worker = std::thread(&ChannelProbe::Work, this);
  changed.notify_all();
  return format;
}
