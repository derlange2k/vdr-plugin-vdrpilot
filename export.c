/*
 * export.c: Converting recordings without commercials to MKV files and DVDs
 *
 * See the README file for copyright information and how to reach the author.
 *
 * The format: H.264 or H.265 at 25 pictures per second, square pixels, Dolby Digital sound.
 * x264 and x265 keep the quality constant, but the bit rate is limited to a part of what the
 * broadcast has. Encoders in hardware have no comparable mode, so they get this bit rate.
 *
 * DVDs: MPEG-2 with 720x576 pixels at 25 pictures per second, encoded in two passes with the bit
 * rate that fills a disc with a single layer. Interlaced broadcasts remain interlaced, and 50
 * pictures per second become 50 fields. dvd.c creates the disc's image.
 */

#include "export.h"
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <algorithm>
#include <chrono>
#include <map>
#include <set>
#include <vector>
#if defined(__linux__)
#include <sys/resource.h>
#include <sys/syscall.h>
#endif
#include "audio.h"
#include "demux.h"
#include "dvd.h"
#include "hdr.h"
#include "hls.h"
#include "pilotconfig.h"
#include "session.h"
#include "video.h"

#define SECOND 90000LL
#define MAX_JOBS 50
#define MAX_TRACKS 2           // one for each language
#define MAX_NAME 180           // bytes
#define SOUND_DELAY (3 * SECOND) // how much later than the picture its sound may be received

// --- Quality ---------------------------------------------------------------

struct QualitySettings {
  const char *name;
  const char *crf;      // of x264, no decimal point because of the locale
  int percent;          // highest bit rate compared to a broadcast in H.264
  const char *deblock;  // of x264
  const char *crf265;   // of x265, whose scale is different
  };

// Broadcasts have a far lower bit rate than for instance a Blu-ray. A better quality than
// theirs is impossible, the encoder would only preserve their artefacts at great expense.
static const QualitySettings Qualities[] = {
  { "low",    "26", 40, "0,0",   "28" },
  { "medium", "23", 60, "0,0",   "25" },
  { "high",   "20", 85, "-1,-1", "22" },
  };

static const QualitySettings &Settings(ExportQuality Quality) { return Qualities[int(Quality)]; }

bool ParseExportQuality(const std::string &Name, ExportQuality &Quality)
{
  if (Name.empty())
     return true;
  for (ExportQuality q : { ExportQuality::low, ExportQuality::medium, ExportQuality::high }) {
      if (Name == Settings(q).name) {
         Quality = q;
         return true;
         }
      }
  return false;
}

bool ParseExportCodec(const std::string &Name, ExportCodec &Codec)
{
  if (Name == "h264")
     Codec = ExportCodec::h264;
  else if (Name == "h265")
     Codec = ExportCodec::h265;
  else
     return Name.empty();
  return true;
}

bool ParseExportFormat(const std::string &Name, ExportFormat &Format)
{
  if (Name == "mkv")
     Format = ExportFormat::mkv;
  else if (Name == "dvd")
     Format = ExportFormat::dvd;
  else
     return Name.empty();
  return true;
}

bool ParseExportEncoder(const std::string &Name, bool &Hardware)
{
  if (Name == "hardware")
     Hardware = true;
  else if (Name == "software")
     Hardware = false;
  else
     return Name.empty();
  return true;
}

// The highest bit rate for the result, or 0 if the one of the recording is unknown.
static int64_t MaxBitRate(ExportQuality Quality, int64_t Source, AVCodecID Codec, bool Reduced, ExportCodec Target)
{
  // How much H.264 needs for the same quality:
  int percent = Codec == AV_CODEC_ID_MPEG2VIDEO ? 60 : Codec == AV_CODEC_ID_HEVC ? 130 : 100;
  if (Target == ExportCodec::h265)
     percent = percent * 7 / 10;
  if (Reduced)
     percent = percent * 2 / 5; // UHD, only a quarter of the pixels remains
  return Source > 0 ? std::max<int64_t>(400000, Source * percent / 100 * Settings(Quality).percent / 100) : 0;
}

// --- ExportName ------------------------------------------------------------

// Only a-z, A-Z, 0-9 and dots. Everything else becomes a dot.
static std::string CleanName(const std::string &Utf8)
{
  static const struct { const char *from, *to; } Letters[] = {
    { "Ä", "Ae" }, { "Ö", "Oe" }, { "Ü", "Ue" }, { "ä", "ae" }, { "ö", "oe" }, { "ü", "ue" }, { "ß", "ss" }, { "ẞ", "SS" },
    { "À", "A" }, { "Á", "A" }, { "Â", "A" }, { "Ã", "A" }, { "Å", "A" }, { "Æ", "Ae" }, { "Ç", "C" }, { "È", "E" }, { "É", "E" },
    { "Ê", "E" }, { "Ë", "E" }, { "Ì", "I" }, { "Í", "I" }, { "Î", "I" }, { "Ï", "I" }, { "Ñ", "N" }, { "Ò", "O" }, { "Ó", "O" },
    { "Ô", "O" }, { "Õ", "O" }, { "Ø", "Oe" }, { "Ù", "U" }, { "Ú", "U" }, { "Û", "U" }, { "Ý", "Y" },
    { "à", "a" }, { "á", "a" }, { "â", "a" }, { "ã", "a" }, { "å", "a" }, { "æ", "ae" }, { "ç", "c" }, { "è", "e" }, { "é", "e" },
    { "ê", "e" }, { "ë", "e" }, { "ì", "i" }, { "í", "i" }, { "î", "i" }, { "ï", "i" }, { "ñ", "n" }, { "ò", "o" }, { "ó", "o" },
    { "ô", "o" }, { "õ", "o" }, { "ø", "oe" }, { "ù", "u" }, { "ú", "u" }, { "û", "u" }, { "ý", "y" }, { "ÿ", "y" },
    { "Č", "C" }, { "č", "c" }, { "Ć", "C" }, { "ć", "c" }, { "Š", "S" }, { "š", "s" }, { "Ž", "Z" }, { "ž", "z" }, { "Đ", "D" }, { "đ", "d" },
    { "Ł", "L" }, { "ł", "l" }, { "ń", "n" }, { "ę", "e" }, { "ą", "a" }, { "ś", "s" }, { "ż", "z" }, { "ź", "z" }, { "ř", "r" }, { "ě", "e" },
    { "ğ", "g" }, { "ı", "i" }, { "İ", "I" }, { "ş", "s" }, { "Ş", "S" }, { "œ", "oe" }, { "Œ", "Oe" },
    { "&", ".und." }, { "'", "" }, { "’", "" }, { "`", "" }, { "´", "" },
    };
  std::string r;
  for (size_t i = 0; i < Utf8.size(); ) {
      const unsigned char c = Utf8[i];
      size_t n = 1;
      std::string s = ".";
      if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))
         s = std::string(1, char(c));
      else {
         for (auto &l : Letters) {
             if (Utf8.compare(i, strlen(l.from), l.from) == 0) {
                n = strlen(l.from);
                s = l.to;
                break;
                }
             }
         }
      i += n;
      for (char x : s) {
          if (x != '.' || (!r.empty() && r.back() != '.'))
             r += x;
          }
      }
  while (!r.empty() && r.back() == '.')
        r.pop_back();
  return r;
}

std::string ExportName::Get(void) const
{
  std::string name = CleanName(title);
  if (name.empty())
     name = "Aufnahme";
  if (name.size() > MAX_NAME)
     name.resize(name.find_last_of('.', MAX_NAME) != std::string::npos ? name.find_last_of('.', MAX_NAME) : MAX_NAME);
  if (withDate) {
     struct tm tm;
     char s[32];
     localtime_r(&start, &tm);
     strftime(s, sizeof(s), "%Y-%m-%d", &tm);
     name += std::string(".") + s;
     }
  name += dual ? ".German.DL" : ".German";
  if (fullScreen)
     name += ".FS";
  if (dvd)
     return name + ".PAL.DVDR-VDR";
  if (height >= 720)
     name += "." + std::to_string(height) + (height > 1080 ? "p.UHDTV" : "p.HDTV");
  else
     name += ".dTV";
  if (hdr)
     name += ".HDR";
  return name + (codec == ExportCodec::h265 ? ".x265-VDR" : ".x264-VDR");
}

// --- Sound -----------------------------------------------------------------

struct Track {
  int pid = 0;
  std::string language;      // ISO 639-2
  AVCodecID codec = AV_CODEC_ID_NONE;
  int channels = 0;
  int64_t bitRate = 0;
  bool copy = false;         // the format is suitable already
};

static std::string Language(const AVStream *Stream)
{
  AVDictionaryEntry *e = av_dict_get(Stream->metadata, "language", NULL, 0);
  std::string s = e ? std::string(e->value).substr(0, 3) : "";
  return s == "ger" || s == "deu" || s.empty() ? "deu" : s;
}

// The best track of each language, German first. Not those for people with impaired
// vision or hearing. DVDs don't know Dolby Digital Plus.
static std::vector<Track> SelectTracks(const AVFormatContext *Input, bool Dvd)
{
  static const char *Special[] = { "mis", "mul", "qks", "qad", "nar", "und" };
  std::vector<Track> tracks;
  for (int pass = 0; pass < 2 && tracks.empty(); pass++) {
      for (unsigned i = 0; i < Input->nb_streams; i++) {
          const AVStream *s = Input->streams[i];
          const AVCodecParameters *par = s->codecpar;
          const int channels = ParameterChannels(par);
          if (par->codec_type != AVMEDIA_TYPE_AUDIO || channels <= 0 || par->sample_rate <= 0 || !avcodec_find_decoder(par->codec_id))
             continue; // announced only, or something unknown
          Track t;
          t.pid = s->id;
          t.language = Language(s);
          t.codec = par->codec_id;
          t.channels = channels;
          t.bitRate = par->bit_rate;
          t.copy = par->codec_id == AV_CODEC_ID_AC3 || par->codec_id == AV_CODEC_ID_EAC3;
          if (Dvd)
             t.copy = par->codec_id == AV_CODEC_ID_AC3 && par->sample_rate == 48000 && t.bitRate > 0 && t.bitRate <= DVD_MAX_AUDIO_RATE;
          bool special = s->disposition & (AV_DISPOSITION_VISUAL_IMPAIRED | AV_DISPOSITION_HEARING_IMPAIRED);
          for (const char *l : Special)
              special |= t.language == l;
          if (special && pass == 0)
             continue;
          auto same = std::find_if(tracks.begin(), tracks.end(), [&](const Track &o) { return o.language == t.language; });
          if (same == tracks.end())
             tracks.push_back(t);
          else if (t.channels > same->channels || (t.channels == same->channels && t.copy && !same->copy))
             *same = t;
          }
      }
  std::stable_sort(tracks.begin(), tracks.end(), [](const Track &a, const Track &b) { return (a.language == "deu") > (b.language == "deu"); });
  if (tracks.size() > MAX_TRACKS)
     tracks.resize(MAX_TRACKS);
  return tracks;
}

// --- LogCapture ------------------------------------------------------------

static thread_local std::string *Captured = NULL;
static thread_local int CapturedLevel = AV_LOG_WARNING;

// Collects the messages of FFmpeg and its encoders in this thread, which say more than the error
// codes. The callback belongs to the whole process, so it is only used after a failure.
class LogCapture {
private:
  static void Callback(void *Context, int Level, const char *Format, va_list Args)
  {
    if (!Captured) {
       av_log_default_callback(Context, Level, Format, Args);
       return;
       }
    if ((Level & 0xFF) > CapturedLevel)
       return;
    char s[512];
    vsnprintf(s, sizeof(s), Format, Args);
    std::string text = s;
    while (!text.empty() && isspace((unsigned char)text.back()))
          text.pop_back();
    if (!text.empty() && Captured->size() < 1000)
       *Captured += (Captured->empty() ? "" : ", ") + text;
  }
public:
  std::string text;
  explicit LogCapture(int Level = AV_LOG_WARNING) { Captured = &text; CapturedLevel = Level; av_log_set_callback(Callback); }
  ~LogCapture() { av_log_set_callback(av_log_default_callback); Captured = NULL; }
  std::string Reason(int Error) const { return AvError(Error) + (text.empty() ? "" : " (" + text + ")"); }
};

// --- FileWriter -------------------------------------------------------------

// An MKV file, or the MPEG program stream of a DVD.
class FileWriter {
private:
  AVFormatContext *muxer = NULL;
  std::string file;
  bool started = false, complete = false;
  int error = 0;
public:
  explicit FileWriter(const std::string &File) :file(File) {}
  ~FileWriter()
  {
    if (muxer) {
       if (muxer->pb)
          avio_closep(&muxer->pb);
       avformat_free_context(muxer);
       if (!complete)
          unlink(file.c_str());
       }
  }
  bool Open(bool Dvd = false)
  {
    error = avformat_alloc_output_context2(&muxer, NULL, Dvd ? "dvd" : "matroska", NULL);
    if (error >= 0 && Dvd) {
       muxer->packet_size = 2048; // a sector
       muxer->max_delay = 700000;
       av_opt_set_int(muxer->priv_data, "muxrate", DVD_MUX_RATE, 0);
       }
    if (error >= 0)
       error = avio_open(&muxer->pb, file.c_str(), AVIO_FLAG_WRITE);
    return error >= 0;
  }
  // Returns the number of the new stream.
  int AddStream(const AVCodecContext *Encoder, const AVCodecParameters *Parameters, const std::string &Language, bool Default)
  {
    AVStream *s = avformat_new_stream(muxer, NULL);
    if (!s)
       error = AVERROR(ENOMEM);
    else {
       int r = Encoder ? avcodec_parameters_from_context(s->codecpar, Encoder) : avcodec_parameters_copy(s->codecpar, Parameters);
       if (r < 0)
          error = r;
       s->codecpar->codec_tag = 0;
       s->time_base = Encoder ? Encoder->time_base : TIMEBASE;
       if (Encoder && Encoder->codec_type == AVMEDIA_TYPE_VIDEO) {
          s->avg_frame_rate = s->r_frame_rate = Encoder->framerate;
          s->sample_aspect_ratio = Encoder->sample_aspect_ratio;
          }
       if (!Language.empty())
          av_dict_set(&s->metadata, "language", Language.c_str(), 0);
       if (Default)
          s->disposition |= AV_DISPOSITION_DEFAULT;
       }
    return int(muxer->nb_streams) - 1;
  }
  bool Start(const std::string &Title)
  {
    av_dict_set(&muxer->metadata, "title", Title.c_str(), 0);
    if (error >= 0)
       error = avformat_write_header(muxer, NULL);
    started = error >= 0;
    return started;
  }
  bool Write(int Stream, AVPacket *Packet, AVRational TimeBase)
  {
    Packet->stream_index = Stream;
    Packet->pos = -1;
    av_packet_rescale_ts(Packet, TimeBase, muxer->streams[Stream]->time_base);
    int r = av_interleaved_write_frame(muxer, Packet);
    if (r < 0 && error >= 0)
       error = r;
    if (muxer->pb->error < 0 && error >= 0)
       error = muxer->pb->error;
    return error >= 0;
  }
  bool Finish(int64_t &Size)
  {
    if (error >= 0)
       error = av_write_trailer(muxer);
    Size = avio_tell(muxer->pb);
    int r = avio_closep(&muxer->pb);
    if (error >= 0)
       error = r;
    complete = error >= 0;
    if (!complete)
       unlink(file.c_str());
    return complete;
  }
  std::string Error(void) const { return "can't write " + file + ": " + AvError(error); }
  static constexpr AVRational TIMEBASE = { 1, 90000 };
  };

constexpr AVRational FileWriter::TIMEBASE;

// --- Picture ---------------------------------------------------------------

struct ExportEncoder {
  std::string name;        // of FFmpeg
  bool hardware = false;
  bool lowPower = false;   // VAAPI low power entry point (newer Intel GPUs)
  std::shared_ptr<AVBufferRef> device; // VAAPI only
  // Some drivers round the size up to a multiple of 16 or 64 and don't tell the player to
  // hide the additional pixels, so that has to be corrected:
  int trimRight = 0, trimBottom = 0;
  std::string header;      // the parameter sets, if the encoder only has them in its pictures
};

struct OutputFormat {
  ExportEncoder encoder;
  int width, height;
  int release;        // 576, 720, 1080 or 2160
  bool fullScreen;
  AVRational fps;
  AVColorSpace colorspace;
  ExportQuality quality;
  int64_t maxBitRate; // 0 if only the level limits it
  ExportCodec codec;
  // If the colors are kept, otherwise they are converted to normal ones with 8 bits:
  bool sourceColors;
  AVPixelFormat pixels;
  AVColorPrimaries primaries;
  AVColorTransferCharacteristic transfer;
  // The rest is for DVDs only:
  bool dvd = false;
  bool wide = true;                   // 16:9 instead of 4:3
  enum { progressive, interlaced, combined } fields = progressive; // combined: two pictures become fields
  AVRational sourceFps = { 25, 1 };
  int pass = 1;
  int64_t bitRate = 0;
  std::shared_ptr<std::string> statistics; // of the first pass
  int64_t pictures = 0;               // the first pass had, or 0
  std::set<int64_t> chapters;         // numbers of the pictures they begin with
  bool Hdr(void) const { return transfer == AVCOL_TRC_ARIB_STD_B67 || transfer == AVCOL_TRC_SMPTE2084; }
};

static const char *SoftwareEncoder(ExportCodec Codec) { return Codec == ExportCodec::h265 ? "libx265" : "libx264"; }

static bool SoftwareSupports(ExportCodec Codec, AVPixelFormat Pixels)
{
  const AVCodec *codec = avcodec_find_encoder_by_name(SoftwareEncoder(Codec));
  std::unique_ptr<AVCodecContext, void (*)(AVCodecContext *)> c(codec ? avcodec_alloc_context3(codec) : NULL, [](AVCodecContext *c) { avcodec_free_context(&c); });
  if (!c)
     return false;
#if LIBAVCODEC_VERSION_MAJOR >= 62
  const void *formats = NULL;
  int count = 0;
  if (avcodec_get_supported_config(c.get(), codec, AV_CODEC_CONFIG_PIX_FORMAT, 0, &formats, &count) < 0 || !formats)
     return false;
  const AVPixelFormat *begin = static_cast<const AVPixelFormat *>(formats);
  return std::find(begin, begin + count, Pixels) != begin + count;
#else
  for (const AVPixelFormat *p = codec->pix_fmts; p && *p != AV_PIX_FMT_NONE; p++) {
      if (*p == Pixels)
         return true;
      }
  return false;
#endif
}

static double PixelAspect(int Width, int Height, AVRational Sar)
{
  // The broadcasts' 16:9 and 4:3 refer to all 720 pixels, but some encoders describe the
  // pixels according to ITU-R BT.601, where it's only 702 of them.
  double sar = Sar.num > 0 && Sar.den > 0 ? av_q2d(Sar) : 1;
  if (Height == 576) {
     const double dar = sar * Width / Height;
     if (fabs(dar - 16.0 / 9) < 0.06)
        sar = 16.0 / 9 * Height / Width;
     else if (fabs(dar - 4.0 / 3) < 0.05)
        sar = 4.0 / 3 * Height / Width;
     }
  return sar;
}

// The exact frame rate of the recording, which only knows it as a decimal number.
static AVRational FrameRate(double FramesPerSecond)
{
  static const AVRational Rates[] = { { 24000, 1001 }, { 24, 1 }, { 25, 1 }, { 30000, 1001 }, { 30, 1 }, { 50, 1 }, { 60000, 1001 }, { 60, 1 } };
  if (!(FramesPerSecond > 0))
     return AVRational{ 25, 1 };
  AVRational best = Rates[0];
  for (const AVRational &r : Rates) {
      if (fabs(av_q2d(r) - FramesPerSecond) < fabs(av_q2d(best) - FramesPerSecond))
         best = r;
      }
  return fabs(av_q2d(best) - FramesPerSecond) < 0.3 ? best : av_d2q(FramesPerSecond, 1001);
}

// More than the 24 to 30 pictures per second of films and interlaced broadcasts?
static bool HighFrameRate(AVRational Fps) { return av_q2d(Fps) > 31; }

// Supports tells whether the encoder accepts such pictures.
static OutputFormat SelectFormat(PictureShape &Shape, double FramesPerSecond, const AVCodecParameters *Video, ExportCodec Codec, const std::function<bool(AVPixelFormat Pixels)> &Supports)
{
  OutputFormat f;
  f.codec = Codec;
  f.pixels = AV_PIX_FMT_YUV420P;
  f.primaries = AVCOL_PRI_UNSPECIFIED;
  f.transfer = AVCOL_TRC_UNSPECIFIED;
  f.sourceColors = false;
  if (Codec == ExportCodec::h265 && Video) {
     const AVPixelFormat pixels = Video->format == AV_PIX_FMT_YUV420P10 || Video->format == AV_PIX_FMT_YUV420P12 ? AV_PIX_FMT_YUV420P10 : AV_PIX_FMT_YUV420P;
     if (Supports(pixels)) {
        f.sourceColors = true;
        f.pixels = pixels;
        f.primaries = Video->color_primaries;
        f.transfer = Video->color_trc;
        }
     }
  // Without support for 10 bits, UHD is reduced together with its colors:
  const bool uhd = Shape.height > 1440;
  const bool reduced = uhd && !f.sourceColors;
  f.release = uhd && !reduced ? 2160 : Shape.height >= 1080 ? 1080 : Shape.height >= 720 ? 720 : 576;
  if (f.release == 720)
     Shape.left = Shape.top = Shape.right = Shape.bottom = 0; // must neither be cropped nor scaled
  const double sar = PixelAspect(Shape.width, Shape.height, Shape.sar);
  const int factor = reduced ? 2 : 1;
  const double w = Shape.width * (1 - Shape.left - Shape.right) * sar / factor;
  const double h = Shape.height * (1 - Shape.top - Shape.bottom) / factor;
  f.fullScreen = w / h < 1.66;
  if (f.release == 576) {
     f.width = f.fullScreen ? 640 : 720;
     f.height = int(lrint(f.width * h / w / 2)) * 2;
     }
  else {
     f.width = int(ceil((w - 1) / 8)) * 8; // rather some pixels of the bars than a part of the picture missing
     f.height = int(ceil((h - 1) / 8)) * 8;
     }
  f.fps = FrameRate(FramesPerSecond);
  f.colorspace = factor > 1 || (Shape.colorspace == AVCOL_SPC_UNSPECIFIED && f.release >= 720) ? AVCOL_SPC_BT709 : Shape.colorspace;
  if (!f.sourceColors && f.colorspace == AVCOL_SPC_BT709) {
     f.primaries = AVCOL_PRI_BT709;
     f.transfer = AVCOL_TRC_BT709;
     }
  return f;
}

// Deinterlaces, crops, scales and encodes the pictures. All parts together have a
// constant frame rate without gaps.
class PictureEncoder {
public:
  typedef std::function<bool(AVPacket *Packet, AVRational TimeBase)> Output;
private:
  const PictureShape shape;
  const OutputFormat format;
  const bool test;           // no messages
  Output output;
  CodecPtr encoder;
  BufferPtr surfaces;        // on the graphics card
  FilterPtr trim;            // see ExportEncoder
  GraphPtr graph;
  AVFilterContext *source = NULL, *sink = NULL;
  int width = 0, height = 0, pixels = -1;
  AVRational sar = { 0, 1 };
  int64_t next = 0;          // number of the next picture
  int64_t partStart = 0;     // number of the part's first picture
  int64_t partPictures = 0;
  FramePtr waiting;          // still on the graphics card
  int64_t waitingNumber = 0;
  bool lost = false;         // it couldn't be copied
  int64_t pushed = -1;       // time of the last picture given to the filters
  HdrConverter hdr;
  std::string error;
  std::string description;   // of the filters
  bool described = false;    // the encoder's settings are in the log
  std::string statistics;    // for the second pass, the encoder changes them
  bool topFirst = true;      // the order of the fields
  int Start(void);
  void SetX264(AVCodecContext *Context) const;
  void SetX265(AVCodecContext *Context) const;
  void SetDvd(AVCodecContext *Context);
  int SetHardware(AVCodecContext *Context);
  int StartTrim(AVCodecID Codec);
  AVPixelFormat Pixels(void) const;
  bool EncodeUploaded(AVFrame *Frame);
  int StartGraph(void);
  std::string MkvFilters(void) const;
  std::string DvdFilters(const AVFrame *Frame);
  bool BuildGraph(const AVFrame *Frame);
  bool Drain(void);
  bool Encode(const AVFrame *Frame);
  bool PushWaiting(void);
public:
  PictureEncoder(const PictureShape &Shape, const OutputFormat &Format, Output Output, bool Test = false) :shape(Shape), format(Format), test(Test), output(Output) {}
  bool Open(void);
  const AVCodecContext *Encoder(void) const { return encoder.get(); }
  // The pictures' time stamps have to begin with 0 in each part.
  void BeginPart(int64_t Length);
  bool Push(FramePtr Frame);
  // The last picture couldn't be copied from the graphics card, so Push() has returned false.
  bool Lost(void) const { return lost; }
  // To go on with other pictures. Returns the time of the last one that has been pushed.
  int64_t Recover(void) { waiting.reset(); lost = false; return pushed; }
  bool EndPart(void);
  bool Finish(void) { return Encode(NULL); }
  int64_t Pictures(void) const { return next; }
  int64_t Position(void) const { return av_rescale(next, SECOND * format.fps.den, format.fps.num); }
  const std::string &Error(void) const { return error; }
};

bool PictureEncoder::Open(void)
{
  int r = Start();
  if (r < 0) {
     LogCapture capture(AV_LOG_INFO); // because of the log_level_offset
     if ((r = Start()) < 0)
        error = "can't start the video encoder: " + capture.Reason(r);
     }
  return r >= 0;
}

int PictureEncoder::Start(void)
{
  const AVCodec *codec = avcodec_find_encoder_by_name(format.encoder.name.c_str());
  encoder.reset(codec ? avcodec_alloc_context3(codec) : NULL);
  if (!encoder)
     return AVERROR_ENCODER_NOT_FOUND;
  AVCodecContext *c = encoder.get();
  c->log_level_offset = AV_LOG_INFO - AV_LOG_ERROR; // errors only
  c->width = format.width;
  c->height = format.height;
  c->sample_aspect_ratio = AVRational{ 1, 1 };
  c->pix_fmt = Pixels();
  c->framerate = format.fps;
  c->time_base = av_inv_q(format.fps);
  c->gop_size = int(lrint(10 * av_q2d(format.fps)));
  c->keyint_min = int(lrint(av_q2d(format.fps)));
  c->colorspace = format.colorspace;
  c->color_primaries = format.primaries;
  c->color_trc = format.transfer;
  c->color_range = AVCOL_RANGE_MPEG;
  if (format.encoder.hardware) {
     int r = SetHardware(c);
     if (r >= 0)
        r = avcodec_open2(c, codec, NULL);
     if (r >= 0 && (format.encoder.trimRight || format.encoder.trimBottom))
        r = StartTrim(codec->id);
     if (r >= 0 && !c->extradata && !format.encoder.header.empty()) {
        const std::string &h = format.encoder.header;
        c->extradata = static_cast<uint8_t *>(av_mallocz(h.size() + AV_INPUT_BUFFER_PADDING_SIZE));
        if (!c->extradata)
           return AVERROR(ENOMEM);
        memcpy(c->extradata, h.data(), h.size());
        c->extradata_size = int(h.size());
        }
     return r;
     }
  if (format.dvd) {
     SetDvd(c);
     return avcodec_open2(c, codec, NULL);
     }
  c->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
  if (format.codec == ExportCodec::h265)
     SetX265(c);
  else
     SetX264(c);
  if (format.maxBitRate > 0) {
     // A large buffer, so that difficult scenes may still have more than others:
     c->rc_max_rate = std::min<int64_t>(c->rc_max_rate, format.maxBitRate);
     c->rc_buffer_size = int(std::min<int64_t>(c->rc_buffer_size, 5 * c->rc_max_rate));
     }
  return avcodec_open2(c, codec, NULL);
}

void PictureEncoder::SetX264(AVCodecContext *c) const
{
  const bool hd = format.release >= 720;
  // What the level allows for High Profile:
  c->rc_max_rate = hd ? 62500000 : 17500000;
  c->rc_buffer_size = hd ? 78125000 : 17500000;
  // Directly, because newer versions of FFmpeg confuse some of them with their own options:
  av_opt_set(c->priv_data, "preset", "slow", 0);
  av_opt_set(c->priv_data, "crf", Settings(format.quality).crf, 0);
  av_opt_set(c->priv_data, "profile", "high", 0);
  // Without a decimal point, which x264 rejects if the locale uses a comma:
  av_opt_set(c->priv_data, "level", !hd ? "31" : format.release >= 1080 && HighFrameRate(format.fps) ? "42" : "41", 0);
  if (hd)
     av_opt_set(c->priv_data, "x264-params", ((format.height > 864 ? "ref=4" : "ref=5") + std::string(":bframes=3:me=umh:deblock=") + Settings(format.quality).deblock).c_str(), 0);
}

// What the levels 5, 4 and 3 of H.265 allow in the Main tier, or 5.1, 4.1 and 3.1 with more
// than 30 pictures per second.
static int MaxRateH265(const OutputFormat &Format)
{
  if (HighFrameRate(Format.fps))
     return Format.release > 1080 ? 40000000 : Format.release >= 720 ? 20000000 : 10000000;
  return Format.release > 1080 ? 25000000 : Format.release >= 720 ? 12000000 : 6000000;
}

void PictureEncoder::SetX265(AVCodecContext *c) const
{
  // x265 finds out the level by itself.
  c->rc_max_rate = c->rc_buffer_size = MaxRateH265(format);
  // The slower presets would take days for UHD:
  av_opt_set(c->priv_data, "preset", "medium", 0);
  av_opt_set(c->priv_data, "crf", Settings(format.quality).crf265, 0);
  // FFmpeg would only encode one picture at a time, 0 lets x265 decide:
  av_opt_set(c->priv_data, "x265-params", "open-gop=0:log-level=error:frame-threads=0", 0);
}

void PictureEncoder::SetDvd(AVCodecContext *c)
{
  av_reduce(&c->sample_aspect_ratio.num, &c->sample_aspect_ratio.den, (format.wide ? 16 : 4) * format.height, (format.wide ? 9 : 3) * format.width, 1000);
  c->bit_rate = format.bitRate;
  c->rc_max_rate = format.maxBitRate;
  c->rc_buffer_size = DVD_VIDEO_BUFFER;
  c->rc_initial_buffer_occupancy = DVD_VIDEO_BUFFER * 3 / 4;
  // At most 15 are allowed. Players jump to these groups, so they have to be independent:
  c->gop_size = 13;
  c->max_b_frames = 2;
  c->flags |= AV_CODEC_FLAG_CLOSED_GOP;
  av_opt_set_int(c, "sc_threshold", 1000000000, AV_OPT_SEARCH_CHILDREN); // the only value that works with it
  if (format.fields != OutputFormat::progressive)
     c->flags |= AV_CODEC_FLAG_INTERLACED_DCT | AV_CODEC_FLAG_INTERLACED_ME;
  c->mb_decision = FF_MB_DECISION_RD;
  c->trellis = 2;
  // By default FFmpeg doesn't go below 2, which leaves a part of the disc empty with clean films:
  c->qmin = 1;
  av_opt_set_int(c, "lmin", FF_QP2LAMBDA, AV_OPT_SEARCH_CHILDREN);
  c->thread_type = FF_THREAD_SLICE;
  c->thread_count = std::min(8, std::max(1, int(std::thread::hardware_concurrency())));
  if (format.pass == 1)
     c->flags |= AV_CODEC_FLAG_PASS1;
  else {
     statistics = *format.statistics;
     c->flags |= AV_CODEC_FLAG_PASS2;
     c->stats_in = &statistics[0]; // not freed by FFmpeg
     }
}

// FFmpeg sets progressive_sequence if there are no fields, which isn't allowed on a DVD. Without
// it, the pictures are still marked as progressive ones.
static void CorrectSequence(AVPacket *Packet)
{
  if (av_packet_make_writable(Packet) < 0)
     return;
  uint8_t *p = Packet->data;
  for (int i = 0; i + 8 < std::min(Packet->size, 400); i++) {
      if (p[i] || p[i + 1] || p[i + 2] != 1)
         continue;
      if (p[i + 3] == 0xB5 && p[i + 4] >> 4 == 1)
         p[i + 5] &= ~0x08; // progressive_sequence
      else if (p[i + 3] == 0xB5 && p[i + 4] >> 4 == 8)
         p[i + 7] |= 0x80;  // top_field_first
      else if (p[i + 3] >= 0x01 && p[i + 3] <= 0xAF)
         break; // the picture itself
      }
}

// The format of the filtered pictures. Hardware mostly wants the colors interleaved.
AVPixelFormat PictureEncoder::Pixels(void) const
{
  if (!format.encoder.hardware)
     return format.pixels;
  if (format.pixels == AV_PIX_FMT_YUV420P10)
     return AV_PIX_FMT_P010;
  return AV_PIX_FMT_NV12;
}

int PictureEncoder::SetHardware(AVCodecContext *c)
{
  // No global header is requested, because some drivers write other parameter sets into the
  // pictures than FFmpeg does into the header. See ExportEncoder::header.
  const bool hd = format.release >= 720;
  const int64_t most = format.codec == ExportCodec::h265 ? MaxRateH265(format) : hd ? 62500000 : 17500000;
  c->bit_rate = std::min<int64_t>(format.maxBitRate, most * 2 / 3);
  c->rc_max_rate = c->bit_rate * 3 / 2;
  c->rc_buffer_size = int(2 * c->rc_max_rate);
  c->gop_size = int(lrint(4 * av_q2d(format.fps))); // there are none at the cuts
  const std::string &name = format.encoder.name;
  if (format.encoder.device) {
     surfaces.reset(av_hwframe_ctx_alloc(format.encoder.device.get()));
     if (!surfaces)
        return AVERROR(ENOMEM);
     AVHWFramesContext *f = reinterpret_cast<AVHWFramesContext *>(surfaces->data);
     f->format = AV_PIX_FMT_VAAPI;
     f->sw_format = Pixels();
     f->width = format.width;
     f->height = format.height;
     int r = av_hwframe_ctx_init(surfaces.get());
     if (r < 0)
        return r;
     c->pix_fmt = AV_PIX_FMT_VAAPI;
     c->hw_frames_ctx = av_buffer_ref(surfaces.get());
     c->max_b_frames = 0; // not all drivers can do these
     if (format.encoder.lowPower)
        av_opt_set(c->priv_data, "low_power", "1", 0);
     }
  else if (name.find("_nvenc") != std::string::npos) {
     av_opt_set(c->priv_data, "preset", "p6", 0);
     av_opt_set(c->priv_data, "rc", "vbr", 0);
     if (format.codec == ExportCodec::h264)
        av_opt_set(c->priv_data, "profile", "high", 0);
     }
  else if (name.find("_qsv") != std::string::npos)
     av_opt_set(c->priv_data, "preset", "slower", 0);
  return 0;
}

int PictureEncoder::StartTrim(AVCodecID Codec)
{
  const AVBitStreamFilter *filter = av_bsf_get_by_name(Codec == AV_CODEC_ID_HEVC ? "hevc_metadata" : "h264_metadata");
  AVBSFContext *f = NULL;
  int r = filter ? av_bsf_alloc(filter, &f) : AVERROR_BSF_NOT_FOUND;
  if (r < 0)
     return r;
  trim.reset(f);
  f->par_in->codec_type = AVMEDIA_TYPE_VIDEO;
  f->par_in->codec_id = Codec;
  av_opt_set_int(f->priv_data, "crop_left", 0, 0);
  av_opt_set_int(f->priv_data, "crop_top", 0, 0);
  av_opt_set_int(f->priv_data, "crop_right", format.encoder.trimRight, 0);
  av_opt_set_int(f->priv_data, "crop_bottom", format.encoder.trimBottom, 0);
  return av_bsf_init(f);
}

// Moves the picture to the graphics card first, if necessary.
bool PictureEncoder::EncodeUploaded(AVFrame *Frame)
{
  if (!surfaces)
     return Encode(Frame);
  FramePtr f(av_frame_alloc());
  int r = av_hwframe_get_buffer(surfaces.get(), f.get(), 0);
  if (r >= 0)
     r = av_hwframe_transfer_data(f.get(), Frame, 0);
  if (r >= 0)
     r = av_frame_copy_props(f.get(), Frame);
  if (r < 0) {
     error = "can't copy a picture to the graphics card: " + AvError(r);
     return false;
     }
  return Encode(f.get());
}

void PictureEncoder::BeginPart(int64_t Length)
{
  graph.reset();
  waiting.reset();
  pushed = -1;
  partStart = next;
  partPictures = av_rescale(Length, format.fps.num, SECOND * format.fps.den);
}

int PictureEncoder::StartGraph(void)
{
  graph.reset(avfilter_graph_alloc());
  AVFilterInOut *in = NULL, *out = NULL;
  int r = avfilter_graph_parse2(graph.get(), description.c_str(), &in, &out);
  avfilter_inout_free(&in);
  avfilter_inout_free(&out);
  return r >= 0 ? avfilter_graph_config(graph.get(), NULL) : r;
}

// Everything between the source and the format. Fields are neither mixed nor do they change
// places, so positions in interlaced pictures have to be multiples of 4 because of the colors.
std::string PictureEncoder::DvdFilters(const AVFrame *Frame)
{
  const bool keep = format.fields == OutputFormat::interlaced, combine = format.fields == OutputFormat::combined;
  const int step = keep ? 4 : 2;
  std::string d;
  bool top = true;
  if (!keep || !IsInterlaced(Frame, top))
     top = true;
  topFirst = top;
  if (keep) {
     // Films are scaled better if their pictures aren't treated as fields:
     if (avfilter_get_by_name("idet"))
        d += ",idet";
     }
  else if (!HighFrameRate(format.sourceFps) && height != 720 && height <= 1440)
     d += ",yadif=mode=send_frame:deint=interlaced";
  d += std::string(",fps=fps=") + (combine ? "50" : "25") + ":start_time=" + std::to_string(av_rescale(next - partStart, SECOND * format.fps.den, format.fps.num)) + "/90000";
  int w = width, h = height;
  if (width * int64_t(shape.height) == height * int64_t(shape.width) && av_cmp_q(sar.num > 0 ? sar : AVRational{ 1, 1 }, shape.sar) == 0) {
     const int x = int(lrint(shape.left * width / 2)) * 2, y = int(lrint(shape.top * height / step)) * step;
     w = (width - x - int(lrint(shape.right * width))) & ~1;
     h = (height - y - int(lrint(shape.bottom * height))) / step * step;
     if (w != width || h != height)
        d += ",crop=" + std::to_string(w) + ":" + std::to_string(h) + ":" + std::to_string(x) + ":" + std::to_string(y);
     }
  const double aspect = double(w) / h * PixelAspect(width, height, sar), wanted = format.wide ? 16.0 / 9 : 4.0 / 3;
  int sw = format.width, sh = format.height;
  if (aspect < wanted * 0.99)
     sw = int(lrint(format.width * aspect / wanted / 2)) * 2;
  else if (aspect > wanted * 1.01)
     sh = int(lrint(format.height * wanted / aspect / 4)) * 4;
  const bool hd = height >= 720;
  const char *matrix = Frame->colorspace == AVCOL_SPC_BT709 || (Frame->colorspace == AVCOL_SPC_UNSPECIFIED && hd) ? "bt709" :
                       Frame->colorspace == AVCOL_SPC_BT2020_NCL || Frame->colorspace == AVCOL_SPC_BT2020_CL ? "bt2020" : "bt601";
  // The scaler converts such colors by way of RGB in the original size, which takes several times as
  // long as everything else together:
  const bool convert = strcmp(matrix, "bt601") != 0, separate = convert && avfilter_get_by_name("colormatrix");
  if (sw != w || sh != h || (convert && !separate))
     d += ",scale=" + std::to_string(sw) + ":" + std::to_string(sh) + ":flags=spline+accurate_rnd+full_chroma_int" + (keep ? ":interl=-1" : "") +
          (convert && !separate ? std::string(":in_color_matrix=") + matrix + ":out_color_matrix=bt601:out_range=tv" : "");
  if (separate)
     d += std::string(",format=yuv420p,colormatrix=src=") + matrix + ":dst=bt601";
  if (sw != format.width || sh != format.height)
     d += ",pad=" + std::to_string(format.width) + ":" + std::to_string(format.height) + ":" + std::to_string(((format.width - sw) / 2) & ~1) + ":" + std::to_string((format.height - sh) / 2 / step * step);
  if (combine)
     d += ",interlace=scan=tff";
  return d;
}

std::string PictureEncoder::MkvFilters(void) const
{
  std::string d;
  if (height != 720 && height <= 1440) { // these are always progressive
     // Films are often broadcast as interlaced, although they aren't:
     if (!HighFrameRate(format.fps) && avfilter_get_by_name("idet"))
        d += ",idet";
     d += ",yadif=mode=send_frame:deint=interlaced";
     }
  d += ",fps=fps=" + std::to_string(format.fps.num) + "/" + std::to_string(format.fps.den) + ":start_time=" +
       std::to_string(av_rescale(next - partStart, SECOND * format.fps.den, format.fps.num)) + "/90000";
  int w = width, h = height;
  // Is it the format most of the programme has?
  if (width * int64_t(shape.height) == height * int64_t(shape.width) && av_cmp_q(sar.num > 0 ? sar : AVRational{ 1, 1 }, shape.sar) == 0) {
     const int x = int(lrint(shape.left * width / 2)) * 2, y = int(lrint(shape.top * height / 2)) * 2;
     w = (width - x - int(lrint(shape.right * width))) & ~1;
     h = (height - y - int(lrint(shape.bottom * height))) & ~1;
     if (format.release >= 720 && PixelAspect(width, height, sar) == 1) {
        // Only cropped, with even borders if the size has been rounded up:
        w = std::min(format.width, width);
        h = std::min(format.height, height);
        d += ",crop=" + std::to_string(w) + ":" + std::to_string(h) + ":" + std::to_string(std::min(std::max(0, x), width - w) & ~1) + ":" + std::to_string(std::min(std::max(0, y), height - h) & ~1);
        }
     else
        d += ",crop=" + std::to_string(w) + ":" + std::to_string(h) + ":" + std::to_string(x) + ":" + std::to_string(y);
     }
  // Everything else gets black bars:
  const double aspect = double(w) / h * PixelAspect(width, height, sar), wanted = double(format.width) / format.height;
  int sw = format.width, sh = format.height;
  if (aspect < wanted * 0.97)
     sw = int(lrint(format.height * aspect / 2)) * 2;
  else if (aspect > wanted * 1.03)
     sh = int(lrint(format.width / aspect / 2)) * 2;
  if (sw != w || sh != h)
     d += ",scale=" + std::to_string(sw) + ":" + std::to_string(sh) + ":flags=spline+accurate_rnd+full_chroma_int";
  if (sw != format.width || sh != format.height)
     d += ",pad=" + std::to_string(format.width) + ":" + std::to_string(format.height) + ":" + std::to_string(((format.width - sw) / 2) & ~1) + ":" + std::to_string(((format.height - sh) / 2) & ~1);
  return d;
}

bool PictureEncoder::BuildGraph(const AVFrame *Frame)
{
  width = Frame->width;
  height = Frame->height;
  pixels = Frame->format;
  sar = Frame->sample_aspect_ratio;
  std::string d = "buffer=video_size=" + std::to_string(width) + "x" + std::to_string(height) + ":pix_fmt=" + std::to_string(pixels) + ":time_base=1/90000:pixel_aspect=1/1";
#if LIBAVFILTER_VERSION_MAJOR >= 10
  d += ":colorspace=" + std::to_string(Frame->colorspace) + ":range=" + std::to_string(Frame->color_range);
#endif
  d += format.dvd ? DvdFilters(Frame) : MkvFilters();
  d += std::string(",setsar=1,format=") + av_get_pix_fmt_name(Pixels()) + ",buffersink";

  if (!test)
     PilotLog(PLOG_INFO, "export: filters %s", d.c_str());
  description = d;
  if (StartGraph() < 0) {
     LogCapture capture;
     int r = StartGraph();
     if (r < 0) {
        error = "can't set up video filters: " + capture.Reason(r);
        graph.reset();
        return false;
        }
     }
  for (unsigned i = 0; i < graph->nb_filters; i++) {
      if (!strcmp(graph->filters[i]->filter->name, "buffer"))
         source = graph->filters[i];
      else if (!strcmp(graph->filters[i]->filter->name, "buffersink"))
         sink = graph->filters[i];
      }
  return true;
}

bool PictureEncoder::Encode(const AVFrame *Frame)
{
  int r = avcodec_send_frame(encoder.get(), Frame);
  PacketPtr packet(av_packet_alloc());
  while (r >= 0) {
        r = avcodec_receive_packet(encoder.get(), packet.get());
        if (r >= 0 && trim) {
           int t = av_bsf_send_packet(trim.get(), packet.get());
           if (t >= 0)
              t = av_bsf_receive_packet(trim.get(), packet.get()); // always one for one
           if (t < 0) {
              error = "can't correct the size of the picture: " + AvError(t);
              return false;
              }
           }
        if (r >= 0) {
           packet->duration = 1;
           if (format.dvd) {
              if (format.fields == OutputFormat::progressive)
                 CorrectSequence(packet.get());
              if (format.pass == 1 && encoder->stats_out)
                 *format.statistics += encoder->stats_out;
              }
           if (!described && !test && !format.encoder.hardware && !format.dvd) {
              described = true;
              // The encoders write their version and all of their settings into the first picture
              // or the header.
              const bool h265 = format.codec == ExportCodec::h265;
              const uint8_t *p = h265 ? encoder->extradata : packet->data;
              const std::string data(p ? reinterpret_cast<const char *>(p) : "", p ? std::min(h265 ? encoder->extradata_size : packet->size, 4096) : 0);
              const size_t begin = data.find(h265 ? "x265 (build" : "x264 - core");
              if (begin != std::string::npos)
                 PilotLog(PLOG_INFO, "export: %s", data.substr(begin, data.find('\0', begin) - begin).c_str());
              }
           if (!output(packet.get(), encoder->time_base)) {
              error = ""; // the output knows better
              return false;
              }
           }
        }
  if (r != AVERROR(EAGAIN) && r != AVERROR_EOF) {
     error = "the video encoder failed: " + AvError(r);
     return false;
     }
  return true;
}

bool PictureEncoder::Drain(void)
{
  FramePtr f(av_frame_alloc());
  int r;
  while ((r = av_buffersink_get_frame(sink, f.get())) >= 0) {
        if (next < partStart + partPictures && (!format.pictures || next < format.pictures)) {
           f->pict_type = format.chapters.count(next) ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;
           f->pts = next++;
           if (format.fields != OutputFormat::progressive)
              SetInterlaced(f.get(), topFirst);
           if (!EncodeUploaded(f.get()))
              return false;
           }
        av_frame_unref(f.get());
        }
  if (r != AVERROR(EAGAIN) && r != AVERROR_EOF) {
     error = "a video filter failed: " + AvError(r);
     return false;
     }
  return true;
}

// The filters for UHD's colors want separate planes.
static FramePtr Planar(const AVFrame *Frame)
{
  const bool wide = Frame->format == AV_PIX_FMT_P010;
  if (!wide && Frame->format != AV_PIX_FMT_NV12)
     return nullptr;
  FramePtr f(av_frame_alloc());
  f->width = Frame->width;
  f->height = Frame->height;
  f->format = wide ? AV_PIX_FMT_YUV420P10 : AV_PIX_FMT_YUV420P;
  if (av_frame_get_buffer(f.get(), 0) < 0 || av_frame_copy_props(f.get(), Frame) < 0)
     return nullptr;
  const int cw = (Frame->width + 1) / 2, ch = (Frame->height + 1) / 2;
  for (int y = 0; y < Frame->height + ch; y++) {
      const bool chroma = y >= Frame->height;
      const int row = chroma ? y - Frame->height : y;
      const uint8_t *in = Frame->data[chroma] + row * Frame->linesize[chroma];
      uint8_t *a = f->data[chroma ? 1 : 0] + row * f->linesize[chroma ? 1 : 0], *b = f->data[2] + row * f->linesize[2];
      if (wide) {
         const uint16_t *in16 = reinterpret_cast<const uint16_t *>(in);
         uint16_t *a16 = reinterpret_cast<uint16_t *>(a), *b16 = reinterpret_cast<uint16_t *>(b);
         if (chroma) {
            for (int x = 0; x < cw; x++) {
                a16[x] = in16[2 * x] >> 6;
                b16[x] = in16[2 * x + 1] >> 6;
                }
            }
         else {
            for (int x = 0; x < Frame->width; x++)
                a16[x] = in16[x] >> 6;
            }
         }
      else if (chroma) {
         for (int x = 0; x < cw; x++) {
             a[x] = in[2 * x];
             b[x] = in[2 * x + 1];
             }
         }
      else
         memcpy(a, in, Frame->width);
      }
  return f;
}

bool PictureEncoder::PushWaiting(void)
{
  if (!waiting)
     return true;
  FramePtr f = DownloadPicture(waiting.get());
  waiting.reset();
  if (f && !format.sourceColors && f->height > 1440)
     f = Planar(f.get());
  lost = !f;
  return f && Push(std::move(f));
}

bool PictureEncoder::Push(FramePtr Frame)
{
  if (Frame->hw_frames_ctx) {
     // Copying takes time, so leave out the pictures the filter 'fps' would drop anyway after
     // reception errors. It takes the last one of those with the same number.
     const int64_t number = av_rescale(Frame->pts, format.fps.num, SECOND * format.fps.den);
     if (waiting && number != waitingNumber && !PushWaiting())
        return false;
     waiting = std::move(Frame);
     waitingNumber = number;
     return true;
     }
  if (waiting && !PushWaiting()) // the decoder has changed to the processor
     return false;
  pushed = Frame->pts;
  if (!format.sourceColors && HdrConverter::Needed(Frame.get())) {
     FramePtr converted = hdr.Convert(Frame.get());
     if (!converted) {
        error = "out of memory";
        return false;
        }
     converted->pts = Frame->pts;
     Frame = std::move(converted);
     }
  if (!graph || Frame->width != width || Frame->height != height || Frame->format != pixels || av_cmp_q(Frame->sample_aspect_ratio, sar)) {
     if (graph && (av_buffersrc_add_frame(source, NULL) < 0 || !Drain()))
        return false;
     if (!BuildGraph(Frame.get()))
        return false;
     }
  int r = av_buffersrc_add_frame(source, Frame.get());
  if (r < 0) {
     error = "a video filter failed: " + AvError(r);
     return false;
     }
  return Drain();
}

bool PictureEncoder::EndPart(void)
{
  if (!PushWaiting() && !lost) // the filters replace a single picture
     return false;
  if (!graph)
     return true;
  bool ok = av_buffersrc_add_frame(source, NULL) >= 0 && Drain();
  graph.reset();
  return ok;
}

// --- Finding an encoder ----------------------------------------------------

// The parameter sets from the first picture.
static std::string ParameterSets(const AVPacket *Packet, AVCodecID Codec)
{
  std::string result;
  const AVBitStreamFilter *filter = av_bsf_get_by_name("extract_extradata");
  AVBSFContext *bsf = NULL;
  if (!filter || av_bsf_alloc(filter, &bsf) < 0)
     return result;
  bsf->par_in->codec_type = AVMEDIA_TYPE_VIDEO;
  bsf->par_in->codec_id = Codec;
  PacketPtr p(av_packet_clone(Packet));
  if (p && av_bsf_init(bsf) >= 0 && av_bsf_send_packet(bsf, p.get()) >= 0 && av_bsf_receive_packet(bsf, p.get()) >= 0) {
#if LIBAVCODEC_VERSION_MAJOR >= 59
     size_t size = 0;
#else
     int size = 0;
#endif
     if (const uint8_t *data = av_packet_get_side_data(p.get(), AV_PKT_DATA_NEW_EXTRADATA, &size))
        result.assign(reinterpret_cast<const char *>(data), size);
     }
  av_bsf_free(&bsf);
  return result;
}

// Encodes some pictures of the given format, and checks the result. An encoder may be part
// of FFmpeg without the matching hardware, driver or permissions being present.
static bool TestEncoder(OutputFormat &Format, std::string &Reason)
{
  const int count = 12;
  PictureShape shape;
  shape.width = Format.width;
  shape.height = Format.height;
  std::vector<PacketPtr> packets;
  PictureEncoder encoder(shape, Format, [&](AVPacket *Packet, AVRational) { packets.emplace_back(av_packet_clone(Packet)); return packets.back() != nullptr; }, true);
  bool ok = encoder.Open();
  const int64_t duration = av_rescale(SECOND, Format.fps.den, Format.fps.num);
  if (ok)
     encoder.BeginPart(count * duration);
  for (int i = 0; ok && i < count; i++) {
      FramePtr f(av_frame_alloc());
      f->width = Format.width;
      f->height = Format.height;
      f->format = Format.pixels;
      f->sample_aspect_ratio = AVRational{ 1, 1 };
      f->colorspace = Format.colorspace;
      f->color_range = AVCOL_RANGE_MPEG;
      if (av_frame_get_buffer(f.get(), 0) < 0)
         return false;
      const bool wide = Format.pixels == AV_PIX_FMT_YUV420P10;
      for (int p = 0; p < 3; p++) {
          for (int y = 0; y < (p ? (Format.height + 1) / 2 : Format.height); y++) {
              uint8_t *line = f->data[p] + y * f->linesize[p];
              for (int x = 0; x < (p ? (Format.width + 1) / 2 : Format.width); x++) {
                  const int v = p ? 128 : 40 + (((x + 4 * i) ^ y) & 127);
                  if (wide)
                     reinterpret_cast<uint16_t *>(line)[x] = uint16_t(v << 2);
                  else
                     line[x] = uint8_t(v);
                  }
              }
          }
      f->pts = i * duration;
      ok = encoder.Push(std::move(f));
      }
  if (!ok || !encoder.EndPart() || !encoder.Finish()) {
     Reason = encoder.Error();
     return false;
     }
  Reason = "test encoding delivered no usable pictures";
  if (int(packets.size()) < count - 1 || !(packets[0]->flags & AV_PKT_FLAG_KEY))
     return false;
  const AVCodecID id = Format.codec == ExportCodec::h265 ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264;
  if (Format.encoder.hardware) {
     Format.encoder.header = ParameterSets(packets[0].get(), id);
     if (Format.encoder.header.empty()) {
        Reason = "test encoding delivered no parameter sets";
        return false;
        }
     }
  // Is the size right? See ExportEncoder.
  const AVCodec *codec = avcodec_find_decoder(id);
  CodecPtr decoder(codec ? avcodec_alloc_context3(codec) : NULL);
  AVCodecParameters *par = avcodec_parameters_alloc();
  if (decoder && par && avcodec_parameters_from_context(par, encoder.Encoder()) >= 0) {
     if (Format.encoder.hardware)
        av_freep(&par->extradata), par->extradata_size = 0;
     avcodec_parameters_to_context(decoder.get(), par);
     decoder->thread_count = 1;
     }
  avcodec_parameters_free(&par);
  if (!decoder || avcodec_open2(decoder.get(), codec, NULL) < 0)
     return true; // can't be checked
  int pictures = 0;
  FramePtr f(av_frame_alloc());
  for (size_t i = 0; i <= packets.size(); i++) {
      avcodec_send_packet(decoder.get(), i < packets.size() ? packets[i].get() : NULL);
      while (avcodec_receive_frame(decoder.get(), f.get()) >= 0) {
            pictures++;
            if (f->width != Format.width || f->height != Format.height) {
               ExportEncoder &e = Format.encoder;
               const int right = decoder->coded_width - Format.width, bottom = decoder->coded_height - Format.height;
               if (e.hardware && !e.trimRight && !e.trimBottom && right >= 0 && bottom >= 0 && right < 128 && bottom < 128 && right + bottom > 0) {
                  e.trimRight = right;
                  e.trimBottom = bottom;
                  if (TestEncoder(Format, Reason))
                     return true;
                  e.trimRight = e.trimBottom = 0;
                  Reason = ", correcting this failed: " + Reason;
                  }
               else
                  Reason = "";
               Reason = "the driver encodes " + std::to_string(f->width) + "x" + std::to_string(f->height) + " instead of " + std::to_string(Format.width) + "x" + std::to_string(Format.height) + Reason;
               return false;
               }
            }
      }
  return pictures >= count - 1;
}

// Completes the format with an encoder that works with it.
static bool FindEncoder(OutputFormat &Format, bool Hardware, const std::string &Device, std::string &Reason)
{
  Format.encoder = ExportEncoder();
  Format.encoder.hardware = Hardware;
  if (!Hardware) {
     Format.encoder.name = SoftwareEncoder(Format.codec);
     if (avcodec_find_encoder_by_name(Format.encoder.name.c_str()))
        return TestEncoder(Format, Reason);
     Reason = "this FFmpeg has no " + Format.encoder.name;
     return false;
     }
  std::string reasons;
  for (const char *type : { "vaapi", "nvenc", "qsv",
#if defined(__APPLE__)
                            "videotoolbox",
#endif
                          }) {
      ExportEncoder &e = Format.encoder;
      e = ExportEncoder();
      e.hardware = true;
      e.name = std::string(Format.codec == ExportCodec::h265 ? "hevc_" : "h264_") + type;
      std::string reason;
      if (!avcodec_find_encoder_by_name(e.name.c_str()))
         reason = "not included in this FFmpeg";
      else if (!strcmp(type, "vaapi")) {
         for (const std::string &node : RenderNodes(Device, reason)) {
             if (!(e.device = OpenRenderNode(node, reason)))
                continue;
             std::string normal, low;
             if (TestEncoder(Format, normal))
                return true;
             e.lowPower = true; // the only mode of some Intel GPUs
             if (TestEncoder(Format, low))
                return true;
             e.lowPower = false;
             reason = node + ": " + normal + "; in low power mode: " + low;
             }
         }
      else if (TestEncoder(Format, reason))
         return true;
      reasons += (reasons.empty() ? "" : "; ") + e.name + ": " + reason;
      }
  Reason = reasons;
  return false;
}

// Lines is 720, 1080 or 2160.
static OutputFormat TestFormat(ExportCodec Codec, AVPixelFormat Pixels, int Lines)
{
  OutputFormat f;
  f.width = Lines * 16 / 9;
  f.height = f.release = Lines;
  f.fullScreen = false;
  f.fps = AVRational{ 50, 1 }; // the most a broadcast may have in Europe
  f.colorspace = AVCOL_SPC_BT709;
  f.quality = ExportQuality::medium;
  f.maxBitRate = 3000000;
  f.codec = Codec;
  f.sourceColors = true;
  f.pixels = Pixels;
  f.primaries = AVCOL_PRI_BT709;
  f.transfer = AVCOL_TRC_BT709;
  return f;
}

// --- Exporter --------------------------------------------------------------

std::vector<Exporter::Ability> Exporter::Abilities(void)
{
  std::lock_guard<std::mutex> lock(probeMutex);
  if (abilities.empty()) {
     for (bool hardware : { false, true }) {
         for (ExportCodec codec : { ExportCodec::h264, ExportCodec::h265 }) {
             // Hardware depends on the size, and it is fast enough to try the real ones:
             OutputFormat format = TestFormat(codec, AV_PIX_FMT_YUV420P, hardware ? 1080 : 720);
             Ability a = { hardware, codec, "" };
             if (FindEncoder(format, hardware, device, a.problem))
                a.problem = "";
             else if (a.problem.empty())
                a.problem = "test encoding failed";
             std::string result = a.problem.empty() ? "ok, " + format.encoder.name : a.problem;
             if (a.problem.empty() && codec == ExportCodec::h265) {
                OutputFormat deep = TestFormat(codec, AV_PIX_FMT_YUV420P10, hardware ? 2160 : 720);
                std::string reason;
                bool ok = (hardware || SoftwareSupports(codec, deep.pixels)) && FindEncoder(deep, hardware, device, reason);
                result += ok ? ", 8 and 10 bits" : ", only 8 bits, so recordings with 10 bits lose HDR and UHD" + (reason.empty() ? "" : " (" + reason + ")");
                }
             PilotLog(PLOG_INFO, "export: %s in %s: %s", codec == ExportCodec::h265 ? "H.265" : "H.264", hardware ? "hardware" : "software", result.c_str());
             abilities.push_back(a);
             }
         }
     }
  return abilities;
}

void Exporter::Probe(void)
{
  if (directory.empty())
     return;
  Abilities();
  const std::string problem = DvdProblem();
  PilotLog(PLOG_INFO, "export: DVD: %s", problem.empty() ? "ok" : problem.c_str());
}

// Live TV and recordings come first.
static void LowerPriority(void)
{
#if defined(__linux__)
  // Both only affect this thread and those it creates, such as the encoder's.
  setpriority(PRIO_PROCESS, id_t(syscall(SYS_gettid)), 19);
#if defined(SYS_ioprio_set)
  syscall(SYS_ioprio_set, 1, 0, 3 << 13); // this thread, idle class
#endif
#endif
}

void Exporter::Stop(void)
{
  {
    std::lock_guard<std::mutex> lock(mutex);
    stopping = true;
    for (auto &j : jobs)
        j->stop = true;
  }
  changed.notify_all();
  if (worker.joinable())
     worker.join();
}

void Exporter::SetState(Job &Job, State State)
{
  std::lock_guard<std::mutex> lock(mutex);
  Job.state = State;
  Job.progress = 0;
  Job.stateSince = time(NULL);
}

std::string Exporter::Add(const ExportRequest &Request, std::string &Code, std::string &Error)
{
  struct stat st;
  if (directory.empty()) {
     Code = "no_export_directory";
     Error = "start the plugin with --export=<directory>";
     return "";
     }
  if (stat(directory.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || access(directory.c_str(), W_OK | X_OK) != 0) {
     Code = "cant_write";
     Error = "VDR can't write to the directory " + directory;
     return "";
     }
  if (Request.format == ExportFormat::dvd) {
     Error = DvdProblem();
     if (!Error.empty()) {
        Code = "no_dvd";
        return "";
        }
     }
  else for (const Ability &a : Abilities()) {
      if (a.hardware == Request.hardware && a.codec == Request.codec && !a.problem.empty()) {
         Code = "no_encoder";
         Error = a.problem;
         return "";
         }
      }
  std::lock_guard<std::mutex> lock(mutex);
  if (stopping) {
     Code = "shutdown";
     Error = "VDR is shutting down";
     return "";
     }
  for (auto &j : jobs) {
      if (j->request.directory == Request.directory && j->state < done && !j->stop)
         return Json(*j);
      }
  // A new attempt replaces the previous one:
  jobs.remove_if([&](const JobPtr &j) { return j->request.directory == Request.directory && j->state >= done; });
  if (jobs.size() >= MAX_JOBS) {
     auto old = std::find_if(jobs.begin(), jobs.end(), [](const JobPtr &j) { return j->state >= done; });
     if (old == jobs.end()) {
        Code = "too_many_exports";
        Error = "too many recordings are waiting to be exported";
        return "";
        }
     jobs.erase(old);
     }
  JobPtr job = std::make_shared<Job>();
  job->id = ++lastId;
  job->request = Request;
  jobs.push_back(job);
  if (!worker.joinable())
     worker = std::thread(&Exporter::Work, this);
  changed.notify_all();
  return Json(*job);
}

bool Exporter::Remove(int Id)
{
  std::lock_guard<std::mutex> lock(mutex);
  for (auto i = jobs.begin(); i != jobs.end(); ++i) {
      if ((*i)->id == Id) {
         (*i)->stop = true; // the worker still has a pointer to it if it is running
         jobs.erase(i);
         return true;
         }
      }
  return false;
}

bool Exporter::Busy(void) const
{
  std::lock_guard<std::mutex> lock(mutex);
  return std::any_of(jobs.begin(), jobs.end(), [](const JobPtr &j) { return j->state < done; });
}

bool Exporter::Uses(const std::string &Recording) const
{
  std::lock_guard<std::mutex> lock(mutex);
  return std::any_of(jobs.begin(), jobs.end(), [&](const JobPtr &j) { return j->state < done && j->request.directory == Recording; });
}

// The caller must hold the mutex.
std::string Exporter::Json(const Job &Job) const
{
  static const char *States[] = { "waiting", "searching", "converting", "done", "failed" };
  static const char *Methods[] = { "none", "marks", "logo" };
  std::string s = "{\"id\":" + std::to_string(Job.id) + ",\"recording\":" + std::to_string(Job.request.id) + ",\"start\":" + std::to_string((long long)Job.request.start) + ",\"title\":" + JsonString(Job.request.title) + ",\"format\":\"" + (Job.request.format == ExportFormat::dvd ? "dvd" : "mkv") + "\",\"state\":\"" + States[Job.state] + "\"";
  if (Job.state == searching || Job.state == converting) {
     s += ",\"progress\":" + Decimal(Job.progress, 3);
     const double seconds = difftime(time(NULL), Job.stateSince);
     if (Job.state == converting && seconds > 20 && Job.progress > 0.002)
        s += ",\"remaining\":" + std::to_string((long long)(seconds / Job.progress * (1 - Job.progress)));
     }
  const bool whole = Job.request.cut.wholeRecording;
  if (whole && Job.state < converting)
     s += ",\"method\":\"whole\"";
  if (Job.state == converting || Job.state == done)
     s += ",\"method\":\"" + std::string(whole ? "whole" : Methods[int(Job.method)]) + "\",\"commercials\":" + std::to_string(Job.commercials) +
          ",\"duration\":" + std::to_string((long long)(Job.length / SECOND)) + ",\"removed\":" + std::to_string((long long)(Job.removed / SECOND));
  if (Job.state == done)
     s += ",\"file\":" + JsonString(Job.file) + ",\"size\":" + std::to_string((long long)Job.size);
  if (Job.state == failed)
     s += ",\"error\":" + JsonString(Job.code) + ",\"message\":" + JsonString(Job.error);
  return s + "}";
}

std::string Exporter::ListJson(void)
{
  std::string list, encoders, names[2];
  if (!directory.empty()) {
     for (const Ability &a : Abilities()) {
         std::string &e = names[a.hardware];
         if (a.problem.empty())
            e += std::string(e.empty() ? "" : ",") + (a.codec == ExportCodec::h265 ? "\"h265\"" : "\"h264\"");
         }
     encoders = "\"encoders\":{\"software\":[" + names[0] + "],\"hardware\":[" + names[1] + "]},\"formats\":[" + (names[0].empty() && names[1].empty() ? "" : "\"mkv\"");
     if (DvdProblem().empty()) // may be installed at any time
        encoders += encoders.back() == '[' ? "\"dvd\"" : ",\"dvd\"";
     encoders += "],";
     }
  std::lock_guard<std::mutex> lock(mutex);
  for (auto &j : jobs)
      list += (list.empty() ? "" : ",\n") + Json(*j);
  return std::string("{\"available\":") + (directory.empty() ? "false" : "true") + "," + encoders + "\"exports\":[" + list + "]}\n";
}

void Exporter::Work(void)
{
  LowerPriority();
  for (;;) {
      JobPtr job;
      {
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait(lock, [&] {
          for (auto &j : jobs) {
              if (j->state == waiting) {
                 job = j;
                 break;
                 }
              }
          return stopping || job;
          });
        if (stopping)
           return;
      }
      Run(*job);
      }
}

void Exporter::Run(Job &Job)
{
  const std::string &name = Job.request.title;
  PilotLog(PLOG_INFO, "exporting '%s' (%s)", name.c_str(), Job.request.directory.c_str());
  SetState(Job, searching);
  CutList list;
  std::string error;
  auto progress = [&](double p) {
    std::lock_guard<std::mutex> lock(mutex);
    Job.progress = p;
    };
  bool ok = FindCommercials(Job.request.directory, Job.request.framesPerSecond, Job.request.cut, Job.stop, progress, list, error);
  if (ok) {
     RecordingReader reader(Job.request.directory, Job.request.framesPerSecond);
     reader.Load(error);
     for (const TimeSpan &p : list.parts)
         PilotLog(PLOG_INFO, "export: keeping %s to %s", RecordingTime(p.begin).c_str(), RecordingTime(p.end).c_str());
     {
       std::lock_guard<std::mutex> lock(mutex);
       Job.method = list.method;
       Job.commercials = list.commercials;
       Job.length = list.Length();
       Job.removed = std::max<int64_t>(0, reader.Length() - Job.length);
     }
     SetState(Job, converting);
     ok = Job.request.format == ExportFormat::dvd ? ConvertDvd(Job, list, error) : Convert(Job, list, error);
     }
  if (ok) {
     PilotLog(PLOG_INFO, "'%s' has been exported to %s", name.c_str(), Job.file.c_str());
     SetState(Job, done);
     }
  else {
     if (Job.stop)
        PilotLog(PLOG_INFO, "exporting '%s' has been cancelled", name.c_str());
     else
        PilotLog(PLOG_ERROR, "can't export '%s': %s", name.c_str(), error.c_str());
     {
       std::lock_guard<std::mutex> lock(mutex);
       Job.code = Job.stop ? "cancelled" : "export_failed";
       Job.error = error;
     }
     SetState(Job, failed);
     }
}

// One track of the MKV file.
struct OutputTrack {
  Track track;
  int stream = -1;
  std::unique_ptr<AudioTrack> converter;
  StreamDecoder decoder;
  int64_t end = 0;       // of the last packet that has been copied
  int64_t received = 0;  // time in the recording
};

// Bits per second of the picture, measured at some positions of the parts. 0 if unknown.
static int64_t VideoBitRate(RecordingDemuxer &Demuxer, const CutList &List, const std::atomic<bool> &Stop)
{
  const int positions = 12;
  const int64_t duration = 10 * SECOND;
  int64_t bytes = 0, time = 0;
  PacketPtr packet(av_packet_alloc());
  for (int i = 0; i < positions && !Stop; i++) {
      int64_t position = List.Length() * (2 * i + 1) / (2 * positions);
      for (const TimeSpan &p : List.parts) {
          if (position < p.Length()) {
             position += p.begin;
             break;
             }
          position -= p.Length();
          }
      std::string error;
      if (!Demuxer.Open(position, error))
         continue;
      // Only complete groups of pictures, because the independent ones are much larger:
      int64_t begin = AV_NOPTS_VALUE, sum = 0;
      while (Demuxer.Read(packet.get())) {
            if (!Demuxer.IsVideo(packet.get()))
               continue;
            if ((packet->flags & AV_PKT_FLAG_KEY) && packet->dts != AV_NOPTS_VALUE) {
               if (begin == AV_NOPTS_VALUE)
                  begin = packet->dts;
               else if (packet->dts - begin >= duration) {
                  bytes += sum;
                  time += packet->dts - begin;
                  break;
                  }
               }
            sum += packet->size;
            }
      }
  return time > 0 ? av_rescale(bytes * 8, SECOND, time) : 0;
}

// The graphics card that encodes, if it can decode as well.
static std::shared_ptr<AVBufferRef> DecodingDevice(const ExportEncoder &Encoder)
{
  if (Encoder.device || !Encoder.hardware)
     return Encoder.device;
  AVHWDeviceType type = AV_HWDEVICE_TYPE_NONE;
  if (Encoder.name.find("_nvenc") != std::string::npos)
     type = AV_HWDEVICE_TYPE_CUDA;
  else if (Encoder.name.find("_videotoolbox") != std::string::npos)
     type = AV_HWDEVICE_TYPE_VIDEOTOOLBOX;
  AVBufferRef *device = NULL;
  if (type == AV_HWDEVICE_TYPE_NONE || av_hwdevice_ctx_create(&device, type, NULL, NULL, 0) < 0)
     return nullptr;
  return std::shared_ptr<AVBufferRef>(device, [](AVBufferRef *b) { av_buffer_unref(&b); });
}

#define TEST_PICTURES 100

// Some pictures from the given position, reduced to a few rows. Returns the time it took, or
// 0 if the device didn't do it.
static double DecodeSamples(RecordingReader &Reader, int64_t Position, const std::shared_ptr<AVBufferRef> &Device, const std::atomic<bool> &Stop, std::map<int64_t, std::vector<uint16_t>> &Samples)
{
  RecordingDemuxer demuxer(Reader, Stop);
  std::string error;
  if (!demuxer.Open(Position, error))
     return 0;
  StreamDecoder decoder(Device);
  PacketPtr packet(av_packet_alloc());
  int count = 0;
  bool ok = true;
  const auto begin = std::chrono::steady_clock::now();
  auto picture = [&](FramePtr Frame) {
    count++;
    if (Device)
       Frame = DownloadPicture(Frame.get());
    const AVPixFmtDescriptor *d = Frame ? av_pix_fmt_desc_get(AVPixelFormat(Frame->format)) : NULL;
    if (!d)
       return ok = false;
    std::vector<uint16_t> &s = Samples[Frame->pts];
    for (int c = 0; c < 3; c++) {
        const int w = c ? (Frame->width + 1) / 2 : Frame->width, h = c ? (Frame->height + 1) / 2 : Frame->height;
        for (int i = 0; i < 4; i++) {
            s.resize(s.size() + w);
            av_read_image_line2(s.data() + s.size() - w, const_cast<const uint8_t **>(Frame->data), Frame->linesize, d, 0, h * (2 * i + 1) / 8, c, w, 0, 2);
            }
        }
    return count < TEST_PICTURES;
    };
  while (ok && count < TEST_PICTURES && demuxer.Read(packet.get())) {
        if (demuxer.IsVideo(packet.get()))
           decoder.Decode(demuxer.Stream(packet.get()), packet.get(), picture, 4);
        }
  return ok && count ? std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count() * TEST_PICTURES / count : 0;
}

// Drivers may have bugs, so compare the results of the graphics card and the processor.
// They have to be the same. Returns the device only if it's worth it.
static std::shared_ptr<AVBufferRef> SelectDecoder(RecordingReader &Reader, int64_t Position, const ExportEncoder &Encoder, AVCodecID Codec, const std::atomic<bool> &Stop)
{
  if (Codec != AV_CODEC_ID_HEVC && Codec != AV_CODEC_ID_H264)
     return nullptr; // SD is no effort
  std::shared_ptr<AVBufferRef> device = DecodingDevice(Encoder);
  if (!device)
     return nullptr;
  std::map<int64_t, std::vector<uint16_t>> expected, samples;
  const double software = DecodeSamples(Reader, Position, nullptr, Stop, expected);
  const double hardware = DecodeSamples(Reader, Position, device, Stop, samples);
  int wrong = 0;
  for (auto &s : samples) {
      auto e = expected.find(s.first);
      wrong += e == expected.end() || e->second != s.second;
      }
  const bool complete = hardware > 0 && samples.size() * 10 >= expected.size() * 9 && !samples.empty();
  const bool use = complete && wrong * 50 <= int(samples.size()) && (hardware < software || software == 0);
  if (!Stop)
     PilotLog(PLOG_INFO, "export: decoding on the %s. Pictures per second: processor %d, graphics card %s", use ? "graphics card" : "processor", software > 0 ? int(TEST_PICTURES / software) : 0,
              !complete ? "impossible" : (std::to_string(int(TEST_PICTURES / hardware)) + (wrong ? ", " + std::to_string(wrong) + " of " + std::to_string(samples.size()) + " are wrong" : "")).c_str());
  return use ? device : nullptr;
}

// Converts all parts of the recording. Writer is only needed if there are sound tracks. Device
// may be NULL.
static bool ConvertParts(const CutList &List, RecordingDemuxer &Demuxer, PictureEncoder &Pictures, const std::vector<std::unique_ptr<OutputTrack>> &Tracks, FileWriter *Writer,
                         std::shared_ptr<AVBufferRef> Device, const std::atomic<bool> &Stop, const std::function<void(double Progress)> &Progress, std::string &Error)
{
  auto failed = [&](const std::string &Reason) {
    Error = !Reason.empty() ? Reason : Writer ? Writer->Error() : "the video encoder failed";
    return false;
    };
  const time_t started = time(NULL);
  int logged = 0;     // tenths of the progress
  int64_t before = 0; // length of the parts that have been converted
  PacketPtr packet(av_packet_alloc());
  for (const TimeSpan &part : List.parts) {
      const int64_t base = Pictures.Position();
      if (!Demuxer.Open(std::max<int64_t>(0, part.begin - SECOND / 2), Error))
         return false;
      StreamDecoder decoder(Device);
      Pictures.BeginPart(part.Length());
      int64_t shown = part.begin;
      bool ended = false, ok = true;
      int silent = 0;               // packets since the last picture
      int64_t resume = -1;          // everything up to this time has been done already
      std::vector<PacketPtr> kept;  // the last two groups of pictures, only with a graphics card
      size_t group = 0;             // where the last one begins
      auto picture = [&](FramePtr Frame) {
        silent = 0;
        if (Frame->pts == AV_NOPTS_VALUE || Frame->pts < part.begin - 100)
           return true;
        if (Frame->pts >= part.end - 100) {
           ended = true;
           return true;
           }
        shown = Frame->pts;
        Frame->pts = std::max<int64_t>(0, Frame->pts - part.begin);
        if (Frame->pts <= resume)
           return true;
        ok = Pictures.Push(std::move(Frame));
        return ok;
        };
      // Other programs may use the graphics card as well, so it may fail at any time. The
      // processor takes over then, beginning with the packets that have been kept.
      auto decode = [&](const AVStream *Stream, const AVPacket *Packet) {
        if (Device && Packet) {
           if ((Packet->flags & AV_PKT_FLAG_KEY) && !kept.empty()) {
              if (shown >= kept[group]->pts)
                 kept.erase(kept.begin(), kept.begin() + group);
              group = kept.size();
              }
           kept.emplace_back(av_packet_clone(Packet));
           silent++;
           }
        bool result = decoder.Decode(Stream, Packet, picture, 4);
        if (Device && (Pictures.Lost() || silent > 60)) {
           PilotLog(PLOG_ERROR, "export: the graphics card has stopped decoding at %s, the processor continues", RecordingTime(shown).c_str());
           Device.reset();
           decoder = StreamDecoder();
           resume = Pictures.Recover();
           ok = result = true;
           for (size_t i = 0; result && i < kept.size(); i++)
               result = !kept[i] || decoder.Decode(Stream, kept[i].get(), picture, 4);
           kept.clear();
           if (result && !Packet)
              result = decoder.Decode(NULL, NULL, picture);
           }
        return result;
        };
      const AVStream *videoStream = NULL;
      for (auto &t : Tracks) {
          t->received = part.begin;
          t->decoder = StreamDecoder();
          }
      int64_t position = part.begin;
      auto soundComplete = [&] {
        for (auto &t : Tracks) {
            if (t->received < part.end && position < part.end + SOUND_DELAY)
               return false;
            }
        return true;
        };
      while (!(ended && soundComplete()) && Demuxer.Read(packet.get())) {
            const AVStream *stream = Demuxer.Stream(packet.get());
            if (Demuxer.IsVideo(packet.get())) {
               if (packet->dts != AV_NOPTS_VALUE)
                  position = packet->dts;
               videoStream = stream;
               if (!ended && !decode(stream, packet.get()))
                  break;
               const double progress = std::min(1.0, double(before + shown - part.begin) / std::max<int64_t>(1, List.Length()));
               if (int(progress * 10) > logged) {
                  logged = int(progress * 10);
                  const double seconds = std::max(1.0, difftime(time(NULL), started));
                  PilotLog(PLOG_INFO, "export: %d %% after %s, %s times real time", logged * 10, RecordingTime(int64_t(seconds) * SECOND).c_str(), Decimal(progress * List.Length() / SECOND / seconds, 2).c_str());
                  }
               Progress(progress);
               continue;
               }
            for (auto &t : Tracks) {
                if (t->track.pid != stream->id || stream->codecpar->codec_id != t->track.codec)
                   continue;
                t->received = packet->pts;
                if (t->track.copy) {
                   const int64_t duration = packet->duration > 0 ? packet->duration : 1536 * SECOND / 48000;
                   int64_t time = packet->pts - part.begin;
                   if (time < -duration / 2 || packet->pts >= part.end - duration / 2 || time + base < t->end - duration / 2)
                      break;
                   time = std::max(time + base, t->end);
                   t->end = time + duration;
                   packet->pts = packet->dts = time;
                   packet->duration = duration;
                   ok = Writer->Write(t->stream, packet.get(), FileWriter::TIMEBASE);
                   }
                else
                   ok = t->decoder.Decode(stream, packet.get(), [&](FramePtr Frame) {
                     if (Frame->pts == AV_NOPTS_VALUE || Frame->pts < part.begin || Frame->pts >= part.end)
                        return true;
                     Frame->pts += base - part.begin;
                     return t->converter->Push(Frame.get());
                     });
                break;
                }
            if (!ok)
               break;
            }
      if (Stop)
         return false;
      if (ok && !ended)
         decode(videoStream, NULL);
      if (!ok || !Pictures.EndPart())
         return failed(Pictures.Error());
      for (auto &t : Tracks) {
          if (t->converter && !t->converter->FillUntil(Pictures.Position()))
             return failed("can't convert the sound");
          }
      before += part.Length();
      }
  if (Pictures.Position() == 0)
     return failed("no picture could be decoded");
  if (!Pictures.Finish())
     return failed(Pictures.Error());
  return true;
}

// Prepares the sound tracks. The demuxer must know the streams.
static bool AddSound(const std::vector<Track> &Sound, const RecordingDemuxer &Demuxer, bool Hd, FileWriter &Writer, std::vector<std::unique_ptr<OutputTrack>> &Tracks)
{
  for (const Track &t : Sound) {
      Tracks.emplace_back(new OutputTrack);
      OutputTrack *o = Tracks.back().get();
      const bool first = Tracks.size() == 1;
      o->track = t;
      if (t.copy) {
         for (unsigned i = 0; i < Demuxer.Input()->nb_streams; i++) {
             const AVStream *s = Demuxer.Input()->streams[i];
             if (s->id == t.pid)
                o->stream = Writer.AddStream(NULL, s->codecpar, t.language, first);
             }
         continue;
         }
      const int channels = t.channels > 2 ? 6 : 2;
      FileWriter *writer = &Writer;
      o->converter.reset(new AudioTrack([writer, o](AVPacket *Packet, const AVCodecContext *Encoder) { writer->Write(o->stream, Packet, Encoder->time_base); }));
      if (!o->converter->Open("ac3", channels > 2 ? Hd ? 448 : 384 : 192, 0, channels, 20))
         return false;
      o->stream = Writer.AddStream(o->converter->Encoder(), NULL, t.language, first);
      }
  return true;
}

static void LogSource(const AVFormatContext *Input, const CutList &List, double FramesPerSecond, int64_t BitRate)
{
  for (unsigned i = 0; i < Input->nb_streams; i++) {
      const AVCodecParameters *p = Input->streams[i]->codecpar;
      if (p->codec_type == AVMEDIA_TYPE_VIDEO)
         PilotLog(PLOG_INFO, "export: video %s %dx%d, %lld kbit/s, pixel aspect %d:%d, %s pictures per second, black bars left %s %%, top %s %%, right %s %%, bottom %s %%", avcodec_get_name(p->codec_id),
                  List.shape.width, List.shape.height, (long long)(BitRate / 1000), List.shape.sar.num, List.shape.sar.den, Decimal(FramesPerSecond, 2).c_str(),
                  Decimal(100 * List.shape.left, 1).c_str(), Decimal(100 * List.shape.top, 1).c_str(), Decimal(100 * List.shape.right, 1).c_str(), Decimal(100 * List.shape.bottom, 1).c_str());
      }
}

static void LogSound(const std::vector<std::unique_ptr<OutputTrack>> &Tracks)
{
  for (auto &t : Tracks)
      PilotLog(PLOG_INFO, "export: audio PID %d, %s, %s, %d channels, %lld kbit/s -> %s", t->track.pid, t->track.language.c_str(), avcodec_get_name(t->track.codec), t->track.channels,
               (long long)(t->track.bitRate / 1000),
               t->converter ? ("ac3, " + std::to_string(t->converter->Encoder()->bit_rate / 1000) + " kbit/s").c_str() : "copied");
}

// The complete path of a file that doesn't exist yet.
static std::string FreeName(const std::string &Directory, ExportName &Name, const std::string &Extension)
{
  auto exists = [](const std::string &File) { return access(File.c_str(), F_OK) == 0; };
  std::string file = Directory + "/" + Name.Get() + Extension;
  if (exists(file)) {
     Name.withDate = true;
     file = Directory + "/" + Name.Get() + Extension;
     for (int i = 2; exists(file); i++)
         file = Directory + "/" + Name.Get() + "." + std::to_string(i) + Extension;
     }
  return file;
}

bool Exporter::Convert(Job &Job, const CutList &List, std::string &Error)
{
  RecordingReader reader(Job.request.directory, Job.request.framesPerSecond);
  if (!reader.Load(Error))
     return false;
  RecordingDemuxer demuxer(reader, Job.stop);
  const int64_t sourceBitRate = VideoBitRate(demuxer, List, Job.stop);

  // Look at the tracks in the middle of the longest part, where all of them are present:
  const TimeSpan &longest = *std::max_element(List.parts.begin(), List.parts.end(), [](const TimeSpan &a, const TimeSpan &b) { return a.Length() < b.Length(); });
  if (!demuxer.Open(longest.begin + longest.Length() / 2, Error))
     return false;
  if (!demuxer.Probe()) {
     Error = "can't read the recording";
     return false;
     }
  const std::vector<Track> sound = SelectTracks(demuxer.Input(), false);

  PictureShape shape = List.shape;
  const AVCodecParameters *video = NULL;
  for (unsigned i = 0; i < demuxer.Input()->nb_streams && !video; i++) {
      if (demuxer.Input()->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO)
         video = demuxer.Input()->streams[i]->codecpar;
      }
  const bool hardware = Job.request.hardware;
  OutputFormat format = SelectFormat(shape, Job.request.framesPerSecond, video, Job.request.codec, [&](AVPixelFormat Pixels) {
    if (!hardware)
       return SoftwareSupports(Job.request.codec, Pixels);
    OutputFormat f = TestFormat(Job.request.codec, Pixels, shape.height > 1440 ? 2160 : 1080);
    std::string reason;
    if (FindEncoder(f, true, device, reason))
       return true;
    PilotLog(PLOG_INFO, "export: no encoder for %s: %s", av_get_pix_fmt_name(Pixels), reason.c_str());
    return false;
    });
  format.quality = Job.request.quality;
  // Hardware always needs a bit rate, so assume a usual one if it is unknown:
  const int64_t usual = !hardware ? 0 : shape.height > 1440 ? 20000000 : shape.height >= 720 ? 9000000 : 4000000;
  format.maxBitRate = MaxBitRate(format.quality, sourceBitRate > 0 ? sourceBitRate : usual, video ? video->codec_id : AV_CODEC_ID_NONE, shape.height > 1440 && format.release <= 1080, format.codec);
  if (hardware) {
     if (!FindEncoder(format, true, device, Error)) {
        Error = std::to_string(format.width) + "x" + std::to_string(format.height) + " " + av_get_pix_fmt_name(format.pixels) + ": " + Error;
        return false;
        }
     if (format.encoder.trimRight || format.encoder.trimBottom)
        PilotLog(PLOG_INFO, "export: the driver adds %d columns and %d rows to the picture, which are hidden", format.encoder.trimRight, format.encoder.trimBottom);
     }
  else
     format.encoder.name = SoftwareEncoder(format.codec);
  ExportName name;
  name.title = Job.request.title;
  name.start = Job.request.start;
  name.dual = sound.size() > 1;
  name.fullScreen = format.fullScreen;
  name.height = format.release;
  name.hdr = format.Hdr();
  name.codec = format.codec;
  const std::string file = FreeName(directory, name, ".mkv");
  const std::string partial = file + ".part";
  FileWriter writer(partial);
  auto failed = [&](const std::string &Reason) {
    if (Error.empty())
       Error = Reason;
    return false;
    };
  Error = "";
  if (!writer.Open())
     return failed(writer.Error());
  PictureEncoder pictures(shape, format, [&](AVPacket *Packet, AVRational TimeBase) { return writer.Write(0, Packet, TimeBase); });
  if (!pictures.Open())
     return failed(pictures.Error());
  writer.AddStream(pictures.Encoder(), NULL, "", true);
  std::vector<std::unique_ptr<OutputTrack>> tracks;
  if (!AddSound(sound, demuxer, format.release >= 720, writer, tracks))
     return failed("this FFmpeg can't encode Dolby Digital");
  if (!writer.Start(Job.request.title))
     return failed(writer.Error());
  LogSource(demuxer.Input(), List, Job.request.framesPerSecond, sourceBitRate);
  const bool h265 = format.codec == ExportCodec::h265;
  std::string settings;
  if (hardware)
     settings = std::to_string(pictures.Encoder()->bit_rate / 1000) + " kbit/s";
  else
     settings = std::string("preset ") + (h265 ? "medium" : "slow") + ", CRF " + (h265 ? Settings(format.quality).crf265 : Settings(format.quality).crf);
  PilotLog(PLOG_INFO, "export: -> %s %dx%d %s%s, %d/%d pictures per second, quality %s: %s, at most %lld kbit/s", format.encoder.name.c_str(), format.width, format.height,
           av_get_pix_fmt_name(format.pixels), format.Hdr() ? " HDR" : "", format.fps.num, format.fps.den, Settings(format.quality).name, settings.c_str(), (long long)(pictures.Encoder()->rc_max_rate / 1000));
  LogSound(tracks);
  std::shared_ptr<AVBufferRef> decodingDevice;
  if (hardware)
     decodingDevice = SelectDecoder(reader, longest.begin + longest.Length() / 2, format.encoder, video ? video->codec_id : AV_CODEC_ID_NONE, Job.stop);
  PilotLog(PLOG_INFO, "export: writing to %s", partial.c_str());

  const time_t started = time(NULL);
  auto progress = [&](double Progress) {
    std::lock_guard<std::mutex> lock(mutex);
    Job.progress = Progress;
    };
  if (!ConvertParts(List, demuxer, pictures, tracks, &writer, decodingDevice, Job.stop, progress, Error))
     return false;
  int64_t size = 0;
  if (!writer.Finish(size))
     return failed(writer.Error());
  if (rename(partial.c_str(), file.c_str()) != 0) {
     Error = "can't write " + file + ": " + strerror(errno);
     unlink(partial.c_str());
     return false;
     }
  PilotLog(PLOG_INFO, "export: %s, %s MB, %s kbit/s, finished after %s", RecordingTime(pictures.Position()).c_str(), Decimal(size / 1e6, 1).c_str(),
           Decimal(size * 8.0 / 1000 * SECOND / pictures.Position(), 0).c_str(), RecordingTime(int64_t(difftime(time(NULL), started)) * SECOND).c_str());
  std::lock_guard<std::mutex> lock(mutex);
  Job.file = file;
  Job.size = size;
  return true;
}

// --- DVD -------------------------------------------------------------------

// Broadcasts with 50 pictures per second often show films with each picture twice. Then half of
// the pictures are enough, otherwise two of them become the fields of one.
static bool DoubledPictures(RecordingReader &Reader, const CutList &List, const std::atomic<bool> &Stop)
{
  const int positions = 8;
  int doubled = 0, smooth = 0;
  for (int i = 0; i < positions && !Stop; i++) {
      int64_t position = List.Length() * (2 * i + 1) / (2 * positions);
      for (const TimeSpan &p : List.parts) {
          if (position < p.Length()) {
             position += p.begin;
             break;
             }
          position -= p.Length();
          }
      std::map<int64_t, std::vector<uint16_t>> samples;
      DecodeSamples(Reader, position, nullptr, Stop, samples);
      double change[2] = { 0, 0 };
      int n = 0;
      const std::vector<uint16_t> *last = NULL;
      for (auto &s : samples) {
          if (last && last->size() == s.second.size()) {
             int64_t sum = 0;
             for (size_t k = 0; k < last->size(); k++)
                 sum += abs(int((*last)[k]) - int(s.second[k]));
             change[n & 1] += double(sum) / last->size();
             }
          last = &s.second;
          n++;
          }
      const double most = std::max(change[0], change[1]), least = std::min(change[0], change[1]);
      if (n < 20 || most / n < 0.05)
         continue; // nothing moves
      (least < most * 0.4 ? doubled : smooth)++;
      }
  PilotLog(PLOG_INFO, "export: pictures are doubled at %d positions and not at %d", doubled, smooth);
  return doubled > 3 * smooth;
}

bool Exporter::ConvertDvd(Job &Job, const CutList &List, std::string &Error)
{
  const time_t started = time(NULL);
  RecordingReader reader(Job.request.directory, Job.request.framesPerSecond);
  if (!reader.Load(Error))
     return false;
  RecordingDemuxer demuxer(reader, Job.stop);
  const TimeSpan &longest = *std::max_element(List.parts.begin(), List.parts.end(), [](const TimeSpan &a, const TimeSpan &b) { return a.Length() < b.Length(); });
  auto probe = [&] {
    if (!demuxer.Open(longest.begin + longest.Length() / 2, Error))
       return false;
    if (demuxer.Probe())
       return true;
    Error = "can't read the recording";
    return false;
    };
  const int64_t sourceBitRate = VideoBitRate(demuxer, List, Job.stop);
  if (!probe())
     return false;
  const std::vector<Track> sound = SelectTracks(demuxer.Input(), true);
  LogSource(demuxer.Input(), List, Job.request.framesPerSecond, sourceBitRate);
  const PictureShape &shape = List.shape;
  const bool hd = shape.height >= 720;
  int64_t audioRate = 0;
  for (const Track &t : sound)
      audioRate += t.copy ? t.bitRate : t.channels > 2 ? hd ? 448000 : 384000 : 192000;
  DvdPlan plan;
  if (!PlanDvd(List.Length(), audioRate, 1, plan, Error))
     return false;

  OutputFormat format;
  format.dvd = true;
  format.encoder.name = "mpeg2video";
  format.width = plan.width;
  format.height = format.release = 576;
  // The shape that leaves the smaller black borders:
  format.wide = shape.width * (1 - shape.left - shape.right) * PixelAspect(shape.width, shape.height, shape.sar) / (shape.height * (1 - shape.top - shape.bottom)) > 1.54;
  format.fullScreen = !format.wide;
  format.fps = AVRational{ 25, 1 };
  format.sourceFps = FrameRate(Job.request.framesPerSecond);
  format.colorspace = AVCOL_SPC_BT470BG;
  format.primaries = AVCOL_PRI_BT470BG;
  format.transfer = AVCOL_TRC_GAMMA28;
  format.quality = ExportQuality::medium;
  format.codec = ExportCodec::h264; // unused
  format.sourceColors = false;
  format.pixels = AV_PIX_FMT_YUV420P;
  format.bitRate = plan.bitRate;
  format.maxBitRate = plan.maxBitRate;
  if (HighFrameRate(format.sourceFps)) {
     if (avfilter_get_by_name("interlace") && !DoubledPictures(reader, List, Job.stop))
        format.fields = OutputFormat::combined;
     }
  else if (av_cmp_q(format.sourceFps, format.fps) == 0 && shape.height != 720 && shape.height <= 1440)
     format.fields = OutputFormat::interlaced;
  std::vector<int64_t> lengths;
  for (const TimeSpan &p : List.parts)
      lengths.push_back(av_rescale(p.Length(), 25, SECOND) * SECOND / 25);
  DvdTitle title;
  title.chapters = DvdChapters(lengths);
  for (int64_t c : title.chapters)
      format.chapters.insert(c * 25 / SECOND);
  title.wide = format.wide;
  for (const Track &t : sound)
      title.languages.push_back(t.language);
  title.label = CleanName(Job.request.title).substr(0, 32);
  for (char &c : title.label)
      c = c == '.' ? '_' : toupper(c);
  if (title.label.empty())
     title.label = "DVD";

  ExportName name;
  name.title = Job.request.title;
  name.start = Job.request.start;
  name.dual = sound.size() > 1;
  name.fullScreen = format.fullScreen;
  name.dvd = true;
  const std::string file = FreeName(directory, name, ".iso");
  // Two of the stream, the DVD's files and the image exist at the same time:
  const double needed = 2.1 * (plan.bitRate + audioRate + 100000) / 8 * List.Length() / SECOND;
  struct statvfs fs;
  if (statvfs(directory.c_str(), &fs) == 0 && double(fs.f_bavail) * fs.f_frsize < needed) {
     Error = "not enough free space in " + directory + ", " + Decimal(needed / 1e9, 1) + " GB are needed";
     return false;
     }
  struct Temporary {
    const std::string directory;
    explicit Temporary(const std::string &Directory) :directory(Directory) { RemoveDirectory(directory); } // left over after a crash
    ~Temporary() { RemoveDirectory(directory); }
    } temporary(file + ".part");
  if (mkdir(temporary.directory.c_str(), 0777) != 0) {
     Error = "can't create " + temporary.directory + ": " + strerror(errno);
     return false;
     }
  static const char *Fields[] = { "progressive", "interlaced", "two pictures as fields" };
  PilotLog(PLOG_INFO, "export: -> DVD, mpeg2video %dx%d, %s, %s, %lld kbit/s, at most %lld kbit/s, %d chapters", format.width, format.height, format.wide ? "16:9" : "4:3", Fields[format.fields],
           (long long)(plan.bitRate / 1000), (long long)(plan.maxBitRate / 1000), int(title.chapters.size()));

  double begin = 0, share = 0.47;
  auto progress = [&](double Progress) {
    std::lock_guard<std::mutex> lock(mutex);
    Job.progress = begin + Progress * share;
    };
  format.statistics = std::make_shared<std::string>();
  {
    PictureEncoder pictures(shape, format, [](AVPacket *, AVRational) { return true; });
    if (!pictures.Open()) {
       Error = pictures.Error();
       return false;
       }
    if (!ConvertParts(List, demuxer, pictures, {}, NULL, nullptr, Job.stop, progress, Error))
       return false;
    format.pictures = pictures.Pictures();
  }
  PilotLog(PLOG_INFO, "export: first pass finished after %s", RecordingTime(int64_t(difftime(time(NULL), started)) * SECOND).c_str());
  format.pass = 2;
  title.video = temporary.directory + "/film.vob";
  begin = share;
  double scale = 1;
  for (int attempt = 1; ; attempt++) {
      FileWriter writer(title.video);
      std::vector<std::unique_ptr<OutputTrack>> tracks;
      if (!probe())
         return false;
      if (!writer.Open(true)) {
         Error = writer.Error();
         return false;
         }
      PictureEncoder pictures(shape, format, [&](AVPacket *Packet, AVRational TimeBase) { return writer.Write(0, Packet, TimeBase); });
      if (!pictures.Open()) {
         Error = pictures.Error();
         return false;
         }
      writer.AddStream(pictures.Encoder(), NULL, "", true);
      if (!AddSound(sound, demuxer, hd, writer, tracks)) {
         Error = "this FFmpeg can't encode Dolby Digital";
         return false;
         }
      if (attempt == 1)
         LogSound(tracks);
      if (!writer.Start(Job.request.title)) {
         Error = writer.Error();
         return false;
         }
      if (!ConvertParts(List, demuxer, pictures, tracks, &writer, nullptr, Job.stop, progress, Error))
         return false;
      int64_t size = 0;
      if (!writer.Finish(size)) {
         Error = writer.Error();
         return false;
         }
      const int64_t most = DVD_CAPACITY - 20000000; // the navigation files are small
      if (size <= most)
         break;
      if (attempt == 3) {
         Error = "the result is too large for a DVD";
         return false;
         }
      PilotLog(PLOG_INFO, "export: %s MB are too large for a DVD, trying again", Decimal(size / 1e6, 1).c_str());
      scale *= 0.97 * most / size;
      if (!PlanDvd(List.Length(), audioRate, scale, plan, Error))
         return false;
      format.bitRate = plan.bitRate; // the size of the picture has to remain the same
      format.maxBitRate = plan.maxBitRate;
      }
  begin += share;
  share = 1 - begin;
  const std::string image = temporary.directory + "/dvd.iso";
  if (!AuthorDvd(title, temporary.directory, image, Job.stop, progress, Error))
     return false;
  struct stat st;
  if (stat(image.c_str(), &st) != 0 || st.st_size > DVD_CAPACITY) {
     Error = "the image is too large for a DVD";
     return false;
     }
  if (rename(image.c_str(), file.c_str()) != 0) {
     Error = "can't write " + file + ": " + strerror(errno);
     return false;
     }
  PilotLog(PLOG_INFO, "export: %s, %s MB, finished after %s", RecordingTime(List.Length()).c_str(), Decimal(st.st_size / 1e6, 1).c_str(), RecordingTime(int64_t(difftime(time(NULL), started)) * SECOND).c_str());
  std::lock_guard<std::mutex> lock(mutex);
  Job.file = file;
  Job.size = st.st_size;
  return true;
}
