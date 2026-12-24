/*
 * hls.c: HLS segments and playlists, all kept in memory
 *
 * See the README file for copyright information and how to reach the author.
 */

#include "hls.h"
#include <inttypes.h>
#include <stdio.h>
#include <time.h>
#include <algorithm>

#define TS_OFFSET 900000 // 10 s, keeps time stamps positive despite the AAC encoder's delay
#define SEGMENT_SLACK 9000 // 100 ms

Rendition::Rendition(bool IsVideo, const std::string &Uri, const PilotConfig &Config, std::mutex &Mutex, std::condition_variable &Changed)
:isVideo(IsVideo)
,uri(Uri)
,segmentSeconds(Config.segmentSeconds)
,windowSeconds(Config.windowSeconds)
,mutex(Mutex)
,changed(Changed)
{
}

Rendition::~Rendition()
{
  CloseMuxer();
}

void Rendition::CloseMuxer(void)
{
  if (muxer) {
     // No trailer: the unfinished segment is of no use to anybody.
     if (muxer->pb) {
        av_freep(&muxer->pb->buffer);
        avio_context_free(&muxer->pb);
        }
     avformat_free_context(muxer);
     muxer = NULL;
     }
}

void Rendition::Reset(void)
{
  CloseMuxer();
  segments.clear();
  sequence = -1;
}

int Rendition::WriteCallback(void *Opaque, PilotWriteBuf *Buf, int Size)
{
  Rendition *r = (Rendition *)Opaque;
  r->current->insert(r->current->end(), Buf, Buf + Size);
  return Size;
}

bool Rendition::OpenMuxer(const AVCodecContext *Encoder)
{
  current = std::make_shared<std::vector<uint8_t>>();
  int r = avformat_alloc_output_context2(&muxer, NULL, "mpegts", NULL);
  if (r < 0)
     return false;
  const int size = 188 * 174;
  uint8_t *buffer = (uint8_t *)av_malloc(size);
  muxer->pb = avio_alloc_context(buffer, size, 1, this, NULL, WriteCallback, NULL);
  muxer->flags |= AVFMT_FLAG_CUSTOM_IO;
  // All renditions must share the same time line, so prevent any adjustments:
  muxer->max_delay = 400000; // us, lets several audio frames share one PES packet
  muxer->avoid_negative_ts = 0;
  AVStream *stream = avformat_new_stream(muxer, NULL);
  if (!stream || avcodec_parameters_from_context(stream->codecpar, Encoder) < 0)
     return false;
  stream->time_base = TIMEBASE_90K;
  r = avformat_write_header(muxer, NULL);
  if (r < 0)
     PilotLog(PLOG_ERROR, "can't open MPEG-TS muxer: %s", AvError(r).c_str());
  return r >= 0;
}

// Extracts the CODECS value, e.g. "avc1.640028", from the H.264 SPS.
static std::string AvcCodecs(const uint8_t *Data, int Size)
{
  for (int i = 0; i + 6 < Size; i++) {
      if (Data[i] == 0 && Data[i + 1] == 0 && Data[i + 2] == 1 && (Data[i + 3] & 0x1F) == 7) {
         char s[16];
         snprintf(s, sizeof(s), "avc1.%02x%02x%02x", Data[i + 4], Data[i + 5], Data[i + 6]);
         return s;
         }
      }
  return "";
}

void Rendition::FinishSegment(int64_t End)
{
  av_write_frame(muxer, NULL); // flushes the last PES packet
  avio_flush(muxer->pb);
  Segment s;
  s.sequence = sequence;
  s.start = segmentStart;
  s.duration = (End - segmentStart) / 90000.0;
  s.data = current;
  size_t size = current->size();
  current = std::make_shared<std::vector<uint8_t>>();
  current->reserve(size + size / 4);
  // Each segment must begin with its own PAT and PMT:
  av_opt_set(muxer->priv_data, "mpegts_flags", "+resend_headers", 0);
  std::lock_guard<std::mutex> lock(mutex);
  segments.push_back(s);
  // Keep a few more than listed, for clients that are using an older playlist:
  while (segments.size() > size_t(windowSeconds / segmentSeconds + 4))
        segments.pop_front();
  changed.notify_all();
}

void Rendition::Finish(int64_t End)
{
  if (muxer && sequence >= 0)
     FinishSegment(End);
}

bool Rendition::Write(AVPacket *Packet, const AVCodecContext *Encoder)
{
  if (!muxer) {
     if (!OpenMuxer(Encoder))
        return false;
     }
  int64_t pts = std::max<int64_t>(0, av_rescale_q(Packet->pts, Encoder->time_base, TIMEBASE_90K));
  if (!isVideo || Packet->flags & AV_PKT_FLAG_KEY) {
     int64_t n = pts / (segmentSeconds * 90000LL);
     if (sequence < 0) {
        // The first packet may start a little early due to the audio encoder's delay, or
        // because the frame rate doesn't fit the segment length:
        n = (pts + SEGMENT_SLACK) / (segmentSeconds * 90000LL);
        std::string c = isVideo ? AvcCodecs(Packet->data, Packet->size) : "mp4a.40.2";
        if (isVideo && c.empty() && Encoder->extradata)
           c = AvcCodecs(Encoder->extradata, Encoder->extradata_size);
        std::lock_guard<std::mutex> lock(mutex);
        codecs = c.empty() ? "avc1.640028" : c;
        sequence = n;
        segmentStart = pts;
        }
     else if (n > sequence) {
        FinishSegment(pts);
        sequence++; // sequence numbers must not have gaps
        segmentStart = pts;
        }
     }
  AVStream *stream = muxer->streams[0];
  av_packet_rescale_ts(Packet, Encoder->time_base, stream->time_base);
  int64_t offset = av_rescale_q(TS_OFFSET, TIMEBASE_90K, stream->time_base);
  Packet->pts += offset;
  Packet->dts += offset;
  Packet->stream_index = 0;
  int r = av_write_frame(muxer, Packet);
  if (r < 0)
     PilotLog(PLOG_ERROR, "MPEG-TS muxer failed: %s", AvError(r).c_str());
  return r >= 0;
}

SegmentData Rendition::Find(int64_t Sequence) const
{
  for (const Segment &s : segments) {
      if (s.sequence == Sequence)
         return s.data;
      }
  return nullptr;
}

std::string Rendition::Playlist(time_t StartTime) const
{
  size_t listed = std::min(segments.size(), size_t(windowSeconds / segmentSeconds));
  size_t first = segments.size() - listed;
  char s[256];
  snprintf(s, sizeof(s), "#EXTM3U\n#EXT-X-VERSION:6\n#EXT-X-INDEPENDENT-SEGMENTS\n#EXT-X-TARGETDURATION:%d\n#EXT-X-MEDIA-SEQUENCE:%" PRId64 "\n",
           segmentSeconds, segments[first].sequence);
  std::string p = s;
  for (size_t i = first; i < segments.size(); i++) {
      const Segment &g = segments[i];
      if (i == first) {
         time_t t = StartTime + g.start / 90000;
         struct tm tm;
         gmtime_r(&t, &tm);
         char date[32];
         strftime(date, sizeof(date), "%Y-%m-%dT%H:%M:%S", &tm);
         snprintf(s, sizeof(s), "#EXT-X-PROGRAM-DATE-TIME:%s.%03dZ\n", date, int(g.start % 90000 / 90));
         p += s;
         }
      snprintf(s, sizeof(s), "#EXTINF:%s,\n%s/%" PRId64 ".ts\n", Decimal(g.duration, 5).c_str(), uri.c_str(), g.sequence);
      p += s;
      }
  return p;
}
