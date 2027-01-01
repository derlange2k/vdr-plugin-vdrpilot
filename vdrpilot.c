/*
 * vdrpilot.c: A plugin for the Video Disk Recorder
 *
 * See the README file for copyright information and how to reach the author.
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <getopt.h>
#include <unistd.h>
#include <vdr/plugin.h>
#include "http.h"
#include "osd.h"
#include "vdrapi.h"
#include "vdrsource.h"

static const char *VERSION        = "0.37.0";
static const char *DESCRIPTION    = trNOOP("Live TV and remote control for iPhone and iPad");

#define HOSTSFILE "vdrpilothosts.conf"

static const char *EncoderNames[] = { "auto", "h264_vaapi", "h264_nvenc", "h264_qsv", "libx264", "libopenh264" };

// --- cPilotSetup -----------------------------------------------------------

struct cPilotSetup {
  int Port = 3080;
  int Priority = -1;
  int SegmentSeconds = 1;
  int WindowSeconds = 60;
  int MaxVariants = 0;
  int MaxHeight = 0;    // index
  int FullFrameRate = 0;
  int AudioKbps = 128;
  int MaxSessions = 2;
  int Encoder = 0;      // index
  int Osd = OSD_AUTO;
  bool Parse(const char *Name, const char *Value);
  PilotConfig Config(const char *Device) const;
  };

static const int Heights[] = { 0, 576, 720, 1080 };

static cPilotSetup PilotSetup;

bool cPilotSetup::Parse(const char *Name, const char *Value)
{
  int n = atoi(Value);
  if      (!strcasecmp(Name, "Port"))           Port = constrain(n, 1, 65535);
  else if (!strcasecmp(Name, "Priority"))       Priority = constrain(n, -99, 99);
  else if (!strcasecmp(Name, "SegmentSeconds")) SegmentSeconds = constrain(n, 1, 6);
  else if (!strcasecmp(Name, "WindowSeconds"))  WindowSeconds = constrain(n, 20, 600);
  else if (!strcasecmp(Name, "MaxVariants"))    MaxVariants = constrain(n, 0, 5);
  else if (!strcasecmp(Name, "MaxHeight"))      MaxHeight = constrain(n, 0, int(sizeof(Heights) / sizeof(*Heights)) - 1);
  else if (!strcasecmp(Name, "FullFrameRate"))  FullFrameRate = constrain(n, 0, 2);
  else if (!strcasecmp(Name, "AudioKbps"))      AudioKbps = constrain(n, 64, 256);
  else if (!strcasecmp(Name, "MaxSessions"))    MaxSessions = constrain(n, 1, 8);
  else if (!strcasecmp(Name, "Osd"))            Osd = constrain(n, int(OSD_AUTO), int(OSD_ALWAYS));
  else if (!strcasecmp(Name, "Encoder"))        Encoder = constrain(n, 0, int(sizeof(EncoderNames) / sizeof(*EncoderNames)) - 1);
  else
     return false;
  return true;
}

PilotConfig cPilotSetup::Config(const char *Device) const
{
  PilotConfig c;
  c.port = Port;
  c.priority = Priority;
  c.segmentSeconds = SegmentSeconds;
  c.windowSeconds = WindowSeconds;
  c.maxVariants = MaxVariants;
  c.maxHeight = Heights[MaxHeight];
  c.fullFrameRate = FullFrameRate;
  c.audioKbps = AudioKbps;
  c.maxSessions = MaxSessions;
  c.encoder = EncoderNames[Encoder];
  c.device = Device ? Device : "";
  return c;
}

// --- cPluginVdrpilot -------------------------------------------------------

class cPluginVdrpilot : public cPlugin {
private:
  cString device;
  std::string webDirectory;
  cVdrSourceFactory factory;
  SessionManager manager;
  PictureGrabber grabber;
  TeletextService teletext;
  std::string logoDirectory;
  ChannelLogos logos;
  cVdrApi api;
  HttpServer server;
  cSVDRPhosts hosts;
  bool haveHosts;
  std::thread probe;
  bool Allowed(in_addr_t Address);
  bool MayControl(in_addr_t Address);
public:
  cPluginVdrpilot(void);
  virtual ~cPluginVdrpilot() override;
  virtual const char *Version(void) override { return VERSION; }
  virtual const char *Description(void) override { return tr(DESCRIPTION); }
  virtual const char *CommandLineHelp(void) override;
  virtual bool ProcessArgs(int argc, char *argv[]) override;
  virtual bool Start(void) override;
  virtual void Stop(void) override;
  virtual void MainThreadHook(void) override { UpdatePilotOsd(PilotSetup.Osd); }
  virtual cString Active(void) override;
  virtual cMenuSetupPage *SetupMenu(void) override;
  virtual bool SetupParse(const char *Name, const char *Value) override;
  virtual const char **SVDRPHelpPages(void) override;
  virtual cString SVDRPCommand(const char *Command, const char *Option, int &ReplyCode) override;
  void ApplySetup(void) { manager.SetConfig(PilotSetup.Config(device)); teletext.SetPriority(PilotSetup.Priority); }
  };

// --- cMenuSetupVdrpilot ----------------------------------------------------

class cMenuSetupVdrpilot : public cMenuSetupPage {
private:
  cPluginVdrpilot *plugin;
  cPilotSetup data;
  const char *heights[4];
  const char *rates[3];
  const char *osd[3];
protected:
  virtual void Store(void) override;
public:
  cMenuSetupVdrpilot(cPluginVdrpilot *Plugin);
  };

cMenuSetupVdrpilot::cMenuSetupVdrpilot(cPluginVdrpilot *Plugin)
:plugin(Plugin)
,data(PilotSetup)
{
  heights[0] = rates[0] = tr("automatic");
  heights[1] = "576";
  heights[2] = "720";
  heights[3] = "1080";
  rates[1] = "25";
  rates[2] = "50";
  Add(new cMenuEditStraItem(tr("Video encoder"), &data.Encoder, sizeof(EncoderNames) / sizeof(*EncoderNames), EncoderNames));
  Add(new cMenuEditIntItem(tr("Number of quality levels"), &data.MaxVariants, 0, 5, tr("automatic")));
  Add(new cMenuEditStraItem(tr("Maximum picture height"), &data.MaxHeight, 4, heights));
  Add(new cMenuEditStraItem(tr("Pictures per second"), &data.FullFrameRate, 3, rates));
  Add(new cMenuEditIntItem(tr("Audio bit rate (kbit/s)"), &data.AudioKbps, 64, 256));
  Add(new cMenuEditIntItem(tr("Segment length (s)"), &data.SegmentSeconds, 1, 6));
  Add(new cMenuEditIntItem(tr("Rewind buffer (s)"), &data.WindowSeconds, 20, 600));
  Add(new cMenuEditIntItem(tr("Simultaneous channels"), &data.MaxSessions, 1, 8));
  osd[OSD_AUTO] = tr("automatic");
  osd[OSD_NEVER] = tr("never");
  osd[OSD_ALWAYS] = tr("always");
  Add(new cMenuEditStraItem(tr("Show menus in VDR Pilot instead of on TV"), &data.Osd, 3, osd));
  Add(new cMenuEditIntItem(tr("Priority"), &data.Priority, -99, 99));
  Add(new cMenuEditIntItem(tr("HTTP port (needs restart)"), &data.Port, 1, 65535));
}

void cMenuSetupVdrpilot::Store(void)
{
  PilotSetup = data;
  SetupStore("Encoder",        PilotSetup.Encoder);
  SetupStore("MaxVariants",    PilotSetup.MaxVariants);
  SetupStore("MaxHeight",      PilotSetup.MaxHeight);
  SetupStore("FullFrameRate",  PilotSetup.FullFrameRate);
  SetupStore("AudioKbps",      PilotSetup.AudioKbps);
  SetupStore("SegmentSeconds", PilotSetup.SegmentSeconds);
  SetupStore("WindowSeconds",  PilotSetup.WindowSeconds);
  SetupStore("MaxSessions",    PilotSetup.MaxSessions);
  SetupStore("Priority",       PilotSetup.Priority);
  SetupStore("Osd",            PilotSetup.Osd);
  SetupStore("Port",           PilotSetup.Port);
  plugin->ApplySetup();
}

// --- cPluginVdrpilot -------------------------------------------------------

cPluginVdrpilot::cPluginVdrpilot(void)
:manager(factory)
,grabber(factory, CapturePilotOsd)
,teletext(factory)
,logoDirectory(LOGO_DIRECTORY)
,api(VERSION, [this](uint32_t Address) { return MayControl(Address); }, factory, manager, logos)
,server(manager, grabber, [this](uint32_t Address) { return Allowed(Address); }, &api)
,haveHosts(false)
{
}

cPluginVdrpilot::~cPluginVdrpilot()
{
  Stop();
}

const char *cPluginVdrpilot::CommandLineHelp(void)
{
  return "  -d DEV,   --device=DEV   use the given render node for VAAPI\n"
         "                           (default: the first one that works)\n"
         "  -e DIR,   --export=DIR   where to put recordings exported as MKV files or DVD\n"
         "                           images, without this option exporting isn't possible\n"
         "  -H NAME,  --host=NAME    also accept requests to this host name, may be\n"
         "                           given several times (see README, Access)\n"
         "  -l DIR,   --logos=DIR    take the logos of the channels from this directory, or\n"
         "                           show none with --logos=off (default:\n"
         "                           " LOGO_DIRECTORY ")\n"
         "  -w DIR,   --web=DIR      deliver the web app in this directory instead of the\n"
         "                           installed one, or none with --web=off\n";
}

bool cPluginVdrpilot::ProcessArgs(int argc, char *argv[])
{
  static const struct option Options[] = {
    { "device", required_argument, NULL, 'd' },
    { "export", required_argument, NULL, 'e' },
    { "host", required_argument, NULL, 'H' },
    { "logos", required_argument, NULL, 'l' },
    { "web", required_argument, NULL, 'w' },
    { NULL, 0, NULL, 0 }
    };
  int c;
  while ((c = getopt_long(argc, argv, "d:e:H:l:w:", Options, NULL)) != -1) {
        if (c == 'd')
           device = optarg;
        else if (c == 'e')
           api.SetExportDirectory(optarg);
        else if (c == 'H')
           server.AddHostName(optarg);
        else if (c == 'l')
           logoDirectory = optarg;
        else if (c == 'w')
           webDirectory = optarg;
        else
           return false;
        }
  return true;
}

// Without a hosts file, access is limited to private networks, because there
// is no authentication and every stream occupies a tuner.
bool cPluginVdrpilot::Allowed(in_addr_t Address)
{
  if (haveHosts)
     return hosts.Acceptable(Address);
  uint32_t a = ntohl(Address);
  return a >> 24 == 127 || a >> 24 == 10 || a >> 20 == 0xAC1 || a >> 16 == 0xC0A8 || a >> 16 == 0xA9FE;
}

// Whoever may control VDR through SVDRP may also do so with the app. A hosts file
// for this plugin replaces VDR's one.
bool cPluginVdrpilot::MayControl(in_addr_t Address)
{
  return haveHosts ? hosts.Acceptable(Address) : SVDRPhosts.Acceptable(Address);
}

bool cPluginVdrpilot::Start(void)
{
  cString FileName = AddDirectory(ConfigDirectory(PLUGIN_NAME_I18N), HOSTSFILE);
  if (access(FileName, F_OK) == 0) {
     haveHosts = true; // if there is an error in the file, nobody has access
     if (!hosts.Load(FileName, true))
        esyslog("vdrpilot: error in %s", *FileName);
     isyslog("vdrpilot: access is allowed as defined in %s", *FileName);
     }
  else
     isyslog("vdrpilot: %s: %s, so live TV is for private networks only and remote control as defined in svdrphosts.conf", *FileName, strerror(errno));
  if (const char *Directory = CacheDirectory(PLUGIN_NAME_I18N))
     api.SetCacheDirectory(Directory);
  if (webDirectory.empty()) {
     if (const char *Directory = ResourceDirectory(PLUGIN_NAME_I18N))
        webDirectory = std::string(Directory) + "/web";
     }
  if (webDirectory != "off")
     server.SetWebDirectory(webDirectory);
  server.SetTeletext(&teletext);
  if (logoDirectory != "off")
     logos.SetDirectory(logoDirectory);
  server.SetLogos(&logos);
  ApplySetup();
  manager.Start();
  // Testing the encoders may take a few seconds, so don't delay VDR's start:
  api.SetDevice(*device ? *device : "");
  probe = std::thread([this] { manager.Codecs(); api.ProbeExport(); });
  server.Start(PilotSetup.Port); // errors are logged, but are no reason to stop VDR
  return true;
}

void cPluginVdrpilot::Stop(void)
{
  if (probe.joinable())
     probe.join();
  grabber.Stop();
  api.Stop();
  teletext.Stop();
  manager.Stop();
  server.Stop();
}

cString cPluginVdrpilot::Active(void)
{
  if (manager.Count())
     return tr("VDR Pilot is streaming");
  return api.Exporting() ? tr("VDR Pilot is exporting a recording") : NULL;
}

cMenuSetupPage *cPluginVdrpilot::SetupMenu(void)
{
  return new cMenuSetupVdrpilot(this);
}

bool cPluginVdrpilot::SetupParse(const char *Name, const char *Value)
{
  return PilotSetup.Parse(Name, Value);
}

const char **cPluginVdrpilot::SVDRPHelpPages(void)
{
  static const char *HelpPages[] = {
    "STAT\n"
    "    Show the available codecs and the running streams (JSON).",
    NULL
    };
  return HelpPages;
}

cString cPluginVdrpilot::SVDRPCommand(const char *Command, const char *Option, int &ReplyCode)
{
  if (strcasecmp(Command, "STAT") == 0) {
     std::string s = manager.StatusJson();
     return cString(s.substr(0, s.find('\n')).c_str());
     }
  return NULL;
}

VDRPLUGINCREATOR(cPluginVdrpilot); // Don't touch this!
