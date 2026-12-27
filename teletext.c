/*
 * teletext.c: Receiving and decoding teletext pages
 *
 * See the README file for copyright information and how to reach the author.
 *
 * The numbers of tables and chapters refer to ETSI EN 300 706.
 */

#include "teletext.h"
#include <string.h>

#define MAX_CHANNELS       4  // received at the same time
#define MAX_SUBPAGES    5000  // per channel
#define IDLE_SECONDS      30  // the tuner is released if nobody has asked for a page for this long
#define FORGET_SECONDS   600  // the pages are kept a bit longer
#define ACTIVE_SECONDS     8  // clients ask again within this time
#define WAIT_SECONDS       8  // for a page
#define SIGNAL_SECONDS    12  // for anything at all
#define RETRY_SECONDS     10  // for a tuner that is about to be released
#define CYCLE_SECONDS     25  // it takes about this long to send all pages
#define NEW_SECONDS       12  // no unknown page for this long: that's all of them
#define SUBPAGE_SECONDS 1800  // a subpage that isn't sent any more is removed

#define MOSAIC_BASE     0xE000 // private use, see API.md

enum { sFlash = 1, sConceal = 2, sDoubleHeight = 4 };

// --- Error protection ------------------------------------------------------

static uint8_t Reverse(uint8_t b)
{
  b = (b & 0xF0) >> 4 | (b & 0x0F) << 4;
  b = (b & 0xCC) >> 2 | (b & 0x33) << 2;
  return (b & 0xAA) >> 1 | (b & 0x55) << 1;
}

static bool OddParity(uint32_t v)
{
  int n = 0;
  for ( ; v; v &= v - 1)
      n++;
  return n & 1;
}

// Hamming 8/4 (8.2): returns 4 bits, or -1 if there is more than one wrong bit.
static int Ham84(uint8_t Byte)
{
  static const struct Table {
    int8_t value[256];
    Table(void)
    {
      memset(value, -1, sizeof(value));
      for (int v = 0; v < 16; v++) {
          int d1 = v & 1, d2 = v >> 1 & 1, d3 = v >> 2 & 1, d4 = v >> 3;
          int p1 = 1 ^ d1 ^ d3 ^ d4, p2 = 1 ^ d1 ^ d2 ^ d4, p3 = 1 ^ d1 ^ d2 ^ d3;
          int p4 = 1 ^ p1 ^ d1 ^ p2 ^ d2 ^ p3 ^ d3 ^ d4;
          int code = p1 | d1 << 1 | p2 << 2 | d2 << 3 | p3 << 4 | d3 << 5 | p4 << 6 | d4 << 7;
          value[code] = v;
          for (int bit = 0; bit < 8; bit++)
              value[code ^ 1 << bit] = v;
          }
    }
    } Table;
  return Table.value[Byte];
}

// Two of them, the lower half first. Negative in case of an error.
static int Ham84Byte(const uint8_t *Data)
{
  int l = Ham84(Data[0]), h = Ham84(Data[1]);
  return l < 0 || h < 0 ? -1 : l | h << 4;
}

// Hamming 24/18 (8.3): returns 18 bits, or -1.
static int Ham2418(const uint8_t *Data)
{
  uint32_t v = Data[0] | Data[1] << 8 | Data[2] << 16;
  int check = 0x1F;
  for (int i = 1; i < 24; i++) {
      if (v >> (i - 1) & 1)
         check ^= i;
      }
  if (check) {
     if (OddParity(v) || check > 23)
        return -1; // two wrong bits
     v ^= 1 << (check - 1);
     }
  return (v >> 2 & 0x1) | (v >> 4 & 0x7) << 1 | (v >> 8 & 0x7F) << 4 | (v >> 16 & 0x7F) << 11;
}

// --- Character sets --------------------------------------------------------

typedef const char16_t *CharSet;

// The characters that depend on the language (table 36), instead of # $ @ [ \ ] ^ _ ` { | } ~
static const char NationalPositions[] = "#$@[\\]^_`{|}~";
static const CharSet English    = u"£$@←½→↑#―¼‖¾÷";
static const CharSet German     = u"#$§ÄÖÜ^_°äöüß";
static const CharSet Swedish    = u"#¤ÉÄÖÅÜ_éäöåü";
static const CharSet Italian    = u"£$é°ç→↑#ùàòèì";
static const CharSet French     = u"éïàëêùî#èâôûç";
static const CharSet Spanish    = u"ç$¡áéíóú¿üñèà";
static const CharSet Czech      = u"#ůčťžýířéáěúš";
static const CharSet Polish     = u"#ńąŻŚŁćóężśłź";
static const CharSet Turkish    = u"₺ğİŞÖÇÜĞışöçü";
static const CharSet Croatian   = u"#ËČĆŽĐŠëčćžđš";
static const CharSet Romanian   = u"#¤ŢÂŞĂÎıţâşăî";
static const CharSet Estonian   = u"#õŠÄÖŽÜÕšäöžü";
static const CharSet Lithuanian = u"#$ŠėęŽčūšąųžį";

// By region and C12-C14 (table 32). Only the Latin sets are supported.
static CharSet NationalSet(int Region, int National)
{
  static const CharSet Sets[][8] = {
    { English, German, Swedish, Italian, French, Spanish, Czech, English },
    { Polish,  German, Swedish, Italian, French, English, Czech, English },
    { English, German, Swedish, Italian, French, Spanish, Turkish, English },
    { English, English, English, English, English, Croatian, English, Romanian },
    { English, German, Estonian, Lithuanian, English, English, Czech, English },
    };
  return Sets[Region >= 0 && Region < 5 ? Region : 0][National & 7];
}

static char16_t G0Char(int Code, CharSet National)
{
  if (Code == 0x7F)
     return u'■';
  if (const char *p = strchr(NationalPositions, Code))
     return National[p - NationalPositions];
  return Code;
}

// Supplementary set (table 37), from 0x20. The accents on their own aren't used.
static const CharSet G2 =
  u" ¡¢£$¥#§¤‘“«←↑→↓°±²³×µ¶·÷’”»¼½¾¿"
  u"                ―¹®©™♪€‰α   ⅛⅜⅝⅞"
  u"ΩÆÐªĦ ĲĿŁØŒºÞŦŊŉĸæđðħıĳŀłøœßþŧŋ■";

// Accented characters by the number of the accent, as pairs.
static char16_t Accented(char16_t c, int Accent)
{
  static const CharSet Pairs[16] = {
    u"",
    u"AÀEÈIÌOÒUÙaàeèiìoòuùNǸnǹWẀwẁYỲyỳ",
    u"AÁCĆEÉIÍLĹNŃOÓRŔSŚUÚYÝZŹaácćeéiílĺnńoórŕsśuúyýzźGǴgǵWẂwẃ",
    u"AÂCĈEÊGĜHĤIÎJĴOÔSŜUÛWŴYŶaâcĉeêgĝhĥiîjĵoôsŝuûwŵyŷ",
    u"AÃIĨNÑOÕUŨaãiĩnñoõuũ",
    u"AĀEĒIĪOŌUŪaāeēiīoōuū",
    u"AĂGĞUŬaăgğuŭEĔeĕIĬiĭOŎoŏ",
    u"CĊEĖGĠIİZŻcċeėgġzż",
    u"AÄEËIÏOÖUÜYŸaäeëiïoöuüyÿ",
    u"",
    u"AÅUŮaåuů",
    u"CÇGĢKĶLĻNŅRŖSŞTŢcçgģkķlļnņrŗsştţ",
    u"",
    u"OŐUŰoőuű",
    u"AĄEĘIĮUŲaąeęiįuų",
    u"CČDĎEĚLĽNŇRŘSŠTŤZŽcčdďeělľnňrřsštťzž",
    };
  for (CharSet p = Pairs[Accent & 15]; *p; p += 2) {
      if (*p == c)
         return p[1];
      }
  return c;
}

static void AddUtf8(std::string &s, char16_t c)
{
  if (c < 0x80)
     s += char(c);
  else if (c < 0x800) {
     s += char(0xC0 | c >> 6);
     s += char(0x80 | (c & 0x3F));
     }
  else {
     s += char(0xE0 | c >> 12);
     s += char(0x80 | (c >> 6 & 0x3F));
     s += char(0x80 | (c & 0x3F));
     }
}

// --- TeletextDecoder -------------------------------------------------------

TeletextDecoder::Page::Page(void)
{
  memset(rows, ' ', sizeof(rows));
}

void TeletextDecoder::Packet(const uint8_t *Ts)
{
  if (Ts[0] != 0x47 || Ts[1] & 0x80 || !(Ts[3] & 0x10))
     return;
  const int Counter = Ts[3] & 0x0F;
  if (Counter == continuity)
     return; // sent twice
  if (continuity >= 0 && Counter != ((continuity + 1) & 0x0F))
     pes.clear();
  continuity = Counter;
  int Offset = 4;
  if (Ts[3] & 0x20)
     Offset += 1 + Ts[4];
  if (Offset >= 188)
     return;
  if (Ts[1] & 0x40) {
     ParsePes();
     pes.clear();
     }
  else if (pes.empty())
     return; // the beginning is missing
  pes.insert(pes.end(), Ts + Offset, Ts + 188);
  if (pes.size() > 70000)
     pes.clear();
}

// See ETSI EN 300 472
void TeletextDecoder::ParsePes(void)
{
  if (pes.size() < 10 || pes[0] || pes[1] || pes[2] != 1 || pes[3] != 0xBD)
     return;
  const size_t Length = pes[4] << 8 | pes[5];
  const size_t End = Length ? std::min(pes.size(), Length + 6) : pes.size();
  size_t i = 9 + pes[8];
  if (i >= End || pes[i] < 0x10 || pes[i] > 0x1F)
     return;
  for (i++; i + 2 <= End; i += 2 + pes[i + 1]) {
      const int Id = pes[i], Size = pes[i + 1];
      if ((Id == 0x02 || Id == 0x03) && Size == 44 && i + 2 + Size <= End) {
         uint8_t Data[42]; // without the line number and the framing code
         for (int n = 0; n < 42; n++)
             Data[n] = Reverse(pes[i + 4 + n]);
         Line(Data);
         }
      }
}

void TeletextDecoder::Line(const uint8_t *Data)
{
  const int Address = Ham84Byte(Data);
  if (Address < 0)
     return;
  const int Index = Address & 7; // magazine 8 is sent as 0
  const int Row = Address >> 3;
  Data += 2;
  Magazine &m = magazines[Index];
  if (Row == 0) {
     Header(Index, Data);
     return;
     }
  if (Row == 29) { // applies to the whole magazine
     const int Designation = Ham84(Data[0]);
     const int t = Ham2418(Data + 1);
     if ((Designation == 0 || Designation == 4) && t >= 0)
        m.region = t >> 10 & 0x0F;
     return;
     }
  if (!m.number)
     return;
  if (Row < ROWS) {
     for (int i = 0; i < COLUMNS; i++) {
         if (OddParity(Data[i]))
            m.page.rows[Row][i] = Data[i] & 0x7F;
         }
     }
  else if (Row == 26) {
     const int Designation = Ham84(Data[0]);
     for (int i = 0; Designation >= 0 && i < 13; i++) {
         const int t = Ham2418(Data + 1 + 3 * i);
         if (t >= 0)
            m.page.triplets[Designation * 13 + i] = t;
         }
     }
  else if (Row == 27 && Ham84(Data[0]) == 0) {
     for (int i = 0; i < 4; i++) {
         const uint8_t *p = Data + 1 + 6 * i;
         const int Page = Ham84Byte(p), s2 = Ham84(p[3]), s4 = Ham84(p[5]);
         m.page.links[i] = 0;
         if (Page < 0 || s2 < 0 || s4 < 0 || (Page & 0x0F) > 9 || Page >> 4 > 9)
            continue;
         int n = Index ^ (s2 >> 3 | (s4 >> 2) << 1);
         m.page.links[i] = (n ? n : 8) * 100 + (Page >> 4) * 10 + (Page & 0x0F);
         }
     }
  else if (Row == 28) {
     const int Designation = Ham84(Data[0]);
     const int t = Ham2418(Data + 1);
     if ((Designation == 0 || Designation == 4) && t >= 0 && (t & 0x0F) == 0)
        m.page.region = t >> 10 & 0x0F;
     }
}

void TeletextDecoder::Header(int Index, const uint8_t *Data)
{
  int c[8];
  for (int i = 0; i < 8; i++)
      c[i] = Ham84(Data[i]);
  if (c[0] < 0 || c[1] < 0)
     return;
  const bool Serial = c[7] >= 0 && c[7] & 1; // C11: a header ends the pages of all magazines
  for (int i = 0; i < 8; i++) {
      if (Serial || i == Index)
         Finish(magazines[i]);
      }
  for (int i = 2; i < 8; i++) {
      if (c[i] < 0)
         return;
      }
  // Pages with other digits are for receivers only or just fill the time.
  if (c[0] > 9 || c[1] > 9)
     return;
  Magazine &m = magazines[Index];
  m.number = (Index ? Index : 8) * 100 + c[1] * 10 + c[0];
  const int s1 = c[2], s2 = c[3] & 7, s3 = c[4], s4 = c[5] & 3;
  // Subpages are numbered 1 to 79. Some pages have the time or something else instead.
  m.sub = s3 || s4 || s1 > 9 ? 0 : s2 * 10 + s1;
  const bool Erase = c[3] & 8; // C4
  auto p = pages.find(m.number);
  if (p != pages.end() && p->second.count(m.sub) && !Erase)
     m.page = p->second[m.sub];
  else
     m.page = Page();
  m.page.noHeader = c[6] & 1;  // C7
  m.page.hidden = c[6] & 8;    // C10
  m.page.national = (c[7] >> 1 & 1) << 2 | (c[7] >> 2 & 1) << 1 | c[7] >> 3; // C12-C14
  for (int i = 8; i < COLUMNS; i++) {
      if (OddParity(Data[i]))
         m.page.rows[0][i] = Data[i] & 0x7F;
      }
}

void TeletextDecoder::Finish(Magazine &Magazine)
{
  const int Number = Magazine.number;
  if (!Number)
     return;
  Magazine.number = 0;
  const auto Now = Clock::now();
  if (pages.empty())
     first = Now;
  if (!pages.count(Number))
     lastNew = Now;
  std::map<int, Page> &Subs = pages[Number];
  Magazine.page.received = time(NULL);
  for (auto i = Subs.begin(); i != Subs.end(); ) {
      // A page either has subpages or not, but this may change:
      if (i->first != Magazine.sub && (!i->first || !Magazine.sub || Magazine.page.received - i->second.received > SUBPAGE_SECONDS)) {
         i = Subs.erase(i);
         count--;
         }
      else
         ++i;
      }
  if (!Subs.count(Magazine.sub)) {
     if (count >= MAX_SUBPAGES) {
        if (Subs.empty())
           pages.erase(Number);
        return;
        }
     count++;
     }
  if (Magazine.page.region < 0)
     Magazine.page.region = Magazine.region;
  Subs[Magazine.sub] = Magazine.page;
  latest[Number] = Magazine.sub;
}

bool TeletextDecoder::Complete(void) const
{
  const auto Now = Clock::now();
  return !pages.empty() && Now - first > std::chrono::seconds(CYCLE_SECONDS) && Now - lastNew > std::chrono::seconds(NEW_SECONDS);
}

struct Cell {
  char16_t c = ' ';
  int fg = 7;
  int bg = 0;
  int style = 0;
};

// Spacing attributes (12.2) take the place of a character. Some are valid from this
// place on, the others from the next one.
static bool RenderRow(const uint8_t *Row, CharSet National, bool MayBeDouble, Cell *Cells)
{
  int fg = 7, bg = 0, style = 0;
  bool mosaic = false, separated = false, hold = false, isDouble = false;
  char16_t held = ' ';
  for (int i = 0; i < TeletextDecoder::COLUMNS; i++) {
      const int c = Row[i];
      char16_t Char = ' ';
      switch (c) {
        case 0x09: style &= ~sFlash; break;
        case 0x0C: if (style & sDoubleHeight)
                      held = ' ';
                   style &= ~sDoubleHeight;
                   break;
        case 0x18: style |= sConceal; break;
        case 0x19: separated = false; break;
        case 0x1A: separated = true; break;
        case 0x1C: bg = 0; break;
        case 0x1D: bg = fg; break;
        case 0x1E: hold = true; break;
        default: ;
        }
      if (c < 0x20)
         Char = hold && mosaic ? held : u' ';
      else if (mosaic && c & 0x20) {
         Char = MOSAIC_BASE + (separated ? 0x40 : 0) + ((c & 0x1F) | (c & 0x40) >> 1);
         held = Char;
         }
      else
         Char = G0Char(c, National);
      Cells[i].c = Char;
      Cells[i].fg = fg;
      Cells[i].bg = bg;
      Cells[i].style = style;
      if (c < 0x08 || (c >= 0x10 && c < 0x18)) {
         if (mosaic != (c >= 0x10))
            held = ' ';
         mosaic = c >= 0x10;
         fg = c & 7;
         style &= ~sConceal;
         }
      else if (c == 0x08)
         style |= sFlash;
      else if ((c == 0x0D || c == 0x0F) && MayBeDouble) {
         if (!(style & sDoubleHeight))
            held = ' ';
         style |= sDoubleHeight;
         isDouble = true;
         }
      else if (c == 0x1F)
         hold = false;
      }
  return isDouble;
}

// Characters from the packets X/26 (12.3) replace those of the page.
static void Enhance(const std::map<int, uint32_t> &Triplets, Cell Cells[][TeletextDecoder::COLUMNS], const bool *Lower)
{
  int Row = 0;
  for (auto &i : Triplets) {
      const int Address = i.second & 0x3F, Mode = i.second >> 6 & 0x1F, Data = i.second >> 11;
      if (Address >= 40) {
         if (Mode == 0x04 || Mode == 0x01)
            Row = Address == 40 ? 24 : Address - 40;
         else if (Mode == 0x07)
            Row = 0;
         else if (Mode >= 0x15) // the end or the definition of an object
            break;
         continue;
         }
      if (Row >= TeletextDecoder::ROWS || Lower[Row] || Data < 0x20)
         continue;
      Cell &c = Cells[Row][Address];
      if (Mode == 0x0F)
         c.c = G2[Data - 0x20];
      else if (Mode == 0x10 && Data == 0x2A)
         c.c = '@';
      else if (Mode == 0x10)
         c.c = Data == 0x7F ? u'■' : char16_t(Data);
      else if (Mode > 0x10)
         c.c = Accented(Data, Mode);
      }
}

static bool IsDigit(char16_t c)
{
  return c >= '0' && c <= '9';
}

std::string TeletextDecoder::Json(int Number, int Sub) const
{
  const bool AllReceived = Complete();
  std::string s = "\"page\":" + std::to_string(Number) + ",\"pages\":" + std::to_string(pages.size());
  if (AllReceived)
     s += ",\"complete\":true";
  if (!pages.empty()) {
     auto Next = pages.upper_bound(Number);
     auto Previous = pages.lower_bound(Number);
     s += ",\"previous\":" + std::to_string(Previous == pages.begin() ? pages.rbegin()->first : (--Previous)->first);
     s += ",\"next\":" + std::to_string(Next == pages.end() ? pages.begin()->first : Next->first);
     }
  auto Found = pages.find(Number);
  if (Found == pages.end())
     return s + ",\"missing\":true";
  const std::map<int, Page> &Subs = Found->second;
  auto Wanted = Subs.find(Sub);
  if (Wanted == Subs.end())
     Wanted = Subs.find(latest.at(Number));
  if (Wanted == Subs.end())
     Wanted = Subs.begin();
  const Page &p = Wanted->second;
  if (Wanted->first) {
     s += ",\"subpage\":" + std::to_string(Wanted->first) + ",\"subpages\":[";
     for (auto &i : Subs)
         s += (&i == &*Subs.begin() ? "" : ",") + std::to_string(i.first);
     s += "]";
     }
  s += ",\"received\":" + std::to_string((long long)p.received);
  if (p.links[0] || p.links[1] || p.links[2] || p.links[3]) {
     s += ",\"links\":[";
     for (int i = 0; i < 4; i++)
         s += (i ? "," : "") + std::to_string(p.links[i]);
     s += "]";
     }

  Cell Cells[ROWS][COLUMNS];
  bool Lower[ROWS] = { false }; // the lower half of a row with double height
  const CharSet National = NationalSet(p.region, p.national);
  if (!p.hidden) {
     for (int Row = 0; Row < ROWS; Row++) {
         if (Lower[Row] || (Row == 0 && p.noHeader))
            continue;
         uint8_t Codes[COLUMNS];
         memcpy(Codes, p.rows[Row], COLUMNS);
         if (Row == 0)
            memcpy(Codes, (" " + std::to_string(Number) + "    ").c_str(), 8);
         if (RenderRow(Codes, National, Row > 0 && Row < ROWS - 1, Cells[Row])) {
            Lower[Row + 1] = true;
            for (int i = 0; i < COLUMNS; i++)
                Cells[Row + 1][i].bg = Cells[Row][i].bg;
            }
         }
     Enhance(p.triplets, Cells, Lower);
     }

  std::string Jumps;
  s += ",\"rows\":[";
  for (int Row = 0; Row < ROWS; Row++) {
      const Cell *r = Cells[Row];
      std::string Text, Fg, Bg, Style;
      bool HasStyle = false;
      for (int i = 0; i < COLUMNS; i++) {
          AddUtf8(Text, r[i].c);
          Fg += char('0' + r[i].fg);
          Bg += char('0' + r[i].bg);
          Style += char('0' + r[i].style);
          HasStyle |= r[i].style != 0;
          }
      s += std::string(Row ? "," : "") + "\n{\"text\":" + JsonString(Text) + ",\"fg\":\"" + Fg + "\",\"bg\":\"" + Bg + "\"" + (HasStyle ? ",\"style\":\"" + Style + "\"" : "") + "}";
      // Numbers of other pages, but no parts of prices, times and larger numbers:
      auto At = [r](int i) { return i >= 0 && i < COLUMNS ? r[i].c : u' '; };
      auto Separator = [&At](int i) { return At(i) == '.' || At(i) == ',' || At(i) == ':'; };
      for (int i = 0; Row > 0 && i + 3 <= COLUMNS; i++) {
          if (!IsDigit(At(i)) || !IsDigit(At(i + 1)) || !IsDigit(At(i + 2)) || IsDigit(At(i - 1)) || IsDigit(At(i + 3)))
             continue;
          if ((Separator(i - 1) && IsDigit(At(i - 2))) || (Separator(i + 3) && IsDigit(At(i + 4))) || r[i].style & sConceal)
             continue;
          const int n = (At(i) - '0') * 100 + (At(i + 1) - '0') * 10 + At(i + 2) - '0';
          if (n >= 100 && n < 900 && n != Number && (!AllReceived || Has(n)))
             Jumps += (Jumps.empty() ? "" : ",") + ("{\"row\":" + std::to_string(Row)) + ",\"column\":" + std::to_string(i) + ",\"page\":" + std::to_string(n) + "}";
          }
      }
  return s + "\n],\"jumps\":[" + Jumps + "]";
}

// --- TeletextService -------------------------------------------------------

static bool Older(Clock::time_point Time, int Seconds)
{
  return Clock::now() - Time > std::chrono::seconds(Seconds);
}

void TeletextService::Stop(void)
{
  std::map<std::string, std::shared_ptr<Channel>> All;
  {
    std::lock_guard<std::mutex> lock(mutex);
    stopping = true;
    All.swap(channels);
    changed.notify_all();
  }
  for (auto &c : All) {
      if (c.second->worker.joinable())
         c.second->worker.join();
      }
}

// Lets other channels go that nobody is reading any more, for example because the client
// has changed the channel. Returns false if there are none left to wait for.
bool TeletextService::Release(const std::string &Key)
{
  bool Any = false;
  for (auto &c : channels) {
      if (c.first != Key && c.second->running) {
         Any = true;
         if (Older(c.second->lastRequest, ACTIVE_SECONDS))
            c.second->stop = true;
         }
      }
  return Any;
}

void TeletextService::MakeWay(const std::string &Channel, const std::string &Client)
{
  std::string Key, Name;
  if (!factory.Resolve(Channel, Key, Name))
     return;
  std::unique_lock<std::mutex> lock(mutex);
  std::vector<std::shared_ptr<TeletextService::Channel>> Stopped;
  for (auto &i : channels) {
      TeletextService::Channel &c = *i.second;
      const bool Own = c.clients.size() == 1 && c.clients.count(Client);
      if (i.first != Key && c.running && (Own || Older(c.lastRequest, ACTIVE_SECONDS))) {
         c.stop = true;
         Stopped.push_back(i.second);
         }
      }
  const auto Begin = Clock::now();
  for (auto &c : Stopped) {
      while (!stopping && c->running && c->stop && !Older(Begin, 3))
            changed.wait_for(lock, std::chrono::milliseconds(200));
      }
}

void TeletextService::Forget(void)
{
  int Running = 0;
  Channel *Oldest = NULL;
  for (auto i = channels.begin(); i != channels.end(); ) {
      Channel &c = *i->second;
      if (!c.running && Older(c.lastRequest, FORGET_SECONDS)) {
         if (c.worker.joinable())
            c.worker.join(); // has already finished
         i = channels.erase(i);
         continue;
         }
      if (c.running && !c.stop) {
         Running++;
         if (!Oldest || c.lastRequest < Oldest->lastRequest)
            Oldest = &c;
         }
      ++i;
      }
  if (Running >= MAX_CHANNELS)
     Oldest->stop = true;
}

void TeletextService::Work(std::string Key, std::shared_ptr<Channel> Channel)
{
  auto Wanted = [&] { return !stopping && !Channel->stop && !Older(Channel->lastRequest, IDLE_SECONDS); }; // needs the lock
  TsBuffer Buffer(4000);
  std::unique_ptr<StreamSource> Source;
  std::string Error;
  const auto Begin = Clock::now();
  bool Started = false;
  for (;;) {
      Source = factory.CreateTeletext(Key, priority);
      if (!Source)
         break;
      if ((Started = Source->Start(Buffer, Error)))
         break;
      Source.reset();
      std::unique_lock<std::mutex> lock(mutex);
      if (!Wanted() || !Release(Key) || Older(Begin, RETRY_SECONDS))
         break;
      changed.wait_for(lock, std::chrono::seconds(1), [this] { return stopping; });
      }
  if (Started) {
     auto LastCheck = Clock::now();
     std::vector<uint8_t> Data(188 * 64);
     for (;;) {
         const int n = Buffer.Get(Data.data(), Data.size(), 200);
         const bool Check = Older(LastCheck, 1);
         const bool Lost = Check && !Source->Alive();
         if (Check)
            LastCheck = Clock::now();
         std::lock_guard<std::mutex> lock(mutex);
         for (int i = 0; i + 188 <= n; i += 188)
             Channel->decoder.Packet(&Data[i]);
         if (n > 0) {
            Channel->received = true;
            changed.notify_all();
            }
         Channel->scrambled = Buffer.Scrambled() > 20 && !Channel->received;
         if (Lost || !Wanted())
            break;
         }
     Source.reset(); // without the lock, this waits for the receiver
     }
  std::lock_guard<std::mutex> lock(mutex);
  if (!Started) {
     Channel->code = Error.empty() ? "no_teletext" : "no_tuner";
     Channel->error = Error.empty() ? "this channel has no teletext" : Error;
     }
  Channel->running = false;
  changed.notify_all();
}

ApiReply TeletextService::Get(const std::string &Channel, const std::string &Page, const std::string &Sub, const std::string &Client)
{
  std::string Key, Name;
  if (!factory.Resolve(Channel, Key, Name))
     return ApiReply::Error(404, "unknown_channel", "there is no such channel");
  const int Number = Page.size() == 3 && Page.find_first_not_of("0123456789") == std::string::npos ? atoi(Page.c_str()) : 0;
  if (Number < 100 || Number > 899)
     return ApiReply::Error(400, "bad_page", "the page must be a number from 100 to 899");
  std::unique_lock<std::mutex> lock(mutex);
  if (stopping)
     return ApiReply::Error(503, "shutdown", "VDR is shutting down");
  std::shared_ptr<TeletextService::Channel> &Entry = channels[Key];
  if (!Entry)
     Entry = std::make_shared<TeletextService::Channel>();
  std::shared_ptr<TeletextService::Channel> c = Entry;
  c->lastRequest = Clock::now();
  if (c->clients.insert(Client).second) {
     for (auto &i : channels) {
         if (i.second != c && i.second->clients.erase(Client) && i.second->clients.empty())
            i.second->stop = true;
         }
     }
  if (!c->running) {
     if (c->worker.joinable())
        c->worker.join(); // has already finished
     Forget();
     c->running = true;
     c->stop = c->scrambled = c->received = false;
     c->code.clear();
     c->error.clear();
     c->started = Clock::now();
     c->worker = std::thread(&TeletextService::Work, this, Key, c);
     }
  c->stop = false;
  const auto Begin = Clock::now();
  auto Silent = [&] { return c->scrambled || (!c->received && Older(c->started, SIGNAL_SECONDS)); };
  while (!stopping && !c->decoder.Has(Number) && !c->decoder.Complete() && c->running && !Silent() && !Older(Begin, WAIT_SECONDS))
        changed.wait_for(lock, std::chrono::milliseconds(200));
  if (!c->decoder.Count()) {
     if (!c->code.empty())
        return ApiReply::Error(c->code == "no_teletext" ? 404 : 503, c->code, c->error);
     if (c->scrambled)
        return ApiReply::Error(504, "no_signal", "the teletext is encrypted and can't be decrypted");
     if (Silent())
        return ApiReply::Error(504, "no_signal", "no teletext has been received in time");
     }
  ApiReply r;
  r.body = "{\"channel\":" + JsonString(Key) + ",\"name\":" + JsonString(ValidUtf8(Name)) + "," + c->decoder.Json(Number, Sub.empty() ? -1 : atoi(Sub.c_str())) + "}\n";
  return r;
}
