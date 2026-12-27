/*
 * teletext.h: Receiving and decoding teletext pages
 *
 * See the README file for copyright information and how to reach the author.
 */

#ifndef __VDRPILOT_TELETEXT_H
#define __VDRPILOT_TELETEXT_H

#include <atomic>
#include <map>
#include <set>
#include "api.h"
#include "session.h"

// Collects the teletext pages of a channel from the TS packets of its teletext PID.
// Supports level 1.5 of ETSI EN 300 706 (with accented characters) and the links for
// the coloured keys.
class TeletextDecoder {
public:
  enum { ROWS = 25, COLUMNS = 40 };
private:
  struct Page {
    uint8_t rows[ROWS][COLUMNS];  // without parity
    std::map<int, uint32_t> triplets; // additional characters, by their position in the packets
    int links[4] = { 0, 0, 0, 0 };
    int national = 0;             // C12-C14
    int region = -1;              // of the character set, -1 if not given
    bool noHeader = false;
    bool hidden = false;
    time_t received = 0;
    Page(void);
  };
  struct Magazine {
    int number = 0;               // of the page that is being received, 0 = none
    int sub = 0;
    int region = 0;
    Page page;
  };
  std::vector<uint8_t> pes;
  int continuity = -1;
  Magazine magazines[8];
  std::map<int, std::map<int, Page>> pages; // by number and subpage
  std::map<int, int> latest;      // the subpage of each page received last
  size_t count = 0;               // of all subpages
  Clock::time_point first, lastNew;
  void ParsePes(void);
  void Line(const uint8_t *Data);
  void Header(int Index, const uint8_t *Data);
  void Finish(Magazine &Magazine);
public:
  void Packet(const uint8_t *Ts);
  bool Has(int Number) const { return pages.count(Number) > 0; }
  size_t Count(void) const { return pages.size(); }
  // True if all pages have probably been received at least once.
  bool Complete(void) const;
  // The members of a JSON object that describe a page. Sub is the wanted subpage, or -1
  // for the current one. Without the page there is only information about the others.
  std::string Json(int Number, int Sub) const;
};

// Receives the teletext of the channels somebody is reading. A tuner is only occupied if
// the channel isn't being received anyway, with the same priority as for live TV.
class TeletextService {
private:
  struct Channel {
    std::set<std::string> clients; // who has asked for this channel last
    std::thread worker;
    bool running = false;
    bool stop = false;
    bool scrambled = false;
    bool received = false;        // anything since the reception was started
    Clock::time_point started, lastRequest;
    std::string code, error;
    TeletextDecoder decoder;
  };
  SourceFactory &factory;
  std::mutex mutex;               // protects everything below
  std::condition_variable changed;
  bool stopping = false;
  std::atomic<int> priority{ -1 }; // not protected by the mutex
  std::map<std::string, std::shared_ptr<Channel>> channels; // by key
  void Work(std::string Key, std::shared_ptr<Channel> Channel);
  bool Release(const std::string &Key);
  void Forget(void);
public:
  TeletextService(SourceFactory &Factory) :factory(Factory) {}
  ~TeletextService() { Stop(); }
  void Stop(void);
  void SetPriority(int Priority) { priority = Priority; }
  // Releases the tuners of other channels that this client or nobody is reading any more,
  // because a stream of this channel is about to be started.
  void MakeWay(const std::string &Channel, const std::string &Client);
  // Waits some seconds if the page hasn't been received yet. A client reads only one
  // channel at a time, its previous one is released.
  ApiReply Get(const std::string &Channel, const std::string &Page, const std::string &Sub, const std::string &Client);
};

#endif //__VDRPILOT_TELETEXT_H
