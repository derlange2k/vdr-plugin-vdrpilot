/*
 * tsbuffer.h: Bounded buffer between the receiver and the transcoder
 *
 * See the README file for copyright information and how to reach the author.
 */

#ifndef __VDRPILOT_TSBUFFER_H
#define __VDRPILOT_TSBUFFER_H

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <stdint.h>
#include <string.h>
#include <vector>

class TsBuffer {
private:
  mutable std::mutex mutex;
  std::condition_variable available;
  std::vector<uint8_t> data;
  size_t head = 0;
  size_t fill = 0;
  bool closed = false;
  uint64_t dropped = 0;
  uint64_t scrambled = 0;
  uint64_t received = 0;
public:
  enum { PACKET = 188 };
  explicit TsBuffer(size_t Packets = 80000) : data(Packets * PACKET) {} // about 15 MB
  // Stores one TS packet. Never blocks: this is called from VDR's receiver
  // thread, which must not be delayed. Drops the packet if the buffer is full.
  void Put(const uint8_t *Packet)
  {
    std::lock_guard<std::mutex> lock(mutex);
    if (closed)
       return;
    received++;
    if (Packet[3] & 0xC0) {
       scrambled++;
       return;
       }
    if (fill + PACKET > data.size()) {
       dropped++;
       return;
       }
    memcpy(&data[(head + fill) % data.size()], Packet, PACKET); // the size is a multiple of PACKET
    fill += PACKET;
    // Waking up the reader for each packet would be wasteful:
    if (fill >= 32 * PACKET)
       available.notify_one();
  }
  // Returns the number of bytes read (whole packets), or 0 once closed or if
  // nothing has been received within the given time (0 = no limit).
  int Get(uint8_t *Dest, int Size, int TimeoutMs = 0)
  {
    std::unique_lock<std::mutex> lock(mutex);
    int waited = 0;
    while (!closed && fill < 32 * PACKET) {
          if (available.wait_for(lock, std::chrono::milliseconds(50)) == std::cv_status::timeout) {
             waited += 50;
             if (fill)
                break;
             if (TimeoutMs && waited >= TimeoutMs)
                return 0;
             }
          }
    if (closed)
       return 0;
    size_t n = std::min(fill, size_t(Size / PACKET) * PACKET);
    size_t first = std::min(n, data.size() - head);
    memcpy(Dest, &data[head], first);
    memcpy(Dest + first, &data[0], n - first);
    head = (head + n) % data.size();
    fill -= n;
    return int(n);
  }
  void Close(void)
  {
    std::lock_guard<std::mutex> lock(mutex);
    closed = true;
    available.notify_all();
  }
  int FillPercent(void) const { std::lock_guard<std::mutex> lock(mutex); return int(fill * 100 / data.size()); }
  uint64_t Dropped(void) const { std::lock_guard<std::mutex> lock(mutex); return dropped; }
  uint64_t Scrambled(void) const { std::lock_guard<std::mutex> lock(mutex); return scrambled; }
  // True if (nearly) everything received so far was still encrypted.
  bool MostlyScrambled(void) const { std::lock_guard<std::mutex> lock(mutex); return received > 500 && scrambled * 2 > received; }
  bool Empty(void) const { std::lock_guard<std::mutex> lock(mutex); return received == 0; }
};

#endif //__VDRPILOT_TSBUFFER_H
