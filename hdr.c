/*
 * hdr.c: Converting HDR and wide color pictures for normal screens
 *
 * See the README file for copyright information and how to reach the author.
 */

#include "hdr.h"
#include <math.h>
#include <algorithm>
#include <system_error>
#include <thread>

#define PEAK         1000.0 // brightest highlights that are taken into account, cd/m2
#define WHITE         203.0 // a sheet of paper in an HDR picture, cd/m2 (ITU-R BT.2408)
#define KNEE            0.5 // darker parts keep their brightness, 1 = WHITE
#define SCREEN_GAMMA    2.4 // of a normal TV set (ITU-R BT.1886)
#define THREADS           4
#define TABLE_SHIFT       5 // 10 bits are divided into POINTS - 1 parts

// --- The colors ------------------------------------------------------------

static double Limit(double Value)
{
  return std::min(std::max(Value, 0.0), 1.0);
}

static double HlgToLight(double v)
{
  return v <= 0.5 ? v * v / 3 : (exp((v - 0.55991073) / 0.17883277) + 0.28466892) / 12;
}

static double PqToLight(double v) // cd/m2
{
  double p = pow(v, 32.0 / 2523);
  return 10000 * pow(std::max(p - 3424.0 / 4096, 0.0) / (2413.0 / 128 - 2392.0 / 128 * p), 8192.0 / 1305);
}

// Compresses everything above KNEE, so that PEAK becomes the screen's white.
static double Compress(double Light)
{
  const double peak = (PEAK / WHITE - KNEE) / (1 - KNEE);
  if (Light <= KNEE)
     return Light;
  double t = std::min((Light - KNEE) / (1 - KNEE), peak);
  return KNEE + (1 - KNEE) * t * (1 + t / (peak * peak)) / (1 + t);
}

bool HdrConverter::Needed(const AVFrame *Frame)
{
  if (Frame->format != AV_PIX_FMT_YUV420P10 && Frame->format != AV_PIX_FMT_YUV420P12 && Frame->format != AV_PIX_FMT_YUV420P)
     return false;
  return Frame->color_trc == AVCOL_TRC_ARIB_STD_B67 || Frame->color_trc == AVCOL_TRC_SMPTE2084 || Frame->colorspace == AVCOL_SPC_BT2020_NCL;
}

void HdrConverter::BuildTable(void)
{
  table.resize(POINTS * POINTS * POINTS);
  const bool full = range == AVCOL_RANGE_JPEG;
  Color *c = table.data();
  for (int i = 0; i < POINTS; i++) {
      for (int j = 0; j < POINTS; j++) {
          for (int k = 0; k < POINTS; k++, c++) {
              double y = i << TABLE_SHIFT, cb = (j << TABLE_SHIFT) - 512, cr = (k << TABLE_SHIFT) - 512;
              y = full ? y / 1023 : (y - 64) / 876;
              cb /= full ? 1023 : 896;
              cr /= full ? 1023 : 896;
              double r = y + 1.4746 * cr, b = y + 1.8814 * cb;
              double g = Limit((y - 0.2627 * r - 0.0593 * b) / 0.6780);
              r = Limit(r);
              b = Limit(b);
              // To light, 1 is white:
              double factor = 1;
              if (transfer == AVCOL_TRC_ARIB_STD_B67) {
                 r = HlgToLight(r);
                 g = HlgToLight(g);
                 b = HlgToLight(b);
                 factor = PEAK / WHITE * pow(0.2627 * r + 0.6780 * g + 0.0593 * b, 0.2);
                 }
              else if (transfer == AVCOL_TRC_SMPTE2084) {
                 r = PqToLight(r);
                 g = PqToLight(g);
                 b = PqToLight(b);
                 factor = 1 / WHITE;
                 }
              else {
                 r = pow(r, SCREEN_GAMMA);
                 g = pow(g, SCREEN_GAMMA);
                 b = pow(b, SCREEN_GAMMA);
                 }
              if (transfer == AVCOL_TRC_ARIB_STD_B67 || transfer == AVCOL_TRC_SMPTE2084) {
                 double light = factor * (0.2627 * r + 0.6780 * g + 0.0593 * b);
                 if (light > 0)
                    factor *= Compress(light) / light;
                 }
              // From BT.2020 to BT.709:
              double R = factor * ( 1.660491 * r - 0.587641 * g - 0.072850 * b);
              double G = factor * (-0.124550 * r + 1.132900 * g - 0.008349 * b);
              double B = factor * (-0.018151 * r - 0.100579 * g + 1.118730 * b);
              // Colors that a normal screen doesn't have become paler, not darker or of another hue:
              double light = Limit(0.2126 * R + 0.7152 * G + 0.0722 * B);
              double low = std::min(R, std::min(G, B)), high = std::max(R, std::max(G, B)), s = 1;
              if (low < 0)
                 s = std::min(s, light / (light - low));
              if (high > 1)
                 s = std::min(s, (1 - light) / (high - light));
              R = pow(Limit(light + s * (R - light)), 1 / SCREEN_GAMMA);
              G = pow(Limit(light + s * (G - light)), 1 / SCREEN_GAMMA);
              B = pow(Limit(light + s * (B - light)), 1 / SCREEN_GAMMA);
              double Y = 0.2126 * R + 0.7152 * G + 0.0722 * B;
              c->y = uint16_t(lrint(64 * (16 + 219 * Y)));
              c->cb = uint16_t(lrint(64 * (128 + 224 * (B - Y) / 1.8556)));
              c->cr = uint16_t(lrint(64 * (128 + 224 * (R - Y) / 1.5748)));
              c->unused = 0;
              }
          }
      }
}

// --- The pictures ----------------------------------------------------------

// Converts some rows of the chroma planes, and twice as many of the brightness. Scale is
// the number of source pixels for each new one, horizontally and vertically.
template<int Scale, class Sample> void HdrConverter::ConvertRows(const AVFrame *In, AVFrame *Out, int Shift, int From, int To) const
{
  const int size = 1 << TABLE_SHIFT, mask = size - 1;
  const int bits = 3 * TABLE_SHIFT + 6;
  // A simple pattern hides the steps of 8 bits in the sky.
  static const int dither[2][2] = { { 1, 5 }, { 7, 3 } };
  const auto scaled = [Shift](int v) { return std::min(Shift >= 0 ? v >> Shift : v << -Shift, 1023); };
  const auto row = [](const AVFrame *f, int plane, int y) { return (const Sample *)(f->data[plane] + y * f->linesize[plane]); };
  const int width = Out->width / 2;
  for (int y = From; y < To; y++) {
      uint8_t *outCb = Out->data[1] + y * Out->linesize[1], *outCr = Out->data[2] + y * Out->linesize[2];
      for (int x = 0; x < width; x++) {
          int sumY = 0, sumCb = 0, sumCr = 0;
          for (int j = 0; j < 2; j++) {
              const Sample *cbs = row(In, 1, Scale == 2 ? 2 * y + j : y), *crs = row(In, 2, Scale == 2 ? 2 * y + j : y);
              const Sample *in = row(In, 0, Scale * (2 * y + j));
              const Sample *next = Scale == 2 ? row(In, 0, 2 * (2 * y + j) + 1) : in;
              uint8_t *out = Out->data[0] + (2 * y + j) * Out->linesize[0];
              for (int i = 0; i < 2; i++) {
                  const int px = 2 * x + i;
                  int Y, Cb, Cr;
                  if (Scale == 2) {
                     Y = scaled((in[2 * px] + in[2 * px + 1] + next[2 * px] + next[2 * px + 1] + 2) >> 2);
                     Cb = scaled(cbs[px]);
                     Cr = scaled(crs[px]);
                     }
                  else {
                     const int right = std::min(x + i, width - 1);
                     Y = scaled(in[px]);
                     Cb = scaled((cbs[x] + cbs[right] + 1) >> 1);
                     Cr = scaled((crs[x] + crs[right] + 1) >> 1);
                     }
                  sumY += Y;
                  sumCb += Cb;
                  sumCr += Cr;
                  // Interpolate between the eight nearest points of the table:
                  const Color *c = &table[((Y >> TABLE_SHIFT) * POINTS + (Cb >> TABLE_SHIFT)) * POINTS + (Cr >> TABLE_SHIFT)];
                  const Color *d = c + POINTS * POINTS;
                  const int fy = Y & mask, fb = Cb & mask, fr = Cr & mask;
                  const int w0 = (size - fb) * (size - fr), w1 = (size - fb) * fr, w2 = fb * (size - fr), w3 = fb * fr;
                  const int a = c[0].y * w0 + c[1].y * w1 + c[POINTS].y * w2 + c[POINTS + 1].y * w3;
                  const int b = d[0].y * w0 + d[1].y * w1 + d[POINTS].y * w2 + d[POINTS + 1].y * w3;
                  out[px] = uint8_t((a * (size - fy) + b * fy + (dither[j][i] << (bits - 3))) >> bits);
                  }
              }
          const int Y = (sumY + 2) >> 2, Cb = (sumCb + 2) >> 2, Cr = (sumCr + 2) >> 2;
          const Color *c = &table[((Y >> TABLE_SHIFT) * POINTS + (Cb >> TABLE_SHIFT)) * POINTS + (Cr >> TABLE_SHIFT)];
          const int fy = Y & mask, fb = Cb & mask, fr = Cr & mask;
          int cb = 1 << (bits - 1), cr = cb;
          for (int n = 0; n < 8; n++) {
              const Color &p = c[(n & 4 ? POINTS * POINTS : 0) + (n & 2 ? POINTS : 0) + (n & 1)];
              const int w = (n & 4 ? fy : size - fy) * (n & 2 ? fb : size - fb) * (n & 1 ? fr : size - fr);
              cb += p.cb * w;
              cr += p.cr * w;
              }
          outCb[x] = uint8_t(cb >> bits);
          outCr[x] = uint8_t(cr >> bits);
          }
      }
}

FramePtr HdrConverter::Convert(const AVFrame *Frame)
{
  if (table.empty() || Frame->color_trc != transfer || Frame->color_range != range) {
     transfer = Frame->color_trc;
     range = Frame->color_range;
     BuildTable();
     }
  const int depth = av_pix_fmt_desc_get(AVPixelFormat(Frame->format))->comp[0].depth;
  const int scale = Frame->height > 1088 ? 2 : 1;
  FramePtr out(av_frame_alloc());
  if (!out || av_frame_copy_props(out.get(), Frame) < 0)
     return FramePtr();
  // The description of the brightness would be passed on to the encoder:
  while (out->nb_side_data > 0)
        av_frame_remove_side_data(out.get(), out->side_data[0]->type);
  out->format = AV_PIX_FMT_YUV420P;
  out->width = Frame->width / scale & ~1;
  out->height = Frame->height / scale & ~1;
  out->colorspace = AVCOL_SPC_BT709;
  out->color_primaries = AVCOL_PRI_BT709;
  out->color_trc = AVCOL_TRC_BT709;
  out->color_range = AVCOL_RANGE_MPEG;
  if (av_frame_get_buffer(out.get(), 0) < 0)
     return FramePtr();
  const int rows = out->height / 2;
  AVFrame *o = out.get();
  const auto part = [=](int i) {
    const int from = rows * i / THREADS, to = rows * (i + 1) / THREADS;
    if (depth == 8)
       scale == 2 ? ConvertRows<2, uint8_t>(Frame, o, -2, from, to) : ConvertRows<1, uint8_t>(Frame, o, -2, from, to);
    else
       scale == 2 ? ConvertRows<2, uint16_t>(Frame, o, depth - 10, from, to) : ConvertRows<1, uint16_t>(Frame, o, depth - 10, from, to);
    };
  std::vector<std::thread> threads;
  threads.reserve(THREADS);
  for (int i = 1; i < THREADS; i++) {
      try {
         threads.emplace_back(part, i);
         }
      catch (const std::system_error &) { // too many threads
         part(i);
         }
      }
  part(0);
  for (std::thread &t : threads)
      t.join();
  return out;
}
