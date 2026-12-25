/*
 * format.c: The picture size of recordings
 *
 * See the README file for copyright information and how to reach the author.
 */

#include "format.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fstream>
#include "avcompat.h"
#include "pilotconfig.h"

#define MAX_BYTES  (8 * 1024 * 1024) // the first picture should be complete by then
#define MAX_RADIO  (512 * 1024)      // a video stream should have been announced by then
#define RETRY_TIME 60                // seconds
#define SAVE_COUNT 100               // save after this many new sizes at the latest

bool ReadPictureSize(const std::string &Directory, PictureSize &Size)
{
  Size = PictureSize();
#if LIBAVFORMAT_VERSION_MAJOR >= 59
  const AVInputFormat *format = av_find_input_format("mpegts");
#else
  AVInputFormat *format = av_find_input_format("mpegts");
#endif
  AVFormatContext *input = NULL;
  // The prefix is necessary because a name may contain a colon.
  if (!format || avformat_open_input(&input, ("file:" + Directory + "/00001.ts").c_str(), format, NULL) < 0)
     return false;
  AVCodecParserContext *parser = NULL;
  CodecPtr codec;
  PacketPtr packet(av_packet_alloc());
  int video = -1;
  bool audio = false;
  while (Size.width <= 0 && avio_tell(input->pb) < (video < 0 && audio ? MAX_RADIO : MAX_BYTES) && av_read_frame(input, packet.get()) >= 0) {
        const AVCodecParameters *par = input->streams[packet->stream_index]->codecpar;
        if (par->codec_type == AVMEDIA_TYPE_AUDIO)
           audio = true;
        else if (par->codec_type == AVMEDIA_TYPE_VIDEO && (video < 0 || video == packet->stream_index)) {
           if (video < 0) {
              video = packet->stream_index;
              parser = av_parser_init(par->codec_id);
              codec.reset(avcodec_alloc_context3(NULL));
              if (!parser || !codec)
                 break;
              parser->flags |= PARSER_FLAG_COMPLETE_FRAMES;
              codec->codec_id = par->codec_id;
              codec->codec_type = par->codec_type;
              }
           uint8_t *data = NULL;
           int size = 0;
           av_parser_parse2(parser, codec.get(), &data, &size, packet->data, packet->size, packet->pts, packet->dts, 0);
           // Some parsers only set the one or the other:
           Size.width = parser->width > 0 ? parser->width : codec->width;
           Size.height = parser->height > 0 ? parser->height : codec->height;
           }
        av_packet_unref(packet.get());
        }
  if (parser)
     av_parser_close(parser);
  avformat_close_input(&input);
  return Size.width > 0 || (video < 0 && audio);
}

FormatCache::~FormatCache()
{
  {
    std::lock_guard<std::mutex> lock(mutex);
    stop = true;
  }
  changed.notify_all();
  if (thread.joinable())
     thread.join();
}

// Each line contains width, height and directory. Radio recordings have the size 0.
void FormatCache::Load(const std::string &FileName)
{
  std::lock_guard<std::mutex> lock(mutex);
  fileName = FileName;
  std::ifstream f(fileName);
  std::string line;
  while (std::getline(f, line)) {
        char *p;
        long width = strtol(line.c_str(), &p, 10);
        long height = strtol(p, &p, 10);
        if (*p != ' ' || p[1] != '/' || width < 0 || height < 0 || width > 16384 || height > 16384)
           continue;
        Entry &e = entries[p + 1];
        e.size.width = int(width);
        e.size.height = int(height);
        e.waiting = false;
        }
}

void FormatCache::Save(std::unique_lock<std::mutex> &Lock)
{
  modified = false;
  if (fileName.empty())
     return;
  std::map<std::string, PictureSize> sizes;
  for (auto &i : entries) {
      if (!i.second.waiting && !i.second.failed && i.first.find('\n') == std::string::npos)
         sizes[i.first] = i.second.size;
      }
  Lock.unlock();
  const std::string temp = fileName + ".new";
  std::ofstream f(temp, std::ios::trunc);
  for (auto &i : sizes) {
      if (access(i.first.c_str(), F_OK) == 0 || errno != ENOENT) // forget deleted recordings
         f << std::to_string(i.second.width) << ' ' << std::to_string(i.second.height) << ' ' << i.first << '\n';
      }
  f.close();
  if (!f || rename(temp.c_str(), fileName.c_str()) != 0) {
     PilotLog(PLOG_ERROR, "can't write %s: %s", fileName.c_str(), strerror(errno));
     unlink(temp.c_str());
     }
  Lock.lock();
}

bool FormatCache::Get(const std::string &Directory, PictureSize &Size)
{
  std::lock_guard<std::mutex> lock(mutex);
  auto i = entries.find(Directory);
  bool isNew = i == entries.end();
  Entry &e = isNew ? entries[Directory] : i->second;
  // A recording that has just started may have no picture yet, so try again later.
  if (isNew || (e.failed && std::chrono::steady_clock::now() - e.time > std::chrono::seconds(RETRY_TIME))) {
     e.failed = false;
     e.waiting = true;
     queue.push_back(Directory);
     if (!thread.joinable())
        thread = std::thread(&FormatCache::Action, this);
     changed.notify_all();
     }
  Size = e.size;
  return !e.waiting;
}

void FormatCache::Action(void)
{
  std::unique_lock<std::mutex> lock(mutex);
  int count = 0;
  for (;;) {
      if (modified && (stop || queue.empty() || count >= SAVE_COUNT)) {
         Save(lock);
         count = 0;
         }
      changed.wait(lock, [this] { return stop || !queue.empty(); });
      if (stop)
         return;
      std::string directory = queue.front();
      queue.pop_front();
      lock.unlock();
      PictureSize size;
      bool ok = ReadPictureSize(directory, size);
      lock.lock();
      Entry &e = entries[directory];
      e.size = size;
      e.failed = !ok;
      e.waiting = false;
      e.time = std::chrono::steady_clock::now();
      if (ok) {
         modified = true;
         count++;
         }
      }
}
