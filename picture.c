/*
 * picture.c: Still pictures of a channel, including VDR's on screen display
 *
 * See the README file for copyright information and how to reach the author.
 */

#include "picture.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <chrono>
#include <random>
#include <utility>
#include "hdr.h"
#include "logo.h"
#include "recording.h"

#define IDLE_SECONDS     20 // the tuner is released if nobody has asked for a picture for this long
#define FRAME_SECONDS    15 // a picture older than this isn't shown any more
#define WAIT_SECONDS      8 // how long to wait for the first picture...
#define WAIT_SCRAMBLED   20 // ...of an encrypted channel...
#define WAIT_WITH_OSD     1 // ...and if there is a menu to be shown anyway
#define RETRY_SECONDS     3
#define MAX_RENDERING     2 // pictures created at the same time, each needs a lot of memory
#define MAX_WIDTH      1920
#define MAX_HEIGHT     1080
#define PICTURE_PRIORITY -50 // give way to recordings, live TV and our own streams

#define LOGO_PICTURES 28             // to find the channel's logo
#define LOGO_TIMEOUT 5               // seconds
#define LOGO_SECONDS 6               // it has to stay visible for this long, for a clip
#define RANDOM_TRIES 4               // to find a picture that isn't black
#define MIN_BRIGHTNESS 32            // average, black is 16
#define MAX_BYTES (16 * 1024 * 1024) // a key frame should have been found by then

#define MAX_CLIP_BYTES (64 * 1024 * 1024)
#define CLIP_TIMEOUT 20              // seconds, then the clip gets shorter
#define CLIP_THREADS 4
#define CLIP_BITS_PER_PIXEL 0.09

// --- Rendering -------------------------------------------------------------

// Sends a single frame through a filter chain.
static FramePtr Filter(const AVFrame *Frame, const std::string &Chain, std::string &Error)
{
  GraphPtr graph(avfilter_graph_alloc());
  graph->nb_threads = 1;
  int sar = Frame->sample_aspect_ratio.num > 0 && Frame->sample_aspect_ratio.den > 0;
  char args[256];
  snprintf(args, sizeof(args), "video_size=%dx%d:pix_fmt=%d:time_base=1/25:pixel_aspect=%d/%d", Frame->width, Frame->height, Frame->format,
           sar ? Frame->sample_aspect_ratio.num : 1, sar ? Frame->sample_aspect_ratio.den : 1);
  AVFilterContext *src = NULL, *sink = NULL;
  AVFilterInOut *in = NULL, *out = NULL;
  int r = avfilter_graph_create_filter(&src, avfilter_get_by_name("buffer"), "in", args, NULL, graph.get());
  if (r >= 0)
     r = avfilter_graph_create_filter(&sink, avfilter_get_by_name("buffersink"), "out", NULL, NULL, graph.get());
  if (r >= 0) {
     out = avfilter_inout_alloc();
     in = avfilter_inout_alloc();
     out->name = av_strdup("in");
     out->filter_ctx = src;
     in->name = av_strdup("out");
     in->filter_ctx = sink;
     r = avfilter_graph_parse_ptr(graph.get(), Chain.c_str(), &in, &out, NULL);
     avfilter_inout_free(&in);
     avfilter_inout_free(&out);
     }
  if (r >= 0)
     r = avfilter_graph_config(graph.get(), NULL);
  FramePtr result(av_frame_alloc());
  if (r >= 0) {
     // The colors are described by the filter chain, because FFmpeg versions
     // differ in how much of the frame's own description they use.
     FramePtr copy(av_frame_clone(Frame));
     copy->colorspace = AVCOL_SPC_UNSPECIFIED;
     copy->color_range = AVCOL_RANGE_UNSPECIFIED;
     copy->pts = 0;
     r = av_buffersrc_add_frame(src, copy.get());
     }
  if (r >= 0)
     r = av_buffersrc_add_frame(src, NULL);
  if (r >= 0)
     r = av_buffersink_get_frame(sink, result.get());
  if (r < 0) {
     Error = "can't convert the picture: " + AvError(r);
     return FramePtr();
     }
  return result;
}

// Averages all source pixels covered by a destination pixel, which keeps small
// text readable. Works with premultiplied alpha to get clean edges.
static void BlendOsd(AVFrame *Picture, const OsdImage &Osd)
{
  if (Osd.width <= 0 || Osd.height <= 0 || Osd.screenWidth <= 0 || Osd.screenHeight <= 0 || Osd.argb.size() < size_t(Osd.width) * Osd.height)
     return;
  const double fx = double(Osd.screenWidth) / Picture->width;
  const double fy = double(Osd.screenHeight) / Picture->height;
  const int x0 = std::max(0, int(floor(Osd.left / fx)));
  const int y0 = std::max(0, int(floor(Osd.top / fy)));
  const int x1 = std::min(Picture->width, int(ceil((Osd.left + Osd.width) / fx)));
  const int y1 = std::min(Picture->height, int(ceil((Osd.top + Osd.height) / fy)));
  if (x1 <= x0 || y1 <= y0)
     return;
  const size_t n = size_t(x1 - x0) * 4;
  std::vector<float> scaled(n), sum(n);
  int scaledRow = -1;
  for (int y = y0; y < y1; y++) {
      std::fill(sum.begin(), sum.end(), 0.0f);
      const double top = y * fy - Osd.top, bottom = top + fy;
      for (int sy = std::max(0, int(floor(top))); sy < Osd.height && sy < bottom; sy++) {
          if (sy != scaledRow) {
             scaledRow = sy;
             std::fill(scaled.begin(), scaled.end(), 0.0f);
             const uint32_t *row = &Osd.argb[size_t(sy) * Osd.width];
             for (int x = x0; x < x1; x++) {
                 const double left = x * fx - Osd.left, right = left + fx;
                 float *d = &scaled[size_t(x - x0) * 4];
                 for (int sx = std::max(0, int(floor(left))); sx < Osd.width && sx < right; sx++) {
                     float w = float((std::min(right, sx + 1.0) - std::max(left, double(sx))) / fx);
                     uint32_t p = row[sx];
                     float a = w * (p >> 24) / 255;
                     d[0] += a * (p & 0xFF);
                     d[1] += a * ((p >> 8) & 0xFF);
                     d[2] += a * ((p >> 16) & 0xFF);
                     d[3] += a;
                     }
                 }
             }
          float w = float((std::min(bottom, sy + 1.0) - std::max(top, double(sy))) / fy);
          for (size_t i = 0; i < n; i++)
              sum[i] += w * scaled[i];
          }
      uint8_t *p = Picture->data[0] + y * Picture->linesize[0] + x0 * 3; // BGR
      for (size_t i = 0; i < n; i += 4, p += 3) {
          if (sum[i + 3] <= 0)
             continue;
          for (int c = 0; c < 3; c++)
              p[c] = uint8_t(std::min(255.0f, sum[i + c] + p[c] * std::max(0.0f, 1 - sum[i + 3]) + 0.5f));
          }
      }
}

void LimitPictureSize(int &Width, int &Height)
{
  double factor = 1;
  if (Width > MAX_WIDTH)
     factor = double(MAX_WIDTH) / Width;
  if (Height > MAX_HEIGHT)
     factor = std::min(factor, double(MAX_HEIGHT) / Height);
  if (factor < 1) {
     if (Width > 0)
        Width = std::max(1, int(lrint(Width * factor)));
     if (Height > 0)
        Height = std::max(1, int(lrint(Height * factor)));
     }
}

bool RenderPicture(const AVFrame *Frame, const OsdImage *Osd, int Width, int Height, int Quality, std::string &Jpeg, std::string &Error)
{
  FramePtr converted;
  if (Frame && HdrConverter::Needed(Frame)) {
     converted = HdrConverter().Convert(Frame);
     if (!converted) {
        Error = "out of memory";
        return false;
        }
     Frame = converted.get();
     }
  double aspect = 16.0 / 9;
  if (Frame) {
     aspect = double(Frame->width) / Frame->height;
     if (Frame->sample_aspect_ratio.num > 0 && Frame->sample_aspect_ratio.den > 0)
        aspect *= av_q2d(Frame->sample_aspect_ratio);
     }
  if (Width <= 0 && Height <= 0)
     Height = Frame ? Frame->height : 720;
  LimitPictureSize(Width, Height); // also avoids an overflow
  if (Height <= 0)
     Height = int(lrint(Width / aspect));
  if (Width <= 0)
     Width = int(lrint(Height * aspect));
  LimitPictureSize(Width, Height);
  Width = std::max(Width, 64) & ~1;
  Height = std::max(Height, 64) & ~1;

  FramePtr picture(av_frame_alloc());
  picture->format = AV_PIX_FMT_BGR24;
  picture->width = Width;
  picture->height = Height;
  if (av_frame_get_buffer(picture.get(), 0) < 0) {
     Error = "out of memory";
     return false;
     }
  for (int y = 0; y < Height; y++)
      memset(picture->data[0] + y * picture->linesize[0], 0, size_t(Width) * 3);

  if (Frame) {
     // Keep the aspect ratio, with black bars if necessary:
     int w = Width, h = Height;
     if (aspect > double(Width) / Height)
        h = std::min(Height, std::max(2, int(lrint(Width / aspect)) & ~1));
     else
        w = std::min(Width, std::max(2, int(lrint(Height * aspect)) & ~1));
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(58, 7, 100)
     bool interlaced = Frame->flags & AV_FRAME_FLAG_INTERLACED;
#else
     bool interlaced = Frame->interlaced_frame;
#endif
     const char *matrix = Frame->colorspace == AVCOL_SPC_BT2020_NCL ? "bt2020" :
                          Frame->colorspace == AVCOL_SPC_BT709 || (Frame->colorspace == AVCOL_SPC_UNSPECIFIED && Frame->height >= 720) ? "bt709" : "bt601";
     // The two fields show different moments, so one of them has to do:
     std::string chain = std::string(interlaced ? "field=top," : "") + "scale=" + std::to_string(w) + ":" + std::to_string(h) +
                         ":in_color_matrix=" + matrix + ":in_range=" + (Frame->color_range == AVCOL_RANGE_JPEG ? "full" : "limited") + ",format=bgr24";
     FramePtr scaled = Filter(Frame, chain, Error);
     if (!scaled)
        return false;
     const int left = (Width - w) / 2, top = (Height - h) / 2;
     for (int y = 0; y < h; y++)
         memcpy(picture->data[0] + (top + y) * picture->linesize[0] + left * 3, scaled->data[0] + y * scaled->linesize[0], size_t(w) * 3);
     }
  if (Osd)
     BlendOsd(picture.get(), *Osd);

  FramePtr yuv = Filter(picture.get(), "scale=out_color_matrix=bt601:out_range=full,format=yuv420p", Error);
  if (!yuv)
     return false;
  yuv->format = AV_PIX_FMT_YUVJ420P; // the same layout, but the scaler warns about it
  const AVCodec *codec = avcodec_find_encoder(AV_CODEC_ID_MJPEG);
  if (!codec) {
     Error = "this FFmpeg has no JPEG encoder";
     return false;
     }
  CodecPtr encoder(avcodec_alloc_context3(codec));
  encoder->width = Width;
  encoder->height = Height;
  encoder->pix_fmt = AV_PIX_FMT_YUVJ420P;
  encoder->color_range = AVCOL_RANGE_JPEG;
  encoder->time_base = AVRational{ 1, 25 };
  encoder->thread_count = 1;
  encoder->flags |= AV_CODEC_FLAG_QSCALE;
  // Map the usual 0...100 to FFmpeg's 31...2, with most of the range for good pictures:
  double loss = (100 - std::min(std::max(Quality, 0), 100)) / 100.0;
  encoder->global_quality = int(lrint((2 + 29 * loss * loss) * FF_QP2LAMBDA));
  yuv->quality = encoder->global_quality;
  yuv->color_range = AVCOL_RANGE_JPEG;
  yuv->pict_type = AV_PICTURE_TYPE_NONE;
  yuv->pts = 0;
  PacketPtr packet(av_packet_alloc());
  int r = avcodec_open2(encoder.get(), codec, NULL);
  if (r >= 0)
     r = avcodec_send_frame(encoder.get(), yuv.get());
  if (r >= 0)
     r = avcodec_send_frame(encoder.get(), NULL);
  if (r >= 0)
     r = avcodec_receive_packet(encoder.get(), packet.get());
  if (r < 0) {
     Error = "can't create a JPEG picture: " + AvError(r);
     return false;
     }
  Jpeg.assign((const char *)packet->data, packet->size);
  return true;
}

// --- Decoding key frames ---------------------------------------------------

static CodecPtr OpenDecoder(const AVCodecParameters *Parameters, std::string &Error, int Threads = 1)
{
  const AVCodec *codec = avcodec_find_decoder(Parameters->codec_id);
  if (!codec) {
     Error = std::string("this FFmpeg has no decoder for ") + avcodec_get_name(Parameters->codec_id);
     return CodecPtr();
     }
  CodecPtr decoder(avcodec_alloc_context3(codec));
  avcodec_parameters_to_context(decoder.get(), Parameters);
  decoder->thread_count = Threads; // more than one delay the picture
  decoder->flags |= AV_CODEC_FLAG_OUTPUT_CORRUPT;
  decoder->log_level_offset = AV_LOG_DEBUG - AV_LOG_ERROR;
  if (avcodec_open2(decoder.get(), codec, NULL) < 0) {
     Error = "can't start the video decoder";
     return CodecPtr();
     }
  return decoder;
}

// To be called after the packets of a key frame have been sent. Resets the decoder.
static FramePtr FinishKeyFrame(AVCodecContext *Decoder)
{
  avcodec_send_packet(Decoder, NULL);
  FramePtr best;
  for (;;) {
      FramePtr f(av_frame_alloc());
      if (avcodec_receive_frame(Decoder, f.get()) < 0)
         break;
      if (!best || (best->pict_type != AV_PICTURE_TYPE_I && f->pict_type == AV_PICTURE_TYPE_I))
         best = std::move(f);
      }
  avcodec_flush_buffers(Decoder);
  return best;
}

// --- Recordings ------------------------------------------------------------

struct ReadLimit {
  RecordingReader *reader;
  int64_t bytes;
};

static int ReadRecording(void *Opaque, uint8_t *Buf, int Size)
{
  ReadLimit *l = (ReadLimit *)Opaque;
  int n = l->bytes > 0 ? l->reader->Read(Buf, Size) : 0;
  l->bytes -= n;
  return n > 0 ? n : AVERROR_EOF;
}

// Returns the first key frame at the reader's position.
static FramePtr NextKeyFrame(RecordingReader &Reader, std::string &Error)
{
  const int size = 188 * 64;
  ReadLimit limit = { &Reader, MAX_BYTES };
  AVIOContext *io = avio_alloc_context((uint8_t *)av_malloc(size), size, 0, &limit, ReadRecording, NULL, NULL);
  AVFormatContext *input = avformat_alloc_context();
  input->pb = io;
  input->flags |= AVFMT_FLAG_CUSTOM_IO;
#if LIBAVFORMAT_VERSION_MAJOR >= 59
  const AVInputFormat *format = av_find_input_format("mpegts");
#else
  AVInputFormat *format = av_find_input_format("mpegts");
#endif
  FramePtr frame;
  Error = "there is no picture in this recording";
  if (avformat_open_input(&input, NULL, format, NULL) >= 0) {
     CodecPtr decoder;
     int stream = -1;
     int sent = 0;
     PacketPtr packet(av_packet_alloc());
     // The packet after the key frame may contain the second field of the picture.
     for ( ; sent < 2 && av_read_frame(input, packet.get()) >= 0; av_packet_unref(packet.get())) {
         const AVCodecParameters *par = input->streams[packet->stream_index]->codecpar;
         if (par->codec_type != AVMEDIA_TYPE_VIDEO || par->codec_id == AV_CODEC_ID_NONE || (stream >= 0 && stream != packet->stream_index))
            continue;
         if (!sent && !(packet->flags & AV_PKT_FLAG_KEY))
            continue;
         if (!decoder) {
            stream = packet->stream_index;
            decoder = OpenDecoder(par, Error);
            if (!decoder)
               break;
            }
         avcodec_send_packet(decoder.get(), packet.get());
         sent++;
         }
     if (sent)
        frame = FinishKeyFrame(decoder.get());
     avformat_close_input(&input);
     }
  av_freep(&io->buffer);
  avio_context_free(&io);
  return frame;
}

// Average brightness from 0 to 255 of a sample of the pixels.
static int Brightness(const AVFrame *Frame)
{
  const AVPixFmtDescriptor *d = av_pix_fmt_desc_get(AVPixelFormat(Frame->format));
  if (!d || d->flags & (AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_PAL | AV_PIX_FMT_FLAG_BE | AV_PIX_FMT_FLAG_HWACCEL) || d->comp[0].plane != 0)
     return 255; // unknown, so take it
  const int step = d->comp[0].step, bits = d->comp[0].depth;
  int64_t sum = 0, n = 0;
  for (int y = 0; y < Frame->height; y += 8) {
      const uint8_t *row = Frame->data[0] + y * Frame->linesize[0] + d->comp[0].offset;
      for (int x = 0; x < Frame->width; x += 8, n++)
          sum += bits > 8 ? ((row[x * step] | row[x * step + 1] << 8) >> d->comp[0].shift) >> (bits - 8) : row[x * step];
      }
  return n ? int(sum / n) : 0;
}

// Rounded up, because RecordingReader::Seek() goes back to the previous key frame.
static int64_t ToMs(int64_t Time)
{
  return (Time + 89) / 90;
}

static FramePtr ToLogoSize(const AVFrame *Frame)
{
  char chain[64];
  snprintf(chain, sizeof(chain), "scale=%d:%d:flags=area,format=gray", LogoFinder::WIDTH, LogoFinder::HEIGHT);
  std::string e;
  return Filter(Frame, chain, e);
}

// Looks for a picture in the middle part that shows the channel's logo and is followed
// by others that do. Returns the time of its key frame, or -1.
static int64_t FindLogo(RecordingReader &Reader, std::mt19937 &Generator, const std::atomic<bool> &Stop)
{
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(LOGO_TIMEOUT);
  auto expired = [&] { return Stop || std::chrono::steady_clock::now() > deadline; };
  std::uniform_real_distribution<double> jitter(0, 1);
  std::string e;
  LogoFinder finder;
  std::vector<int64_t> times;
  std::vector<int> brightness;
  // Not in chronological order, so that they are spread if there isn't enough time for all.
  for (int i = 0; i < LOGO_PICTURES && !expired(); i++) {
      double part = (i * 11 % LOGO_PICTURES + jitter(Generator)) / LOGO_PICTURES;
      int64_t t = Reader.Seek(int64_t(Reader.Length() * (0.08 + 0.84 * part)));
      if (t < 0 || std::find(times.begin(), times.end(), t) != times.end())
         continue;
      FramePtr f = NextKeyFrame(Reader, e);
      FramePtr gray = f ? ToLogoSize(f.get()) : FramePtr();
      if (!gray) {
         if (times.empty() && i >= RANDOM_TRIES)
            return -1; // no picture at all, for instance radio
         continue;
         }
      finder.Add(gray->data[0], gray->linesize[0]);
      times.push_back(t);
      brightness.push_back(Brightness(f.get()));
      }
  if (!finder.Find())
     return -1;
  std::vector<int> candidates;
  for (int i = 0; i < finder.Pictures(); i++) {
      if (times[i] >= Reader.Length() * 0.25 && times[i] <= Reader.Length() * 0.75 && brightness[i] >= MIN_BRIGHTNESS && finder.Shows(i))
         candidates.push_back(i);
      }
  std::shuffle(candidates.begin(), candidates.end(), Generator);
  for (int i : candidates) {
      if (expired())
         break;
      if (Reader.Seek(times[i] + LOGO_SECONDS * 90000) < 0)
         continue;
      FramePtr f = NextKeyFrame(Reader, e);
      FramePtr gray = f ? ToLogoSize(f.get()) : FramePtr();
      if (gray && finder.Shows(gray->data[0], gray->linesize[0]))
         return times[i];
      }
  return candidates.empty() ? -1 : times[candidates[0]];
}

FramePtr RecordingPicture(const std::string &Directory, double FramesPerSecond, const std::atomic<bool> &Stop, int64_t &Position, std::string &Error)
{
  RecordingReader reader(Directory, FramesPerSecond);
  FramePtr best;
  if (!reader.Load(Error))
     return best;
  if (Position >= 0) {
     int64_t t = reader.Seek(std::min(Position, reader.Length() / 90) * 90);
     if (t < 0)
        Error = "can't read the recording";
     else {
        Position = ToMs(t);
        best = NextKeyFrame(reader, Error);
        }
     return best;
     }
  std::mt19937 generator{ std::random_device()() };
  int64_t logo = FindLogo(reader, generator, Stop);
  if (logo >= 0) {
     int64_t t = reader.Seek(logo);
     best = NextKeyFrame(reader, Error);
     if (best) {
        Position = ToMs(t);
        return best;
        }
     }
  std::uniform_real_distribution<double> position(0.3, 0.7);
  int brightness = -1;
  std::string e;
  for (int i = 0; i < RANDOM_TRIES && brightness < MIN_BRIGHTNESS; i++) {
      int64_t t = reader.Seek(int64_t(reader.Length() * position(generator)));
      if (t < 0) {
         e = "can't read the recording";
         continue;
         }
      FramePtr f = NextKeyFrame(reader, e);
      int b = f ? Brightness(f.get()) : -1;
      if (b > brightness) {
         brightness = b;
         best = std::move(f);
         Position = ToMs(t);
         }
      }
  if (!best)
     Error = e;
  return best;
}

// --- Clips -----------------------------------------------------------------

// Writes H.264 packets to an MP4 file in memory.
class ClipWriter {
private:
  AVFormatContext *muxer = NULL;
  bool failed = false;
  // The muxer needs the parameter sets, which not all encoders provide separately.
  static std::string ParameterSets(const AVPacket *Packet)
  {
    std::string sets;
    const uint8_t *p = Packet->data, *end = p + Packet->size;
    auto next = [end](const uint8_t *q) {
      while (q + 3 < end && !(q[0] == 0 && q[1] == 0 && q[2] == 1))
            q++;
      return q + 3 < end ? q : end;
      };
    for (p = next(p); p < end; ) {
        const uint8_t *n = next(p + 3);
        int type = p[3] & 0x1F;
        if (type == 7 || type == 8)
           sets.append(1, 0).append((const char *)p, n - p);
        else if (type == 1 || type == 5)
           break;
        p = n;
        }
    return sets;
  }
  bool Open(const AVPacket *Packet, const AVCodecContext *Encoder)
  {
    if (avformat_alloc_output_context2(&muxer, NULL, "mp4", NULL) < 0 || avio_open_dyn_buf(&muxer->pb) < 0)
       return false;
    AVStream *stream = avformat_new_stream(muxer, NULL);
    if (!stream || avcodec_parameters_from_context(stream->codecpar, Encoder) < 0)
       return false;
    AVCodecParameters *par = stream->codecpar;
    if (par->extradata_size <= 0) {
       std::string sets = ParameterSets(Packet);
       if (sets.empty())
          return false;
       av_freep(&par->extradata);
       par->extradata = (uint8_t *)av_mallocz(sets.size() + AV_INPUT_BUFFER_PADDING_SIZE);
       if (!par->extradata)
          return false;
       memcpy(par->extradata, sets.data(), sets.size());
       par->extradata_size = int(sets.size());
       }
    par->codec_tag = 0;
    stream->time_base = TIMEBASE_90K;
    stream->avg_frame_rate = Encoder->framerate;
    return avformat_write_header(muxer, NULL) >= 0;
  }
public:
  ~ClipWriter()
  {
    if (muxer) {
       if (muxer->pb) {
          uint8_t *data = NULL;
          avio_close_dyn_buf(muxer->pb, &data);
          av_free(data);
          }
       avformat_free_context(muxer);
       }
  }
  void Write(AVPacket *Packet, const AVCodecContext *Encoder)
  {
    if (failed)
       return;
    if (!muxer && !Open(Packet, Encoder)) {
       failed = true;
       return;
       }
    Packet->stream_index = 0;
    Packet->duration = av_rescale_q(1, av_inv_q(Encoder->framerate), Encoder->time_base);
    av_packet_rescale_ts(Packet, Encoder->time_base, muxer->streams[0]->time_base);
    failed = av_write_frame(muxer, Packet) < 0;
  }
  bool Finish(std::string &Mp4)
  {
    if (failed || !muxer || av_write_trailer(muxer) < 0)
       return false;
    uint8_t *data = NULL;
    int size = avio_close_dyn_buf(muxer->pb, &data);
    muxer->pb = NULL;
    if (size > 0)
       Mp4.assign((const char *)data, size);
    av_free(data);
    return size > 0;
  }
  };

bool RecordingClip(const std::string &Directory, double FramesPerSecond, int64_t Position, int Seconds, int Width, const VideoEncoder &Encoder, const std::atomic<bool> &Stop, std::string &Mp4, std::string &Error)
{
  RecordingReader reader(Directory, FramesPerSecond);
  if (!reader.Load(Error))
     return false;
  if (reader.Seek(std::min(std::max<int64_t>(Position, 0), reader.Length() / 90) * 90) < 0) {
     Error = "can't read the recording";
     return false;
     }
  VideoVariant variant;
  variant.width = std::min(std::max(Width, 160), 1280) & ~1;
  variant.height = (variant.width * 9 / 16 + 1) & ~1;
  // Half the frame rate is enough for a small picture and saves a lot of data:
  variant.fps = fabs(FramesPerSecond - 24) < 0.1 ? AVRational{ 24000, 1001 } :
                fabs(FramesPerSecond - 30) < 0.5 || fabs(FramesPerSecond - 60) < 1 ? AVRational{ 30000, 1001 } : AVRational{ 25, 1 };
  variant.kbps = std::max(200, int(variant.width * variant.height * av_q2d(variant.fps) * CLIP_BITS_PER_PIXEL / 1000));
  ClipWriter writer;
  VideoPipeline pipeline(Encoder, { variant }, Seconds + 1, [&writer](int, AVPacket *Packet, const AVCodecContext *Context) { writer.Write(Packet, Context); });

  const int size = 188 * 64;
  ReadLimit limit = { &reader, MAX_CLIP_BYTES };
  AVIOContext *io = avio_alloc_context((uint8_t *)av_malloc(size), size, 0, &limit, ReadRecording, NULL, NULL);
  AVFormatContext *input = avformat_alloc_context();
  input->pb = io;
  input->flags |= AVFMT_FLAG_CUSTOM_IO;
#if LIBAVFORMAT_VERSION_MAJOR >= 59
  const AVInputFormat *format = av_find_input_format("mpegts");
#else
  AVInputFormat *format = av_find_input_format("mpegts");
#endif
  Error = "there is no picture in this recording";
  int64_t first = AV_NOPTS_VALUE, last = -1;
  bool ok = true, done = false;
  if (avformat_open_input(&input, NULL, format, NULL) >= 0) {
     const auto deadline = Clock::now() + std::chrono::seconds(CLIP_TIMEOUT);
     CodecPtr decoder;
     int stream = -1;
     AVRational timeBase = TIMEBASE_90K;
     auto receive = [&] {
       FramePtr frame(av_frame_alloc());
       while (ok && !done && avcodec_receive_frame(decoder.get(), frame.get()) >= 0) {
             int64_t pts = frame->best_effort_timestamp;
             if (pts == AV_NOPTS_VALUE || first == AV_NOPTS_VALUE)
                continue;
             pts = av_rescale_q(pts, timeBase, TIMEBASE_90K) - first;
             // Pictures before the first key frame can't be decoded completely. The time
             // stamps may jump where the recording was interrupted or cut.
             if (pts <= last)
                continue;
             if (pts >= Seconds * 90000LL || (last >= 0 && pts > last + 90000)) {
                done = true;
                break;
                }
             last = pts;
             frame->pts = pts;
             // Players would guess it from the size of the clip, but it depends on the broadcast:
             if (frame->colorspace == AVCOL_SPC_UNSPECIFIED) {
                bool hd = frame->height >= 720;
                frame->colorspace = hd ? AVCOL_SPC_BT709 : AVCOL_SPC_BT470BG;
                frame->color_primaries = hd ? AVCOL_PRI_BT709 : AVCOL_PRI_BT470BG;
                frame->color_trc = AVCOL_TRC_BT709;
                }
             ok = pipeline.Push(frame.get());
             }
       };
     PacketPtr packet(av_packet_alloc());
     for ( ; ok && !done && !Stop && Clock::now() < deadline && av_read_frame(input, packet.get()) >= 0; av_packet_unref(packet.get())) {
         const AVStream *s = input->streams[packet->stream_index];
         if (s->codecpar->codec_type != AVMEDIA_TYPE_VIDEO || s->codecpar->codec_id == AV_CODEC_ID_NONE || (stream >= 0 && stream != packet->stream_index))
            continue;
         if (!decoder) {
            if (!(packet->flags & AV_PKT_FLAG_KEY) || packet->pts == AV_NOPTS_VALUE)
               continue;
            stream = packet->stream_index;
            timeBase = s->time_base;
            first = av_rescale_q(packet->pts, timeBase, TIMEBASE_90K);
            decoder = OpenDecoder(s->codecpar, Error, CLIP_THREADS);
            if (!decoder)
               break;
            decoder->pkt_timebase = timeBase;
            }
         avcodec_send_packet(decoder.get(), packet.get());
         receive();
         }
     if (decoder && ok && !done) {
        avcodec_send_packet(decoder.get(), NULL);
        receive();
        }
     avformat_close_input(&input);
     }
  av_freep(&io->buffer);
  avio_context_free(&io);
  if (last < 0 && ok)
     return false;
  if (!ok || !pipeline.Flush() || !writer.Finish(Mp4)) {
     Error = pipeline.Error().empty() ? "can't create an MP4 file" : pipeline.Error();
     return false;
     }
  return true;
}

// --- PictureGrabber --------------------------------------------------------

PictureGrabber::PictureGrabber(SourceFactory &Factory, OsdCallback Osd)
:factory(Factory)
,osd(Osd)
{
}

PictureGrabber::~PictureGrabber()
{
  Stop();
}

void PictureGrabber::Stop(void)
{
  {
    std::lock_guard<std::mutex> lock(mutex);
    stopping = true;
    changed.notify_all();
  }
  if (worker.joinable())
     worker.join();
}

bool PictureGrabber::ResolveKey(const std::string &Channel, std::string &Key)
{
  std::string name;
  std::string channel = Channel.empty() ? factory.Current() : Channel;
  return !channel.empty() && factory.Resolve(channel, Key, name);
}

void PictureGrabber::Fail(const std::string &Code, const std::string &Message)
{
  std::lock_guard<std::mutex> lock(mutex);
  frameKey = key;
  frame.reset();
  errorCode = Code;
  error = Message;
  changed.notify_all();
}

// The channel is looked up again every time, because VDR may have switched to
// another one. Going back to the old one would take the tuner away from it.
bool PictureGrabber::Wanted(void)
{
  std::string channel;
  {
    std::lock_guard<std::mutex> lock(mutex);
    if (stopping || Clock::now() - lastRequest > std::chrono::seconds(IDLE_SECONDS))
       return false;
    channel = requested;
  }
  std::string k;
  return ResolveKey(channel, k) && k == key;
}

int PictureGrabber::ReadCallback(void *Opaque, uint8_t *Buf, int Size)
{
  PictureGrabber *g = (PictureGrabber *)Opaque;
  while (!g->finished) {
      if (Clock::now() - g->lastCheck > std::chrono::milliseconds(300)) {
         g->lastCheck = Clock::now();
         if (!g->Wanted() || !g->source->Alive()) {
            g->finished = true;
            break;
            }
         std::lock_guard<std::mutex> lock(g->mutex);
         g->scrambled = g->buffer->MostlyScrambled();
         }
      int n = g->buffer->Get(Buf, Size, 100);
      if (n > 0)
         return n;
      }
  return AVERROR_EOF;
}

void PictureGrabber::Decode(void)
{
  const int size = 188 * 64;
  AVIOContext *io = avio_alloc_context((uint8_t *)av_malloc(size), size, 0, this, ReadCallback, NULL, NULL);
  AVFormatContext *input = avformat_alloc_context();
  input->pb = io;
  input->flags |= AVFMT_FLAG_CUSTOM_IO;
#if LIBAVFORMAT_VERSION_MAJOR >= 59
  const AVInputFormat *format = av_find_input_format("mpegts");
#else
  AVInputFormat *format = av_find_input_format("mpegts");
#endif
  if (avformat_open_input(&input, NULL, format, NULL) >= 0) {
     bool video = input->nb_streams == 0;
     for (unsigned i = 0; i < input->nb_streams; i++)
         video |= input->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO;
     if (!video) {
        Fail("no_picture", "this is a radio station");
        finished = true;
        }
     CodecPtr decoder;
     int stream = -1;
     int pending = 0; // packets still to be sent for the current picture
     PacketPtr packet(av_packet_alloc());
     for ( ; av_read_frame(input, packet.get()) >= 0; av_packet_unref(packet.get())) {
         const AVStream *s = input->streams[packet->stream_index];
         if (s->codecpar->codec_type != AVMEDIA_TYPE_VIDEO || s->codecpar->codec_id == AV_CODEC_ID_NONE || (stream >= 0 && stream != packet->stream_index))
            continue;
         if (!decoder) {
            std::string e;
            stream = packet->stream_index;
            decoder = OpenDecoder(s->codecpar, e);
            if (!decoder) {
               Fail("no_decoder", e);
               break;
               }
            }
         // Only the key frames are decoded. The packet after one is needed as
         // well, because it may contain the second field of the picture.
         if (packet->flags & AV_PKT_FLAG_KEY && !pending)
            pending = 2;
         if (!pending)
            continue;
         avcodec_send_packet(decoder.get(), packet.get());
         if (--pending)
            continue;
         if (FramePtr best = FinishKeyFrame(decoder.get())) {
            std::lock_guard<std::mutex> lock(mutex);
            frameKey = key;
            frame = std::move(best);
            frameTime = Clock::now();
            error.clear();
            errorCode.clear();
            changed.notify_all();
            }
         }
     avformat_close_input(&input);
     }
  av_freep(&io->buffer);
  avio_context_free(&io);
}

void PictureGrabber::Receive(void)
{
  TsBuffer b(20000);
  std::unique_ptr<StreamSource> s = factory.Create(key, PICTURE_PRIORITY);
  std::string e;
  if (!s->Start(b, e)) {
     Fail("no_tuner", e);
     return;
     }
  buffer = &b;
  source = s.get();
  lastCheck = Clock::now();
  finished = false;
  Decode();
  source = NULL;
  buffer = NULL;
  b.Close();
}

void PictureGrabber::Work(void)
{
  for (;;) {
      std::string channel;
      {
        std::unique_lock<std::mutex> lock(mutex);
        while (!stopping && Clock::now() - lastRequest > std::chrono::seconds(IDLE_SECONDS)) {
              frame.reset();
              changed.wait(lock);
              }
        if (stopping)
           return;
        channel = requested;
        scrambled = false;
      }
      if (ResolveKey(channel, key))
         Receive();
      // Don't try again right away after an error, unless the channel has changed:
      for (int i = 0; i < RETRY_SECONDS * 5; i++) {
          {
            std::unique_lock<std::mutex> lock(mutex);
            changed.wait_for(lock, std::chrono::milliseconds(200), [this] { return stopping; });
            if (error.empty() || frameKey != key)
               break;
          }
          if (!Wanted())
             break;
          }
      }
}

std::string PictureGrabber::Grab(const std::string &Channel, int Width, int Height, int Quality, int &Status, std::string &Code, std::string &Error)
{
  OsdImage image;
  bool hasOsd = osd && osd(image);
  std::string k;
  FramePtr picture;
  if (ResolveKey(Channel, k)) {
     std::unique_lock<std::mutex> lock(mutex);
     requested = Channel;
     lastRequest = Clock::now();
     if (!stopping && !worker.joinable())
        worker = std::thread(&PictureGrabber::Work, this);
     if (frameKey != k) {
        frame.reset();
        error.clear();
        errorCode.clear();
        frameKey = k;
        }
     changed.notify_all();
     auto start = Clock::now();
     auto available = [&] { return frameKey == k && frame && Clock::now() - frameTime < std::chrono::seconds(FRAME_SECONDS); };
     while (!stopping && !available() && error.empty()) {
           int limit = hasOsd ? WAIT_WITH_OSD : scrambled ? WAIT_SCRAMBLED : WAIT_SECONDS;
           if (Clock::now() - start > std::chrono::seconds(limit))
              break;
           changed.wait_for(lock, std::chrono::milliseconds(100));
           }
     if (available())
        picture.reset(av_frame_clone(frame.get()));
     else if (frameKey == k && !error.empty()) {
        Status = 503;
        Code = errorCode;
        Error = error;
        }
     else {
        Status = 504;
        Code = "no_signal";
        Error = scrambled ? "the channel is encrypted and can't be decrypted" : "no picture has been received in time";
        }
     }
  else {
     Status = 404;
     Code = Channel.empty() ? "no_channel" : "unknown_channel";
     Error = Channel.empty() ? "VDR isn't tuned to a channel" : "there is no such channel";
     }
  if (!picture && !hasOsd)
     return "";
  image = OsdImage();
  {
    std::unique_lock<std::mutex> lock(renderMutex);
    rendered.wait(lock, [this] { return rendering < MAX_RENDERING; });
    rendering++;
  }
  // The menu may have changed while waiting:
  if (osd) {
     hasOsd = osd(image);
     }
  std::string jpeg;
  bool ok = RenderPicture(picture.get(), hasOsd ? &image : NULL, Width, Height, Quality, jpeg, Error);
  {
    std::lock_guard<std::mutex> lock(renderMutex);
    rendering--;
  }
  rendered.notify_one();
  if (!ok) {
     Status = 501;
     Code = "no_encoder";
     return "";
     }
  return jpeg;
}
