/*
 * video.c: Finding a working H.264 encoder, and the decode-side to
 *          multi-bitrate video pipeline
 *
 * See the README file for copyright information and how to reach the author.
 */

#include "video.h"
#include <inttypes.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <algorithm>
#include <utility>

static std::string Format(const char *Fmt, ...) __attribute__((format(printf, 1, 2)));
static std::string Format(const char *Fmt, ...)
{
  char s[512];
  va_list ap;
  va_start(ap, Fmt);
  vsnprintf(s, sizeof(s), Fmt, ap);
  va_end(ap);
  return s;
}

// --- Variants --------------------------------------------------------------

std::vector<VideoVariant> SelectVariants(const PilotConfig &Config, const VideoEncoder &Encoder, int SourceHeight, AVRational SourceFps)
{
  int maxHeight = Config.maxHeight ? Config.maxHeight : Encoder.IsHardware() ? 1080 : 720;
  size_t count = Config.maxVariants ? Config.maxVariants : Encoder.IsHardware() ? 4 : 3;
  bool full = Config.fullFrameRate ? Config.fullFrameRate == 2 : Encoder.IsHardware();

  // Broadcasts come in a few well known frame rates:
  double fps = SourceFps.num > 0 && SourceFps.den > 0 ? av_q2d(SourceFps) : 50;
  AVRational high = { 50, 1 };
  AVRational low = { 25, 1 };
  if (fabs(fps - 24) < 0.1)
     high = low = AVRational{ 24000, 1001 };
  else if (fabs(fps - 30) < 0.5 || fabs(fps - 60) < 1) {
     high = AVRational{ 60000, 1001 };
     low = AVRational{ 30000, 1001 };
     }
  // 720 lines are always progressive. All others may be interlaced, where
  // each field is a point in time of its own, so 25 pictures make up 50.
  if (SourceHeight == 720 && fps < 31)
     high = low;

  std::vector<LadderStep> steps;
  for (const LadderStep &s : Config.ladder) {
      if (s.height <= maxHeight && s.height <= SourceHeight * 11 / 10)
         steps.push_back(s);
      }
  std::sort(steps.begin(), steps.end(), [](const LadderStep &a, const LadderStep &b) { return a.height > b.height; });
  if (steps.empty())
     steps.push_back({ std::max(144, std::min(SourceHeight, maxHeight)) & ~1, 600 });
  count = std::min(count, steps.size());

  std::vector<VideoVariant> result;
  for (size_t i = 0; i < count; i++) {
      const LadderStep &s = steps[count > 1 ? (i * (steps.size() - 1) + (count - 1) / 2) / (count - 1) : 0];
      VideoVariant v;
      v.height = s.height & ~1;
      v.width = (v.height * 16 / 9 + 1) & ~1; // always 16:9, other formats get black bars
      v.kbps = s.kbps;
      v.fps = full && (i == 0 || v.height >= 720) ? high : low;
      result.push_back(v);
      }
  return result;
}

// --- VideoPipeline ---------------------------------------------------------

VideoPipeline::VideoPipeline(const VideoEncoder &Encoder, const std::vector<VideoVariant> &Variants, int SegmentSeconds, Output Output, int64_t Start)
:choice(Encoder)
,variants(Variants)
,segmentTicks(int64_t(SegmentSeconds) * 90000)
,output(Output)
,branches(Variants.size())
,nextStart(Start)
,filtered(av_frame_alloc())
,packet(av_packet_alloc())
{
}

bool VideoPipeline::BuildGraph(const AVFrame *Frame)
{
  graph.reset(avfilter_graph_alloc());
  if (!graph)
     return false;
  width = Frame->width;
  height = Frame->height;
  format = Frame->format;
  sar = Frame->sample_aspect_ratio;
  colorspace = Frame->colorspace;
  range = Frame->color_range;

  // Size of the picture inside the 16:9 frame:
  double aspect = double(width) / height * (sar.num > 0 && sar.den > 0 ? av_q2d(sar) : 1);
  double fitX = 1, fitY = 1;
  if (aspect < 16.0 / 9 * 0.98)
     fitX = aspect / (16.0 / 9);
  else if (aspect > 16.0 / 9 * 1.02)
     fitY = (16.0 / 9) / aspect;
  bool bars = fitX < 1 || fitY < 1;
  bool gpu = choice.gpuFilters && !bars; // black bars on the GPU need FFmpeg 6.1, so do these in software

  bool fields = false; // whether any variant needs one picture per field
  for (const VideoVariant &v : variants)
      fields |= av_q2d(v.fps) > 31;

  std::string d = Format("buffer@in=video_size=%dx%d:pix_fmt=%d:time_base=1/90000:pixel_aspect=%d/%d",
                         width, height, format, sar.num > 0 ? sar.num : 1, sar.num > 0 && sar.den > 0 ? sar.den : 1);
#if LIBAVFILTER_VERSION_MAJOR >= 10
  d += Format(":colorspace=%d:range=%d", colorspace, range);
#endif
  if (gpu)
     d += Format(",format=nv12,hwupload,deinterlace_vaapi=rate=%s:auto=1", fields ? "field" : "frame");
  else
     d += Format(",yadif=mode=%s:deint=interlaced", fields ? "send_field" : "send_frame");
  d += Format(",split=%zu", variants.size());
  for (size_t i = 0; i < variants.size(); i++)
      d += Format("[s%zu]", i);
  for (size_t i = 0; i < variants.size(); i++) {
      const VideoVariant &v = variants[i];
      // The fps filter fills gaps and starts exactly where the last graph ended,
      // so all variants have the same, uninterrupted time line. The time is given
      // as a fraction, because both printf() and FFmpeg's parser depend on the locale:
      d += Format(";[s%zu]fps=fps=%d/%d:start_time=%" PRId64 "/90000", i, v.fps.num, v.fps.den, nextStart);
      if (gpu)
         d += Format(",scale_vaapi=w=%d:h=%d:format=nv12", v.width, v.height);
      else {
         int w = int(v.width * fitX + 0.5) & ~1;
         int h = int(v.height * fitY + 0.5) & ~1;
         d += Format(",scale=%d:%d:flags=bicubic", w, h);
         if (bars)
            d += Format(",pad=%d:%d:%d:%d", v.width, v.height, ((v.width - w) / 2) & ~1, ((v.height - h) / 2) & ~1);
         d += choice.name == "h264_qsv" || choice.IsVaapi() ? ",format=nv12" : ",format=yuv420p";
         if (choice.IsVaapi())
            d += ",hwupload";
         }
      d += Format(",setsar=1,buffersink@out%zu", i);
      }

  AVFilterInOut *in = NULL, *out = NULL;
  int r = avfilter_graph_parse2(graph.get(), d.c_str(), &in, &out);
  avfilter_inout_free(&in);
  avfilter_inout_free(&out);
  if (r >= 0) {
     for (unsigned i = 0; i < graph->nb_filters; i++) {
         AVFilterContext *f = graph->filters[i];
         if (choice.hwDevice && !strcmp(f->filter->name, "hwupload"))
            f->hw_device_ctx = av_buffer_ref(choice.hwDevice.get());
         }
     r = avfilter_graph_config(graph.get(), NULL);
     }
  if (r < 0) {
     error = "can't set up video filters: " + AvError(r);
     PilotLog(PLOG_ERROR, "%s: %s", error.c_str(), d.c_str());
     graph.reset();
     return false;
     }
  source = NULL;
  size_t sinks = 0;
  for (unsigned i = 0; i < graph->nb_filters; i++) {
      AVFilterContext *f = graph->filters[i];
      if (!strcmp(f->filter->name, "buffer"))
         source = f;
      else if (!strcmp(f->filter->name, "buffersink") && sinks < branches.size())
         branches[sinks++].sink = f; // filters are listed in the order of the description
      }
  return source && sinks == branches.size();
}

bool VideoPipeline::OpenEncoder(int Index, const AVFrame *Frame)
{
  Branch &b = branches[Index];
  const VideoVariant &v = variants[Index];
  const AVCodec *codec = avcodec_find_encoder_by_name(choice.name.c_str());
  if (!codec)
     return false;
  CodecPtr c(avcodec_alloc_context3(codec));
  if (!c)
     return false;
  c->log_level_offset = AV_LOG_INFO - AV_LOG_ERROR; // errors only
  c->width = Frame->width;
  c->height = Frame->height;
  c->sample_aspect_ratio = AVRational{ 1, 1 };
  c->pix_fmt = AVPixelFormat(Frame->format);
  c->time_base = av_buffersink_get_time_base(b.sink);
  c->framerate = v.fps;
  c->bit_rate = v.kbps * 1000LL;
  c->rc_max_rate = v.kbps * 1300LL;
  c->rc_buffer_size = v.kbps * 2000;
  c->max_b_frames = 0; // keeps the delay low, and works with all hardware encoders
  // Key frames are requested explicitly at each segment start; this is just the upper limit:
  c->gop_size = int(av_q2d(v.fps) * segmentTicks / 90000 + 0.5);
  c->colorspace = Frame->colorspace;
  c->color_primaries = Frame->color_primaries;
  c->color_trc = Frame->color_trc;
  c->color_range = Frame->color_range;
  AVDictionary *o = NULL;
  if (choice.name == "libx264") {
     av_dict_set(&o, "preset", "veryfast", 0);
     av_dict_set(&o, "forced-idr", "1", 0);
     av_dict_set(&o, "x264-params", "scenecut=0:open-gop=0", 0);
     }
  else if (choice.IsVaapi()) {
     c->hw_frames_ctx = av_buffer_ref(av_buffersink_get_hw_frames_ctx(b.sink));
     if (choice.lowPower)
        av_dict_set(&o, "low_power", "1", 0);
     }
  else if (choice.name == "h264_nvenc") {
     av_opt_set(c->priv_data, "profile", "high", 0); // the others use High Profile by default
     av_dict_set(&o, "preset", "p4", 0);
     av_dict_set(&o, "rc", "vbr", 0);
     av_dict_set(&o, "forced-idr", "1", 0);
     av_dict_set(&o, "no-scenecut", "1", 0);
     }
  else if (choice.name == "h264_qsv") {
     av_dict_set(&o, "preset", "veryfast", 0);
     av_dict_set(&o, "forced_idr", "1", 0);
     }
  int r = avcodec_open2(c.get(), codec, &o);
  av_dict_free(&o);
  if (r < 0) {
     error = Format("can't open encoder for %dx%d: ", c->width, c->height) + AvError(r);
     PilotLog(PLOG_DEBUG, "%s: %s", choice.name.c_str(), error.c_str());
     return false;
     }
  b.encoder = std::move(c);
  return true;
}

bool VideoPipeline::Encode(int Index, AVFrame *Frame)
{
  Branch &b = branches[Index];
  if (Frame) {
     if (!b.encoder && !OpenEncoder(Index, Frame))
        return false;
     if (b.lastPts != AV_NOPTS_VALUE && Frame->pts <= b.lastPts)
        return true; // may happen when the graph was rebuilt
     b.lastPts = Frame->pts;
     int64_t segment = av_rescale_q(Frame->pts, b.encoder->time_base, TIMEBASE_90K) / segmentTicks;
     // The decoder's picture type must not be passed on to the encoder:
     Frame->pict_type = segment != b.segment ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;
     b.segment = segment;
     }
  if (!b.encoder)
     return true;
  int r = avcodec_send_frame(b.encoder.get(), Frame);
  if (r < 0 && r != AVERROR_EOF) {
     error = "video encoder failed: " + AvError(r);
     PilotLog(PLOG_ERROR, "%s", error.c_str());
     return false;
     }
  while ((r = avcodec_receive_packet(b.encoder.get(), packet.get())) >= 0) {
        output(Index, packet.get(), b.encoder.get());
        av_packet_unref(packet.get());
        }
  return r == AVERROR(EAGAIN) || r == AVERROR_EOF;
}

bool VideoPipeline::Drain(void)
{
  // Poll the branches in turn, so that none of them has to queue many pictures.
  for (size_t i = 0; i < branches.size(); i++) {
      int r;
      while ((r = av_buffersink_get_frame(branches[i].sink, filtered.get())) >= 0) {
            bool ok = Encode(int(i), filtered.get());
            av_frame_unref(filtered.get());
            if (!ok)
               return false;
            }
      if (r != AVERROR(EAGAIN) && r != AVERROR_EOF) {
         error = "video filter failed: " + AvError(r);
         PilotLog(PLOG_ERROR, "%s", error.c_str());
         return false;
         }
      }
  return true;
}

bool VideoPipeline::Push(AVFrame *Frame)
{
  FramePtr converted;
  if (HdrConverter::Needed(Frame)) {
     converted = hdr.Convert(Frame);
     if (!converted) {
        error = "out of memory";
        return false;
        }
     Frame = converted.get();
     }
  // Stations switch between 4:3 and 16:9, or even the resolution, at any time.
  if (!graph || Frame->width != width || Frame->height != height || Frame->format != format
     || av_cmp_q(Frame->sample_aspect_ratio, sar) || Frame->colorspace != colorspace || Frame->color_range != range) {
     if (graph) {
        // Get out what is left in the old graph:
        if (av_buffersrc_add_frame(source, NULL) < 0 || !Drain())
           return false;
        nextStart = 0;
        for (const Branch &b : branches) {
            if (b.encoder && b.lastPts != AV_NOPTS_VALUE)
               nextStart = std::max(nextStart, av_rescale_q(b.lastPts + 1, b.encoder->time_base, TIMEBASE_90K));
            }
        }
     if (!BuildGraph(Frame))
        return false;
     }
  int r = av_buffersrc_add_frame_flags(source, Frame, AV_BUFFERSRC_FLAG_KEEP_REF);
  if (r < 0) {
     PilotLog(PLOG_ERROR, "video filter rejected picture: %s", AvError(r).c_str());
     return false;
     }
  return Drain();
}

bool VideoPipeline::Flush(void)
{
  if (!graph)
     return true;
  bool ok = av_buffersrc_add_frame(source, NULL) >= 0 && Drain();
  for (size_t i = 0; ok && i < branches.size(); i++)
      ok = Encode(int(i), NULL);
  return ok;
}

// --- Probing ---------------------------------------------------------------

// Sends some pictures through the complete pipeline, like a real stream would.
static bool TryEncoder(const VideoEncoder &Encoder, std::string &Reason)
{
  std::vector<VideoVariant> variants = { { 1280, 720, 3000, { 50, 1 } }, { 640, 360, 600, { 25, 1 } } };
  int packets[2] = { 0, 0 };
  bool key[2] = { false, false };
  VideoPipeline pipeline(Encoder, variants, 1, [&](int Variant, AVPacket *Packet, const AVCodecContext *) {
    if (Packet->size > 0 && !packets[Variant]++)
       key[Variant] = Packet->flags & AV_PKT_FLAG_KEY;
    });
  FramePtr frame(av_frame_alloc());
  for (int i = 0; i < 15; i++) {
      av_frame_unref(frame.get());
      frame->width = 1920;
      frame->height = 1080;
      frame->format = AV_PIX_FMT_YUV420P;
      frame->sample_aspect_ratio = AVRational{ 1, 1 };
      if (av_frame_get_buffer(frame.get(), 0) < 0)
         return false;
      for (int p = 0; p < 3; p++)
          memset(frame->data[p], p ? 128 : 16 + i * 8, size_t(frame->linesize[p]) * (p ? 540 : 1080));
      frame->pts = i * 3600;
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(58, 7, 100)
      frame->flags |= AV_FRAME_FLAG_INTERLACED | AV_FRAME_FLAG_TOP_FIELD_FIRST;
#else
      frame->interlaced_frame = 1;
      frame->top_field_first = 1;
#endif
      if (!pipeline.Push(frame.get())) {
         Reason = pipeline.Error();
         return false;
         }
      }
  if (!pipeline.Flush()) {
     Reason = pipeline.Error();
     return false;
     }
  Reason = "test encoding delivered no usable pictures";
  return packets[0] > 5 && packets[1] > 2 && key[0] && key[1];
}

std::vector<std::string> RenderNodes(const std::string &Device, std::string &Reason)
{
  std::vector<std::string> nodes, result;
  if (!Device.empty())
     nodes.push_back(Device);
  else {
     for (int i = 128; i < 136; i++) {
         std::string node = Format("/dev/dri/renderD%d", i);
         if (access(node.c_str(), F_OK) == 0)
            nodes.push_back(node);
         }
     }
  Reason = "no render node /dev/dri/renderD*";
  for (const std::string &node : nodes) {
      if (access(node.c_str(), R_OK | W_OK) == 0)
         result.push_back(node);
      else
         Reason = "no permission for " + node + " (add the vdr user to the group that owns it, usually 'render')";
      }
  return result;
}

std::shared_ptr<AVBufferRef> OpenRenderNode(const std::string &Node, std::string &Reason)
{
  AVBufferRef *device = NULL;
  int r = av_hwdevice_ctx_create(&device, AV_HWDEVICE_TYPE_VAAPI, Node.c_str(), NULL, 0);
  if (r < 0) {
     Reason = Node + ": " + AvError(r) + " (VAAPI driver installed?)";
     return nullptr;
     }
  return std::shared_ptr<AVBufferRef>(device, [](AVBufferRef *b) { av_buffer_unref(&b); });
}

static bool TryVaapi(const PilotConfig &Config, VideoEncoder &Encoder, std::string &Reason)
{
  for (const std::string &node : RenderNodes(Config.device, Reason)) {
      std::shared_ptr<AVBufferRef> device = OpenRenderNode(node, Reason);
      if (!device)
         continue;
      Encoder.device = node;
      Encoder.hwDevice = device;
      std::string detail;
      for (int mode = 0; mode < 4; mode++) {
          Encoder.gpuFilters = mode < 2 && avfilter_get_by_name("deinterlace_vaapi") && avfilter_get_by_name("scale_vaapi");
          Encoder.lowPower = mode & 1;
          if ((mode >= 2 || Encoder.gpuFilters) && TryEncoder(Encoder, detail))
             return true;
          }
      Reason = node + ": the driver can't encode H.264 (" + detail + ")";
      }
  return false;
}

CodecReport ProbeCodecs(const PilotConfig &Config)
{
  CodecReport report;
  static const struct { AVCodecID id; const char *name; } Decoders[] = {
    { AV_CODEC_ID_MPEG2VIDEO, "MPEG-2" }, { AV_CODEC_ID_H264, "H.264" }, { AV_CODEC_ID_HEVC, "HEVC" },
    { AV_CODEC_ID_MP2, "MP2" }, { AV_CODEC_ID_MP3, "MP3" }, { AV_CODEC_ID_AC3, "AC-3" }, { AV_CODEC_ID_EAC3, "E-AC-3" },
    { AV_CODEC_ID_AAC, "AAC" }, { AV_CODEC_ID_AAC_LATM, "AAC-LATM" },
    };
  for (auto &d : Decoders) {
      if (!avcodec_find_decoder(d.id))
         report.missingDecoders.push_back(d.name);
      }
  for (const char *f : { "buffer", "buffersink", "yadif", "split", "fps", "scale", "pad", "format", "setsar" }) {
      if (!avfilter_get_by_name(f))
         report.missingFilters.push_back(f);
      }
  for (const char *a : { "libfdk_aac", "aac" }) {
      if (report.audioEncoder.empty() && avcodec_find_encoder_by_name(a))
         report.audioEncoder = a;
      }
  if (!report.missingFilters.empty())
     return report;
  for (const char *name : { "h264_vaapi", "h264_nvenc", "h264_qsv", "libx264", "libopenh264" }) {
      if (Config.encoder != "auto" && Config.encoder != name)
         continue;
      VideoEncoder e;
      e.name = name;
      std::string reason = "test encoding failed";
      bool ok = false;
      if (!avcodec_find_encoder_by_name(name))
         reason = "not included in this FFmpeg";
      else if (e.IsVaapi())
         ok = TryVaapi(Config, e, reason);
      else
         ok = TryEncoder(e, reason);
      report.tried.push_back(std::string(name) + ": " + (ok ? "ok" : reason));
      if (ok) {
         report.video = e;
         break;
         }
      }
  return report;
}
