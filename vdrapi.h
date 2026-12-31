/*
 * vdrapi.h: Channels, programme guide, timers, recordings and remote control
 *
 * See the README file for copyright information and how to reach the author.
 */

#ifndef __VDRPILOT_VDRAPI_H
#define __VDRPILOT_VDRAPI_H

#include <chrono>
#include <functional>
#include <mutex>
#include <stdint.h>
#include <time.h>
#include "api.h"
#include "channellogo.h"
#include "export.h"
#include "format.h"
#include "probe.h"
#include "session.h"
#include "system.h"

class cChannel;
class cJson;
class cRecording;

class cVdrApi : public Api {
public:
  typedef std::function<bool(uint32_t Address)> AccessCheck;
private:
  const char *version;
  AccessCheck allowed;
  std::mutex mutex; // only one change at a time, like with SVDRP
  std::mutex grabMutex;
  std::chrono::steady_clock::time_point grabFailed;
  FormatCache formats;
  SessionManager &manager;
  ChannelLogos &logos;
  ChannelProbe probe;
  Exporter exporter;
  std::mutex systemMutex; // protects the following members
  SystemMonitor monitor;
  std::string systemReply;
  std::chrono::steady_clock::time_point systemTime;
  bool AddFormat(cJson &Json, const cRecording *Recording);
  ApiReply Info(void);
  ApiReply System(void);
  cJson ChannelObject(const cChannel *Channel);
  std::string ChannelJson(const cChannel *Channel, const char *Group = NULL);
  std::string LiveJson(void);
  ApiReply Channels(void);
  ApiReply ChannelList(void);
  ApiReply ChannelData(const std::string &Id);
  ApiReply NewEntry(const ApiRequest &Request);
  ApiReply EditEntry(const std::string &Id, const ApiRequest &Request);
  ApiReply MoveEntries(const ApiRequest &Request);
  ApiReply DeleteEntries(const ApiRequest &Request);
  ApiReply ExportChannels(void);
  ApiReply ImportChannels(const ApiRequest &Request);
  ApiReply PresentEvents(size_t MaxText);
  ApiReply EventsAt(time_t Time, size_t MaxText);
  ApiReply Search(const std::string &Text, bool Descriptions);
  ApiReply Repeats(const std::string &Channel, uint32_t EventId);
  ApiReply Schedule(const std::string &Channel);
  ApiReply Timers(void);
  ApiReply Recordings(void);
  ApiReply Recording(int Id);
  ApiReply PressKey(const std::string &Key);
  ApiReply SwitchChannel(const std::string &Channel);
  ApiReply NewTimer(const ApiRequest &Request);
  ApiReply EditTimer(int Id, const ApiRequest &Request);
  ApiReply DeleteTimer(int Id, const ApiRequest &Request);
  ApiReply DeleteRecording(int Id, const ApiRequest &Request);
  ApiReply Play(int Id, const ApiRequest &Request);
  ApiReply Export(int Id, const ApiRequest &Request);
public:
  cVdrApi(const char *Version, AccessCheck Allowed, SourceFactory &Factory, SessionManager &Manager, ChannelLogos &Logos);
  void Stop(void) { probe.Stop(); exporter.Stop(); }
  // Where recordings are exported to, has to be called before the server starts.
  void SetExportDirectory(const std::string &Directory) { exporter.SetDirectory(Directory); }
  void SetDevice(const std::string &Device) { exporter.SetDevice(Device); }
  // Finds out which encoders work, and writes it to the log. This may take some seconds.
  void ProbeExport(void) { exporter.Probe(); }
  bool Exporting(void) const { return exporter.Busy(); }
  void SetCacheDirectory(const std::string &Directory) { formats.Load(Directory + "/formats"); }
  virtual bool Allowed(uint32_t Address) override { return allowed(Address); }
  virtual ApiReply Handle(const ApiRequest &Request) override;
  virtual ApiReply FindRecording(int Id, const ApiRequest &Request, RecordingFiles &Files) override;
  virtual std::string Grab(int Width, int Height, int Quality) override;
  };

#endif //__VDRPILOT_VDRAPI_H
