/*
 * export.c: Converting recordings without commercials to MKV files
 *
 * See the README file for copyright information and how to reach the author.
 *
 * The format: x264 or x265 at 25 pictures per second, square pixels, Dolby Digital sound. The quality
 * is constant, but the bit rate is limited to a part of what the broadcast has.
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
#include <unistd.h>
#include <algorithm>
#include <regex>
#include <vector>
#if defined(__linux__)
#include <sys/resource.h>
#include <sys/syscall.h>
#endif
#include "audio.h"
#include "demux.h"
#include "hdr.h"
#include "hls.h"
#include "pilotconfig.h"
#include "session.h"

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

// "S02E05", if the programme guide tells the season as well. Rest gets the text without it.
static std::string Episode(const std::string &Text, std::string *Rest = NULL)
{
  static const std::regex Patterns[] = {
    std::regex("\\bS([0-9]{1,2})[ /]?[EF]([0-9]{1,3})\\b", std::regex::icase),
    std::regex("\\b([0-9]{1,2})\\. ?Staffel[^0-9.]{1,3}(?:Folge|Episode|Teil) ?([0-9]{1,3})\\b", std::regex::icase),
    std::regex("\\bStaffel ?([0-9]{1,2})[^0-9.]{1,3}(?:Folge|Episode|Teil) ?([0-9]{1,3})\\b", std::regex::icase),
    std::regex("\\b([0-9]{1,2})\\. ?Staffel[^0-9.]{1,3}([0-9]{1,3})\\. ?(?:Folge|Episode|Teil)\\b", std::regex::icase),
    };
  for (const std::regex &p : Patterns) {
      std::smatch m;
      if (std::regex_search(Text, m, p)) {
         char s[32];
         snprintf(s, sizeof(s), "S%02dE%02d", atoi(m[1].str().c_str()), atoi(m[2].str().c_str()));
         if (Rest)
            *Rest = m.prefix().str() + " " + m.suffix().str();
         return s;
         }
      }
  return "";
}

std::string ExportName::Get(void) const
{
  std::string name = CleanName(title);
  if (name.empty())
     name = "Aufnahme";
  const std::string beginning = description.substr(0, 400);
  std::string rest = shortText;
  std::string episode = Episode(shortText, &rest);
  if (episode.empty())
     episode = Episode(beginning);
  if (!episode.empty())
     name += "." + episode;
  // Some stations put a description or the genre there instead of an episode's title:
  std::string text = CleanName(rest);
  if (!text.empty() && text.size() <= 60 && text != name)
     name += "." + text;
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
  bool copy = false;         // it is Dolby Digital already
};

static std::string Language(const AVStream *Stream)
{
  AVDictionaryEntry *e = av_dict_get(Stream->metadata, "language", NULL, 0);
  std::string s = e ? std::string(e->value).substr(0, 3) : "";
  return s == "ger" || s == "deu" || s.empty() ? "deu" : s;
}

// The best track of each language, German first. Not those for people with impaired
// vision or hearing.
static std::vector<Track> SelectTracks(const AVFormatContext *Input)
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
          t.copy = par->codec_id == AV_CODEC_ID_AC3;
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

// --- MkvWriter -------------------------------------------------------------

class MkvWriter {
private:
  AVFormatContext *muxer = NULL;
  std::string file;
  bool started = false, complete = false;
  int error = 0;
public:
  explicit MkvWriter(const std::string &File) :file(File) {}
  ~MkvWriter()
  {
    if (muxer) {
       if (muxer->pb)
          avio_closep(&muxer->pb);
       avformat_free_context(muxer);
       if (!complete)
          unlink(file.c_str());
       }
  }
  bool Open(void)
  {
    error = avformat_alloc_output_context2(&muxer, NULL, "matroska", NULL);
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
          s->sample_aspect_ratio = AVRational{ 1, 1 };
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
  std::string Error(void) const { return AvError(error); }
  static constexpr AVRational TIMEBASE = { 1, 90000 };
  };

constexpr AVRational MkvWriter::TIMEBASE;

// --- Picture ---------------------------------------------------------------

struct OutputFormat {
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
  bool Hdr(void) const { return transfer == AVCOL_TRC_ARIB_STD_B67 || transfer == AVCOL_TRC_SMPTE2084; }
};

static const char *EncoderName(ExportCodec Codec) { return Codec == ExportCodec::h265 ? "libx265" : "libx264"; }

static bool EncoderSupports(ExportCodec Codec, AVPixelFormat Pixels)
{
  const AVCodec *codec = avcodec_find_encoder_by_name(EncoderName(Codec));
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

static OutputFormat SelectFormat(PictureShape &Shape, double FramesPerSecond, const AVCodecParameters *Video, ExportCodec Codec)
{
  OutputFormat f;
  f.codec = Codec;
  f.pixels = AV_PIX_FMT_YUV420P;
  f.primaries = AVCOL_PRI_UNSPECIFIED;
  f.transfer = AVCOL_TRC_UNSPECIFIED;
  f.sourceColors = false;
  if (Codec == ExportCodec::h265 && Video) {
     const AVPixelFormat pixels = Video->format == AV_PIX_FMT_YUV420P10 || Video->format == AV_PIX_FMT_YUV420P12 ? AV_PIX_FMT_YUV420P10 : AV_PIX_FMT_YUV420P;
     if (EncoderSupports(Codec, pixels)) {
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
  const double fps = FramesPerSecond > 0 ? FramesPerSecond : 25;
  f.fps = fabs(fps - 24) < 0.1 ? AVRational{ 24000, 1001 } : fabs(fps - 30) < 0.5 || fabs(fps - 60) < 1 ? AVRational{ 30000, 1001 } : AVRational{ 25, 1 };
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
  Output output;
  CodecPtr encoder;
  GraphPtr graph;
  AVFilterContext *source = NULL, *sink = NULL;
  int width = 0, height = 0, pixels = -1;
  AVRational sar = { 0, 1 };
  int64_t next = 0;          // number of the next picture
  int64_t partStart = 0;     // number of the part's first picture
  int64_t partPictures = 0;
  HdrConverter hdr;
  std::string error;
  std::string description;   // of the filters
  bool described = false;    // the encoder's settings are in the log
  int Start(void);
  void SetX264(AVCodecContext *Context) const;
  void SetX265(AVCodecContext *Context) const;
  int StartGraph(void);
  bool BuildGraph(const AVFrame *Frame);
  bool Drain(void);
  bool Encode(const AVFrame *Frame);
public:
  PictureEncoder(const PictureShape &Shape, const OutputFormat &Format, Output Output) :shape(Shape), format(Format), output(Output) {}
  bool Open(void);
  const AVCodecContext *Encoder(void) const { return encoder.get(); }
  // The pictures' time stamps have to begin with 0 in each part.
  void BeginPart(int64_t Length);
  bool Push(FramePtr Frame);
  bool EndPart(void);
  bool Finish(void) { return Encode(NULL); }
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
  const AVCodec *codec = avcodec_find_encoder_by_name(EncoderName(format.codec));
  encoder.reset(codec ? avcodec_alloc_context3(codec) : NULL);
  if (!encoder)
     return AVERROR_ENCODER_NOT_FOUND;
  AVCodecContext *c = encoder.get();
  c->log_level_offset = AV_LOG_INFO - AV_LOG_ERROR; // errors only
  c->width = format.width;
  c->height = format.height;
  c->sample_aspect_ratio = AVRational{ 1, 1 };
  c->pix_fmt = format.pixels;
  c->framerate = format.fps;
  c->time_base = av_inv_q(format.fps);
  c->gop_size = int(lrint(10 * av_q2d(format.fps)));
  c->keyint_min = int(lrint(av_q2d(format.fps)));
  c->colorspace = format.colorspace;
  c->color_primaries = format.primaries;
  c->color_trc = format.transfer;
  c->color_range = AVCOL_RANGE_MPEG;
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
  av_opt_set(c->priv_data, "level", hd ? "41" : "31", 0);
  if (hd)
     av_opt_set(c->priv_data, "x264-params", ((format.height > 864 ? "ref=4" : "ref=5") + std::string(":bframes=3:me=umh:deblock=") + Settings(format.quality).deblock).c_str(), 0);
}

void PictureEncoder::SetX265(AVCodecContext *c) const
{
  // What the levels 5, 4 and 3 allow in the Main tier. x265 finds out the level by itself.
  c->rc_max_rate = c->rc_buffer_size = format.release > 1080 ? 25000000 : format.release >= 720 ? 12000000 : 6000000;
  // The slower presets would take days for UHD:
  av_opt_set(c->priv_data, "preset", "medium", 0);
  av_opt_set(c->priv_data, "crf", Settings(format.quality).crf265, 0);
  av_opt_set(c->priv_data, "x265-params", "open-gop=0:log-level=error", 0);
}

void PictureEncoder::BeginPart(int64_t Length)
{
  graph.reset();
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
  if (height != 720) {
     // Films are often broadcast as interlaced, although they aren't:
     if (avfilter_get_by_name("idet"))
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
  d += std::string(",setsar=1,format=") + av_get_pix_fmt_name(format.pixels) + ",buffersink";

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
        if (r >= 0) {
           packet->duration = 1;
           if (!described) {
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
        if (next < partStart + partPictures) {
           f->pts = next++;
           f->pict_type = AV_PICTURE_TYPE_NONE;
           if (!Encode(f.get()))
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

bool PictureEncoder::Push(FramePtr Frame)
{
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
  if (!graph)
     return true;
  bool ok = av_buffersrc_add_frame(source, NULL) >= 0 && Drain();
  graph.reset();
  return ok;
}

// --- Exporter --------------------------------------------------------------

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
  if (!avcodec_find_encoder_by_name(EncoderName(Request.codec))) {
     Code = "no_encoder";
     Error = std::string("this FFmpeg has no ") + EncoderName(Request.codec);
     return "";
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
  std::string s = "{\"id\":" + std::to_string(Job.id) + ",\"recording\":" + std::to_string(Job.request.id) + ",\"start\":" + std::to_string((long long)Job.request.start) + ",\"title\":" + JsonString(Job.request.title) + ",\"state\":\"" + States[Job.state] + "\"";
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

std::string Exporter::ListJson(void) const
{
  std::string list;
  std::lock_guard<std::mutex> lock(mutex);
  for (auto &j : jobs)
      list += (list.empty() ? "" : ",\n") + Json(*j);
  return std::string("{\"available\":") + (directory.empty() ? "false" : "true") + ",\"exports\":[" + list + "]}\n";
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
     ok = Convert(Job, list, error);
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
  std::vector<std::unique_ptr<OutputTrack>> tracks;
  for (const Track &t : SelectTracks(demuxer.Input())) {
      tracks.emplace_back(new OutputTrack);
      tracks.back()->track = t;
      }

  PictureShape shape = List.shape;
  const AVCodecParameters *video = NULL;
  for (unsigned i = 0; i < demuxer.Input()->nb_streams && !video; i++) {
      if (demuxer.Input()->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO)
         video = demuxer.Input()->streams[i]->codecpar;
      }
  OutputFormat format = SelectFormat(shape, Job.request.framesPerSecond, video, Job.request.codec);
  format.quality = Job.request.quality;
  format.maxBitRate = MaxBitRate(format.quality, sourceBitRate, video ? video->codec_id : AV_CODEC_ID_NONE, shape.height > 1440 && format.release <= 1080, format.codec);
  ExportName name;
  name.title = Job.request.title;
  name.shortText = Job.request.shortText;
  name.description = Job.request.description;
  name.start = Job.request.start;
  name.dual = tracks.size() > 1;
  name.fullScreen = format.fullScreen;
  name.height = format.release;
  name.hdr = format.Hdr();
  name.codec = format.codec;
  auto exists = [](const std::string &File) { return access(File.c_str(), F_OK) == 0; };
  std::string file = directory + "/" + name.Get() + ".mkv";
  if (exists(file)) {
     name.withDate = true;
     file = directory + "/" + name.Get() + ".mkv";
     for (int i = 2; exists(file); i++)
         file = directory + "/" + name.Get() + "." + std::to_string(i) + ".mkv";
     }

  const std::string partial = file + ".part";
  MkvWriter writer(partial);
  auto failed = [&](const std::string &Reason) {
    if (Error.empty())
       Error = Reason;
    return false;
    };
  Error = "";
  if (!writer.Open())
     return failed("can't write " + partial + ": " + writer.Error());
  PictureEncoder pictures(shape, format, [&](AVPacket *Packet, AVRational TimeBase) { return writer.Write(0, Packet, TimeBase); });
  if (!pictures.Open())
     return failed(pictures.Error());
  writer.AddStream(pictures.Encoder(), NULL, "", true);
  for (auto &t : tracks) {
      const bool first = t == tracks.front();
      if (t->track.copy) {
         for (unsigned i = 0; i < demuxer.Input()->nb_streams; i++) {
             const AVStream *s = demuxer.Input()->streams[i];
             if (s->id == t->track.pid)
                t->stream = writer.AddStream(NULL, s->codecpar, t->track.language, first);
             }
         continue;
         }
      OutputTrack *o = t.get();
      const int channels = t->track.channels > 2 ? 6 : 2;
      t->converter.reset(new AudioTrack([&writer, o](AVPacket *Packet, const AVCodecContext *Encoder) { writer.Write(o->stream, Packet, Encoder->time_base); }));
      if (!t->converter->Open("ac3", channels > 2 ? format.release >= 720 ? 448 : 384 : 192, 0, channels, 20))
         return failed("this FFmpeg can't encode Dolby Digital");
      t->stream = writer.AddStream(t->converter->Encoder(), NULL, t->track.language, first);
      }
  if (!writer.Start(Job.request.title))
     return failed("can't write " + partial + ": " + writer.Error());
  for (unsigned i = 0; i < demuxer.Input()->nb_streams; i++) {
      const AVCodecParameters *p = demuxer.Input()->streams[i]->codecpar;
      if (p->codec_type == AVMEDIA_TYPE_VIDEO)
         PilotLog(PLOG_INFO, "export: video %s %dx%d, %lld kbit/s, pixel aspect %d:%d, %s pictures per second, black bars left %s %%, top %s %%, right %s %%, bottom %s %%", avcodec_get_name(p->codec_id),
                  shape.width, shape.height, (long long)(sourceBitRate / 1000), shape.sar.num, shape.sar.den, Decimal(Job.request.framesPerSecond, 2).c_str(),
                  Decimal(100 * List.shape.left, 1).c_str(), Decimal(100 * List.shape.top, 1).c_str(), Decimal(100 * List.shape.right, 1).c_str(), Decimal(100 * List.shape.bottom, 1).c_str());
      }
  const bool h265 = format.codec == ExportCodec::h265;
  PilotLog(PLOG_INFO, "export: -> %s %dx%d %s%s, %d/%d pictures per second, preset %s, quality %s: CRF %s, at most %lld kbit/s", EncoderName(format.codec), format.width, format.height,
           av_get_pix_fmt_name(format.pixels), format.Hdr() ? " HDR" : "", format.fps.num, format.fps.den, h265 ? "medium" : "slow",
           Settings(format.quality).name, h265 ? Settings(format.quality).crf265 : Settings(format.quality).crf, (long long)(pictures.Encoder()->rc_max_rate / 1000));
  for (auto &t : tracks)
      PilotLog(PLOG_INFO, "export: audio PID %d, %s, %s, %d channels -> %s", t->track.pid, t->track.language.c_str(), avcodec_get_name(t->track.codec), t->track.channels,
               t->converter ? ("ac3, " + std::to_string(t->converter->Encoder()->bit_rate / 1000) + " kbit/s").c_str() : "copied");
  PilotLog(PLOG_INFO, "export: writing to %s", partial.c_str());

  const time_t started = time(NULL);
  int logged = 0;     // tenths of the progress
  int64_t before = 0; // length of the parts that have been converted
  PacketPtr packet(av_packet_alloc());
  for (const TimeSpan &part : List.parts) {
      const int64_t base = pictures.Position();
      if (!demuxer.Open(std::max<int64_t>(0, part.begin - SECOND / 2), Error))
         return false;
      StreamDecoder decoder;
      pictures.BeginPart(part.Length());
      int64_t shown = part.begin;
      bool ended = false, ok = true;
      auto picture = [&](FramePtr Frame) {
        if (Frame->pts == AV_NOPTS_VALUE || Frame->pts < part.begin - 100)
           return true;
        if (Frame->pts >= part.end - 100) {
           ended = true;
           return true;
           }
        shown = Frame->pts;
        Frame->pts = std::max<int64_t>(0, Frame->pts - part.begin);
        ok = pictures.Push(std::move(Frame));
        return ok;
        };
      for (auto &t : tracks) {
          t->received = part.begin;
          t->decoder = StreamDecoder();
          }
      int64_t position = part.begin;
      auto soundComplete = [&] {
        for (auto &t : tracks) {
            if (t->received < part.end && position < part.end + SOUND_DELAY)
               return false;
            }
        return true;
        };
      while (!(ended && soundComplete()) && demuxer.Read(packet.get())) {
            const AVStream *stream = demuxer.Stream(packet.get());
            if (demuxer.IsVideo(packet.get())) {
               if (packet->dts != AV_NOPTS_VALUE)
                  position = packet->dts;
               if (!ended && !decoder.Decode(stream, packet.get(), picture, 4))
                  break;
               const double progress = std::min(1.0, double(before + shown - part.begin) / std::max<int64_t>(1, List.Length()));
               if (int(progress * 10) > logged) {
                  logged = int(progress * 10);
                  const double seconds = std::max(1.0, difftime(time(NULL), started));
                  PilotLog(PLOG_INFO, "export: %d %% after %s, %s times real time", logged * 10, RecordingTime(int64_t(seconds) * SECOND).c_str(), Decimal(progress * List.Length() / SECOND / seconds, 2).c_str());
                  }
               std::lock_guard<std::mutex> lock(mutex);
               Job.progress = progress;
               continue;
               }
            for (auto &t : tracks) {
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
                   ok = writer.Write(t->stream, packet.get(), MkvWriter::TIMEBASE);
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
      if (Job.stop)
         return false;
      if (ok && !ended)
         decoder.Decode(NULL, NULL, picture);
      if (!ok || !pictures.EndPart())
         return failed(pictures.Error().empty() ? "can't write " + partial + ": " + writer.Error() : pictures.Error());
      for (auto &t : tracks) {
          if (t->converter && !t->converter->FillUntil(pictures.Position()))
             return failed("can't convert the sound");
          }
      before += part.Length();
      }
  if (pictures.Position() == 0)
     return failed("no picture could be decoded");
  if (!pictures.Finish())
     return failed(pictures.Error().empty() ? "can't write " + partial + ": " + writer.Error() : pictures.Error());
  int64_t size = 0;
  if (!writer.Finish(size))
     return failed("can't write " + partial + ": " + writer.Error());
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
