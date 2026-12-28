/*
 * session.h: A running stream of a channel or recording, and all of them together
 *
 * See the README file for copyright information and how to reach the author.
 */

#ifndef __VDRPILOT_SESSION_H
#define __VDRPILOT_SESSION_H

#include <atomic>
#include <chrono>
#include <map>
#include <set>
#include <thread>
#include <utility>
#include "audio.h"
#include "hls.h"
#include "recording.h"
#include "tsbuffer.h"
#include "video.h"

typedef std::chrono::steady_clock Clock;

// Delivers the TS packets of a channel, including a PAT and PMT.
class StreamSource {
public:
  virtual ~StreamSource() {}
  // Tunes and starts writing to Buffer. Error is a message for the user.
  virtual bool Start(TsBuffer &Buffer, std::string &Error) = 0;
  // Returns false if the source has been lost, e.g. in favor of a recording.
  virtual bool Alive(void) = 0;
};

class SourceFactory {
public:
  virtual ~SourceFactory() {}
  // Finds a channel by its number or ID. Key identifies it uniquely.
  virtual bool Resolve(const std::string &Channel, std::string &Key, std::string &Name) = 0;
  // Returns the number or ID of the channel VDR is tuned to, or an empty string.
  virtual std::string Current(void) = 0;
  virtual std::unique_ptr<StreamSource> Create(const std::string &Key, int Priority) = 0;
  // Only the packets of the channel's teletext. NULL if it has none.
  virtual std::unique_ptr<StreamSource> CreateTeletext(const std::string &, int) { return NULL; }
};

class Session {
public:
  const std::string id;
  const std::string key;
  const std::string name;
  std::set<std::string> clients; // protected by the SessionManager's mutex
private:
  struct Decoder {
    CodecPtr codec;
    int track = -1;             // index of the audio track, -1 for video
    std::unique_ptr<AudioTrack> audio;
    std::shared_ptr<Rendition> rendition;
    std::string label;
    std::string language;
    bool failed = false;
  };
  const PilotConfig config;
  const CodecReport codecs;
  TsBuffer buffer;
  std::unique_ptr<StreamSource> source;    // live TV
  std::unique_ptr<RecordingReader> reader; // recording, one of these two is set
  const int64_t length;         // of the recording, 90 kHz
  const int64_t segmentCount;   // of the recording
  std::mutex closeMutex;
  std::thread thread;
  std::atomic<bool> stopping{ false };
  std::atomic<bool> ended{ false };
  std::atomic<bool> lost{ false };
  std::atomic<int64_t> lastAccess;
  std::atomic<int64_t> lastProgress;
  mutable std::mutex mutex;     // protects the following members
  std::condition_variable changed;
  std::vector<std::shared_ptr<Rendition>> renditions;
  bool ready = false;           // set once the list of renditions is final enough to be published
  time_t startTime = 0;
  std::string error;
  // For recordings only. The transcoder starts at the segment a player asks for, and
  // stays a little ahead of it:
  std::atomic<int64_t> wanted{ -1 };    // segment at which the transcoder has to start again
  std::atomic<bool> suspended{ false }; // no player has asked for anything for a while
  bool running = false;
  int64_t runFirst = 0;         // segment at which the transcoder has started
  int64_t requested = 0;        // latest segment a player has asked for since then
  // Only used by the transcoder thread:
  std::map<int, Decoder> decoders;
  std::vector<std::pair<int, FramePtr>> early; // audio received before the first picture
  std::unique_ptr<VideoPipeline> pipeline;
  int videoStream = -1;
  bool radio = false;
  int clockStream = -1;
  bool started = false;
  int64_t begin = 0;            // stream time at which the output starts, 90 kHz
  int64_t clockStart = 0;       // stream time of the first picture that is read, 90 kHz
  std::map<std::string, std::unique_ptr<AudioTrack>> silent; // tracks without any sound here, by URI
  FramePtr lastPicture;
  int64_t offset = 0;           // broadcast time -> stream time, 90 kHz
  int64_t position = 0;         // time of the latest picture, 90 kHz
  int64_t step = 3600;          // duration of a picture, 90 kHz
  static int ReadCallback(void *Opaque, uint8_t *Buf, int Size);
  void Transcode(void);
  void TranscodeRecording(void);
  bool Interrupted(void) const { return stopping || wanted >= 0 || suspended; }
  bool WaitForPlayer(void);
  bool Finish(void);
  void FreeTranscoder(void);
  std::shared_ptr<Rendition> FindRendition(const std::string &Uri) const;
  int64_t LastSequence(void) const;
  bool FillAudio(void);
  bool Run(std::string &Error);
  bool HandlePacket(AVFormatContext *Input, AVPacket *Packet);
  bool OpenDecoder(const AVStream *Stream, Decoder &Decoder);
  bool HandleFrame(int Stream, Decoder &Decoder, AVFrame *Frame);
  bool HandleVideo(Decoder &Decoder, AVFrame *Frame);
  bool HandleAudio(int Stream, Decoder &Decoder, FramePtr Frame);
  bool Advance(int64_t &Pts);
  void StartClock(int64_t Pts);
  void CheckReady(void);
  std::string FailureReason(void) const;
public:
  Session(const std::string &Id, const std::string &Key, const std::string &Name, const PilotConfig &Config, const CodecReport &Codecs, std::unique_ptr<StreamSource> Source, std::unique_ptr<RecordingReader> Reader = nullptr);
  ~Session();
  bool Start(std::string &Error);
  void Close(void); // releases the tuner and stops transcoding, must not be in the manager's list any more
  void Touch(void) { lastAccess = Clock::now().time_since_epoch().count(); }
  double IdleSeconds(void) const { return Since(lastAccess); }
  static double Since(int64_t Ticks) { return std::chrono::duration<double>(Clock::now().time_since_epoch() - Clock::duration(Ticks)).count(); }
  // Ended, lost its tuner, or got no more data. Reason is set in this case.
  bool Dead(std::string &Reason);
  bool IsRecording(void) const { return reader != nullptr; }
  // Stops transcoding a recording nobody has asked for lately, e.g. while it is paused.
  // It continues with the next request. Returns false if there is nothing to stop.
  bool Suspend(void);
  // True if VDR has taken away the source, which makes it worth trying again.
  bool Lost(void) const { return lost; }
  uint64_t Scrambled(void) const { return buffer.Scrambled(); }
  // Waits until the stream can be played. Decryption may take a while to start,
  // so there is more time if encrypted data has been received.
  int SegmentSeconds(void) const { return config.segmentSeconds; }
  bool WaitReady(int Seconds, int SecondsIfScrambled, std::string &Error);
  std::string MasterPlaylist(const std::string &Prefix) const;
  std::string MediaPlaylist(const std::string &Uri) const; // empty = not found
  // Segments of a recording are made on demand, so this may take a moment.
  SegmentData GetSegment(const std::string &Uri, int64_t Sequence);
  std::string StatusJson(void) const;
};

class SessionManager {
private:
  SourceFactory &factory;
  mutable std::mutex mutex;     // protects config, sessions
  PilotConfig config;
  std::map<std::string, std::shared_ptr<Session>> sessions; // by id
  bool shutdown = false;
  std::mutex startMutex;        // sessions are started one after the other
  std::mutex probeMutex;        // protects the following members
  std::string probedFor;
  std::shared_ptr<const CodecReport> report;
  std::thread reaper;
  std::condition_variable wakeup;
  void Reap(void);
  typedef std::function<std::shared_ptr<Session>(PilotConfig Config, const CodecReport &Codecs)> Creator;
  std::shared_ptr<Session> Enter(const std::string &Key, const std::string &Name, const std::string &Client, Creator Create, int &Status, std::string &Code, std::string &Error, bool &Lost);
  std::shared_ptr<Session> TryOpen(const std::string &Channel, const std::string &Client, int &Status, std::string &Code, std::string &Error, bool &Lost);
public:
  explicit SessionManager(SourceFactory &Factory);
  ~SessionManager();
  void SetConfig(const PilotConfig &Config);
  PilotConfig Config(void) const;
  void Start(void);
  void Stop(void);              // closes all sessions
  std::shared_ptr<const CodecReport> Codecs(void); // probes on first use
  // Returns a playable session, or NULL with an HTTP status, code and message.
  std::shared_ptr<Session> Open(const std::string &Channel, const std::string &Client, int &Status, std::string &Code, std::string &Error);
  // The same for a recording. Every client gets a stream of its own, with its own position.
  std::shared_ptr<Session> OpenRecording(const std::string &Directory, const std::string &Name, double FramesPerSecond, const std::string &Client, int &Status, std::string &Code, std::string &Error);
  std::shared_ptr<Session> Find(const std::string &Id) const;
  void Leave(const std::string &Client); // closes sessions nobody else is using
  int Count(void) const;
  struct Info {
    std::string key, name;    // the key of a channel is its ID
    bool recording;
    int clients;
  };
  std::vector<Info> List(void) const;
  std::string StatusJson(void);
};

std::string JsonString(const std::string &s);
// A track's name for the user and the short form of its language, if known.
void AudioName(const char *Code, AVCodecID Codec, int Track, std::string &Name, std::string &Language);
// Replaces everything that isn't valid UTF-8.
std::string ValidUtf8(const std::string &s);

#endif //__VDRPILOT_SESSION_H
