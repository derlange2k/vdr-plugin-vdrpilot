/*
 * video.h: Finding a working H.264 encoder, and the decode-side to
 *          multi-bitrate video pipeline
 *
 * See the README file for copyright information and how to reach the author.
 */

#ifndef __VDRPILOT_VIDEO_H
#define __VDRPILOT_VIDEO_H

#include <functional>
#include <vector>
#include "avcompat.h"
#include "hdr.h"
#include "pilotconfig.h"

#define TIMEBASE_90K (AVRational{ 1, 90000 })

struct VideoEncoder {
  std::string name;            // FFmpeg encoder name, empty = none found
  std::string device;          // VAAPI render node
  bool lowPower = false;       // VAAPI low power entry point (newer Intel GPUs)
  bool gpuFilters = false;     // deinterlace and scale on the GPU
  std::shared_ptr<AVBufferRef> hwDevice;
  bool IsVaapi(void) const { return name == "h264_vaapi"; }
  bool IsHardware(void) const { return !name.empty() && name != "libx264" && name != "libopenh264"; }
};

// The VAAPI devices VDR has access to, or only the given one. Reason tells why there is none.
std::vector<std::string> RenderNodes(const std::string &Device, std::string &Reason);
std::shared_ptr<AVBufferRef> OpenRenderNode(const std::string &Node, std::string &Reason);

struct CodecReport {
  VideoEncoder video;
  std::string audioEncoder;                 // empty = none found
  std::vector<std::string> tried;           // "h264_vaapi: ok", "h264_nvenc: ..."
  std::vector<std::string> missingDecoders; // broadcast codecs this FFmpeg can't decode
  std::vector<std::string> missingFilters;
  bool Usable(void) const { return !video.name.empty() && !audioEncoder.empty() && missingFilters.empty(); }
};

// Checks which codecs are available. Encoders are not just looked up by name,
// but have to encode a few pictures, because an encoder may be compiled into
// FFmpeg without the matching hardware, driver or permissions being present.
CodecReport ProbeCodecs(const PilotConfig &Config);

struct VideoVariant {
  int width;
  int height;
  int kbps;
  AVRational fps;
};

// Selects the quality levels for a source picture height and frame rate.
std::vector<VideoVariant> SelectVariants(const PilotConfig &Config, const VideoEncoder &Encoder, int SourceHeight, AVRational SourceFps);

class VideoPipeline {
public:
  typedef std::function<void(int Variant, AVPacket *Packet, const AVCodecContext *Encoder)> Output;
private:
  struct Branch {
    AVFilterContext *sink = NULL; // owned by the graph
    CodecPtr encoder;
    int64_t segment = -1;
    int64_t lastPts = AV_NOPTS_VALUE;
  };
  VideoEncoder choice;
  std::vector<VideoVariant> variants;
  int64_t segmentTicks;
  Output output;
  std::string error;
  std::vector<Branch> branches;
  GraphPtr graph;
  AVFilterContext *source = NULL;
  int width = 0, height = 0, format = -1, colorspace = -1, range = -1;
  AVRational sar = { 0, 1 };
  int64_t nextStart; // where a new graph has to start or continue, 90 kHz
  HdrConverter hdr;
  FramePtr filtered;
  PacketPtr packet;
  bool BuildGraph(const AVFrame *Frame);
  bool OpenEncoder(int Index, const AVFrame *Frame);
  bool Drain(void);
  bool Encode(int Index, AVFrame *Frame);
public:
  VideoPipeline(const VideoEncoder &Encoder, const std::vector<VideoVariant> &Variants, int SegmentSeconds, Output Output, int64_t Start = 0);
  // Frame->pts must be in 90 kHz units, starting at the given time and increasing.
  bool Push(AVFrame *Frame);
  bool Flush(void);
  const std::string &Error(void) const { return error; } // reason of the last failure
};

#endif //__VDRPILOT_VIDEO_H
