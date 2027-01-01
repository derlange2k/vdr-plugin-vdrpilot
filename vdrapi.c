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
#include <ctype.h>
#include <map>
#include <memory>
#include <set>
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
#define SYSTEM_TIME 1000        // ms, several apps get the same reply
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
  cJson &Number(const char *Name, double Value, int Digits) { return Raw(Name, Decimal(Value, Digits)); }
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

cJson cVdrApi::ChannelObject(const cChannel *Channel)
{
  cJson j;
  return j.Add("number", Channel->Number())
                .Add("id", *Channel->GetChannelID().ToString())
                .Add("name", Channel->Name())
                .Add("shortName", Channel->ShortName())
                .Add("logo", logos.Address(*Channel->GetChannelID().ToString(), Channel->Name()).c_str())
                .Add("provider", Channel->Provider())
                .Add("source", *cSource::ToString(Channel->Source()))
                .Flag("radio", !Channel->Vpid())
                .Flag("teletext", Channel->Tpid())
                .Flag("encrypted", Channel->Ca() >= CA_ENCRYPTED_MIN);
}

std::string cVdrApi::ChannelJson(const cChannel *Channel, const char *Group)
{
  return ChannelObject(Channel).Add("group", Group).Get();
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

cVdrApi::cVdrApi(const char *Version, AccessCheck Allowed, SourceFactory &Factory, SessionManager &Manager, ChannelLogos &Logos)
:version(Version)
,allowed(Allowed)
,manager(Manager)
,logos(Logos)
,probe(Factory)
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
     if (p.size() == 1 && What == "system")
        return System();
     if (p.size() == 1 && What == "channels")
        return Channels();
     if (p.size() == 1 && What == "channels.conf")
        return ExportChannels();
     if (p.size() == 1 && What == "channellist")
        return ChannelList();
     if (p.size() == 2 && What == "channellist")
        return ChannelData(p[1]);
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
     if (p.size() == 1 && What == "exports") {
        ApiReply r;
        r.body = exporter.ListJson();
        return r;
        }
     }
  else {
     std::lock_guard<std::mutex> lock(mutex);
     if (Post && p.size() == 2 && What == "key")
        return PressKey(p[1]);
     if (Post && p.size() == 2 && What == "channel")
        return SwitchChannel(p[1]);
     if (Post && p.size() == 1 && What == "channels.conf")
        return ImportChannels(Request);
     if (Post && p.size() == 1 && What == "channellist")
        return NewEntry(Request);
     if (Post && p.size() == 2 && What == "channellist")
        return p[1] == "move" ? MoveEntries(Request) : p[1] == "delete" ? DeleteEntries(Request) : EditEntry(p[1], Request);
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
     if (Post && p.size() == 3 && What == "recordings" && p[2] == "export")
        return Export(Id, Request);
     if (Delete && p.size() == 2 && What == "exports")
        return exporter.Remove(Id) ? ApiReply() : ApiReply::Error(404, "unknown_export", "there is no such export");
     }
  return ApiReply::Error(404, "not_found", "there is nothing at this address");
}

ApiReply cVdrApi::Info(void)
{
  cJson j;
  j.Add("api", API_VERSION).Add("plugin", version).Add("vdr", VDRVERSION).Add("name", Setup.SVDRPHostName).Flag("export", !exporter.Directory().empty());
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

// --- List of channels with its groups --------------------------------------

typedef std::vector<cChannel *> tEntries;

// Channels have an ID of their own, groups get one from their position and text. So
// it's no longer valid if the group has been changed or another one was put before it.
static std::string EntryId(const cChannel *Channel, int &Groups)
{
  if (!Channel->GroupSep())
     return *Channel->GetChannelID().ToString();
  uint32_t Hash = 2166136261u;
  cString Line = Channel->ToText();
  for (const char *s = Line; *s; s++)
      Hash = (Hash ^ (unsigned char)*s) * 16777619u;
  return *cString::sprintf("group-%d-%08x", ++Groups, Hash);
}

static tEntries Entries(cChannels *Channels)
{
  tEntries List;
  for (cChannel *Channel = Channels->First(); Channel; Channel = Channels->Next(Channel))
      List.push_back(Channel);
  return List;
}

static cChannel *FindEntry(const tEntries &List, const std::string &Id)
{
  int Groups = 0;
  for (cChannel *Channel : List) {
      if (EntryId(Channel, Groups) == Id)
         return Channel;
      }
  return NULL;
}

static bool Contains(const tEntries &List, const cChannel *Channel)
{
  return std::find(List.begin(), List.end(), Channel) != List.end();
}

static std::vector<std::string> SplitText(const std::string &s, char Delimiter)
{
  std::vector<std::string> Parts;
  size_t Begin = 0;
  for (size_t End; (End = s.find(Delimiter, Begin)) != std::string::npos; Begin = End + 1)
      Parts.push_back(s.substr(Begin, End - Begin));
  Parts.push_back(s.substr(Begin));
  return Parts;
}

// The entries with the comma separated IDs, in the order of the list. False if one is missing.
// Ids come as the content of the request, thousands of them were too long for its address.
static bool FindEntries(const tEntries &List, const std::string &Ids, tEntries &Found)
{
  std::vector<std::string> Parts = SplitText(Ids, ',');
  std::set<std::string> Wanted(Parts.begin(), Parts.end());
  int Groups = 0;
  for (cChannel *Channel : List) {
      if (Wanted.count(EntryId(Channel, Groups)))
         Found.push_back(Channel);
      }
  return Found.size() == Wanted.size();
}

// Makes List the list of channels. The channels in Removed are deleted, all others that
// were there before must be part of List. Does the same as VDR's menu "Channels".
static void Rearrange(cChannels *Channels, const tEntries &List, const tEntries &Removed = tEntries())
{
  const int OldNumber = cDevice::CurrentChannel();
  cChannel *Old = Channels->GetByNumber(OldNumber);
  cChannel *Current = Old;
  std::set<cChannel *> Gone(Removed.begin(), Removed.end());
  if (Current && Gone.count(Current)) {
     auto Usable = [&](cChannel *c) { return !c->GroupSep() && !Gone.count(c); };
     while (Current && !Usable(Current))
           Current = Channels->Next(Current);
     if (!Current) {
        for (Current = Old; Current && !Usable(Current); )
            Current = Channels->Prev(Current);
        }
     }
  for (cChannel *Channel : Removed)
      Channels->Del(Channel);
  while (cChannel *Channel = Channels->First())
        Channels->cListBase::Del(Channel, false);
  for (cChannel *Channel : List)
      Channels->Add(Channel);
  Channels->ReNumber();
  Channels->SetModifiedByUser();
  Channels->SetModified();
  if (Current && cDevice::PrimaryDevice()) {
     if (Current != Old && (!cDevice::PrimaryDevice()->Replaying() || cDevice::PrimaryDevice()->Transferring()))
        Channels->SwitchTo(Current->Number());
     else if (Current->Number() != OldNumber)
        cDevice::SetCurrentChannel(Current->Number());
     }
}

// The fields of a line in channels.conf after the name:
static const struct { const char *name; const char *characters; int max; } ChannelFields[] = {
  { "frequency",  "0123456789", 999999999 },
  { "parameters", NULL, 0 },
  { "source",     NULL, 0 },
  { "symbolRate", "0123456789", 999999999 },
  { "video",      "0123456789+=", 0 },
  { "audio",      NULL, 0 },
  { "teletext",   NULL, 0 },
  { "ca",         "0123456789abcdefABCDEF,", 0 },
  { "sid",        "0123456789", 65535 },
  { "nid",        "0123456789", 65535 },
  { "tid",        "0123456789", 65535 },
  { "rid",        "0123456789", 65535 },
  };
static const size_t NumChannelFields = sizeof(ChannelFields) / sizeof(*ChannelFields);

struct ChannelText {
  std::string name, shortName, provider;
  std::vector<std::string> fields = std::vector<std::string>(NumChannelFields, "0");
};

static ChannelText SplitChannel(const cChannel *Channel)
{
  // Not from the channel's functions, whose names may contain the source.
  ChannelText Text;
  std::vector<std::string> Parts = SplitText(*Channel->ToText(), ':');
  std::string Name = Parts[0];
  std::replace(Name.begin(), Name.end(), '|', ':');
  size_t p = Name.find(';');
  if (p != std::string::npos) {
     Text.provider = Name.substr(p + 1);
     Name.erase(p);
     }
  p = Name.rfind(',');
  if (p != std::string::npos) {
     Text.shortName = Name.substr(p + 1);
     Name.erase(p);
     }
  Text.name = Name;
  for (size_t i = 0; i < NumChannelFields && i + 1 < Parts.size(); i++)
      Text.fields[i] = Parts[i + 1];
  return Text;
}

// Replaces characters that have a meaning in channels.conf, and spaces around the text.
static std::string CleanName(const std::string &Utf8, const char *Forbidden = "")
{
  std::string s = FromUtf8(Utf8);
  for (char &c : s) {
      if ((unsigned char)c < ' ' || strchr(Forbidden, c))
         c = ' ';
      else if (c == ':')
         c = '|';
      }
  s.erase(0, s.find_first_not_of(' '));
  s.erase(s.find_last_not_of(' ') + 1);
  return s;
}

static ApiReply BadChannel(const std::string &Message)
{
  return ApiReply::Error(400, "bad_channel", Message);
}

// Changes what is given and makes a channel of it.
static ApiReply ParseChannel(ChannelText Text, const ApiRequest &Request, cChannel &Channel)
{
  auto Given = [&](const char *Name) { return Request.args.count(Name) > 0; };
  // The rest has no characters to be replaced, except for what VDR has written itself.
  std::string Name = CleanName(Given("name") ? Request.Arg("name") : ToUtf8(Text.name.c_str()), ";");
  std::string ShortName = CleanName(Given("shortName") ? Request.Arg("shortName") : ToUtf8(Text.shortName.c_str()), ",;");
  std::string Provider = CleanName(Given("provider") ? Request.Arg("provider") : ToUtf8(Text.provider.c_str()));
  if (Name.empty())
     return BadChannel("name: missing");
  std::string Line = Name;
  if (!ShortName.empty() || Name.find(',') != std::string::npos)
     Line += "," + ShortName;
  if (!Provider.empty())
     Line += ";" + Provider;
  for (size_t i = 0; i < NumChannelFields; i++) {
      const auto &Field = ChannelFields[i];
      std::string Value = Given(Field.name) ? Request.Arg(Field.name) : Text.fields[i];
      if (Value.empty())
         Value = "0";
      bool Ok = Value.size() < 200;
      for (unsigned char c : Value)
          Ok = Ok && c > ' ' && c < 0x7F && c != ':' && (!Field.characters || strchr(Field.characters, c));
      if (Field.max)
         Ok = Ok && Value.size() < 10 && atoi(Value.c_str()) <= Field.max;
      else if (i >= 4 && i <= 6) // PIDs
         Ok = Ok && isdigit((unsigned char)Value[0]);
      if (!Ok)
         return BadChannel(std::string(Field.name) + ": invalid value");
      Line += ":" + Value;
      }
  if (Request.args.count("sid") && atoi(Request.Arg("sid").c_str()) == 0)
     return BadChannel("sid: missing");
  // VDR would accept any letter:
  if (Request.args.count("source") && Request.Arg("source") != Text.fields[2] && Sources.Count() && !Sources.Get(cSource::FromString(Request.Arg("source").c_str())))
     return BadChannel("source: not in sources.conf");
  if (!Channel.Parse(Line.c_str()) || Channel.GroupSep())
     return BadChannel("VDR doesn't accept this channel");
  if (!Channel.Frequency() && (Channel.IsSat() || Channel.IsCable() || Channel.IsTerr()))
     return BadChannel("frequency: missing");
  return ApiReply();
}

// A group begins with a separator. With a number, the following channels are counted from there.
static ApiReply ParseGroup(const cChannel *Old, const ApiRequest &Request, cChannel &Group)
{
  std::string Name = Request.args.count("name") || !Old ? CleanName(Request.Arg("name")) : Old->Name();
  std::string Number = Request.args.count("number") || !Old ? Request.Arg("number") : std::to_string(Old->Number());
  if (Number.size() > 6 || Number.find_first_not_of("0123456789") != std::string::npos)
     return ApiReply::Error(400, "bad_group", "number: invalid value");
  const int n = atoi(Number.c_str());
  if (n == 0)
     Name.erase(0, Name.find_first_not_of("@ ")); // would become a number when read again
  if (Name.empty() && n == 0)
     return ApiReply::Error(400, "bad_group", "name: missing");
  if (!Group.Parse(((n ? ":@" + std::to_string(n) + " " : ":") + Name).c_str()))
     return ApiReply::Error(400, "bad_group", "VDR doesn't accept this group");
  return ApiReply();
}

static ApiReply EntryReply(cChannels *Channels, const cChannel *Channel)
{
  int Groups = 0;
  for (const cChannel *c = Channels->First(); c; c = Channels->Next(c)) {
      std::string Id = EntryId(c, Groups);
      if (c == Channel)
         return Reply(cJson().Add("id", Id.c_str()).Get());
      }
  return ApiReply();
}

ApiReply cVdrApi::ChannelList(void)
{
  std::string List;
  std::string SourceList;
  int Groups = 0;
  LOCK_TIMERS_READ;
  LOCK_CHANNELS_READ;
  for (const cChannel *Channel = Channels->First(); Channel; Channel = Channels->Next(Channel)) {
      if (Channel->GroupSep()) {
         cJson j;
         j.Add("id", EntryId(Channel, Groups).c_str()).Flag("group", true).Add("name", Channel->Name());
         if (Channel->Number())
            j.Add("number", Channel->Number());
         AddTo(List, j.Get());
         }
      else
         AddTo(List, ChannelObject(Channel).Flag("timer", Timers->UsesChannel(Channel)).Get());
      }
  for (const cSource *Source = Sources.First(); Source; Source = Sources.Next(Source))
      AddTo(SourceList, cJson().Add("id", *cSource::ToString(Source->Code())).Add("name", Source->Description()).Get());
  return Reply(cJson().Object("entries", "[" + List + "]").Object("sources", "[" + SourceList + "]").Get());
}

// All data of a channel as in channels.conf, to change it.
ApiReply cVdrApi::ChannelData(const std::string &Id)
{
  LOCK_CHANNELS_READ;
  const cChannel *Channel = FindChannel(Channels, Id);
  if (!Channel)
     return UnknownChannel();
  ChannelText Text = SplitChannel(Channel);
  cJson j;
  j.Add("id", Id.c_str()).Add("name", Text.name.c_str()).Add("shortName", Text.shortName.c_str()).Add("provider", Text.provider.c_str());
  for (size_t i = 0; i < NumChannelFields; i++)
      j.Add(ChannelFields[i].name, Text.fields[i].c_str());
  return Reply(j.Get());
}

ApiReply cVdrApi::NewEntry(const ApiRequest &Request)
{
  LOCK_CHANNELS_WRITE;
  Channels->SetExplicitModify();
  tEntries List = Entries(Channels);
  auto Position = List.end();
  if (!Request.Arg("before").empty()) {
     Position = std::find(List.begin(), List.end(), FindEntry(List, Request.Arg("before")));
     if (Position == List.end())
        return Changed();
     }
  std::unique_ptr<cChannel> New(new cChannel);
  ApiReply r = Request.Arg("group") == "1" ? ParseGroup(NULL, Request, *New) : ParseChannel(ChannelText(), Request, *New);
  if (!r.error.empty())
     return r;
  if (!New->GroupSep() && !Channels->HasUniqueChannelID(New.get()))
     return ApiReply::Error(409, "duplicate_channel", "there already is a channel with these data");
  cChannel *Channel = New.release();
  List.insert(Position, Channel);
  Rearrange(Channels, List);
  isyslog("vdrpilot: %s added channel %d %s", Request.address.c_str(), Channel->Number(), *Channel->ToText());
  return EntryReply(Channels, Channel);
}

ApiReply cVdrApi::EditEntry(const std::string &Id, const ApiRequest &Request)
{
  LOCK_CHANNELS_WRITE;
  Channels->SetExplicitModify();
  tEntries List = Entries(Channels);
  cChannel *Channel = FindEntry(List, Id);
  if (!Channel)
     return Changed();
  cChannel New;
  ApiReply r = Channel->GroupSep() ? ParseGroup(Channel, Request, New) : ParseChannel(SplitChannel(Channel), Request, New);
  if (!r.error.empty())
     return r;
  if (!New.GroupSep() && !Channels->HasUniqueChannelID(&New, Channel))
     return ApiReply::Error(409, "duplicate_channel", "there already is a channel with these data");
  if (strcmp(*New.ToText(), *Channel->ToText()) != 0) {
     const int Number = Channel->Number(); // until all are numbered again
     *Channel = New;
     if (!Channel->GroupSep())
        Channel->SetNumber(Number);
     Rearrange(Channels, List);
     isyslog("vdrpilot: %s edited channel %d %s", Request.address.c_str(), Channel->Number(), *Channel->ToText());
     }
  return EntryReply(Channels, Channel);
}

ApiReply cVdrApi::MoveEntries(const ApiRequest &Request)
{
  LOCK_CHANNELS_WRITE;
  Channels->SetExplicitModify();
  tEntries List = Entries(Channels), Moved;
  const std::string &Before = Request.Arg("before");
  const cChannel *Target = Before.empty() ? NULL : FindEntry(List, Before);
  if (!FindEntries(List, Request.body, Moved) || (!Before.empty() && !Target))
     return Changed();
  if (Contains(Moved, Target))
     return ApiReply::Error(400, "bad_position", "before must not be one of the moved entries");
  std::set<cChannel *> Moving(Moved.begin(), Moved.end());
  tEntries New;
  for (cChannel *Channel : List) {
      if (Channel == Target)
         New.insert(New.end(), Moved.begin(), Moved.end());
      if (!Moving.count(Channel))
         New.push_back(Channel);
      }
  if (!Target)
     New.insert(New.end(), Moved.begin(), Moved.end());
  if (New != List) {
     Rearrange(Channels, New);
     isyslog("vdrpilot: %s moved %d channels", Request.address.c_str(), int(Moved.size()));
     }
  return ApiReply();
}

ApiReply cVdrApi::DeleteEntries(const ApiRequest &Request)
{
  LOCK_TIMERS_READ; // must be locked before the channels
  LOCK_CHANNELS_WRITE;
  Channels->SetExplicitModify();
  tEntries List = Entries(Channels), Removed, Rest;
  if (!FindEntries(List, Request.body, Removed))
     return Changed();
  std::set<cChannel *> Gone(Removed.begin(), Removed.end());
  bool Any = false;
  for (cChannel *Channel : List) {
      if (!Gone.count(Channel)) {
         Rest.push_back(Channel);
         Any |= !Channel->GroupSep();
         }
      else if (!Channel->GroupSep() && Timers->UsesChannel(Channel))
         return ApiReply::Error(409, "channel_used", ToUtf8(Channel->Name()));
      }
  if (!Any)
     return ApiReply::Error(409, "last_channel", "VDR needs at least one channel");
  const int n = Removed.size();
  Rearrange(Channels, Rest, Removed);
  isyslog("vdrpilot: %s deleted %d channels", Request.address.c_str(), n);
  return ApiReply();
}

ApiReply cVdrApi::ExportChannels(void)
{
  ApiReply r;
  r.type = "text/plain; charset=utf-8";
  r.fileName = "channels.conf";
  r.body.clear();
  LOCK_CHANNELS_READ;
  for (const cChannel *Channel = Channels->First(); Channel; Channel = Channels->Next(Channel))
      r.body += ToUtf8(*Channel->ToText()) + "\n";
  return r;
}

// The text of a file as VDR would read it. Old files may not be in UTF-8.
static std::string ImportText(const std::string &Body)
{
  std::string s = Body.compare(0, 3, "\xEF\xBB\xBF") == 0 ? Body.substr(3) : Body;
  if (ValidUtf8(s) != s) {
     cCharSetConv Conv("ISO-8859-1", "UTF-8");
     s = Conv.Convert(s.c_str());
     }
  return FromUtf8(s);
}

// Reads a channels.conf. By default it replaces the list, with "add" only those channels
// that are missing get appended. With "test" nothing is changed. Existing channels are
// kept as objects, because timers refer to them.
ApiReply cVdrApi::ImportChannels(const ApiRequest &Request)
{
  const bool Add = Request.Arg("add") == "1";
  const bool Test = Request.Arg("test") == "1";
  if (Request.body.find('\0') != std::string::npos)
     return ApiReply::Error(400, "bad_line", "line 1: not a text file");
  std::vector<std::unique_ptr<cChannel>> Parsed;
  std::set<std::string> Ids;
  int Duplicates = 0, NumChannels = 0, Line = 0;
  for (std::string &s : SplitText(ImportText(Request.body), '\n')) {
      Line++;
      s.erase(s.find_last_not_of(" \t\r") + 1);
      s.erase(0, s.find_first_not_of(" \t"));
      if (s.empty())
         continue;
      std::unique_ptr<cChannel> Channel(new cChannel);
      if (!Channel->Parse(s.c_str()))
         return ApiReply::Error(400, "bad_line", "line " + std::to_string(Line) + ": not a channel");
      if (!Channel->GroupSep()) {
         if (!Ids.insert(*Channel->GetChannelID().ToString()).second) {
            Duplicates++;
            continue;
            }
         NumChannels++;
         }
      Parsed.push_back(std::move(Channel));
      }
  if (!NumChannels)
     return ApiReply::Error(400, "no_channels", "there are no channels in this file");

  LOCK_TIMERS_READ;
  LOCK_CHANNELS_WRITE;
  Channels->SetExplicitModify();
  const tEntries Old = Entries(Channels);
  std::map<std::string, cChannel *> Existing;
  for (cChannel *Channel : Old) {
      if (!Channel->GroupSep())
         Existing[*Channel->GetChannelID().ToString()] = Channel;
      }
  tEntries List, Removed, Kept;
  int Added = 0;
  std::vector<std::pair<cChannel *, cChannel *>> Updates; // existing channel, new data
  std::vector<std::unique_ptr<cChannel>> New;             // to be deleted if nothing is changed
  if (Add) {
     List = Old;
     std::unique_ptr<cChannel> Group;
     for (auto &c : Parsed) {
         if (c->GroupSep())
            Group = std::move(c);
         else if (!Existing.count(*c->GetChannelID().ToString())) {
            if (Group) { // only those with new channels
               List.push_back(Group.get());
               New.push_back(std::move(Group));
               }
            List.push_back(c.get());
            New.push_back(std::move(c));
            Added++;
            }
         }
     }
  else {
     for (auto &c : Parsed) {
         auto i = c->GroupSep() ? Existing.end() : Existing.find(*c->GetChannelID().ToString());
         if (i != Existing.end()) {
            List.push_back(i->second);
            Updates.push_back({ i->second, c.get() });
            Existing.erase(i);
            }
         else {
            Added += !c->GroupSep();
            List.push_back(c.get());
            New.push_back(std::move(c));
            }
         }
     for (cChannel *Channel : Old) {
         if (Channel->GroupSep())
            Removed.push_back(Channel);
         else if (Existing.count(*Channel->GetChannelID().ToString()))
            (Timers->UsesChannel(Channel) ? Kept : Removed).push_back(Channel);
         }
     List.insert(List.end(), Kept.begin(), Kept.end());
     }
  int Lost = 0;
  for (cChannel *Channel : Removed)
      Lost += !Channel->GroupSep();
  cJson j;
  j.Add("channels", NumChannels).Add("added", Added).Add("removed", Lost).Add("kept", int(Kept.size())).Add("duplicates", Duplicates);
  if (Test || (Add && !Added))
     return Reply(j.Get());
  if (const char *FileName = Channels->FileName()) {
     cString Backup = cString::sprintf("%s.vdrpilot", FileName);
     cSafeFile f(Backup);
     bool Ok = f.Open();
     for (cChannel *Channel : Old)
         Ok = Ok && Channel->Save(f);
     if (!f.Close() || !Ok)
        return ApiReply::Error(500, "no_backup", "can't write a backup of the present channels");
     }
  for (auto &u : Updates) {
      const int Number = u.first->Number();
      *u.first = *u.second;
      u.first->SetNumber(Number);
      }
  for (auto &c : New)
      c.release();
  Rearrange(Channels, List, Removed);
  isyslog("vdrpilot: %s imported channels, %d added, %d removed", Request.address.c_str(), Added, Lost);
  return Reply(j.Get());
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
  Json.Flag("dolby", Format.dolby).Flag("dolbyPlus", Format.dolbyPlus);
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

// --- State of the system ---------------------------------------------------

struct Tuner {
  cDevice *device;
  cJson json;
  std::string recordings, streams;
};

static void AddName(std::string &List, const std::string &Name)
{
  List += (List.empty() ? "" : ",") + JsonString(Name);
}

// In kHz. Depending on the source, channels.conf contains MHz, kHz or Hz.
static int FrequencyKHz(const cChannel *Channel)
{
  int f = Channel->Frequency();
  if (Channel->IsSat()) {
     while (f > 20000)
           f /= 1000;
     return f * 1000;
     }
  while (f > 1000000)
        f /= 1000;
  return f < 1000 ? f * 1000 : f;
}

// Asks the drivers, so this is done without locking any of VDR's lists.
static std::vector<Tuner> Tuners(void)
{
  std::vector<Tuner> List;
  for (int i = 0; i < cDevice::NumDevices(); i++) {
      cDevice *d = cDevice::GetDevice(i);
      if (!d || d->NumProvidedSystems() <= 0)
         continue; // only an output device
      Tuner t;
      t.device = d;
      // Counts tuners only, VDR's own number includes output devices such as dummydevice:
      t.json.Add("number", int(List.size()) + 1).Add("device", d->DeviceNumber() + 1).Add("name", *d->DeviceName()).Add("type", *d->DeviceType());
      const bool Lock = d->HasLock();
      t.json.Flag("lock", Lock).Flag("receiving", d->Receiving());
      if (Lock) {
         int Strength = d->SignalStrength();
         int Quality = d->SignalQuality();
         if (Strength >= 0)
            t.json.Add("strength", std::min(Strength, 100));
         if (Quality >= 0)
            t.json.Add("quality", std::min(Quality, 100));
         int Valid = 0;
         double Dbm = 0, Cnr = 0;
         if (d->SignalStats(Valid, &Dbm, &Cnr)) {
            if (Valid & DTV_STAT_VALID_STRENGTH)
               t.json.Number("dBm", Dbm, 1);
            if (Valid & DTV_STAT_VALID_CNR)
               t.json.Number("cnr", Cnr, 1);
            }
         // Only numbers, because the tuner may get another channel at any time:
         if (const cChannel *Channel = d->GetCurrentlyTunedTransponder()) {
            if (Channel->Source() && Channel->Frequency()) {
               t.json.Add("source", *cSource::ToString(Channel->Source())).Add("frequency", FrequencyKHz(Channel));
               if (const cSource *Source = Sources.Get(Channel->Source()))
                  t.json.Add("sourceName", Source->Description());
               }
            }
         }
      List.push_back(t);
      }
  return List;
}

// The tuner that most likely receives a channel. VDR doesn't tell which receiver
// belongs to which device.
static Tuner *FindTuner(std::vector<Tuner> &List, const cChannel *Channel)
{
  for (Tuner &t : List) {
      if (t.device->Receiving() && t.device->IsTunedToTransponder(Channel))
         return &t;
      }
  return NULL;
}

std::string cVdrApi::LiveJson(void)
{
  cJson j;
  std::string Key;
  int AudioPid = 0;
  cDevice *Primary = cDevice::PrimaryDevice();
  const bool Output = Primary && Primary->HasDecoder() && !PilotOsdActive();
  if (Output) {
     j.Add("output", *Primary->DeviceName()).Flag("replaying", Primary->Replaying() && !Primary->Transferring());
     if (const tTrackId *Track = Primary->GetTrack(Primary->GetCurrentAudioTrack()))
        AudioPid = Track->id;
     }
  {
    LOCK_CHANNELS_READ;
    const cChannel *Channel = Channels->GetByNumber(cDevice::CurrentChannel());
    if (!Channel)
       return "";
    Key = *Channel->GetChannelID().ToString();
    j.Object("channel", ChannelJson(Channel));
    LOCK_SCHEDULES_READ;
    const cSchedule *Schedule = Schedules->GetSchedule(Channel);
    if (const cEvent *Event = Schedule ? Schedule->GetPresentEvent() : NULL)
       j.Object("event", EventJson(Event, 0));
  }
  const ChannelFormat f = probe.Get(Key);
  j.Flag("scanning", !f.complete && f.error.empty()).Add("error", f.error.c_str());
  if (!f.complete)
     return j.Get();
  if (!f.codec.empty()) {
     cJson v;
     v.Add("codec", f.codec.c_str()).Add("width", f.width).Add("height", f.height).Flag("interlaced", f.interlaced);
     if (f.hertz > 0)
        v.Number("hertz", f.hertz, 2);
     v.Add("aspect", f.aspect.c_str()).Add("hdr", f.hdr.c_str());
     if (f.bits > 0)
        v.Add("bits", f.bits);
     if (f.kbps > 0)
        v.Add("kbps", f.kbps);
     j.Object("video", v.Get());
     }
  std::string Audio;
  for (const AudioFormat &a : f.audio) {
      cJson t;
      t.Add("codec", a.codec.c_str()).Add("name", a.name.c_str());
      if (a.channels > 0)
         t.Add("channels", a.channels);
      if (a.sampleRate > 0)
         t.Add("sampleRate", a.sampleRate);
      if (a.kbps > 0)
         t.Add("kbps", a.kbps);
      AddTo(Audio, t.Flag("current", AudioPid && a.pid == AudioPid).Get());
      }
  return j.Object("audio", "[" + Audio + "]").Get();
}

ApiReply cVdrApi::System(void)
{
  std::lock_guard<std::mutex> lock(systemMutex);
  auto Now = std::chrono::steady_clock::now();
  if (!systemReply.empty() && Now - systemTime < std::chrono::milliseconds(SYSTEM_TIME))
     return Reply(systemReply);
  std::string Computer, Process, Streams;
  monitor.Get(Computer, Process);
  const std::string Disk = DiskJson();
  const std::string Live = LiveJson();
  const std::vector<SessionManager::Info> Sessions = manager.List();
  std::vector<Tuner> Devices = Tuners();
  cJson j, v;
  v.Add("version", VDRVERSION).Add("plugin", version);
  {
    LOCK_TIMERS_READ;
    LOCK_CHANNELS_READ;
    int Active = 0, Recordings = 0, Count = 0;
    for (const cTimer *Timer = Timers->First(); Timer; Timer = Timers->Next(Timer)) {
        if (Timer->Remote() || !Timer->Channel())
           continue;
        Active += Timer->HasFlags(tfActive) ? 1 : 0;
        if (Timer->Recording()) {
           Recordings++;
           if (Tuner *t = FindTuner(Devices, Timer->Channel()))
              AddName(t->recordings, ToUtf8(Timer->File()));
           }
        }
    for (const cChannel *Channel = Channels->First(); Channel; Channel = Channels->Next(Channel))
        Count += Channel->GroupSep() ? 0 : 1;
    v.Add("timers", Active).Add("recording", Recordings).Add("channels", Count);
    if (const cChannel *Channel = Channels->GetByNumber(cDevice::CurrentChannel())) {
       cDevice *Actual = cDevice::ActualDevice();
       for (Tuner &t : Devices)
           t.json.Flag("live", t.device == Actual && t.device->IsTunedToTransponder(Channel));
       }
    for (const SessionManager::Info &s : Sessions) {
        AddTo(Streams, cJson().Object("name", JsonString(ToUtf8(s.name.c_str()))).Flag("recording", s.recording).Add("clients", s.clients).Get());
        const cChannel *Channel = s.recording ? NULL : Channels->GetByChannelID(tChannelID::FromString(s.key.c_str()));
        if (Tuner *t = Channel ? FindTuner(Devices, Channel) : NULL)
           AddName(t->streams, ToUtf8(Channel->Name()));
        }
  }
  {
    LOCK_RECORDINGS_READ;
    v.Add("recordings", Recordings->Count());
  }
  std::string List;
  for (Tuner &t : Devices) {
      if (!t.recordings.empty())
         t.json.Object("recordings", "[" + t.recordings + "]");
      if (!t.streams.empty())
         t.json.Object("streams", "[" + t.streams + "]");
      AddTo(List, t.json.Get());
      }
  std::shared_ptr<const CodecReport> Codecs = manager.Codecs();
  v.Add("encoder", Codecs->video.name.c_str()).Add("ffmpeg", av_version_info());
  j.Object("vdr", v.Get()).Object("process", Process).Object("system", Computer);
  if (!Disk.empty())
     j.Object("disk", Disk);
  if (!Live.empty())
     j.Object("live", Live);
  j.Object("tuners", "[" + List + "]").Object("streams", "[" + Streams + "]");
  systemReply = j.Get();
  systemTime = std::chrono::steady_clock::now();
  return Reply(systemReply);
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
  if (const int Size = std::max(0, Recording->FileSizeMB())) // VDR remembers it
     j.Add("size", Size * 1048576LL);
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
  if (exporter.Uses(*FileName))
     return ApiReply::Error(409, "in_use_export", "the recording is being exported");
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

ApiReply cVdrApi::Export(int Id, const ApiRequest &Request)
{
  ExportRequest r;
  if (!ParseExportQuality(Request.Arg("quality"), r.quality))
     return ApiReply::Error(400, "bad_quality", "the quality must be low, medium or high");
  if (!ParseExportCodec(Request.Arg("codec"), r.codec))
     return ApiReply::Error(400, "bad_codec", "the codec must be h264 or h265");
  if (!ParseExportEncoder(Request.Arg("encoder"), r.hardware))
     return ApiReply::Error(400, "bad_encoder", "the encoder must be software or hardware");
  if (!ParseExportFormat(Request.Arg("format"), r.format))
     return ApiReply::Error(400, "bad_format", "the format must be mkv or dvd");
  {
    LOCK_RECORDINGS_READ;
    const cRecording *Recording = Recordings->GetById(Id);
    if (!Recording)
       return UnknownRecording();
    if (!SameStart(Request, Recording->Start()))
       return Changed();
    if (Recording->IsPesRecording())
       return ApiReply::Error(501, "old_format", "recordings made by VDR versions before 1.7 can't be exported");
    if (int Use = Recording->IsInUse() & ~ruReplay) {
       if (Use & ruTimer)
          return ApiReply::Error(409, "in_use_timer", "the recording is still running");
       return ApiReply::Error(409, "in_use", "the recording is being edited, copied or moved");
       }
    const cRecordingInfo *Info = Recording->Info();
    r.id = Id;
    r.directory = Recording->FileName();
    r.framesPerSecond = Recording->FramesPerSecond();
    r.start = Recording->Start();
    r.title = ToUtf8(Info->Title());
    if (r.title.empty()) {
       r.title = ToUtf8(Recording->Name());
       r.title.erase(0, r.title.rfind(FOLDERDELIMCHAR) + 1); // npos + 1 is 0
       }
    r.cut.wholeRecording = Request.Arg("cut") == "0";
    // The marks of an edited recording only show where something has been cut out:
    r.cut.ignoreMarks = Recording->IsEdited();
    const cEvent *Event = Info->GetEvent();
    if (Event && Event->StartTime() > 0 && Event->Duration() > 0 && Event->EndTime() > r.start) {
       r.cut.programmeBegin = std::max<int64_t>(0, Event->StartTime() - r.start) * 90000;
       r.cut.programmeEnd = int64_t(Event->EndTime() - r.start) * 90000;
       }
  }
  std::string Code, Error;
  ApiReply Reply;
  Reply.body = exporter.Add(r, Code, Error) + "\n";
  if (!Code.empty())
     return ApiReply::Error(Code == "too_many_exports" ? 503 : Code == "cant_write" ? 500 : 501, Code, Error);
  isyslog("vdrpilot: %s exports recording %s", Request.address.c_str(), r.directory.c_str());
  return Reply;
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
