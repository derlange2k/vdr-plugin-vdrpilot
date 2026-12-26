/*
 * hdr.h: Converting HDR and wide color pictures for normal screens
 *
 * See the README file for copyright information and how to reach the author.
 */

#ifndef __VDRPILOT_HDR_H
#define __VDRPILOT_HDR_H

#include <vector>
#include "avcompat.h"

// UHD channels use the BT.2020 colors, many of them with a high dynamic range (HLG or PQ).
// Without a conversion they would look pale and too dark, because the streams and pictures
// are BT.709 with 8 bits. FFmpeg's own filters for this are too slow or not always there.
class HdrConverter {
private:
  static const int POINTS = 33; // of the table in each direction
  struct Color {
    uint16_t y, cb, cr, unused; // 8 bits plus 6 bits fraction
  };
  int transfer = -1;
  int range = -1;
  std::vector<Color> table; // [y][cb][cr]
  void BuildTable(void);
  template<int Scale, class Sample> void ConvertRows(const AVFrame *In, AVFrame *Out, int Shift, int From, int To) const;
public:
  static bool Needed(const AVFrame *Frame);
  // Returns a new picture with BT.709 colors, UHD is reduced to half the width and height.
  // To be called if Needed(). Returns NULL if there is not enough memory.
  FramePtr Convert(const AVFrame *Frame);
};

#endif //__VDRPILOT_HDR_H
