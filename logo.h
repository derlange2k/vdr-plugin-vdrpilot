/*
 * logo.h: Finding pictures of a recording that show the channel's logo
 *
 * See the README file for copyright information and how to reach the author.
 */

#ifndef __VDRPILOT_LOGO_H
#define __VDRPILOT_LOGO_H

#include <stdint.h>
#include <vector>

// Commercials are broadcast without the channel's logo. Nothing is known about the logo
// itself, but its outline is at the same place in most of the pictures, while everything
// else in the corners of the screen changes from one scene to the next.
class LogoFinder {
public:
  // All pictures have to be scaled to this size, 8 bits brightness per pixel.
  static const int WIDTH = 960;
  static const int HEIGHT = 540;
private:
  static const int CORNERS = 4;
  static const int CORNER_WIDTH = WIDTH * 28 / 100;
  static const int CORNER_HEIGHT = HEIGHT * 26 / 100;
  static const int CORNER_SIZE = CORNER_WIDTH * CORNER_HEIGHT;
  struct Outline { // direction of the brightness change, or 0/0 where there is none
    int8_t x, y;
  };
  typedef std::vector<Outline> Picture; // all corners, one after the other
  std::vector<Picture> pictures;
  std::vector<int> pixels;     // the logo's outline, as indexes for Picture
  std::vector<Outline> logo;   // the direction at each of these pixels
  static int Left(int Corner);
  static int Top(int Corner);
  static Picture Outlines(const uint8_t *Data, int Stride);
  double Visible(const Picture &Picture) const; // 0...1
public:
  void Add(const uint8_t *Data, int Stride);
  int Pictures(void) const { return int(pictures.size()); }
  // To be called after some pictures have been added. Returns false if there is no logo.
  bool Find(void);
  // Whether the logo can be seen in one of the added pictures, or in another one.
  bool Shows(int Index) const;
  bool Shows(const uint8_t *Data, int Stride) const;
  // The part of the logo's outline that is visible, 0...1. Background is the average
  // brightness there: a white logo can't be seen on a white background.
  double Visible(const uint8_t *Data, int Stride, int &Background) const;
};

#endif //__VDRPILOT_LOGO_H
