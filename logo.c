/*
 * logo.c: Finding pictures of a recording that show the channel's logo
 *
 * See the README file for copyright information and how to reach the author.
 */

#include "logo.h"
#include <math.h>
#include <stdlib.h>
#include <algorithm>
#include <functional>

#define MIN_PICTURES  8
#define MIN_CONTRAST 10    // change of brightness at an outline, logos may be translucent
#define MIN_PIXELS   60    // of a logo's outline
#define MIN_SHARE     0.4  // share of the pictures that have to show the logo
#define SIMILAR       0.7  // cosine of the angle between two directions
#define VISIBLE       0.5  // share of the outline that has to be found in a picture
#define UNIT        100    // length of an Outline

// The outermost pixels may contain garbage.
int LogoFinder::Left(int Corner)
{
  return Corner & 1 ? WIDTH - WIDTH / 50 - CORNER_WIDTH : WIDTH / 50;
}

int LogoFinder::Top(int Corner)
{
  return Corner & 2 ? HEIGHT - HEIGHT / 50 - CORNER_HEIGHT : HEIGHT / 50;
}

LogoFinder::Picture LogoFinder::Outlines(const uint8_t *Data, int Stride)
{
  Picture result(CORNERS * CORNER_SIZE);
  Outline *o = result.data();
  for (int c = 0; c < CORNERS; c++) {
      const int left = Left(c), top = Top(c);
      for (int y = top; y < top + CORNER_HEIGHT; y++) {
          const uint8_t *p = Data + y * Stride + left;
          for (int x = 0; x < CORNER_WIDTH; x++, p++, o++) {
              int dx = p[1] - p[-1], dy = p[Stride] - p[-Stride];
              if (abs(dx) + abs(dy) < MIN_CONTRAST)
                 continue;
              double length = sqrt(double(dx * dx + dy * dy));
              o->x = int8_t(lrint(dx * UNIT / length));
              o->y = int8_t(lrint(dy * UNIT / length));
              }
          }
      }
  return result;
}

void LogoFinder::Add(const uint8_t *Data, int Stride)
{
  pictures.push_back(Outlines(Data, Stride));
}

bool LogoFinder::Find(void)
{
  pixels.clear();
  logo.clear();
  if (pictures.size() < MIN_PICTURES)
     return false;
  double best = 0;
  for (int c = 0; c < CORNERS; c++) {
      // Directions that change from picture to picture cancel each other out.
      std::vector<float> share(CORNER_SIZE);
      std::vector<Outline> direction(CORNER_SIZE);
      for (int i = 0; i < CORNER_SIZE; i++) {
          int x = 0, y = 0;
          for (const Picture &p : pictures) {
              x += p[c * CORNER_SIZE + i].x;
              y += p[c * CORNER_SIZE + i].y;
              }
          double length = sqrt(double(x) * x + double(y) * y);
          if (length < MIN_SHARE * UNIT * pictures.size())
             continue;
          share[i] = float(length / UNIT / pictures.size());
          direction[i].x = int8_t(lrint(x * UNIT / length));
          direction[i].y = int8_t(lrint(y * UNIT / length));
          }
      // The black bars of a movie have a constant outline, too, but it is a long line.
      std::vector<int> rows(CORNER_HEIGHT), columns(CORNER_WIDTH);
      for (int i = 0; i < CORNER_SIZE; i++) {
          if (share[i] > 0) {
             rows[i / CORNER_WIDTH]++;
             columns[i % CORNER_WIDTH]++;
             }
          }
      std::vector<float> shares;
      for (int i = 0; i < CORNER_SIZE; i++) {
          if (rows[i / CORNER_WIDTH] > CORNER_WIDTH / 2 || columns[i % CORNER_WIDTH] > CORNER_HEIGHT * 2 / 3)
             share[i] = 0;
          else if (share[i] > 0)
             shares.push_back(share[i]);
          }
      if (shares.size() < MIN_PIXELS)
         continue;
      // A studio's scenery may be visible in many pictures, but the logo in even more.
      std::nth_element(shares.begin(), shares.begin() + MIN_PIXELS - 1, shares.end(), std::greater<float>());
      double s = shares[MIN_PIXELS - 1];
      if (s <= best)
         continue;
      best = s;
      pixels.clear();
      logo.clear();
      for (int i = 0; i < CORNER_SIZE; i++) {
          if (share[i] > 0 && share[i] >= s * 0.8) {
             pixels.push_back(c * CORNER_SIZE + i);
             logo.push_back(direction[i]);
             }
          }
      }
  return !pixels.empty();
}

double LogoFinder::Visible(const Picture &Picture) const
{
  if (pixels.empty())
     return 0;
  int n = 0;
  for (size_t i = 0; i < pixels.size(); i++) {
      const Outline &o = Picture[pixels[i]];
      if (o.x * logo[i].x + o.y * logo[i].y > SIMILAR * UNIT * UNIT)
         n++;
      }
  return double(n) / pixels.size();
}

bool LogoFinder::Shows(int Index) const
{
  return Visible(pictures[Index]) >= VISIBLE;
}

bool LogoFinder::Shows(const uint8_t *Data, int Stride) const
{
  return Visible(Outlines(Data, Stride)) >= VISIBLE;
}

double LogoFinder::Visible(const uint8_t *Data, int Stride, int &Background) const
{
  int64_t sum = 0;
  for (int i : pixels) {
      const int corner = i / CORNER_SIZE, y = i % CORNER_SIZE / CORNER_WIDTH, x = i % CORNER_WIDTH;
      sum += Data[(Top(corner) + y) * Stride + Left(corner) + x];
      }
  Background = pixels.empty() ? 0 : int(sum / int64_t(pixels.size()));
  return Visible(Outlines(Data, Stride));
}
