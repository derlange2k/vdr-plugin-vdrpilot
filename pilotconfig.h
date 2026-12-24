/*
 * pilotconfig.h: Settings shared by all parts of the vdrpilot plugin
 *
 * See the README file for copyright information and how to reach the author.
 *
 * Everything except vdrpilot.c and vdrsource.c is independent of VDR, so the
 * streaming core can be tested without a tuner (see test/pilot-test.c).
 */

#ifndef __VDRPILOT_CONFIG_H
#define __VDRPILOT_CONFIG_H

#include <stdint.h>
#include <string>
#include <vector>

struct LadderStep {
  int height;
  int kbps;
};

struct PilotConfig {
  int port = 3080;
  int priority = -1;        // VDR receiver priority (-1 = never disturb live TV or recordings)
  int segmentSeconds = 1;   // length of one HLS segment
  int windowSeconds = 60;   // how much of the stream can be rewound
  int maxVariants = 0;      // number of quality levels, 0 = automatic
  int maxHeight = 0;        // highest picture height, 0 = automatic
  int fullFrameRate = 0;    // 0 = automatic, 1 = off (25 fps), 2 = on (50 fps)
  int audioKbps = 128;
  int maxSessions = 2;      // channels that may be streamed at the same time
  int idleSeconds = 20;     // a session without any request for this long is closed
  std::string encoder = "auto"; // auto, h264_vaapi, h264_nvenc, ...
  std::string device;       // VAAPI render node, empty = automatic
  std::vector<LadderStep> ladder = {
    { 1080, 6000 }, { 720, 3500 }, { 576, 2000 }, { 432, 1100 }, { 360, 600 }
  };
};

enum { PLOG_ERROR, PLOG_INFO, PLOG_DEBUG };

// Writes to syslog; the test program additionally mirrors it to stderr.
void PilotLog(int Level, const char *Format, ...) __attribute__((format(printf, 2, 3)));
extern bool PilotLogToStderr;

// Formats a number with a decimal point. VDR sets the user's locale, so that
// printf("%.3f") may write a comma, which breaks playlists and JSON.
std::string Decimal(double Value, int Digits);

#endif //__VDRPILOT_CONFIG_H
