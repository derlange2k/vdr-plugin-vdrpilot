/*
 * audio.c: Converting one broadcast audio track to AAC or Dolby Digital
 *
 * See the README file for copyright information and how to reach the author.
 */

#include "audio.h"
#include <algorithm>
#include "pilotconfig.h"

AudioTrack::AudioTrack(Output Output)
:output(Output)
,tolerance(RATE / 10)
,encoded(0)
{
}

bool AudioTrack::Open(const std::string &EncoderName, int Kbps, int64_t Start, int Channels, int Tolerance)
{
  channels = Channels;
  tolerance = int64_t(Tolerance) * RATE / 1000;
  const AVCodec *codec = avcodec_find_encoder_by_name(EncoderName.c_str());
  if (!codec)
     return false;
  encoder.reset(avcodec_alloc_context3(codec));
  encoder->log_level_offset = AV_LOG_INFO - AV_LOG_ERROR; // errors only
  encoder->sample_rate = RATE;
  encoder->sample_fmt = EncoderName == "libfdk_aac" ? AV_SAMPLE_FMT_S16 : AV_SAMPLE_FMT_FLTP;
  encoder->bit_rate = Kbps * 1000;
  encoder->time_base = AVRational{ 1, RATE };
  SetChannels(encoder.get(), channels);
  int r = avcodec_open2(encoder.get(), codec, NULL);
  if (r < 0) {
     PilotLog(PLOG_ERROR, "can't open audio encoder %s: %s", EncoderName.c_str(), AvError(r).c_str());
     encoder.reset();
     return false;
     }
  fifo.reset(av_audio_fifo_alloc(encoder->sample_fmt, channels, RATE));
  encoded = av_rescale(Start, RATE, 90000);
  return fifo != nullptr;
}

bool AudioTrack::AddSilence(int64_t Samples)
{
  while (Samples > 0) {
        FramePtr f(av_frame_alloc());
        f->nb_samples = int(std::min<int64_t>(Samples, RATE / 10));
        f->format = encoder->sample_fmt;
        f->sample_rate = RATE;
        SetChannels(f.get(), channels);
        if (av_frame_get_buffer(f.get(), 0) < 0)
           return false;
        av_samples_set_silence(f->extended_data, 0, f->nb_samples, channels, encoder->sample_fmt);
        if (av_audio_fifo_write(fifo.get(), (void **)f->extended_data, f->nb_samples) < f->nb_samples)
           return false;
        Samples -= f->nb_samples;
        if (!Encode())
           return false;
        }
  return true;
}

bool AudioTrack::Push(const AVFrame *Frame)
{
  if (Frame->nb_samples <= 0 || Frame->sample_rate <= 0)
     return true;
  if (!resampler || Frame->sample_rate != inRate || Frame->format != inFormat || FrameChannels(Frame) != inChannels) {
     // Happens when a film with Dolby Digital 5.1 follows a stereo programme.
     resampler.reset(NewResampler(Frame, encoder->sample_fmt, RATE, channels));
     if (!resampler)
        return true; // skip formats we can't handle, the gap will be filled with silence
     inRate = Frame->sample_rate;
     inFormat = Frame->format;
     inChannels = FrameChannels(Frame);
     }
  if (Frame->pts != AV_NOPTS_VALUE) {
     int64_t diff = av_rescale(Frame->pts, RATE, 90000) - swr_get_delay(resampler.get(), RATE) - End();
     if (diff < -tolerance)
        return true; // this time span has already been covered
     if (diff > tolerance && !AddSilence(diff))
        return false;
     }
  int max = swr_get_out_samples(resampler.get(), Frame->nb_samples);
  FramePtr f(av_frame_alloc());
  f->nb_samples = std::max(max, 1);
  f->format = encoder->sample_fmt;
  f->sample_rate = RATE;
  SetChannels(f.get(), channels);
  if (av_frame_get_buffer(f.get(), 0) < 0)
     return false;
  int n = swr_convert(resampler.get(), f->extended_data, f->nb_samples, (const uint8_t **)Frame->extended_data, Frame->nb_samples);
  if (n < 0)
     return true;
  if (av_audio_fifo_write(fifo.get(), (void **)f->extended_data, n) < n)
     return false;
  return Encode();
}

bool AudioTrack::FillUntil(int64_t Position)
{
  int64_t missing = av_rescale(Position, RATE, 90000) - End();
  return missing <= 0 || AddSilence(missing);
}

bool AudioTrack::Encode(void)
{
  int size = encoder->frame_size > 0 ? encoder->frame_size : 1024;
  PacketPtr packet(av_packet_alloc());
  while (av_audio_fifo_size(fifo.get()) >= size) {
        FramePtr f(av_frame_alloc());
        f->nb_samples = size;
        f->format = encoder->sample_fmt;
        f->sample_rate = RATE;
        SetChannels(f.get(), channels);
        if (av_frame_get_buffer(f.get(), 0) < 0 || av_audio_fifo_read(fifo.get(), (void **)f->extended_data, size) < size)
           return false;
        f->pts = encoded;
        encoded += size;
        int r = avcodec_send_frame(encoder.get(), f.get());
        while (r >= 0) {
              r = avcodec_receive_packet(encoder.get(), packet.get());
              if (r >= 0) {
                 output(packet.get(), encoder.get());
                 av_packet_unref(packet.get());
                 }
              }
        if (r != AVERROR(EAGAIN)) {
           PilotLog(PLOG_ERROR, "audio encoder failed: %s", AvError(r).c_str());
           return false;
           }
        }
  return true;
}
