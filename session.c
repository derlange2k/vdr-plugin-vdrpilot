/*
 * session.c: A running stream of a channel or recording, and all of them together
 *
 * See the README file for copyright information and how to reach the author.
 */

#include "session.h"
#include <inttypes.h>
#include <stdio.h>
#include <time.h>
#include <algorithm>
#include <random>
#include <utility>

#define MAX_AUDIO_TRACKS 6
#define SECOND 90000
#define SCRAMBLED_TIMEOUT 40 // seconds to wait for an encrypted channel, players give up after about 60
#define START_SEGMENTS 3 // players keep this distance to the end of a live playlist, and stall with less
#define RECORDING_SEGMENT 2 // seconds, playlists of recordings list all segments, so these are a little longer
#define RECORDING_WINDOW 70 // seconds of a recording that are kept in memory
#define RECORDING_AHEAD 10 // segments to be made in advance
#define RECORDING_NEAR 15 // segments to wait for, instead of starting again at another position
#define RECORDING_IDLE 60 // seconds without a request until transcoding is suspended
#define RECORDING_MAX_IDLE (4 * 3600) // seconds a recording may be paused
#define RECORDING_TIMEOUT 25 // seconds to wait for a segment
#define MAX_PADDING 30 // seconds to be added if a recording is shorter than its index says

std::string JsonString(const std::string &s)
{
  std::string r = "\"";
  for (unsigned char c : s) {
      if (c == '"' || c == '\\') {
         r += '\\';
         r += char(c);
         }
      else if (c < 0x20) {
         char b[8];
         snprintf(b, sizeof(b), "\\u%04x", c);
         r += b;
         }
      else
         r += char(c);
      }
  return r + "\"";
}

std::string ValidUtf8(const std::string &s)
{
  std::string r;
  r.reserve(s.size());
  for (size_t i = 0; i < s.size(); ) {
      unsigned char c = s[i];
      size_t n = c < 0x80 ? 1 : c >= 0xC2 && c < 0xE0 ? 2 : c >= 0xE0 && c < 0xF0 ? 3 : c >= 0xF0 && c < 0xF5 ? 4 : 0;
      bool valid = n > 0 && i + n <= s.size();
      for (size_t j = 1; valid && j < n; j++)
          valid = (s[i + j] & 0xC0) == 0x80;
      if (valid && n > 2) { // overlong forms, surrogates and values above U+10FFFF
         unsigned char d = s[i + 1];
         valid = !(c == 0xE0 && d < 0xA0) && !(c == 0xED && d >= 0xA0) && !(c == 0xF0 && d < 0x90) && !(c == 0xF4 && d >= 0x90);
         }
      if (valid)
         r.append(s, i, n);
      else
         r += "\xEF\xBF\xBD"; // U+FFFD
      i += valid ? n : 1;
      }
  return r;
}

static std::string JsonList(const std::vector<std::string> &List)
{
  std::string r = "[";
  for (const std::string &s : List)
      r += (r.size() > 1 ? "," : "") + JsonString(s);
  return r + "]";
}

// DVB uses three letter codes, HLS wants the shortest form. Broadcasters use
// "mis", "mul" and "qaa"... for things like audio description or original sound.
void AudioName(const char *Code, AVCodecID Codec, int Track, std::string &Name, std::string &Language)
{
  static const struct { const char *code; const char *tag; const char *name; } Languages[] = {
    { "deu", "de", "Deutsch" }, { "ger", "de", "Deutsch" }, { "eng", "en", "English" },
    { "fra", "fr", "Français" }, { "fre", "fr", "Français" }, { "ita", "it", "Italiano" },
    { "spa", "es", "Español" }, { "esl", "es", "Español" }, { "nld", "nl", "Nederlands" }, { "dut", "nl", "Nederlands" },
    { "pol", "pl", "Polski" }, { "tur", "tr", "Türkçe" }, { "por", "pt", "Português" }, { "dan", "da", "Dansk" },
    { "swe", "sv", "Svenska" }, { "nor", "no", "Norsk" }, { "fin", "fi", "Suomi" }, { "rus", "ru", "Русский" },
    { "ces", "cs", "Čeština" }, { "cze", "cs", "Čeština" },
    };
  std::string code = Code ? std::string(Code).substr(0, 3) : "";
  Name = "Audio " + std::to_string(Track + 1);
  for (auto &l : Languages) {
      if (code == l.code) {
         Name = l.name;
         Language = l.tag;
         }
      }
  if (Codec == AV_CODEC_ID_AC3 || Codec == AV_CODEC_ID_EAC3)
     Name += " (Dolby)";
}

// --- Session ---------------------------------------------------------------

// A very short rest isn't worth a segment of its own.
static int64_t SegmentCount(const RecordingReader *Reader, int SegmentSeconds)
{
  if (!Reader)
     return 0;
  int64_t segment = SegmentSeconds * int64_t(SECOND);
  return std::max<int64_t>(1, (Reader->Length() + segment - SECOND / 2) / segment);
}

Session::Session(const std::string &Id, const std::string &Key, const std::string &Name, const PilotConfig &Config, const CodecReport &Codecs, std::unique_ptr<StreamSource> Source, std::unique_ptr<RecordingReader> Reader)
:id(Id)
,key(Key)
,name(Name)
,config(Config)
,codecs(Codecs)
,source(std::move(Source))
,reader(std::move(Reader))
,length(reader ? std::min(reader->Length(), SegmentCount(reader.get(), Config.segmentSeconds) * Config.segmentSeconds * SECOND) : 0)
,segmentCount(SegmentCount(reader.get(), Config.segmentSeconds))
{
  Touch();
  lastProgress = lastAccess.load();
}

Session::~Session()
{
  Close();
}

void Session::Close(void)
{
  std::lock_guard<std::mutex> lock(closeMutex);
  {
    std::lock_guard<std::mutex> lock(mutex);
    stopping = true;
    changed.notify_all();
  }
  source.reset(); // detaches from the device, there are no calls to buffer.Put() after this
  buffer.Close();
  if (thread.joinable())
     thread.join();
}

bool Session::Start(std::string &Error)
{
  if (reader) {
     wanted = 0;
     thread = std::thread(&Session::TranscodeRecording, this);
     return true;
     }
  if (!source->Start(buffer, Error))
     return false;
  thread = std::thread(&Session::Transcode, this);
  return true;
}

int Session::ReadCallback(void *Opaque, uint8_t *Buf, int Size)
{
  Session *s = (Session *)Opaque;
  if (s->reader && s->Interrupted())
     return AVERROR_EOF;
  int n = s->reader ? s->reader->Read(Buf, Size) : s->buffer.Get(Buf, Size);
  return n > 0 ? n : AVERROR_EOF;
}

void Session::Transcode(void)
{
  std::string e;
  if (!Run(e) && !stopping)
     PilotLog(PLOG_ERROR, "stream of '%s' failed: %s", name.c_str(), e.c_str());
  FreeTranscoder();
  std::lock_guard<std::mutex> lock(mutex);
  error = e.empty() ? "the stream has ended" : e;
  ended = true;
  changed.notify_all();
}

// Done right after use, because GPUs allow only a limited number of encoders.
void Session::FreeTranscoder(void)
{
  pipeline.reset();
  decoders.clear();
  silent.clear();
  early.clear();
  lastPicture.reset();
  videoStream = clockStream = -1;
  started = false;
}

void Session::TranscodeRecording(void)
{
  std::string e;
  std::unique_lock<std::mutex> lock(mutex);
  while (!stopping) {
        changed.wait(lock, [this] { return stopping || wanted >= 0; });
        if (stopping)
           break;
        runFirst = requested = wanted;
        wanted = -1;
        suspended = false;
        running = true;
        for (auto &r : renditions)
            r->Reset();
        lock.unlock();
        begin = runFirst * config.segmentSeconds * SECOND;
        clockStart = reader->Seek(begin);
        bool ok = false;
        if (clockStart < 0)
           e = "can't read the recording's files";
        else
           ok = Run(e) && (Interrupted() || Finish());
        FreeTranscoder();
        lock.lock();
        running = false;
        if (suspended) {
           for (auto &r : renditions)
               r->Clear();
           }
        if (!ok && !Interrupted()) {
           PilotLog(PLOG_ERROR, "stream of '%s' failed: %s", name.c_str(), e.c_str());
           break;
           }
        if (ok && !Interrupted() && !ready) { // a very short recording
           ready = !renditions.empty();
           for (auto &r : renditions)
               ready &= r->Ready();
           if (!ready) {
              e = "the recording contains neither picture nor sound that can be decoded";
              break;
              }
           }
        changed.notify_all();
        }
  error = e.empty() ? "the stream has ended" : e;
  ended = true;
  changed.notify_all();
}

// Keeps the transcoder from making the whole recording at once.
bool Session::WaitForPlayer(void)
{
  std::unique_lock<std::mutex> lock(mutex);
  changed.wait(lock, [this] { return Interrupted() || LastSequence() < requested + RECORDING_AHEAD; });
  return !Interrupted();
}

// At the end of a recording. The playlist has promised a certain length, so make sure
// that all of its segments exist.
bool Session::Finish(void)
{
  if (pipeline && lastPicture) {
     for (int64_t end = std::min(length, position + MAX_PADDING * SECOND); position + step < end && !Interrupted(); ) {
         position += step;
         lastPicture->pts = position;
         if (!pipeline->Push(lastPicture.get()))
            return false;
         }
     if (!pipeline->Flush())
        return false;
     }
  position = std::min(length, std::max(begin, position + step));
  for (auto &d : decoders) {
      if (d.second.audio && !d.second.audio->FillUntil(position))
         return false;
      }
  for (auto &s : silent) {
      if (!s.second->FillUntil(position))
         return false;
      }
  for (auto &r : renditions)
      r->Finish(position);
  return true;
}

// The caller must hold the mutex, except for the transcoder thread.
std::shared_ptr<Rendition> Session::FindRendition(const std::string &Uri) const
{
  for (auto &r : renditions) {
      if (r->uri == Uri)
         return r;
      }
  return nullptr;
}

// The caller must hold the mutex. The first rendition is a video if there is one.
int64_t Session::LastSequence(void) const
{
  return renditions.empty() ? -1 : renditions.front()->LastSequence();
}

bool Session::Suspend(void)
{
  std::lock_guard<std::mutex> lock(mutex);
  if (!reader || suspended || !ready)
     return false;
  suspended = true;
  if (!running) {
     for (auto &r : renditions)
         r->Clear();
     }
  changed.notify_all();
  return true;
}

bool Session::Run(std::string &Error)
{
  Error = "transcoding failed, see the VDR log";
  const int size = 188 * 64;
  AVIOContext *io = avio_alloc_context((uint8_t *)av_malloc(size), size, 0, this, ReadCallback, NULL, NULL);
  AVFormatContext *input = avformat_alloc_context();
  input->pb = io;
  input->flags |= AVFMT_FLAG_CUSTOM_IO;
#if LIBAVFORMAT_VERSION_MAJOR >= 59
  const AVInputFormat *format = av_find_input_format("mpegts");
#else
  AVInputFormat *format = av_find_input_format("mpegts");
#endif
  int r = format ? avformat_open_input(&input, NULL, format, NULL) : AVERROR_DEMUXER_NOT_FOUND;
  bool ok = r >= 0;
  if (!ok)
     Error = "can't read the broadcast stream: " + AvError(r);
  else {
     // The decoders get everything they need from the stream itself, so the slow
     // avformat_find_stream_info() isn't necessary - this makes zapping faster.
     radio = true;
     for (unsigned i = 0; i < input->nb_streams; i++)
         radio &= input->streams[i]->codecpar->codec_type != AVMEDIA_TYPE_VIDEO;
     PacketPtr packet(av_packet_alloc());
     while (!stopping && (!reader || WaitForPlayer()) && (r = av_read_frame(input, packet.get())) >= 0) {
           ok = HandlePacket(input, packet.get());
           av_packet_unref(packet.get());
           if (!ok)
              break;
           if (reader && started && position >= length + 2 * SECOND) // sound comes later than the picture
              break;
           }
     if (ok)
        Error = "";
     avformat_close_input(&input);
     }
  av_freep(&io->buffer);
  avio_context_free(&io);
  return ok;
}

bool Session::OpenDecoder(const AVStream *Stream, Decoder &Decoder)
{
  const AVCodecParameters *par = Stream->codecpar;
  const AVCodec *codec = avcodec_find_decoder(par->codec_id);
  if (!codec) {
     PilotLog(PLOG_ERROR, "'%s': this FFmpeg has no decoder for %s", name.c_str(), avcodec_get_name(par->codec_id));
     return false;
     }
  Decoder.codec.reset(avcodec_alloc_context3(codec));
  avcodec_parameters_to_context(Decoder.codec.get(), par);
  Decoder.codec->pkt_timebase = Stream->time_base;
  Decoder.codec->thread_count = par->codec_type == AVMEDIA_TYPE_VIDEO ? 4 : 1;
  Decoder.codec->log_level_offset = AV_LOG_DEBUG - AV_LOG_ERROR; // reception errors are not worth a message each
  if (avcodec_open2(Decoder.codec.get(), codec, NULL) < 0)
     return false;
  PilotLog(PLOG_DEBUG, "'%s': decoding %s", name.c_str(), avcodec_get_name(par->codec_id));
  return true;
}

bool Session::HandlePacket(AVFormatContext *Input, AVPacket *Packet)
{
  const AVStream *stream = Input->streams[Packet->stream_index];
  AVMediaType type = stream->codecpar->codec_type;
  if (stream->codecpar->codec_id == AV_CODEC_ID_NONE)
     return true;
  if (type == AVMEDIA_TYPE_VIDEO) {
     if (videoStream < 0)
        videoStream = Packet->stream_index;
     if (radio || Packet->stream_index != videoStream)
        return true;
     // A recording is read from an independent picture whose time is known. Others may
     // precede it when displayed, but these can't be decoded:
     if (reader && !started && Packet->pts != AV_NOPTS_VALUE) {
        StartClock(av_rescale_q(Packet->pts, stream->time_base, TIMEBASE_90K));
        position--;
        }
     }
  else if (type != AVMEDIA_TYPE_AUDIO)
     return true;
  auto it = decoders.find(Packet->stream_index);
  if (it == decoders.end()) {
     int tracks = 0;
     for (auto &d : decoders)
         tracks += d.second.track >= 0;
     if (type == AVMEDIA_TYPE_AUDIO && tracks >= MAX_AUDIO_TRACKS)
        return true;
     Decoder &d = decoders[Packet->stream_index];
     if (type == AVMEDIA_TYPE_AUDIO) {
        // Keep the order in which the station lists its tracks:
        d.track = 0;
        for (int i = 0; i < Packet->stream_index; i++)
            d.track += Input->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO;
        AVDictionaryEntry *e = av_dict_get(stream->metadata, "language", NULL, 0);
        AudioName(e ? e->value : NULL, stream->codecpar->codec_id, d.track, d.label, d.language);
        }
     d.failed = !OpenDecoder(stream, d);
     if (d.failed && type == AVMEDIA_TYPE_VIDEO)
        return false;
     it = decoders.find(Packet->stream_index);
     }
  Decoder &d = it->second;
  if (d.failed)
     return true;
  int r = avcodec_send_packet(d.codec.get(), Packet);
  if (r < 0 && r != AVERROR(EAGAIN))
     return true; // damaged data, go on with the next packet
  for (;;) {
      FramePtr frame(av_frame_alloc());
      if (avcodec_receive_frame(d.codec.get(), frame.get()) < 0)
         return true;
      frame->pts = frame->best_effort_timestamp;
      if (frame->pts != AV_NOPTS_VALUE)
         frame->pts = av_rescale_q(frame->pts, stream->time_base, TIMEBASE_90K);
      bool ok = d.track < 0 ? HandleVideo(d, frame.get()) : HandleAudio(Packet->stream_index, d, std::move(frame));
      if (!ok)
         return false;
      }
}

void Session::StartClock(int64_t Pts)
{
  offset = clockStart - Pts;
  position = clockStart;
  started = true;
  std::lock_guard<std::mutex> lock(mutex);
  startTime = time(NULL);
}

// Maps a time stamp of the clock stream (video, or the first audio track of a
// radio station) to stream time. Skips over interruptions, so that the stream
// time always runs continuously. Returns false if the frame is to be dropped.
bool Session::Advance(int64_t &Pts)
{
  if (!started) {
     if (Pts == AV_NOPTS_VALUE)
        return false;
     StartClock(Pts);
     Pts = clockStart;
     return true;
     }
  int64_t t = Pts == AV_NOPTS_VALUE ? position + step : Pts + offset;
  if (t > position + SECOND || t < position - SECOND) {
     PilotLog(PLOG_DEBUG, "'%s': time stamps jump by %.1f s", name.c_str(), double(t - position) / SECOND);
     offset += position + step - t;
     t = position + step;
     }
  if (t <= position)
     return false;
  position = t;
  Pts = t;
  return true;
}

bool Session::HandleVideo(Decoder &Decoder, AVFrame *Frame)
{
  if (!Advance(Frame->pts))
     return true;
  if (reader && (Frame->pts < begin || Frame->pts >= length))
     return true;
  if (!pipeline) {
     AVRational fps = Decoder.codec->framerate;
     if (fps.num > 0 && fps.den > 0)
        step = av_rescale(SECOND, fps.den, fps.num);
     std::vector<VideoVariant> variants = SelectVariants(config, codecs.video, Frame->height, fps);
     std::vector<std::shared_ptr<Rendition>> list;
     for (size_t i = 0; i < variants.size(); i++) {
         if (auto r = FindRendition("v" + std::to_string(i))) { // the transcoder of a recording was started again
            list.push_back(r);
            variants[i] = r->video;
            continue;
            }
         auto r = std::make_shared<Rendition>(true, "v" + std::to_string(i), config, mutex, changed);
         r->video = variants[i];
         list.push_back(r);
         PilotLog(PLOG_INFO, "'%s': %dx%d -> %dx%d, %.4g fps, %d kbit/s (%s)", name.c_str(), Frame->width, Frame->height,
                  variants[i].width, variants[i].height, av_q2d(variants[i].fps), variants[i].kbps, codecs.video.name.c_str());
         }
     bool again = !renditions.empty() && renditions.front()->isVideo;
     pipeline.reset(new VideoPipeline(codecs.video, variants, config.segmentSeconds, [list](int Variant, AVPacket *Packet, const AVCodecContext *Encoder) {
       list[Variant]->Write(Packet, Encoder);
       }, begin));
     if (!again) {
        std::lock_guard<std::mutex> lock(mutex);
        renditions.insert(renditions.begin(), list.begin(), list.end());
        }
     }
  if (!pipeline->Push(Frame))
     return false;
  if (reader)
     lastPicture.reset(av_frame_clone(Frame));
  if (!early.empty()) {
     std::vector<std::pair<int, FramePtr>> frames;
     frames.swap(early);
     for (auto &f : frames) {
         if (!HandleAudio(f.first, decoders[f.first], std::move(f.second)))
            return false;
         }
     }
  if (!FillAudio())
     return false;
  CheckReady();
  return true;
}

bool Session::FillAudio(void)
{
  // Audio is normally received up to one second after the picture it belongs to.
  const int64_t until = position - 3 * SECOND;
  for (auto &d : decoders) {
      if (d.second.audio && !d.second.audio->FillUntil(until))
         return false;
      }
  if (!reader || until < begin)
     return true;
  // Players know the tracks from where they have started, so all of them have to exist
  // in the entire recording. Only this thread changes 'renditions'.
  for (auto &r : renditions) {
      bool used = r->isVideo || silent.count(r->uri);
      for (auto &d : decoders)
          used |= d.second.rendition == r;
      if (!used) {
         std::unique_ptr<AudioTrack> track(new AudioTrack([r](AVPacket *Packet, const AVCodecContext *Encoder) { r->Write(Packet, Encoder); }));
         if (!track->Open(codecs.audioEncoder, config.audioKbps, begin))
            return false;
         silent[r->uri] = std::move(track);
         }
      }
  for (auto &s : silent) {
      if (!s.second->FillUntil(until))
         return false;
      }
  return true;
}

bool Session::HandleAudio(int Stream, Decoder &Decoder, FramePtr Frame)
{
  if (radio) {
     if (clockStream < 0)
        clockStream = Stream;
     if (Stream == clockStream) {
        step = av_rescale(Frame->nb_samples, SECOND, std::max(1, Frame->sample_rate));
        if (!Advance(Frame->pts))
           return true;
        }
     else if (!started)
        return true;
     else if (Frame->pts != AV_NOPTS_VALUE)
        Frame->pts += offset;
     }
  else if (!started) {
     if (Frame->pts != AV_NOPTS_VALUE)
        early.push_back(std::make_pair(Stream, std::move(Frame)));
     if (early.size() > 1000) // sound may be decrypted long before the picture
        early.erase(early.begin(), early.begin() + 500);
     return true;
     }
  else if (Frame->pts != AV_NOPTS_VALUE)
     Frame->pts += offset;
  if (Frame->pts != AV_NOPTS_VALUE) {
     if (Frame->pts < begin || (reader && Frame->pts >= length) || Frame->pts > position + 5 * SECOND || Frame->pts < position - 5 * SECOND)
        return true; // before the start, or next to an interruption
     }
  else if (!Decoder.audio)
     return true;
  if (!Decoder.audio && reader) {
     if (auto r = FindRendition("a" + std::to_string(Decoder.track))) { // the transcoder was started again
        auto s = silent.find(r->uri);
        if (s != silent.end()) {
           Decoder.audio = std::move(s->second);
           silent.erase(s);
           }
        else {
           Decoder.audio.reset(new AudioTrack([r](AVPacket *Packet, const AVCodecContext *Encoder) { r->Write(Packet, Encoder); }));
           if (!Decoder.audio->Open(codecs.audioEncoder, config.audioKbps, begin))
              return false;
           }
        Decoder.rendition = r;
        }
     else if (ready) { // too late, players already have the list of tracks
        Decoder.failed = true;
        return true;
        }
     }
  if (!Decoder.audio) {
     const int64_t segment = config.segmentSeconds * SECOND;
     auto r = std::make_shared<Rendition>(false, "a" + std::to_string(Decoder.track), config, mutex, changed);
     r->name = Decoder.label;
     r->language = Decoder.language;
     std::unique_ptr<AudioTrack> track(new AudioTrack([r](AVPacket *Packet, const AVCodecContext *Encoder) { r->Write(Packet, Encoder); }));
     if (!track->Open(codecs.audioEncoder, config.audioKbps, reader ? begin : Frame->pts / segment * segment))
        return false;
     Decoder.audio = std::move(track);
     Decoder.rendition = r;
     std::lock_guard<std::mutex> lock(mutex);
     // Names have to be unique within the group:
     int same = 1;
     for (auto &o : renditions)
         same += !o->isVideo && (o->name == r->name || o->name.compare(0, r->name.size() + 1, r->name + " ") == 0);
     if (same > 1)
        r->name += " " + std::to_string(same);
     auto pos = std::find_if(renditions.begin(), renditions.end(), [&](const std::shared_ptr<Rendition> &o) { return !o->isVideo && o->uri > r->uri; });
     renditions.insert(pos, r);
     }
  if (!Decoder.audio->Push(Frame.get()))
     return false;
  if (radio) {
     if (!FillAudio())
        return false;
     CheckReady();
     }
  return true;
}

void Session::CheckReady(void)
{
  std::lock_guard<std::mutex> lock(mutex);
  int64_t last = -1;
  bool all = !renditions.empty();
  for (auto &r : renditions) {
      all &= r->Ready(reader ? 2 : START_SEGMENTS);
      last = std::max(last, r->LastSequence());
      }
  static thread_local int64_t reported = -1; // each session has its own thread
  if (last != reported) {
     reported = last;
     lastProgress = Clock::now().time_since_epoch().count();
     }
  if (all && !ready) {
     ready = true;
     changed.notify_all();
     }
}

std::string Session::FailureReason(void) const
{
  if (reader)
     return "the server is too slow to transcode this recording";
  if (buffer.MostlyScrambled())
     return "the channel is encrypted and can't be decrypted";
  if (buffer.Empty())
     return "no data is being received, check the signal";
  return "no picture or sound could be decoded in time";
}

bool Session::Dead(std::string &Reason)
{
  if (ended) {
     std::lock_guard<std::mutex> lock(mutex);
     Reason = error;
     return true;
     }
  if (reader)
     return false;
  if (!source->Alive()) {
     lost = true;
     Reason = "the tuner was needed for something else, or the channel has changed";
     return true;
     }
  bool running;
  {
    std::lock_guard<std::mutex> lock(mutex);
    running = ready; // until then, WaitReady() takes care of the timeout
  }
  if (running && Since(lastProgress) > 20) {
     Reason = FailureReason();
     return true;
     }
  return false;
}

bool Session::WaitReady(int Seconds, int SecondsIfScrambled, std::string &Error)
{
  int waited = 0;
  std::unique_lock<std::mutex> lock(mutex);
  while (!changed.wait_for(lock, std::chrono::seconds(1), [this] { return ready || ended; })) {
        Touch(); // somebody is waiting, so this isn't idle
        if (++waited >= (buffer.Scrambled() ? std::max(Seconds, SecondsIfScrambled) : Seconds)) {
           Error = FailureReason();
           return false;
           }
        }
  if (ended)
     Error = error;
  return !ended;
}

std::string Session::MasterPlaylist(const std::string &Prefix) const
{
  std::lock_guard<std::mutex> lock(mutex);
  std::string p = "#EXTM3U\n#EXT-X-VERSION:6\n#EXT-X-INDEPENDENT-SEGMENTS\n";
  bool first = true;
  std::string audioCodecs;
  char s[512];
  for (auto &r : renditions) {
      if (r->isVideo || !r->Ready())
         continue;
      audioCodecs = r->Codecs();
      std::string language = r->language.empty() ? "" : ",LANGUAGE=\"" + r->language + "\"";
      if (radio && first) // for radio, the first track is the stream itself
         snprintf(s, sizeof(s), "#EXT-X-STREAM-INF:BANDWIDTH=%d,CODECS=\"%s\"\n%s%s.m3u8\n",
                  config.audioKbps * 1300, r->Codecs().c_str(), Prefix.c_str(), r->uri.c_str());
      else if (!radio)
         snprintf(s, sizeof(s), "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"audio\",NAME=\"%s\"%s,DEFAULT=%s,AUTOSELECT=YES,CHANNELS=\"2\",URI=\"%s%s.m3u8\"\n",
                  r->name.c_str(), language.c_str(), first ? "YES" : "NO", Prefix.c_str(), r->uri.c_str());
      else
         *s = 0;
      p += s;
      first = false;
      }
  for (auto &r : renditions) {
      if (!r->isVideo)
         continue;
      const VideoVariant &v = r->video;
      int audio = audioCodecs.empty() ? 0 : config.audioKbps;
      // Peak and average including some 8% for the transport stream packaging:
      snprintf(s, sizeof(s), "#EXT-X-STREAM-INF:BANDWIDTH=%d,AVERAGE-BANDWIDTH=%d,CODECS=\"%s%s%s\",RESOLUTION=%dx%d,FRAME-RATE=%s%s\n%s%s.m3u8\n",
               (v.kbps * 14 / 10 + audio * 13 / 10) * 1000, (v.kbps + audio) * 1080,
               r->Codecs().c_str(), audio ? "," : "", audioCodecs.c_str(), v.width, v.height, Decimal(av_q2d(v.fps), 3).c_str(),
               audio ? ",AUDIO=\"audio\"" : "", Prefix.c_str(), r->uri.c_str());
      p += s;
      }
  return p;
}

std::string Session::MediaPlaylist(const std::string &Uri) const
{
  std::lock_guard<std::mutex> lock(mutex);
  std::shared_ptr<Rendition> r = FindRendition(Uri);
  if (!r)
     return "";
  if (!reader)
     return r->Ready() ? r->Playlist(startTime) : "";
  std::string p = "#EXTM3U\n#EXT-X-VERSION:6\n#EXT-X-PLAYLIST-TYPE:VOD\n#EXT-X-INDEPENDENT-SEGMENTS\n#EXT-X-TARGETDURATION:" + std::to_string(config.segmentSeconds) + "\n#EXT-X-MEDIA-SEQUENCE:0\n";
  for (int64_t i = 0; i < segmentCount; i++) {
      double seconds = std::min<int64_t>(config.segmentSeconds * SECOND, length - i * config.segmentSeconds * SECOND) / double(SECOND);
      p += "#EXTINF:" + Decimal(seconds, 5) + ",\n" + Uri + "/" + std::to_string(i) + ".ts\n";
      }
  return p + "#EXT-X-ENDLIST\n";
}

SegmentData Session::GetSegment(const std::string &Uri, int64_t Sequence)
{
  const auto deadline = Clock::now() + std::chrono::seconds(RECORDING_TIMEOUT);
  bool asked = false;
  std::unique_lock<std::mutex> lock(mutex);
  std::shared_ptr<Rendition> r = FindRendition(Uri);
  if (!r)
     return nullptr;
  if (!reader)
     return r->Find(Sequence);
  if (Sequence < 0 || Sequence >= segmentCount)
     return nullptr;
  while (!ended && !stopping) {
        if (wanted < 0 && !suspended && Sequence >= runFirst && Sequence > requested && Sequence <= std::max(runFirst, LastSequence()) + RECORDING_NEAR) {
           requested = Sequence;
           changed.notify_all(); // the transcoder may be waiting for this
           }
        if (SegmentData data = r->Find(Sequence))
           return data;
        bool coming;
        if (wanted >= 0)
           coming = Sequence >= wanted && Sequence <= wanted + RECORDING_NEAR;
        else
           coming = running && !suspended && Sequence >= runFirst && Sequence > r->LastSequence() && Sequence <= std::max(runFirst, LastSequence()) + RECORDING_NEAR;
        if (!coming) {
           if (asked) // the player has gone somewhere else in the meantime
              return nullptr;
           asked = true;
           wanted = Sequence;
           suspended = false;
           changed.notify_all();
           }
        if (changed.wait_until(lock, deadline) == std::cv_status::timeout)
           return nullptr;
        Touch();
        }
  return nullptr;
}

std::string Session::StatusJson(void) const
{
  std::lock_guard<std::mutex> lock(mutex);
  std::string variants, audio;
  for (auto &r : renditions) {
      char s[128];
      if (r->isVideo) {
         snprintf(s, sizeof(s), "{\"width\":%d,\"height\":%d,\"fps\":%s,\"kbps\":%d}", r->video.width, r->video.height, Decimal(av_q2d(r->video.fps), 3).c_str(), r->video.kbps);
         variants += (variants.empty() ? "" : ",") + std::string(s);
         }
      else
         audio += (audio.empty() ? "" : ",") + JsonString(r->name);
      }
  char s[160];
  snprintf(s, sizeof(s), "\"ready\":%s,\"idleSeconds\":%.0f,\"bufferPercent\":%d,\"droppedPackets\":%" PRIu64,
           ready ? "true" : "false", IdleSeconds(), buffer.FillPercent(), buffer.Dropped());
  std::string what = reader ? "\"recording\":true" : "\"channel\":" + JsonString(key);
  return "{" + what + ",\"name\":" + JsonString(name) + "," + s + ",\"variants\":[" + variants + "],\"audio\":[" + audio + "]}";
}

// --- SessionManager --------------------------------------------------------

SessionManager::SessionManager(SourceFactory &Factory)
:factory(Factory)
{
}

SessionManager::~SessionManager()
{
  Stop();
}

void SessionManager::SetConfig(const PilotConfig &Config)
{
  std::lock_guard<std::mutex> lock(mutex);
  config = Config;
}

PilotConfig SessionManager::Config(void) const
{
  std::lock_guard<std::mutex> lock(mutex);
  return config;
}

void SessionManager::Start(void)
{
  reaper = std::thread(&SessionManager::Reap, this);
}

void SessionManager::Stop(void)
{
  std::map<std::string, std::shared_ptr<Session>> closing;
  {
    std::lock_guard<std::mutex> lock(mutex);
    shutdown = true;
    closing.swap(sessions);
    wakeup.notify_all();
  }
  for (auto &s : closing)
      s.second->Close();
  if (reaper.joinable())
     reaper.join();
}

std::shared_ptr<const CodecReport> SessionManager::Codecs(void)
{
  PilotConfig c = Config();
  std::string wanted = c.encoder + "|" + c.device;
  std::lock_guard<std::mutex> lock(probeMutex);
  if (!report || probedFor != wanted) {
     report = std::make_shared<CodecReport>(ProbeCodecs(c));
     probedFor = wanted;
     for (const std::string &s : report->tried)
         PilotLog(PLOG_INFO, "encoder %s", s.c_str());
     for (const std::string &s : report->missingDecoders)
         PilotLog(PLOG_ERROR, "FFmpeg has no decoder for %s, channels using it can't be streamed", s.c_str());
     for (const std::string &s : report->missingFilters)
         PilotLog(PLOG_ERROR, "FFmpeg has no filter '%s'", s.c_str());
     if (report->Usable())
        PilotLog(PLOG_INFO, "using %s%s%s%s and %s", report->video.name.c_str(), report->video.device.empty() ? "" : " on ", report->video.device.c_str(),
                 report->video.gpuFilters ? " with GPU scaling" : "", report->audioEncoder.c_str());
     else
        PilotLog(PLOG_ERROR, "no usable H.264/AAC encoder found, streaming is not possible");
     }
  return report;
}

// A request may still be waiting for one of these sessions and thus keep the
// object alive, so make sure that the tuner is released right now.
static void CloseAll(const std::vector<std::shared_ptr<Session>> &Sessions)
{
  for (auto &s : Sessions)
      s->Close();
}

// Whoever knows the id can watch the stream, even without the login of a reverse
// proxy (see README), so it must be impossible to guess.
static std::string NewId(void)
{
  std::random_device random;
  char s[40];
  snprintf(s, sizeof(s), "%08x%08x%08x%08x", unsigned(random()), unsigned(random()), unsigned(random()), unsigned(random()));
  return s;
}

// When starting an encrypted channel, VDR may detach the receiver to try another
// CAM, and any channel's PIDs may be updated after tuning. Both are over soon, so
// start again instead of leaving that to the user.
std::shared_ptr<Session> SessionManager::Open(const std::string &Channel, const std::string &Client, int &Status, std::string &Code, std::string &Error)
{
  const auto start = Clock::now();
  bool again = false;
  for (int attempt = 1; ; attempt++) {
      bool lost = false;
      std::shared_ptr<Session> session = TryOpen(Channel, Client, Status, Code, Error, lost);
      double seconds = std::chrono::duration<double>(Clock::now() - start).count();
      if (session) {
         if (seconds > 1)
            PilotLog(PLOG_INFO, "'%s' is playable after %.1f s (attempt %d, %" PRIu64 " encrypted packets)", session->name.c_str(), seconds, attempt, session->Scrambled());
         return session;
         }
      again |= lost;
      // After a loss, there may be no tuner or CAM for a moment:
      if (!(lost || (again && Code == "no_tuner")) || seconds > SCRAMBLED_TIMEOUT / 2)
         return nullptr;
      PilotLog(PLOG_INFO, "reception was interrupted while starting, trying again");
      std::this_thread::sleep_for(std::chrono::milliseconds(500));
      }
}

std::shared_ptr<Session> SessionManager::TryOpen(const std::string &Channel, const std::string &Client, int &Status, std::string &Code, std::string &Error, bool &Lost)
{
  std::string key, name;
  if (!factory.Resolve(Channel, key, name)) {
     Status = 404;
     Code = "unknown_channel";
     Error = "there is no such channel";
     return nullptr;
     }
  return Enter(key, name, Client, [&](PilotConfig Config, const CodecReport &Codecs) {
    return std::make_shared<Session>(NewId(), key, name, Config, Codecs, factory.Create(key, Config.priority));
    }, Status, Code, Error, Lost);
}

std::shared_ptr<Session> SessionManager::OpenRecording(const std::string &Directory, const std::string &Name, double FramesPerSecond, const std::string &Client, int &Status, std::string &Code, std::string &Error)
{
  std::unique_ptr<RecordingReader> reader(new RecordingReader(Directory, FramesPerSecond));
  if (!reader->Load(Error)) {
     PilotLog(PLOG_ERROR, "can't stream '%s': %s", Name.c_str(), Error.c_str());
     Status = 500;
     Code = "unreadable";
     return nullptr;
     }
  // A recording that is still running gets a new stream if it has become longer:
  std::string key = "recording " + Client + " " + std::to_string(reader->Frames()) + " " + Directory;
  bool lost = false;
  return Enter(key, Name, Client, [&](PilotConfig Config, const CodecReport &Codecs) {
    Config.segmentSeconds = RECORDING_SEGMENT;
    Config.windowSeconds = RECORDING_WINDOW;
    return std::make_shared<Session>(NewId(), key, Name, Config, Codecs, nullptr, std::move(reader));
    }, Status, Code, Error, lost);
}

std::shared_ptr<Session> SessionManager::Enter(const std::string &Key, const std::string &Name, const std::string &Client, Creator Create, int &Status, std::string &Code, std::string &Error, bool &Lost)
{
  std::shared_ptr<const CodecReport> codecs = Codecs();
  if (!codecs->Usable()) {
     Status = 501;
     Code = "no_encoder";
     Error = "the server has no usable H.264/AAC encoder, see /status";
     return nullptr;
     }
  std::shared_ptr<Session> session;
  {
    // Release the tuner of the channel this client has been watching so far
    // before looking for a free one:
    std::lock_guard<std::mutex> startLock(startMutex);
    std::vector<std::shared_ptr<Session>> closing; // destroyed (which takes a moment) without holding 'mutex'
    PilotConfig c;
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (shutdown) {
         Status = 503;
         Code = "shutdown";
         Error = "VDR is shutting down";
         return nullptr;
         }
      c = config;
      std::string reason;
      for (auto it = sessions.begin(); it != sessions.end(); ) {
          Session &s = *it->second;
          if (s.key == Key && !s.Dead(reason)) {
             session = it->second;
             ++it;
             }
          else if (s.key == Key || (s.clients.erase(Client) && s.clients.empty())) {
             closing.push_back(it->second);
             it = sessions.erase(it);
             }
          else
             ++it;
          }
      if (!session && int(sessions.size()) >= c.maxSessions) {
         // Replace the one that hasn't been used for the longest time, unless it's still being watched:
         auto oldest = std::max_element(sessions.begin(), sessions.end(), [](const std::pair<const std::string, std::shared_ptr<Session>> &a, const std::pair<const std::string, std::shared_ptr<Session>> &b) {
           return a.second->IdleSeconds() < b.second->IdleSeconds();
           });
         if (oldest == sessions.end() || oldest->second->IdleSeconds() < (oldest->second->IsRecording() ? RECORDING_IDLE : c.segmentSeconds * 2 + 4)) {
            Status = 503;
            Code = "too_many_streams";
            Error = "the maximum number of simultaneous streams has been reached";
            return nullptr;
            }
         closing.push_back(oldest->second);
         sessions.erase(oldest);
         }
      if (session) {
         session->clients.insert(Client);
         session->Touch();
         }
    }
    CloseAll(closing);
    if (!session) {
       session = Create(c, *codecs);
       if (!session->Start(Error)) {
          PilotLog(PLOG_ERROR, "can't stream '%s': %s", Name.c_str(), Error.c_str());
          Status = 503;
          Code = "no_tuner";
          return nullptr;
          }
       PilotLog(PLOG_INFO, "started streaming '%s'", Name.c_str());
       session->clients.insert(Client);
       std::unique_lock<std::mutex> lock(mutex);
       if (shutdown) { // while tuning
          lock.unlock();
          session->Close();
          Status = 503;
          Code = "shutdown";
          Error = "VDR is shutting down";
          return nullptr;
          }
       sessions[session->id] = session;
       }
  }
  if (!session->WaitReady((session->IsRecording() ? 25 : 12) + START_SEGMENTS * session->SegmentSeconds(), SCRAMBLED_TIMEOUT, Error)) {
     PilotLog(PLOG_ERROR, "can't stream '%s': %s", Name.c_str(), Error.c_str());
     Status = 504;
     Code = session->IsRecording() ? "unplayable" : "no_signal";
     Lost = session->Lost();
     {
       std::lock_guard<std::mutex> lock(mutex);
       sessions.erase(session->id);
     }
     session->Close();
     return nullptr;
     }
  session->Touch();
  return session;
}

std::shared_ptr<Session> SessionManager::Find(const std::string &Id) const
{
  std::lock_guard<std::mutex> lock(mutex);
  auto it = sessions.find(Id);
  return it != sessions.end() ? it->second : nullptr;
}

void SessionManager::Leave(const std::string &Client)
{
  std::vector<std::shared_ptr<Session>> closing;
  std::lock_guard<std::mutex> startLock(startMutex);
  {
    std::lock_guard<std::mutex> lock(mutex);
    for (auto it = sessions.begin(); it != sessions.end(); ) {
        if (it->second->clients.erase(Client) && it->second->clients.empty()) {
           PilotLog(PLOG_INFO, "stopped streaming '%s'", it->second->name.c_str());
           closing.push_back(it->second);
           it = sessions.erase(it);
           }
        else
           ++it;
        }
  }
  CloseAll(closing);
}

int SessionManager::Count(void) const
{
  std::lock_guard<std::mutex> lock(mutex);
  return int(sessions.size());
}

void SessionManager::Reap(void)
{
  std::unique_lock<std::mutex> lock(mutex);
  while (!shutdown) {
        wakeup.wait_for(lock, std::chrono::seconds(1));
        std::vector<std::shared_ptr<Session>> closing;
        for (auto it = sessions.begin(); it != sessions.end(); ) {
            std::string reason;
            bool recording = it->second->IsRecording();
            if (recording && it->second->IdleSeconds() > RECORDING_IDLE && it->second->Suspend())
               PilotLog(PLOG_INFO, "suspended streaming '%s'", it->second->name.c_str());
            if (it->second->Dead(reason) || (it->second->IdleSeconds() > (recording ? RECORDING_MAX_IDLE : config.idleSeconds) && (reason = "not in use any more", true))) {
               PilotLog(PLOG_INFO, "stopped streaming '%s': %s", it->second->name.c_str(), reason.c_str());
               closing.push_back(it->second);
               it = sessions.erase(it);
               }
            else
               ++it;
            }
        if (!closing.empty()) {
           lock.unlock();
           CloseAll(closing);
           lock.lock();
           }
        }
}

std::vector<SessionManager::Info> SessionManager::List(void) const
{
  std::vector<Info> l;
  std::lock_guard<std::mutex> lock(mutex);
  for (auto &i : sessions)
      l.push_back({ i.second->key, i.second->name, i.second->IsRecording(), int(i.second->clients.size()) });
  return l;
}

std::string SessionManager::StatusJson(void)
{
  std::shared_ptr<const CodecReport> c = Codecs();
  std::vector<std::shared_ptr<Session>> list;
  {
    std::lock_guard<std::mutex> lock(mutex);
    for (auto &s : sessions)
        list.push_back(s.second);
  }
  std::string s;
  for (auto &i : list)
      s += (s.empty() ? "" : ",") + i->StatusJson();
  return std::string("{\"usable\":") + (c->Usable() ? "true" : "false")
       + ",\"ffmpeg\":" + JsonString(av_version_info())
       + ",\"videoEncoder\":" + JsonString(c->video.name)
       + ",\"audioEncoder\":" + JsonString(c->audioEncoder)
       + ",\"gpuFilters\":" + (c->video.gpuFilters ? "true" : "false")
       + ",\"tried\":" + JsonList(c->tried)
       + ",\"missingDecoders\":" + JsonList(c->missingDecoders)
       + ",\"missingFilters\":" + JsonList(c->missingFilters)
       + ",\"sessions\":[" + s + "]}\n";
}
