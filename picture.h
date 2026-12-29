/*
 * picture.h: Still pictures of a channel, including VDR's on screen display
 *
 * See the README file for copyright information and how to reach the author.
 */

#ifndef __VDRPILOT_PICTURE_H
#define __VDRPILOT_PICTURE_H

#include <atomic>
#include <functional>
#include "recording.h"
#include "session.h"

// The visible part of the on screen display and its position on the screen.
struct OsdImage {
  int screenWidth = 0, screenHeight = 0;
  int left = 0, top = 0, width = 0, height = 0;
  std::vector<uint32_t> argb; // width * height pixels
};

// Reduces the size to at most 1920x1080 and keeps the aspect ratio. Values up to 0
// mean "not given".
void LimitPictureSize(int &Width, int &Height);

// Creates a JPEG picture. Both Frame and Osd may be NULL.
bool RenderPicture(const AVFrame *Frame, const OsdImage *Osd, int Width, int Height, int Quality, std::string &Jpeg, std::string &Error);

// Returns the first key frame at the reader's position.
FramePtr NextKeyFrame(RecordingReader &Reader, std::string &Error);

// Scales a picture for LogoFinder.
FramePtr ToLogoSize(const AVFrame *Frame);

// Decodes a picture of a recording at or before the given position in ms, or from a
// random one in the middle part if it is negative. The latter shows the channel's logo,
// if there is one, to avoid commercials. Returns the actual position.
FramePtr RecordingPicture(const std::string &Directory, double FramesPerSecond, const std::atomic<bool> &Stop, int64_t &Position, std::string &Error);

// Creates a short H.264 video without sound as an MP4 file. It begins with the picture
// that RecordingPicture() returns for the same position.
bool RecordingClip(const std::string &Directory, double FramesPerSecond, int64_t Position, int Seconds, int Width, const VideoEncoder &Encoder, const std::atomic<bool> &Stop, std::string &Mp4, std::string &Error);

// Receives the current channel for as long as somebody asks for pictures. It
// does so with the lowest priority, and only decodes the key frames.
class PictureGrabber {
public:
  typedef std::function<bool(OsdImage &Osd)> OsdCallback; // returns false if there is no OSD
private:
  SourceFactory &factory;
  OsdCallback osd;
  std::mutex renderMutex;     // for the following two members
  std::condition_variable rendered;
  int rendering = 0;          // number of pictures being created
  std::mutex mutex;           // protects the following members
  std::condition_variable changed;
  std::thread worker;
  bool stopping = false;
  std::string requested;      // empty = follow the current channel
  Clock::time_point lastRequest;
  std::string frameKey;       // the channel 'frame' and 'error' belong to
  FramePtr frame;
  Clock::time_point frameTime;
  std::string error, errorCode;
  bool scrambled = false;
  // Only used by the worker thread:
  TsBuffer *buffer = NULL;
  StreamSource *source = NULL;
  std::string key;
  Clock::time_point lastCheck;
  bool finished = false;      // stop reading, even if FFmpeg tries again
  static int ReadCallback(void *Opaque, uint8_t *Buf, int Size);
  bool ResolveKey(const std::string &Channel, std::string &Key);
  bool Wanted(void);          // false if the worker has to stop receiving 'key'
  void Work(void);
  void Receive(void);
  void Decode(void);
  void Fail(const std::string &Code, const std::string &Message);
public:
  PictureGrabber(SourceFactory &Factory, OsdCallback Osd);
  ~PictureGrabber();
  void Stop(void);
  // Channel may be empty for the current one. Without Width and Height the
  // picture has the size of the broadcast. Returns an empty string and sets an
  // HTTP status, code and message in case of an error.
  std::string Grab(const std::string &Channel, int Width, int Height, int Quality, int &Status, std::string &Code, std::string &Error);
};

#endif //__VDRPILOT_PICTURE_H
