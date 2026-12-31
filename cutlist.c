/*
 * cutlist.c: Finding the commercials in a recording
 *
 * See the README file for copyright information and how to reach the author.
 */

#include "cutlist.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <map>
#include <set>
#include <memory>
#include <system_error>
#include <thread>
#include <tuple>
#include <utility>
#include "demux.h"
#include "logo.h"
#include "picture.h"
#include "pilotconfig.h"

#define SECOND 90000LL
#define MAX_THREADS         4   // that examine pictures at the same time
#define SAMPLE_SECONDS      2   // distance of the pictures that are examined
#define MAX_SHAPE_PICTURES 300  // if only the shape is of interest
#define LOGO_PICTURES      90   // to find out what the logo looks like
#define SWITCH_COST         6.0 // how many pictures have to agree before the logo has gone or come back
#define WHITE             205   // logos are hardly visible on a background brighter than this
#define MIN_BREAK          60   // seconds, there are no shorter commercial breaks...
#define MAX_BREAK        1200   // ...and no longer ones
#define MIN_PROGRAMME      90   // the channel's own trailers between commercials do have the logo
#define MIN_LOGO_SHARE      0.5 // of the recording, otherwise it isn't the logo
#define MIN_KEPT            0.6 // of the programme's duration, otherwise something is wrong
#define BLACK              24   // brightness of a row or a picture
#define PART_BORDER        60   // seconds next to a commercial break that may show something else
#define DARK               30   // too dark to see where black bars begin
#define SILENCE             0.003 // root mean square
#define MIN_STEREO          3   // seconds without surround sound, not just an interruption
#define MIN_SURROUND        5   // seconds with surround sound at the programme's side
#define MIN_BARS            0.03 // of the size, narrower ones don't tell anything

// --- Marks -----------------------------------------------------------------

// Like VDR's cMarks: each line begins with h:mm:ss.ff, marks at the same position cancel
// each other out.
std::vector<TimeSpan> ReadMarks(const std::string &Directory, double FramesPerSecond, int64_t Length)
{
  std::vector<int64_t> marks;
  if (FILE *f = fopen((Directory + "/marks").c_str(), "re")) {
     char line[1024];
     while (fgets(line, sizeof(line), f)) {
           int h, m, s, n = 1;
           if (sscanf(line, "%d:%d:%d.%d", &h, &m, &s, &n) >= 3) {
              double frame = round((h * 3600.0 + m * 60 + s) * FramesPerSecond) + n - 1; // the first one is 1
              marks.push_back(int64_t(std::max(0.0, frame) * SECOND / FramesPerSecond));
              }
           }
     fclose(f);
     }
  std::sort(marks.begin(), marks.end());
  std::vector<TimeSpan> parts;
  for (size_t i = 0; i < marks.size(); ) {
      if (i + 1 < marks.size() && marks[i] == marks[i + 1])
         i += 2;
      else {
         TimeSpan part = { marks[i++], Length };
         while (i + 1 < marks.size() && marks[i] == marks[i + 1])
               i += 2;
         if (i < marks.size())
            part.end = std::min(Length, marks[i++]);
         if (part.Length() > 0)
            parts.push_back(part);
         }
      }
  return parts;
}

// --- Pictures --------------------------------------------------------------

// Access to the brightness, which is all that matters here.
class Luma {
private:
  const AVFrame *frame;
  int step, shift, offset;
  bool wide, valid;
public:
  explicit Luma(const AVFrame *Frame) :frame(Frame)
  {
    const AVPixFmtDescriptor *d = av_pix_fmt_desc_get(AVPixelFormat(Frame->format));
    valid = d && !(d->flags & (AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_PAL | AV_PIX_FMT_FLAG_BE | AV_PIX_FMT_FLAG_HWACCEL)) && d->comp[0].plane == 0;
    step = valid ? d->comp[0].step : 1;
    offset = valid ? d->comp[0].offset : 0;
    wide = valid && d->comp[0].depth > 8;
    shift = valid ? d->comp[0].shift + d->comp[0].depth - 8 : 0;
  }
  bool Valid(void) const { return valid; }
  int At(int X, int Y) const
  {
    const uint8_t *p = frame->data[0] + Y * frame->linesize[0] + offset + X * step;
    return wide ? (p[0] | p[1] << 8) >> shift : *p;
  }
};

struct Bars {
  int left = 0, top = 0, right = 0, bottom = 0;
};

// Is this row or column black, apart from some noise?
static bool IsBlack(const Luma &Luma, int X, int Y, int Dx, int Dy, int Count)
{
  int bright = 0;
  for (int i = 0; i < Count; i++)
      bright += Luma.At(X + i * Dx, Y + i * Dy) > BLACK + 8;
  return bright * 200 <= Count;
}

static Bars FindBars(const Luma &Luma, int Width, int Height)
{
  Bars b;
  // Only look at the middle, because the channel's logo may be on top of the bars.
  // Sky's reaches from 5 to 21 % of the width.
  const int x = Width * 3 / 10, nx = Width * 2 / 5 / 4, y = Height / 4, ny = Height / 2 / 2;
  while (b.top < Height / 3 && IsBlack(Luma, x, b.top, 4, 0, nx))
        b.top++;
  while (b.bottom < Height / 3 && IsBlack(Luma, x, Height - 1 - b.bottom, 4, 0, nx))
        b.bottom++;
  while (b.left < Width / 3 && IsBlack(Luma, b.left, y, 0, 2, ny))
        b.left++;
  while (b.right < Width / 3 && IsBlack(Luma, Width - 1 - b.right, y, 0, 2, ny))
        b.right++;
  return b;
}

struct Sample {
  int64_t time = 0;
  double evidence = 0; // from -1: there is no logo, to 1: there is one
  bool dark = false;
  int width = 0, height = 0;
  AVRational sar = { 1, 1 };
  AVColorSpace colorspace = AVCOL_SPC_UNSPECIFIED;
  Bars bars;
};

static int64_t InnerBrightness(const Luma &Luma, int Width, int Height)
{
  int64_t sum = 0, n = 0;
  for (int y = 0; y < Height; y += 8) {
      for (int x = 0; x < Width; x += 8, n++)
          sum += Luma.At(x, y);
      }
  return n ? sum / n : 0;
}

static void Describe(const AVFrame *Frame, Sample &Sample)
{
  Sample.width = Frame->width;
  Sample.height = Frame->height;
  if (Frame->sample_aspect_ratio.num > 0 && Frame->sample_aspect_ratio.den > 0)
     Sample.sar = Frame->sample_aspect_ratio;
  Sample.colorspace = Frame->colorspace;
  Luma luma(Frame);
  Sample.dark = !luma.Valid() || InnerBrightness(luma, Frame->width, Frame->height) < DARK;
  if (luma.Valid())
     Sample.bars = FindBars(luma, Frame->width, Frame->height);
}

// Stations sometimes change the format for a moment, so take what occurs most often.
// The bars are those of the picture with the most content, except for some outliers. Before
// and after a film there are often trailers without bars, so the first and last sixth only
// count if there is more than that. The same applies to the time next to a commercial break:
// there the station announces something in full size and with its logo.
static bool FindShape(const std::vector<Sample> &Samples, const std::vector<TimeSpan> &Parts, PictureShape &Shape)
{
  typedef std::tuple<int, int, int, int> Format;
  auto format = [](const Sample &s) { return Format(s.width, s.height, s.sar.num, s.sar.den); };
  std::map<Format, int> count;
  std::vector<const Sample *> kept;
  std::set<const Sample *> border;
  for (const Sample &s : Samples) {
      for (const TimeSpan &p : Parts) {
          if (s.width && s.time >= p.begin && s.time < p.end) {
             kept.push_back(&s);
             const int64_t distance = std::min<int64_t>(PART_BORDER * SECOND, (p.end - p.begin) / 4);
             if (s.time < p.begin + distance || s.time >= p.end - distance)
                border.insert(&s);
             count[format(s)]++;
             }
          }
      }
  if (kept.empty())
     return false;
  Format best = std::max_element(count.begin(), count.end(), [](const std::pair<const Format, int> &a, const std::pair<const Format, int> &b) { return a.second < b.second; })->first;
  std::vector<Bars> all, middle;
  for (size_t i = 0; i < kept.size(); i++) {
      const Sample *s = kept[i];
      if (format(*s) != best)
         continue;
      Shape.width = s->width;
      Shape.height = s->height;
      Shape.sar = s->sar;
      Shape.colorspace = s->colorspace;
      if (!s->dark) {
         all.push_back(s->bars);
         if (i >= kept.size() / 6 && i < kept.size() - kept.size() / 6 && !border.count(s))
            middle.push_back(s->bars);
         }
      }
  // The size that is only undercut by the given percentage of the pictures:
  auto smallest = [](const std::vector<Bars> &List, int Bars::*Side, int Percent) {
    std::vector<int> v;
    for (const Bars &b : List)
        v.push_back(b.*Side);
    std::sort(v.begin(), v.end());
    return v.empty() ? 0 : v[v.size() * Percent / 100];
    };
  auto size = [&](int Bars::*Side) {
    const int whole = smallest(all, Side, 12);
    return middle.empty() ? whole : std::min(whole, smallest(middle, Side, 1));
    };
  Shape.left = double(size(&Bars::left)) / Shape.width;
  Shape.right = double(size(&Bars::right)) / Shape.width;
  Shape.top = double(size(&Bars::top)) / Shape.height;
  Shape.bottom = double(size(&Bars::bottom)) / Shape.height;
  return true;
}

// --- Logo ------------------------------------------------------------------

static FramePtr GrayPicture(RecordingReader &Reader, int64_t Time, Sample *Sample = NULL)
{
  std::string e;
  FramePtr f = Reader.Seek(Time) >= 0 ? NextKeyFrame(Reader, e) : FramePtr();
  if (!f)
     return f;
  if (Sample)
     Describe(f.get(), *Sample);
  return ToLogoSize(f.get());
}

// Finds the most likely sequence of times with and without the logo (Viterbi algorithm).
// Returns the indexes of the first and one past the last sample of those without.
static std::vector<std::pair<size_t, size_t>> WithoutLogo(const std::vector<Sample> &Samples)
{
  const size_t n = Samples.size();
  std::vector<uint8_t> from[2] = { std::vector<uint8_t>(n), std::vector<uint8_t>(n) };
  double score[2] = { 0, 0 };
  for (size_t i = 0; i < n; i++) {
      double next[2];
      for (int s = 0; s < 2; s++) { // 1 = with logo
          bool stay = i == 0 || score[s] >= score[!s] - SWITCH_COST;
          from[s][i] = uint8_t(stay ? s : !s);
          next[s] = (stay ? score[s] : score[!s] - SWITCH_COST) + (s ? Samples[i].evidence : -Samples[i].evidence);
          }
      score[0] = next[0];
      score[1] = next[1];
      }
  std::vector<std::pair<size_t, size_t>> result;
  int state = score[1] >= score[0];
  size_t end = n;
  for (size_t i = n; i-- > 0; ) {
      int previous = from[state][i];
      if (!state && (i == 0 || previous))
         result.push_back(std::make_pair(i, end));
      if (state && !previous)
         end = i;
      state = previous;
      }
  std::reverse(result.begin(), result.end());
  return result;
}

// Joins times without the logo that belong to the same commercial break, and removes
// those that are no commercials.
static std::vector<std::pair<size_t, size_t>> Breaks(const std::vector<std::pair<size_t, size_t>> &Spans)
{
  struct Break {
    size_t begin, end, without;
  };
  std::vector<Break> list;
  for (auto &s : Spans) {
      const size_t length = s.second - s.first;
      if (!list.empty() && (s.first - list.back().end) * SAMPLE_SECONDS < MIN_PROGRAMME) {
         list.back().end = s.second;
         list.back().without += length;
         }
      else
         list.push_back({ s.first, s.second, length });
      }
  std::vector<std::pair<size_t, size_t>> result;
  for (const Break &b : list) {
      const size_t length = b.end - b.begin;
      if (b.without * SAMPLE_SECONDS >= MIN_BREAK && length * SAMPLE_SECONDS <= MAX_BREAK && b.without * 10 >= length * 6)
         result.push_back(std::make_pair(b.begin, b.end));
      }
  return result;
}

// --- Exact position --------------------------------------------------------

struct Instant { // a picture
  int64_t time = 0;
  bool black = false;
  double change = 0; // compared to the previous one
};

#define GRID_X 32
#define GRID_Y 18

// Finds the best place for a cut between From and To: black and silent, or at least a
// change of the scene, and preferably near Target.
static int64_t FindCut(RecordingReader &Reader, int64_t From, int64_t To, int64_t Target, const std::atomic<bool> &Stop)
{
  From = std::max<int64_t>(0, From);
  RecordingDemuxer demuxer(Reader, Stop);
  std::string e;
  if (!demuxer.Open(From, e))
     return Target;
  StreamDecoder video, audio;
  std::vector<Instant> pictures;
  std::vector<TimeSpan> silence;
  std::vector<int> last;
  int track = -1;
  PacketPtr packet(av_packet_alloc());
  int64_t position = From;
  const int threads = std::max(1, std::min(16, int(std::thread::hardware_concurrency()))); // UHD takes long
  auto picture = [&](FramePtr f) {
    if (f->pts == AV_NOPTS_VALUE || f->pts < From || f->pts > To)
       return true;
    Luma luma(f.get());
    if (!luma.Valid())
       return true;
    std::vector<int> grid(GRID_X * GRID_Y);
    for (int y = 0; y < GRID_Y; y++) {
        for (int x = 0; x < GRID_X; x++) {
            int sum = 0;
            for (int i = 0; i < 16; i++) // without the edges, which may contain garbage
                sum += luma.At(int((x + 0.1 + (i % 4) * 0.25) * f->width / GRID_X), int((y + 0.1 + (i / 4) * 0.25) * f->height / GRID_Y));
            grid[y * GRID_X + x] = sum / 16;
            }
        }
    Instant p;
    p.time = f->pts;
    int brightest = 0;
    int64_t change = 0;
    for (size_t i = 0; i < grid.size(); i++) {
        brightest = std::max(brightest, grid[i]);
        change += last.empty() ? 0 : abs(grid[i] - last[i]);
        }
    p.black = brightest <= BLACK + 6;
    p.change = double(change) / double(grid.size());
    last.swap(grid);
    pictures.push_back(p);
    return true;
    };
  auto sound = [&](FramePtr f) {
    if (f->pts == AV_NOPTS_VALUE || f->nb_samples <= 0 || f->sample_rate <= 0)
       return true;
    double sum = 0;
    const int channels = FrameChannels(f.get());
    const bool planar = av_sample_fmt_is_planar(AVSampleFormat(f->format));
    const AVSampleFormat type = av_get_packed_sample_fmt(AVSampleFormat(f->format));
    const int planes = planar ? channels : 1, samples = f->nb_samples * (planar ? 1 : channels);
    for (int p = 0; p < planes; p++) {
        for (int i = 0; i < samples; i++) {
            double v = type == AV_SAMPLE_FMT_FLT ? ((const float *)f->extended_data[p])[i] : type == AV_SAMPLE_FMT_S16 ? ((const int16_t *)f->extended_data[p])[i] / 32768.0 : 1;
            sum += v * v;
            }
        }
    if (sqrt(sum / (double(planes) * samples)) < SILENCE) {
       int64_t end = f->pts + f->nb_samples * SECOND / f->sample_rate;
       if (!silence.empty() && f->pts - silence.back().end < SECOND / 50)
          silence.back().end = end;
       else
          silence.push_back({ f->pts, end });
       }
    return true;
    };
  while (position < To + SECOND && demuxer.Read(packet.get())) {
        const AVStream *stream = demuxer.Stream(packet.get());
        if (demuxer.IsVideo(packet.get())) {
           if (packet->dts != AV_NOPTS_VALUE)
              position = packet->dts;
           video.Decode(stream, packet.get(), picture, threads);
           }
        else {
           if (track < 0)
              track = packet->stream_index;
           if (track == packet->stream_index)
              audio.Decode(stream, packet.get(), sound);
           }
        }
  video.Decode(NULL, NULL, picture);
  int64_t best = Target;
  double bestValue = 0.5;
  for (size_t i = 1; i < pictures.size(); i++) {
      const Instant &p = pictures[i], &q = pictures[i - 1];
      // The middle of a black gap belongs to neither side:
      bool black = q.black && !p.black;
      bool scene = p.change > 12 && p.change > 3 * q.change;
      if (!black && !scene && !p.black)
         continue;
      double value = black || p.black ? 3 : 1;
      for (const TimeSpan &s : silence) {
          if (s.Length() >= SECOND / 20 && p.time > s.begin - SECOND / 5 && p.time < s.end + SECOND / 5) {
             value += 2;
             break;
             }
          }
      if (p.black)
         value -= 0.1;
      value -= 2.0 * llabs(p.time - Target) / std::max<int64_t>(1, To - From);
      if (value > bestValue) {
         bestValue = value;
         best = p.time;
         }
      }
  return best;
}

// --- Format of the sound ---------------------------------------------------

// Films are often broadcast in 5.1, while commercials and the channel's own trailers are in
// stereo. These trailers may show the logo, so the format is more exact than the logo.

// Dolby Digital (Plus) with more than two channels?
static bool IsSurround(const AVPacket *Packet)
{
  const uint8_t *d = Packet->data;
  if (Packet->size < 7 || d[0] != 0x0B || d[1] != 0x77)
     return false;
  const int mode = d[5] >> 3 > 10 ? d[4] >> 1 & 7 : d[6] >> 5; // the number tells whether it's Plus
  return mode > 2;
}

// Returns the times with surround sound between From and To. This also works if the track
// disappears during the commercials.
static std::vector<TimeSpan> Surround(RecordingReader &Reader, int64_t From, int64_t To, const std::atomic<bool> &Stop)
{
  std::vector<TimeSpan> spans;
  RecordingDemuxer demuxer(Reader, Stop);
  std::string e;
  if (!demuxer.Open(From, e))
     return spans;
  int track = -1;
  PacketPtr packet(av_packet_alloc());
  int64_t position = From;
  while (position < To + SECOND && demuxer.Read(packet.get())) {
        if (demuxer.IsVideo(packet.get())) {
           if (packet->dts != AV_NOPTS_VALUE)
              position = packet->dts;
           continue;
           }
        const AVCodecID codec = demuxer.Stream(packet.get())->codecpar->codec_id;
        if ((codec != AV_CODEC_ID_AC3 && codec != AV_CODEC_ID_EAC3) || (track >= 0 && track != packet->stream_index))
           continue;
        track = packet->stream_index;
        const int64_t t = packet->pts;
        if (t == AV_NOPTS_VALUE || t < From || t > To || !IsSurround(packet.get()))
           continue;
        if (!spans.empty() && t - spans.back().end < MIN_STEREO * SECOND)
           spans.back().end = std::max(spans.back().end, t);
        else
           spans.push_back({ t, t });
        }
  return spans;
}

// Finds out when the sound changes to stereo at the begin of a break, or back at its end.
// Time is where the logo has gone or come back. Returns -1 if the format doesn't tell.
static int64_t FindSoundChange(RecordingReader &Reader, int64_t Time, bool Begin, int64_t Length, const std::atomic<bool> &Stop)
{
  // The logo may already be gone or not be back yet while the programme is running, but
  // trailers with the logo take longer.
  const int64_t first = Time - (Begin ? 30 : 15) * SECOND, last = Time + (Begin ? 12 : 30) * SECOND;
  const int64_t from = std::max<int64_t>(0, first - 10 * SECOND), to = std::min<int64_t>(Length, last + 10 * SECOND);
  const std::vector<TimeSpan> spans = Surround(Reader, from, to, Stop);
  if (spans.empty())
     return -1;
  // The programme has surround sound up to the edge of what has been examined:
  const TimeSpan &s = Begin ? spans.front() : spans.back();
  if (s.Length() < MIN_SURROUND * SECOND || (Begin ? s.begin > from + SECOND : s.end < to - 2 * SECOND))
     return -1;
  const int64_t change = Begin ? s.end : s.begin;
  const int64_t stereo = Begin ? to - change : change - from;
  return change >= first && change <= last && stereo >= MIN_STEREO * SECOND ? change : -1;
}

// The picture changes up to a second before the format of the sound does.
static int64_t FindCutAtSound(RecordingReader &Reader, int64_t Change, const std::atomic<bool> &Stop)
{
  return FindCut(Reader, Change - SECOND * 6 / 5, Change + SECOND * 3 / 10, Change - SECOND * 3 / 10, Stop);
}

// --- Black bars ------------------------------------------------------------

// If a film has black bars, the channel's trailers and commercials next to it usually
// don't. So the bars also are more exact than the logo.

enum { UNKNOWN, WITH_BARS, WITHOUT_BARS };

static bool HasUsefulBars(const PictureShape &Shape)
{
  return std::max(std::max(Shape.left, Shape.right), std::max(Shape.top, Shape.bottom)) >= MIN_BARS;
}

// Does the picture have at least the same black bars as the film?
static uint8_t BarState(const Bars &Bars, int Width, int Height, const PictureShape &Film)
{
  if (!Width || !Height)
     return UNKNOWN;
  if ((Bars.top >= Height / 3 && Bars.bottom >= Height / 3) || (Bars.left >= Width / 3 && Bars.right >= Width / 3))
     return UNKNOWN; // all black
  auto fits = [](int Bar, int Size, double Wanted) { return Wanted < MIN_BARS || Bar >= Wanted * 0.92 * Size; };
  return fits(Bars.left, Width, Film.left) && fits(Bars.right, Width, Film.right) &&
         fits(Bars.top, Height, Film.top) && fits(Bars.bottom, Height, Film.bottom) ? WITH_BARS : WITHOUT_BARS;
}

// Splits the list where it changes from First to the opposite, tolerating some outliers.
// Before and After are the known states next to the change. Returns false if there is
// no clear change, with at least Min known states at both sides.
static bool FindChange(const std::vector<uint8_t> &States, uint8_t First, int Min, size_t &Before, size_t &After)
{
  int second = 0, known = 0;
  for (uint8_t s : States) {
      known += s != UNKNOWN;
      second += s != UNKNOWN && s != First;
      }
  int best = -1, first = 0, others = 0, left = 0, right = 0;
  size_t split = 0;
  for (size_t i = 0; i < States.size(); i++) {
      if (States[i] == UNKNOWN)
         continue;
      (States[i] == First ? first : others)++;
      const int fit = first + second - others;
      if (fit > best) {
         best = fit;
         split = i;
         left = first + others;
         right = known - left;
         }
      }
  if (left < Min || right < Min || best * 100 < known * 85)
     return false;
  Before = split;
  for (After = split + 1; States[After] == UNKNOWN; )
      After++;
  return States[Before] == First && States[After] != First;
}

// Finds out where the film's black bars disappear at the begin of a break, or come back at
// its end. Index is the sample where the logo has gone or come back. Returns -1 if the
// bars don't tell.
static int64_t FindBarsChange(RecordingReader &Reader, const std::vector<Sample> &Samples, size_t Index, bool Begin, const PictureShape &Film, const std::atomic<bool> &Stop)
{
  // From the programme's side to the break's side there is one change. It may be up to 45
  // seconds from the logo's, as trailers may show the logo.
  const int before = (Begin ? 75 : 35) / SAMPLE_SECONDS, after = (Begin ? 35 : 75) / SAMPLE_SECONDS;
  const size_t from = Index > size_t(before) ? Index - before : 0, to = std::min(Samples.size(), Index + after);
  std::vector<uint8_t> states;
  for (size_t i = from; i < to; i++)
      states.push_back(BarState(Samples[i].bars, Samples[i].width, Samples[i].height, Film));
  const uint8_t first = Begin ? WITH_BARS : WITHOUT_BARS;
  size_t a, b;
  if (!FindChange(states, first, 5, a, b))
     return -1;
  const int64_t time = Samples[Index].time, t1 = Samples[from + a].time, t2 = Samples[from + b].time;
  if (t2 < time - (Begin ? 45 : 15) * SECOND || t1 > time + (Begin ? 12 : 45) * SECOND || t2 - t1 > 12 * SECOND)
     return -1;
  // Now look at every picture. The samples are key frames at or before their time.
  const int64_t begin = std::max<int64_t>(0, t1 - 3 * SECOND), end = t2 + SECOND / 2;
  RecordingDemuxer demuxer(Reader, Stop);
  std::string e;
  if (!demuxer.Open(begin, e))
     return -1;
  StreamDecoder video;
  std::vector<int64_t> times;
  states.clear();
  auto picture = [&](FramePtr f) {
    Luma luma(f.get());
    if (f->pts != AV_NOPTS_VALUE && f->pts >= begin && f->pts <= end && luma.Valid()) {
       times.push_back(f->pts);
       states.push_back(BarState(FindBars(luma, f->width, f->height), f->width, f->height, Film));
       }
    return true;
    };
  PacketPtr packet(av_packet_alloc());
  int64_t position = begin;
  const int threads = std::max(1, std::min(16, int(std::thread::hardware_concurrency())));
  while (position < end + SECOND && demuxer.Read(packet.get())) {
        if (demuxer.IsVideo(packet.get())) {
           if (packet->dts != AV_NOPTS_VALUE)
              position = packet->dts;
           video.Decode(demuxer.Stream(packet.get()), packet.get(), picture, threads);
           }
        }
  video.Decode(NULL, NULL, picture);
  if (Stop || !FindChange(states, first, 5, a, b))
     return -1;
  return times[Begin ? a + 1 : b]; // black pictures in between belong to neither side
}

// --- FindCommercials -------------------------------------------------------

static std::vector<TimeSpan> Remaining(const std::vector<TimeSpan> &Breaks, int64_t Begin, int64_t End)
{
  std::vector<TimeSpan> parts;
  int64_t t = Begin;
  for (const TimeSpan &b : Breaks) {
      if (b.end <= t || b.begin >= End)
         continue;
      if (b.begin > t)
         parts.push_back({ t, b.begin });
      t = b.end;
      }
  if (t < End)
     parts.push_back({ t, End });
  // What remains between two breaks may be too short to be of any use:
  parts.erase(std::remove_if(parts.begin(), parts.end(), [](const TimeSpan &p) { return p.Length() < SECOND; }), parts.end());
  return parts;
}

std::string RecordingTime(int64_t Time)
{
  const int64_t tenths = (std::max<int64_t>(0, Time) * 10 + SECOND / 2) / SECOND;
  char s[32];
  snprintf(s, sizeof(s), "%d:%02d:%02d.%d", int(tenths / 36000), int(tenths / 600 % 60), int(tenths / 10 % 60), int(tenths % 10));
  return s;
}

// Calls Examine for 0 to Count - 1 in several threads, each of them with its own reader.
// They inherit the priority of this thread, which is the only one to call Progress.
static bool ForEachPicture(const std::string &Directory, double FramesPerSecond, int Count, const std::atomic<bool> &Stop,
                           const std::function<void(RecordingReader &Reader, int Index)> &Examine, const std::function<void(double Progress)> &Progress, std::string &Error)
{
  std::vector<std::unique_ptr<RecordingReader>> readers;
  const int wanted = std::max(1, std::min(std::min(MAX_THREADS, Count), int(std::thread::hardware_concurrency())));
  while (int(readers.size()) < wanted) {
        readers.emplace_back(new RecordingReader(Directory, FramesPerSecond));
        if (!readers.back()->Load(Error))
           return false;
        }
  std::atomic<int> next{0};
  auto work = [&](RecordingReader &Reader, bool Report) {
    int i;
    while (!Stop && (i = next++) < Count) {
          Examine(Reader, i);
          if (Report)
             Progress(double(i) / Count);
          }
    };
  std::vector<std::thread> threads;
  try {
     for (size_t i = 1; i < readers.size(); i++)
         threads.emplace_back(work, std::ref(*readers[i]), false);
     }
  catch (const std::system_error &) {
     // The others do it alone then.
     }
  work(*readers[0], true);
  for (std::thread &t : threads)
      t.join();
  return !Stop;
}

bool FindCommercials(const std::string &Directory, double FramesPerSecond, const CutRequest &Request, const std::atomic<bool> &Stop,
                     const std::function<void(double Progress)> &Progress, CutList &List, std::string &Error)
{
  RecordingReader reader(Directory, FramesPerSecond);
  if (!reader.Load(Error))
     return false;
  const int64_t length = reader.Length();
  List = CutList();
  if (!Request.wholeRecording && !Request.ignoreMarks) {
     List.parts = ReadMarks(Directory, FramesPerSecond, length);
     if (!List.parts.empty())
        List.method = CutMethod::marks;
     }
  const bool search = !Request.wholeRecording && !Request.ignoreMarks && List.parts.empty();
  PilotLog(PLOG_INFO, "export: length %s, programme %s to %s, %s", RecordingTime(length).c_str(),
           Request.programmeBegin >= 0 ? RecordingTime(Request.programmeBegin).c_str() : "?", Request.programmeEnd >= 0 ? RecordingTime(Request.programmeEnd).c_str() : "?",
           Request.wholeRecording ? "not searching for commercials" : Request.ignoreMarks ? "already cut, so not searching for commercials" :
           List.parts.empty() ? "no editing marks, searching for commercials" : "using the editing marks");
  if (List.parts.empty())
     List.parts.push_back({ 0, length });

  LogoFinder finder;
  bool logo = false;
  if (search) {
     std::vector<FramePtr> pictures(LOGO_PICTURES);
     auto examine = [&](RecordingReader &Reader, int i) { pictures[i] = GrayPicture(Reader, int64_t(length * (0.03 + 0.94 * i / LOGO_PICTURES))); };
     if (!ForEachPicture(Directory, FramesPerSecond, LOGO_PICTURES, Stop, examine, [&](double p) { Progress(0.1 * p); }, Error))
        return false;
     for (const FramePtr &gray : pictures) {
         if (gray)
            finder.Add(gray->data[0], gray->linesize[0]);
         }
     logo = finder.Find();
     }

  int64_t step = SAMPLE_SECONDS * SECOND;
  if (!logo)
     step = std::max(step, length / MAX_SHAPE_PICTURES);
  std::vector<Sample> samples((length + step - 1) / step);
  auto examine = [&](RecordingReader &Reader, int i) {
    Sample &s = samples[i];
    s.time = i * step;
    FramePtr gray = GrayPicture(Reader, s.time, &s);
    if (gray && logo) {
       int background = 0;
       double v = finder.Visible(gray->data[0], gray->linesize[0], background);
       s.evidence = std::min(1.0, std::max(-1.0, (v - 0.4) * 4));
       if (background > WHITE)
          s.evidence *= s.evidence < 0 ? 0.1 : 1;
       }
    };
  if (!ForEachPicture(Directory, FramesPerSecond, int(samples.size()), Stop, examine, [&](double p) { Progress(0.1 + 0.85 * p); }, Error))
     return false;
  double visible = 0;
  int judged = 0;
  for (const Sample &s : samples) {
      if (fabs(s.evidence) > 0.2) {
         judged++;
         visible += s.evidence > 0;
         }
      }
  if (std::none_of(samples.begin(), samples.end(), [](const Sample &s) { return s.width > 0; })) {
     Error = "there is no picture in this recording";
     return false;
     }

  if (search) {
     std::vector<TimeSpan> breaks;
     if (!logo)
        PilotLog(PLOG_INFO, "export: no logo found");
     else
        PilotLog(PLOG_INFO, "export: logo found, visible in %d %% of %d pictures%s", judged > 0 ? int(lrint(100 * visible / judged)) : 0, judged,
                 visible >= MIN_LOGO_SHARE * judged ? "" : ", which is too little");
     if (logo && visible >= MIN_LOGO_SHARE * judged) {
        const std::vector<std::pair<size_t, size_t>> found = Breaks(WithoutLogo(samples));
        // The film's black bars, for which the rough positions are good enough:
        std::vector<TimeSpan> rough;
        for (auto &b : found)
            rough.push_back({ samples[b.first].time, b.second < samples.size() ? samples[b.second].time : length });
        PictureShape film;
        const bool bars = FindShape(samples, Remaining(rough, 0, length), film) && HasUsefulBars(film);
        auto edge = [&](size_t Index, bool Begin, int64_t Earliest, const char *&Reason) {
          const int64_t t = samples[Index].time;
          int64_t change = FindSoundChange(reader, t, Begin, length, Stop);
          if (change >= 0) {
             Reason = "sound";
             return FindCutAtSound(reader, change, Stop);
             }
          change = bars ? FindBarsChange(reader, samples, Index, Begin, film, Stop) : -1;
          if (change >= 0) {
             Reason = "black bars";
             return change;
             }
          // The logo disappears at the beginning of a break or shortly before, and
          // comes back some seconds after the programme has started again.
          Reason = "logo";
          return Begin ? FindCut(reader, t - 4 * SECOND, t + 12 * SECOND, t, Stop) :
                         FindCut(reader, std::max<int64_t>(Earliest, t - 15 * SECOND), t + SECOND, t - 2 * SECOND, Stop);
          };
        for (auto &b : found) {
            if (Stop)
               return false;
            TimeSpan span = { 0, length };
            const char *first = "recording", *last = "recording";
            if (b.first > 0)
               span.begin = edge(b.first, true, 0, first);
            if (b.second < samples.size())
               span.end = edge(b.second, false, span.begin, last);
            if (span.Length() > 0) {
               breaks.push_back(span);
               PilotLog(PLOG_INFO, "export: commercials from %s (%s) to %s (%s)", RecordingTime(span.begin).c_str(), first, RecordingTime(span.end).c_str(), last);
               }
            }
        }
     // What comes before and after the programme. The times are only roughly right, so
     // rather keep too much, unless there is a break near them.
     int64_t begin = 0, end = length;
     const int64_t wantedBegin = Request.programmeBegin, wantedEnd = Request.programmeEnd;
     if (wantedBegin > 0 && wantedBegin < length) {
        begin = std::max<int64_t>(0, wantedBegin - 60 * SECOND);
        int64_t distance = 300 * SECOND;
        for (const TimeSpan &b : breaks) {
            // A break that begins later belongs to the programme.
            if (b.begin < wantedBegin + 60 * SECOND && llabs(b.end - wantedBegin) < distance) {
               distance = llabs(b.end - wantedBegin);
               begin = b.end;
               }
            }
        }
     if (wantedEnd > begin && wantedEnd < length) {
        end = std::min<int64_t>(length, wantedEnd + 300 * SECOND);
        for (const TimeSpan &b : breaks) {
            if (b.begin > wantedEnd - 60 * SECOND && b.begin < end) {
               end = b.begin;
               break;
               }
            }
        }
     List.parts = Remaining(breaks, begin, end);
     const int64_t expected = wantedBegin >= 0 && wantedEnd > wantedBegin ? std::min(wantedEnd, length) - wantedBegin : length;
     if (!breaks.empty() && (List.parts.empty() || List.Length() < MIN_KEPT * std::min(expected, end - begin))) {
        PilotLog(PLOG_INFO, "the commercials found in %s make up too much of it, so it isn't cut", Directory.c_str());
        List.parts = { { std::max<int64_t>(0, begin), end } };
        breaks.clear();
        }
     for (const TimeSpan &b : breaks)
         List.commercials += b.begin > begin && b.end < end;
     if (!breaks.empty())
        List.method = CutMethod::logo;
     }
  else if (List.method == CutMethod::marks)
     List.commercials = int(List.parts.size()) - 1;
  if (!FindShape(samples, List.parts, List.shape)) {
     Error = "there is no picture in this recording";
     return false;
     }
  Progress(1);
  return true;
}
