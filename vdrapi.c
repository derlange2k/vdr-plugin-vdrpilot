/*
 * vdrapi.c: Channels, programme guide, timers, recordings and remote control
 *
 * See the README file for copyright information and how to reach the author.
 *
 * The changes follow VDR's SVDRP commands CHAN, DELR, DELT, HITK, MODT, NEWT and PLAY,
 * which are also executed outside of VDR's main thread.
 */

#include "vdrapi.h"
#include "picture.h"
#include <vdr/channels.h>
#include <vdr/device.h>
#include <vdr/epg.h>
#include <vdr/menu.h>
#include <vdr/player.h>
#include <vdr/recording.h>
#include <vdr/remote.h>
#include <vdr/sources.h>
#include <vdr/timers.h>
#include <vdr/videodir.h>
#include "osd.h"
#include "session.h"
#include <algorithm>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <utility>
#include <vector>

#define API_VERSION 1           // increase this if old apps can't handle the replies any more
#define GRAB_RETRY  30          // seconds to wait after the output device had no picture
#define MAX_TEXT    1000        // bytes of a description in a list of all channels
#define MAX_REPEATS 100
#define MAX_FOUND   200
#define MAX_TIMER   (24 * 3600) // seconds

// --- JSON ------------------------------------------------------------------

// Texts from VDR, which may use another character set, and from broadcasters,
// which may contain anything. A single wrong byte would make the reply unusable.
static std::string ToUtf8(const char *s)
{
  if (!s)
     return "";
  if (cCharSetConv::SystemCharacterTable()) {
     cCharSetConv Conv(NULL, "UTF-8");
     return ValidUtf8(Conv.Convert(s));
     }
  return ValidUtf8(s);
}

static std::string Text(const char *s)
{
  return JsonString(ToUtf8(s));
}

// The beginning of a text, at most Max bytes, without cutting a character in half.
static std::string Excerpt(const char *s, size_t Max)
{
  std::string t = ToUtf8(s);
  if (t.size() > Max) {
     while (Max > 0 && (t[Max] & 0xC0) == 0x80)
           Max--;
     t.resize(Max);
     }
  return t;
}

static std::string FromUtf8(const std::string &s)
{
  if (cCharSetConv::SystemCharacterTable()) {
     cCharSetConv Conv("UTF-8", cCharSetConv::SystemCharacterTable());
     return Conv.Convert(s.c_str());
     }
  return s;
}

// An object with only those members that have a value.
class cJson {
private:
  std::string s;
  cJson &Raw(const char *Name, const std::string &Value)
  {
    s += (s.empty() ? "\"" : ",\"") + std::string(Name) + "\":" + Value;
    return *this;
  }
public:
  cJson &Add(const char *Name, const char *Value) { return Value && *Value ? Raw(Name, Text(Value)) : *this; }
  cJson &Add(const char *Name, long long Value) { return Raw(Name, std::to_string(Value)); }
  cJson &Flag(const char *Name, bool Value) { return Value ? Raw(Name, "true") : *this; }
  cJson &Object(const char *Name, const std::string &Value) { return Raw(Name, Value); }
  std::string Get(void) const { return "{" + s + "}"; }
  };

static void AddTo(std::string &List, const std::string &Item)
{
  if (!List.empty())
     List += ",\n";
  List += Item;
}

static ApiReply Reply(const std::string &Body)
{
  ApiReply r;
  r.body = Body + "\n";
  return r;
}

static ApiReply ListReply(const char *Name, const std::string &List)
{
  return Reply("{\"" + std::string(Name) + "\":[" + List + "]}");
}

static std::string ChannelJson(const cChannel *Channel, const char *Group = NULL)
{
  return cJson().Add("number", Channel->Number())
                .Add("id", *Channel->GetChannelID().ToString())
                .Add("name", Channel->Name())
                .Add("shortName", Channel->ShortName())
                .Add("provider", Channel->Provider())
                .Add("source", *cSource::ToString(Channel->Source()))
                .Flag("radio", !Channel->Vpid())
                .Flag("encrypted", Channel->Ca() >= CA_ENCRYPTED_MIN)
                .Add("group", Group)
                .Get();
}

// The descriptions would make up most of a list of all channels, so such a list has
// at most the first MaxText bytes of them.
static std::string EventJson(const cEvent *Event, size_t MaxText)
{
  cJson j;
  j.Add("id", Event->EventID())
   .Add("start", Event->StartTime())
   .Add("duration", Event->Duration())
   .Add("title", Event->Title())
   .Add("shortText", Event->ShortText());
  if (MaxText && Event->Description() && *Event->Description())
     j.Object("description", JsonString(Excerpt(Event->Description(), MaxText)));
  return j.Get();
}

// --- Helpers ---------------------------------------------------------------

static const cChannel *FindChannel(const cChannels *Channels, const std::string &Channel)
{
  const cChannel *c = isnumber(Channel.c_str()) ? Channels->GetByNumber(atoi(Channel.c_str())) : Channels->GetByChannelID(tChannelID::FromString(Channel.c_str()));
  return c && !c->GroupSep() ? c : NULL;
}

static ApiReply UnknownChannel(void)
{
  return ApiReply::Error(404, "unknown_channel", "there is no such channel");
}

// The numbers of timers and recordings change when VDR is restarted. An app that
// has an old list must not delete something else, so it also sends the start time.
static bool SameStart(const ApiRequest &Request, time_t Start)
{
  const std::string &s = Request.Arg("start");
  return s.empty() || strtoll(s.c_str(), NULL, 10) == (long long)Start;
}

// How much of the descriptions a list of all channels shall have, by default nothing.
static size_t TextSize(const ApiRequest &Request)
{
  return std::min(std::max(atoi(Request.Arg("text").c_str()), 0), MAX_TEXT);
}

static ApiReply Changed(void)
{
  return ApiReply::Error(409, "changed", "the list has changed, load it again");
}

static time_t TimerStart(const cTimer *Timer)
{
  return cTimer::SetTime(Timer->Day(), cTimer::TimeToInt(Timer->Start()));
}

// --- cVdrApi ---------------------------------------------------------------

cVdrApi::cVdrApi(const char *Version, AccessCheck Allowed)
:version(Version)
,allowed(Allowed)
{
}

ApiReply cVdrApi::Handle(const ApiRequest &Request)
{
  const std::vector<std::string> &p = Request.path;
  const std::string What = p.empty() ? "" : p[0];
  const bool Get = Request.method == "GET";
  const bool Post = Request.method == "POST";
  const bool Delete = Request.method == "DELETE";
  const int Id = p.size() > 1 && isnumber(p[1].c_str()) ? atoi(p[1].c_str()) : 0;
  if (Get) {
     if (p.size() == 1 && What == "info")
        return Info();
     if (p.size() == 1 && What == "channels")
        return Channels();
     if (p.size() == 2 && What == "epg")
        return p[1] == "now" ? PresentEvents(TextSize(Request)) : Schedule(p[1]);
     if (p.size() == 3 && What == "epg" && p[1] == "at") {
        time_t Time = strtoll(p[2].c_str(), NULL, 10);
        return Time > 0 ? EventsAt(Time, TextSize(Request)) : ApiReply::Error(400, "bad_time", "the time must be given in seconds since 1970");
        }
     if (p.size() == 4 && What == "epg" && p[1] == "repeats")
        return Repeats(p[2], strtoul(p[3].c_str(), NULL, 10));
     if (p.size() == 1 && What == "search")
        return Search(Request.Arg("q"), Request.Arg("descriptions") == "1");
     if (p.size() == 1 && What == "timers")
        return Timers();
     if (p.size() == 1 && What == "recordings")
        return Recordings();
     if (p.size() == 2 && What == "recordings")
        return Recording(Id);
     }
  else {
     std::lock_guard<std::mutex> lock(mutex);
     if (Post && p.size() == 2 && What == "key")
        return PressKey(p[1]);
     if (Post && p.size() == 2 && What == "channel")
        return SwitchChannel(p[1]);
     if (Post && p.size() == 1 && What == "timers")
        return NewTimer(Request);
     if (Post && p.size() == 2 && What == "timers")
        return EditTimer(Id, Request);
     if (Delete && p.size() == 2 && What == "timers")
        return DeleteTimer(Id, Request);
     if (Delete && p.size() == 2 && What == "recordings")
        return DeleteRecording(Id, Request);
     if (Post && p.size() == 3 && What == "recordings" && p[2] == "play")
        return Play(Id, Request);
     }
  return ApiReply::Error(404, "not_found", "there is nothing at this address");
}

ApiReply cVdrApi::Info(void)
{
  cJson j;
  j.Add("api", API_VERSION).Add("plugin", version).Add("vdr", VDRVERSION).Add("name", Setup.SVDRPHostName);
  LOCK_CHANNELS_READ;
  if (const cChannel *Channel = Channels->GetByNumber(cDevice::CurrentChannel()))
     j.Object("channel", ChannelJson(Channel));
  return Reply(j.Get());
}

ApiReply cVdrApi::Channels(void)
{
  std::string List;
  const char *Group = NULL;
  LOCK_CHANNELS_READ;
  for (const cChannel *Channel = Channels->First(); Channel; Channel = Channels->Next(Channel)) {
      if (!Channel->GroupSep())
         AddTo(List, ChannelJson(Channel, Group));
      else if (*Channel->Name()) // one without a name only sets the next channel number
         Group = Channel->Name();
      }
  return ListReply("channels", List);
}

ApiReply cVdrApi::PresentEvents(size_t MaxText)
{
  std::string List;
  LOCK_SCHEDULES_READ;
  for (const cSchedule *Schedule = Schedules->First(); Schedule; Schedule = Schedules->Next(Schedule)) {
      if (const cEvent *Event = Schedule->GetPresentEvent())
         AddTo(List, cJson().Add("channel", *Schedule->ChannelID().ToString()).Object("event", EventJson(Event, MaxText)).Get());
      }
  return ListReply("events", List);
}

// The programme that is on at the given time on every channel. Unlike the present
// event this doesn't depend on the running status sent by the channel.
ApiReply cVdrApi::EventsAt(time_t Time, size_t MaxText)
{
  std::string List;
  LOCK_SCHEDULES_READ;
  for (const cSchedule *Schedule = Schedules->First(); Schedule; Schedule = Schedules->Next(Schedule)) {
      const cEvent *Event = Schedule->GetEventAround(Time);
      if (Event && Event->EndTime() > Time) // GetEventAround() also returns one that ends at this time
         AddTo(List, cJson().Add("channel", *Schedule->ChannelID().ToString()).Object("event", EventJson(Event, MaxText)).Get());
      }
  return ListReply("events", List);
}

// Makes texts comparable: lower case, and without accents, so that "Muller" finds "Müller".
// Doesn't depend on the locale, which is often missing for a daemon like VDR.
static std::string Fold(const std::string &Utf8)
{
  // The base letters of U+00C0 to U+017F, '*' if there are none
  static const char base[] = "aaaaaaaceeeeiiiidnooooo*ouuuuy*saaaaaaaceeeeiiiidnooooo*ouuuuy*y"
                             "aaaaaaccccccccddddeeeeeeeeeegggggggghhhhiiiiiiiiiiiijjkkklllllll"
                             "lllnnnnnnnnnoooooooorrrrrrssssssssttttttuuuuuuuuuuuuwwyyyzzzzzzs";
  std::string s;
  s.reserve(Utf8.size());
  for (size_t i = 0; i < Utf8.size(); i++) {
      const unsigned char c = Utf8[i];
      const unsigned char d = i + 1 < Utf8.size() ? Utf8[i + 1] : 0;
      if (c >= 'A' && c <= 'Z')
         s += char(c + 'a' - 'A');
      else if (c < 0x80)
         s += char(c);
      else if (c >= 0xC3 && c <= 0xC5 && d) {
         const int n = ((c & 0x1F) << 6 | (d & 0x3F)) - 0xC0;
         if (base[n] == '*')
            s.append(1, c).append(1, d);
         else
            s += base[n];
         if (n == 0xDF - 0xC0) // sharp s
            s += 's';
         i++;
         }
      else if (c == 0xCC || (c == 0xCD && d < 0xB0)) // accents following their letter
         i++;
      else if (c == 0xCE && d >= 0x91 && d <= 0xA9) { // Greek
         const int n = 0x3B1 + d - 0x91;
         s.append(1, char(0xC0 | n >> 6)).append(1, char(0x80 | (n & 0x3F)));
         i++;
         }
      else if (c == 0xD0 && d >= 0x80 && d <= 0xAF) { // Cyrillic
         const int n = d < 0x90 ? 0x450 + d - 0x80 : 0x430 + d - 0x90;
         s.append(1, char(0xC0 | n >> 6)).append(1, char(0x80 | (n & 0x3F)));
         i++;
         }
      else
         s += char(c);
      }
  return s;
}

// All present and upcoming programmes that contain all words of the given text, on any channel.
ApiReply cVdrApi::Search(const std::string &Text, bool Descriptions)
{
  std::vector<std::string> Words;
  const std::string Folded = Fold(Text);
  for (size_t i = 0; (i = Folded.find_first_not_of(" \t\r\n", i)) != std::string::npos; ) {
      const size_t End = std::min(Folded.find_first_of(" \t\r\n", i), Folded.size());
      Words.push_back(Folded.substr(i, End - i));
      i = End;
      }
  if (Words.empty())
     return ApiReply::Error(400, "bad_text", "there is nothing to search for");
  std::vector<std::pair<const cChannel *, const cEvent *>> Found;
  std::vector<std::pair<std::pair<time_t, int>, size_t>> Order; // start and channel number, index in Found
  const time_t Now = time(NULL);
  LOCK_CHANNELS_READ;
  LOCK_SCHEDULES_READ;
  for (const cSchedule *Schedule = Schedules->First(); Schedule; Schedule = Schedules->Next(Schedule)) {
      const cChannel *Channel = Channels->GetByChannelID(Schedule->ChannelID(), true);
      if (!Channel)
         continue;
      for (const cEvent *Event = Schedule->Events()->First(); Event; Event = Schedule->Events()->Next(Event)) {
          if (Event->EndTime() <= Now)
             continue;
          std::string s = Fold(ToUtf8(Event->Title()) + "\n" + ToUtf8(Event->ShortText()));
          auto Matches = [&] { return std::all_of(Words.begin(), Words.end(), [&](const std::string &w) { return s.find(w) != std::string::npos; }); };
          bool Match = Matches();
          if (!Match && Descriptions) {
             s += "\n" + Fold(ToUtf8(Event->Description()));
             Match = Matches();
             }
          if (Match) {
             Order.push_back(std::make_pair(std::make_pair(Event->StartTime(), Channel->Number()), Found.size()));
             Found.push_back(std::make_pair(Channel, Event));
             }
          }
      }
  std::sort(Order.begin(), Order.end());
  const bool More = Order.size() > MAX_FOUND;
  if (More)
     Order.resize(MAX_FOUND);
  std::string List;
  for (const auto &o : Order) {
      const auto &f = Found[o.second];
      AddTo(List, cJson().Add("channel", *f.first->GetChannelID().ToString()).Object("event", EventJson(f.second, MAX_TEXT)).Get());
      }
  return Reply(cJson().Object("events", "[" + List + "]").Flag("more", More).Get());
}

// All present and upcoming programmes with the same title, on any channel.
ApiReply cVdrApi::Repeats(const std::string &Channel, uint32_t EventId)
{
  std::vector<std::pair<time_t, std::string>> Found;
  time_t Now = time(NULL);
  LOCK_CHANNELS_READ;
  const cChannel *c = FindChannel(Channels, Channel);
  if (!c)
     return UnknownChannel();
  LOCK_SCHEDULES_READ;
  const cEvent *Wanted = NULL;
  if (const cSchedule *Schedule = Schedules->GetSchedule(c)) {
     for (const cEvent *Event = Schedule->Events()->First(); Event && !Wanted; Event = Schedule->Events()->Next(Event)) {
         if (Event->EventID() == EventId)
            Wanted = Event;
         }
     }
  if (!Wanted)
     return ApiReply::Error(404, "unknown_event", "there is no such programme");
  if (Wanted->Title() && *Wanted->Title()) {
     for (const cSchedule *Schedule = Schedules->First(); Schedule; Schedule = Schedules->Next(Schedule)) {
         for (const cEvent *Event = Schedule->Events()->First(); Event; Event = Schedule->Events()->Next(Event)) {
             if (Event != Wanted && Event->EndTime() > Now && Event->Title() && strcasecmp(Event->Title(), Wanted->Title()) == 0)
                Found.push_back(std::make_pair(Event->StartTime(), cJson().Add("channel", *Schedule->ChannelID().ToString()).Object("event", EventJson(Event, MAX_TEXT)).Get()));
             }
         }
     }
  std::sort(Found.begin(), Found.end());
  if (Found.size() > MAX_REPEATS)
     Found.resize(MAX_REPEATS);
  std::string List;
  for (size_t i = 0; i < Found.size(); i++)
      AddTo(List, Found[i].second);
  return ListReply("events", List);
}

ApiReply cVdrApi::Schedule(const std::string &Channel)
{
  std::string List;
  time_t Now = time(NULL);
  LOCK_CHANNELS_READ;
  const cChannel *c = FindChannel(Channels, Channel);
  if (!c)
     return UnknownChannel();
  LOCK_SCHEDULES_READ;
  if (const cSchedule *Schedule = Schedules->GetSchedule(c)) {
     for (const cEvent *Event = Schedule->Events()->First(); Event; Event = Schedule->Events()->Next(Event)) {
         if (Event->EndTime() > Now)
            AddTo(List, EventJson(Event, SIZE_MAX));
         }
     }
  return ListReply("events", List);
}

ApiReply cVdrApi::Timers(void)
{
  std::string List;
  LOCK_TIMERS_READ;
  LOCK_CHANNELS_READ;
  (void)Channels; // protects Timer->Channel()
  for (const cTimer *Timer = Timers->First(); Timer; Timer = Timers->Next(Timer)) {
      if (Timer->Remote() || !Timer->Channel())
         continue;
      cJson j;
      j.Add("id", Timer->Id()).Add("channel", *Timer->Channel()->GetChannelID().ToString()).Add("title", Timer->File());
      j.Flag("active", Timer->HasFlags(tfActive)).Flag("recording", Timer->Recording());
      if (Timer->IsSingleEvent()) {
         time_t Start = TimerStart(Timer);
         time_t Stop = cTimer::SetTime(Timer->Day(), cTimer::TimeToInt(Timer->Stop()));
         if (Stop <= Start)
            Stop = cTimer::SetTime(cTimer::IncDay(Timer->Day(), 1), cTimer::TimeToInt(Timer->Stop()));
         j.Add("start", Start).Add("stop", Stop);
         }
      else {
         // Not "start", because old apps would send that when deleting the timer.
         Timer->Matches(0, true); // sets the times of the next recording
         j.Flag("repeating", true).Add("days", Timer->WeekDays()).Add("nextStart", Timer->StartTime()).Add("nextStop", Timer->StopTime());
         }
      AddTo(List, j.Get());
      }
  return ListReply("timers", List);
}

// VDR limits the names of directories if it has been started with --vfat (40 bytes) or
// --dirnames, and a recording's name is that of its directory. This is the length
// there, see VDR's LimitNameLengths().
static size_t DirectoryNameLength(const std::string &Name)
{
  size_t Length = 0;
  for (size_t i = 0; i < Name.size(); i++)
      Length += DirectoryEncoding && (strchr("\"\\/:*?|<>#", Name[i]) || (Name[i] == '.' && i + 1 == Name.size())) ? 3 : 1;
  return Length;
}

// Is Name the beginning of Title? Blanks and underscores are the same in names of directories.
static bool Begins(const std::string &Title, const std::string &Name)
{
  if (Title.size() < Name.size())
     return false;
  for (size_t i = 0; i < Name.size(); i++) {
      if (Title[i] != Name[i] && !(strchr(" _\n~", Title[i]) && strchr(" _", Name[i])))
         return false;
      }
  return true;
}

// The name of a recording before VDR has shortened it, in UTF-8. The missing part is
// taken from the programme's title or short text, or shown as "…" if it isn't there.
// Empty if nothing is missing.
static std::string FullName(const cRecording *Recording)
{
  const std::string Name = Recording->Name() ? Recording->Name() : "";
  std::string Full;
  bool Shortened = false;
  for (size_t Begin = 0; Begin <= Name.size(); ) {
      size_t End = std::min(Name.find(FOLDERDELIMCHAR, Begin), Name.size());
      std::string Part = Name.substr(Begin, End - Begin);
      Begin = End + 1;
      std::string Mark; // VDR adds a '%' to cut recordings afterwards
      if (Part[0] == '%') {
         Mark = "%";
         Part.erase(0, 1);
         }
      // The next character didn't fit, it may need up to four bytes:
      const size_t Length = DirectoryNameLength(Part);
      std::string Text = ToUtf8(Part.c_str());
      if (Length + 4 > size_t(DirectoryNameMax) && Length <= size_t(DirectoryNameMax)) {
         if (Text[0] == '@') {
            Mark += "@";
            Text.erase(0, 1);
            }
         bool Known = false;
         for (const char *s : { Recording->Info()->Title(), Recording->Info()->ShortText() }) {
             std::string Title = ToUtf8(s);
             if (!Known && !Text.empty() && Begins(Title, Text)) {
                Known = true;
                if (Title.size() > Text.size()) {
                   Shortened = true;
                   Text = Title;
                   for (char &c : Text) {
                       if (c == FOLDERDELIMCHAR || c == '\n')
                          c = ' ';
                       }
                   }
                }
             }
         if (!Known) {
            Shortened = true;
            Text.erase(Text.find_last_not_of(' ') + 1);
            Text += "…";
            }
         }
      Full += (Full.empty() ? "" : "~") + Mark + Text;
      }
  return Shortened ? Full : "";
}

static cJson RecordingJson(const cRecording *Recording)
{
  cJson j;
  j.Add("id", Recording->Id()).Add("name", Recording->Name()).Add("start", Recording->Start());
  std::string Name = FullName(Recording);
  if (!Name.empty())
     j.Object("fullName", JsonString(Name));
  int Length = Recording->LengthInSeconds();
  if (Length >= 0)
     j.Add("duration", Length);
  j.Flag("new", Recording->IsNew());
#if VDRVERSNUM >= 20600
  j.Flag("errors", Recording->Info()->Errors() > 0);
#endif
  return j;
}

// Returns false if the format isn't known yet.
bool cVdrApi::AddFormat(cJson &Json, const cRecording *Recording)
{
  RecordingFormat Format;
  bool Known = Recording->IsPesRecording() || formats.Get(Recording->FileName(), Format);
#if VDRVERSNUM >= 20606
  if (Recording->Info()->FrameWidth() > 0 && Recording->Info()->FrameHeight() > 0) { // 0 for recordings made by older versions
     Format.width = Recording->Info()->FrameWidth();
     Format.height = Recording->Info()->FrameHeight();
     }
#endif
  if (Format.width > 0 && Format.height > 0)
     Json.Add("width", Format.width).Add("height", Format.height);
  Json.Flag("dolby", Format.dolby);
  return Known;
}

// The space for recordings, as VDR itself shows it: deleted recordings count as free,
// because VDR removes them as soon as it needs the space.
static std::string DiskJson(void)
{
  int FreeMB = 0;
  int UsedMB = 0;
  cVideoDirectory::VideoDiskSpace(&FreeMB, &UsedMB);
  if (FreeMB < 0 || UsedMB < 0 || FreeMB + int64_t(UsedMB) == 0)
     return "";
  return cJson().Add("total", (FreeMB + int64_t(UsedMB)) * MEGABYTE(1)).Add("free", int64_t(FreeMB) * MEGABYTE(1)).Get();
}

ApiReply cVdrApi::Recordings(void)
{
  std::string Disk = DiskJson(); // has a lock of its own
  std::string List;
  bool Complete = true;
  LOCK_RECORDINGS_READ;
  for (const cRecording *Recording = Recordings->First(); Recording; Recording = Recordings->Next(Recording)) {
      cJson j = RecordingJson(Recording);
      Complete &= AddFormat(j, Recording);
      AddTo(List, j.Get());
      }
  // As long as "scanning" is set, more formats will be available soon.
  cJson j;
  j.Object("recordings", "[" + List + "]").Flag("scanning", !Complete);
  if (!Disk.empty())
     j.Object("disk", Disk);
  return Reply(j.Get());
}

static ApiReply UnknownRecording(void)
{
  return ApiReply::Error(404, "unknown_recording", "there is no such recording");
}

ApiReply cVdrApi::Recording(int Id)
{
  LOCK_RECORDINGS_READ;
  const cRecording *Recording = Recordings->GetById(Id);
  if (!Recording)
     return UnknownRecording();
  const cRecordingInfo *Info = Recording->Info();
  cJson j = RecordingJson(Recording);
  AddFormat(j, Recording);
  return Reply(j.Add("channelName", Info->ChannelName())
                .Add("title", Info->Title())
                .Add("shortText", Info->ShortText())
                .Add("description", Info->Description())
                .Get());
}

ApiReply cVdrApi::PressKey(const std::string &Key)
{
  if (!cRemote::Enabled())
     return ApiReply::Error(503, "keys_disabled", "VDR doesn't accept keys at the moment");
  eKeys k = cKey::FromString(Key.c_str());
  if (k == kNone)
     return ApiReply::Error(404, "unknown_key", "there is no such key");
  if (!cRemote::Put(k))
     return ApiReply::Error(503, "too_many_keys", "VDR has not yet handled the previous keys");
  return ApiReply();
}

ApiReply cVdrApi::SwitchChannel(const std::string &Channel)
{
  LOCK_CHANNELS_READ;
  const cChannel *c = FindChannel(Channels, Channel);
  if (!c)
     return UnknownChannel();
  if (!cDevice::PrimaryDevice()->SwitchChannel(c, true))
     return ApiReply::Error(503, "cant_switch", "VDR can't switch to this channel");
  return Reply(ChannelJson(c));
}

static ApiReply BadTimer(const char *Message)
{
  return ApiReply::Error(400, "bad_timer", Message);
}

static int ClockTime(time_t Time)
{
  struct tm t;
  localtime_r(&Time, &t);
  return t.tm_hour * 100 + t.tm_min;
}

// Changes only what is given and leaves everything else as it is, such as the priority.
ApiReply cVdrApi::EditTimer(int Id, const ApiRequest &Request)
{
  const bool NewTimes = !Request.Arg("newStart").empty() || !Request.Arg("newStop").empty();
  const std::string &Days = Request.Arg("days");
  const std::string &Active = Request.Arg("active");
  std::string Title = FromUtf8(Request.Arg("title"));
  for (char &c : Title) {
      if ((unsigned char)c < ' ')
         c = ' ';
      }
  LOCK_TIMERS_WRITE;
  Timers->SetExplicitModify();
  cTimer *Timer = Timers->GetById(Id);
  if (!Timer)
     return ApiReply::Error(404, "unknown_timer", "there is no such timer");
  const bool Single = Timer->IsSingleEvent();
  // The times of the next recording, or of the current one:
  if (!Single)
     Timer->Matches(0, true);
  const time_t OldStart = Single ? TimerStart(Timer) : Timer->StartTime();
  if (Single && !SameStart(Request, OldStart))
     return Changed();
  if (!Request.Arg("title").empty() && Title.find_first_not_of(' ') == std::string::npos)
     return BadTimer("the title is empty");
  if (!Active.empty() && Active != "0" && Active != "1")
     return BadTimer("active must be 0 or 1");
  if (!Days.empty() && (Single || !isnumber(Days.c_str()) || atoi(Days.c_str()) < 1 || atoi(Days.c_str()) > 127))
     return BadTimer("days must be 1 to 127 and is only possible for repeating timers");
  time_t Start = Request.Arg("newStart").empty() ? OldStart : strtoll(Request.Arg("newStart").c_str(), NULL, 10);
  time_t Stop = strtoll(Request.Arg("newStop").c_str(), NULL, 10);
  if (NewTimes) {
     Start -= Start % 60;
     Stop -= Stop % 60;
     if (Start <= 0 || Stop <= Start || Stop - Start >= MAX_TIMER)
        return BadTimer("newStop is required and must be less than 24 hours after newStart");
     if (Single && Stop <= time(NULL))
        return BadTimer("the end is in the past");
#if VDRVERSNUM >= 20600
     if (Timer->HasFlags(tfSpawned))
        return ApiReply::Error(409, "timer_automatic", "VDR adjusts the times of this timer to the programme guide");
#endif
     }
  // The recording already has its name and its beginning:
  if (Timer->Recording() && (Start != OldStart || !Title.empty() || !Days.empty() || Active == "0"))
     return ApiReply::Error(409, "timer_recording", "only the end can be changed while recording");
  // Like VDR itself, change a copy. Assigning it makes VDR look for the event again.
  cTimer t = *Timer;
  if (NewTimes) {
     if (Single)
        t.SetDay(cTimer::SetTime(Start, 0));
     t.SetStart(ClockTime(Start));
     t.SetStop(ClockTime(Stop));
     t.ClrFlags(tfVps); // otherwise the broadcaster's times would be used
     }
  if (!Title.empty())
     t.SetFile(Title.c_str());
  if (!Days.empty())
     t.SetWeekDays(atoi(Days.c_str()));
  if (Active == "1")
     t.SetFlags(tfActive);
  else if (Active == "0")
     t.ClrFlags(tfActive);
  *Timer = t;
#if VDRVERSNUM >= 20600
  if (Timer->IsPatternTimer())
     Timer->SetEvent(NULL);
  Timer->TriggerRespawn();
#endif
  Timer->Matches(0, true); // sets the new times
  Timers->SetModified();
  isyslog("vdrpilot: %s modified timer %s (%s)", Request.address.c_str(), *Timer->ToDescr(), Timer->HasFlags(tfActive) ? "active" : "inactive");
  return ApiReply();
}

ApiReply cVdrApi::NewTimer(const ApiRequest &Request)
{
  time_t Start = strtoll(Request.Arg("start").c_str(), NULL, 10);
  time_t Stop = strtoll(Request.Arg("stop").c_str(), NULL, 10);
  std::string Title = FromUtf8(Request.Arg("title"));
  for (char &c : Title) {
      if (c == ':')
         c = '|'; // see cTimer::Parse()
      else if ((unsigned char)c < ' ')
         c = ' ';
      }
  if (Start <= 0 || Stop <= Start || Stop - Start >= MAX_TIMER || Title.find_first_not_of(' ') == std::string::npos)
     return ApiReply::Error(400, "bad_timer", "channel, start, stop and title are required");
  std::string ChannelID;
  {
    LOCK_CHANNELS_READ;
    const cChannel *c = FindChannel(Channels, Request.Arg("channel"));
    if (!c)
       return UnknownChannel();
    ChannelID = *c->GetChannelID().ToString();
  }
  struct tm t1, t2;
  localtime_r(&Start, &t1);
  localtime_r(&Stop, &t2);
  // The same priority and lifetime as before with SVDRP:
  cString Definition = cString::sprintf("%d:%s:%04d-%02d-%02d:%02d%02d:%02d%02d:50:99:%s:", tfActive, ChannelID.c_str(),
                                        t1.tm_year + 1900, t1.tm_mon + 1, t1.tm_mday, t1.tm_hour, t1.tm_min, t2.tm_hour, t2.tm_min, Title.c_str());
  std::unique_ptr<cTimer> Timer(new cTimer);
  if (!Timer->Parse(Definition))
     return ApiReply::Error(400, "bad_timer", "VDR doesn't accept this timer");
  LOCK_TIMERS_WRITE;
  // The app repeats its request if the connection was lost:
  if (cTimer *t = Timers->GetTimer(Timer.get())) {
     if (t->IsSingleEvent()) {
        t->SetFlags(tfActive);
        return Reply(cJson().Add("id", t->Id()).Get());
        }
     }
  Timer->ClrFlags(tfRecording);
  cTimer *t = Timer.release();
  Timers->Add(t);
  isyslog("vdrpilot: %s added timer %s", Request.address.c_str(), *t->ToDescr());
  return Reply(cJson().Add("id", t->Id()).Get());
}

ApiReply cVdrApi::DeleteTimer(int Id, const ApiRequest &Request)
{
  LOCK_TIMERS_WRITE;
  Timers->SetExplicitModify();
  cTimer *Timer = Timers->GetById(Id);
  if (!Timer)
     return ApiReply::Error(404, "unknown_timer", "there is no such timer");
  if (!SameStart(Request, TimerStart(Timer)))
     return Changed();
  if (Timer->Recording()) {
#if VDRVERSNUM >= 20800
     cRecordControls::Stop(Timer);
#else
     Timer->Skip();
     cRecordControls::Process(Timers, time(NULL));
#endif
     }
#if VDRVERSNUM >= 20600
  Timer->TriggerRespawn();
#endif
  isyslog("vdrpilot: %s deleted timer %s", Request.address.c_str(), *Timer->ToDescr());
  Timers->Del(Timer);
  Timers->SetModified();
  return ApiReply();
}

ApiReply cVdrApi::DeleteRecording(int Id, const ApiRequest &Request)
{
  LOCK_RECORDINGS_WRITE;
  Recordings->SetExplicitModify();
  cRecording *Recording = Recordings->GetById(Id);
  if (!Recording)
     return UnknownRecording();
  if (!SameStart(Request, Recording->Start()))
     return Changed();
  if (int Use = Recording->IsInUse()) {
     if (Use & ruTimer)
        return ApiReply::Error(409, "in_use_timer", "the recording is still running");
     if (Use & ruReplay)
        return ApiReply::Error(409, "in_use_replay", "the recording is being replayed");
     return ApiReply::Error(409, "in_use", "the recording is being edited, copied or moved");
     }
  cString FileName = Recording->FileName();
  if (!Recording->Delete())
     return ApiReply::Error(500, "cant_delete", "VDR can't delete the recording");
#if VDRVERSNUM >= 20800
  LOCK_DELETEDRECORDINGS_WRITE;
  Recordings->Del(Recording, false);
  DeletedRecordings->Add(Recording);
#else
  Recordings->DelByName(FileName);
#endif
  Recordings->SetModified();
  isyslog("vdrpilot: %s deleted recording %s", Request.address.c_str(), *FileName);
  return ApiReply();
}

ApiReply cVdrApi::Play(int Id, const ApiRequest &Request)
{
  cString FileName;
  bool IsPesRecording = false;
  {
    LOCK_RECORDINGS_READ; // must not be held during the call to cControl::Shutdown()
    const cRecording *Recording = Recordings->GetById(Id);
    if (!Recording)
       return UnknownRecording();
    if (!SameStart(Request, Recording->Start()))
       return Changed();
    FileName = Recording->FileName();
    IsPesRecording = Recording->IsPesRecording();
  }
  cReplayControl::SetRecording(NULL);
  cControl::Shutdown();
  if (Request.Arg("from") == "begin")
     cResumeFile(FileName, IsPesRecording).Delete();
  cReplayControl::SetRecording(FileName);
  cControl::Launch(new cReplayControl);
  cControl::Attach();
  return ApiReply();
}

ApiReply cVdrApi::FindRecording(int Id, const ApiRequest &Request, RecordingFiles &Files)
{
  LOCK_RECORDINGS_READ;
  const cRecording *Recording = Recordings->GetById(Id);
  if (!Recording)
     return UnknownRecording();
  if (!SameStart(Request, Recording->Start()))
     return Changed();
  if (Recording->IsPesRecording())
     return ApiReply::Error(501, "old_format", "recordings made by VDR versions before 1.7 can't be streamed");
  Files.directory = Recording->FileName();
  Files.name = Recording->Name();
  Files.framesPerSecond = Recording->FramesPerSecond();
  return ApiReply();
}

std::string cVdrApi::Grab(int Width, int Height, int Quality)
{
  if (PilotOsdActive())
     return ""; // there is no output device
  std::lock_guard<std::mutex> lock(grabMutex);
  auto Now = std::chrono::steady_clock::now();
  if (grabFailed != std::chrono::steady_clock::time_point() && Now - grabFailed < std::chrono::seconds(GRAB_RETRY))
     return "";
  cDevice *Device = cDevice::PrimaryDevice();
  int Size = 0;
  LimitPictureSize(Width, Height);
  bool Scale = Width > 0 && Height > 0;
  uchar *Image = Device ? Device->GrabImage(Size, true, constrain(Quality, 1, 100), Scale ? Width : -1, Scale ? Height : -1) : NULL;
  std::string s;
  if (Image && Size > 2 && Image[0] == 0xFF && Image[1] == 0xD8)
     s.assign((const char *)Image, Size);
  free(Image);
  grabFailed = s.empty() ? Now : std::chrono::steady_clock::time_point();
  return s;
}
