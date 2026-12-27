/*
 * vdrsource.c: Receiving a channel from one of VDR's devices
 *
 * See the README file for copyright information and how to reach the author.
 */

#include "vdrsource.h"
#include <vdr/channels.h>
#include <vdr/device.h>
#include <vdr/pat.h>
#include <vdr/receiver.h>
#include <vdr/remux.h>
#include <stdlib.h>

#define PATPMT_INTERVAL 200 // ms

// --- cPilotReceiver --------------------------------------------------------

class cPilotReceiver : public cReceiver {
private:
  TsBuffer &buffer;
  cPatPmtGenerator patPmt;
  cTimeMs timer;
protected:
  virtual void Receive(const uchar *Data, int Length) override;
public:
  cPilotReceiver(const cChannel *Channel, int Priority, TsBuffer &Buffer);
  virtual ~cPilotReceiver() override;
  };

cPilotReceiver::cPilotReceiver(const cChannel *Channel, int Priority, TsBuffer &Buffer)
:cReceiver(Channel, Priority)
,buffer(Buffer)
,patPmt(Channel)
,timer(0)
{
  DelPids(Channel->Spids()); // subtitles aren't supported (yet)
}

cPilotReceiver::~cPilotReceiver()
{
  cReceiver::Detach();
}

void cPilotReceiver::Receive(const uchar *Data, int Length)
{
  if (timer.TimedOut()) {
     // Only the PIDs of the channel are received, so add the tables that describe them:
     buffer.Put(patPmt.GetPat());
     int Index = 0;
     while (uchar *Pmt = patPmt.GetPmt(Index))
           buffer.Put(Pmt);
     timer.Set(PATPMT_INTERVAL);
     }
  for ( ; Length >= TS_SIZE; Data += TS_SIZE, Length -= TS_SIZE) {
      if (*Data == TS_SYNC_BYTE)
         buffer.Put(Data);
      }
}

// --- cVdrSource ------------------------------------------------------------

class cVdrSource : public StreamSource {
private:
  tChannelID channelID;
  int priority;
  int vpid;
  int apid;
  std::string caDescriptors;
  TsBuffer *buffer;
  cPilotReceiver *receiver;
public:
  cVdrSource(tChannelID ChannelID, int Priority);
  virtual ~cVdrSource() override;
  virtual bool Start(TsBuffer &Buffer, std::string &Error) override;
  virtual bool Alive(void) override;
  };

cVdrSource::cVdrSource(tChannelID ChannelID, int Priority)
:channelID(ChannelID)
,priority(Priority)
,vpid(0)
,apid(0)
,buffer(NULL)
,receiver(NULL)
{
}

cVdrSource::~cVdrSource()
{
  delete receiver;
}

// The data a CAM needs to decrypt the channel. VDR learns it from the PMT, which
// is only received after tuning.
static std::string CaDescriptors(const cChannel *Channel)
{
  if (Channel->Ca() < CA_ENCRYPTED_MIN)
     return "";
  static const int AllCaSystems[] = { 0xFFFF, 0 };
  cDynamicBuffer Buffer;
  GetCaDescriptors(Channel->Source(), Channel->Transponder(), Channel->Sid(), AllCaSystems, Buffer, -1);
  return Buffer.Length() > 0 ? std::string((const char *)Buffer.Data(), Buffer.Length()) : "";
}

static int FirstApid(const cChannel *Channel)
{
  return Channel->Apid(0) ? Channel->Apid(0) : Channel->Dpid(0);
}

// If a device is already in use on the channel's transponder (e.g. for live TV),
// another receiver can be attached without disturbing anybody. In this case the
// priority doesn't matter, but cDevice::GetDevice() may still refuse the device.
// Encrypted channels are left to VDR, because they also need a CAM.
static cDevice *GetSharedDevice(const cChannel *Channel)
{
  if (Channel->Ca() >= CA_ENCRYPTED_MIN)
     return NULL;
  for (int i = 0; i < cDevice::NumDevices(); i++) {
      cDevice *d = cDevice::GetDevice(i);
      if (d && d->IsTunedToTransponder(Channel) && (d->Receiving() || d->Priority() > IDLEPRIORITY))
         return d;
      }
  return NULL;
}

// Describes why there is no device, for the log and the client.
static std::string DescribeDevices(const cChannel *Channel, int Priority)
{
  std::string s;
  for (int i = 0; i < cDevice::NumDevices(); i++) {
      cDevice *d = cDevice::GetDevice(i);
      if (!d)
         continue;
      s += *cString::sprintf("%sdevice %d %s \"%s\"%s: %s, priority %d%s%s%s", s.empty() ? "" : "; ", i + 1, *d->DeviceType(), *d->DeviceName(),
                             d == cDevice::PrimaryDevice() ? " (primary)" : "",
                             d->ProvidesTransponder(Channel) ? "can receive it" : "can't receive it", d->Priority(),
                             d->Receiving() ? ", receiving" : "", d->IsTunedToTransponder(Channel) ? ", same transponder" : "",
                             d->Occupied() ? ", occupied" : "");
      }
  return std::string(*cString::sprintf("requested priority %d, CA %X; ", Priority, Channel->Ca())) + s;
}

// Returns a device that is tuned to the channel, or NULL and an error.
static cDevice *TunedDevice(const cChannel *Channel, int Priority, std::string &Error)
{
  cDevice *Device = GetSharedDevice(Channel);
  if (Device)
     return Device;
  Device = cDevice::GetDevice(Channel, Priority, false);
  if (!Device)
     Error = "no free tuner, or the channel can't be decrypted (" + DescribeDevices(Channel, Priority) + ")";
  else if (!Device->SwitchChannel(Channel, false)) {
     Error = "the tuner can't switch to this channel (" + DescribeDevices(Channel, Priority) + ")";
     Device = NULL;
     }
  return Device;
}

bool cVdrSource::Start(TsBuffer &Buffer, std::string &Error)
{
  // Work with a copy, so that the channels aren't locked while tuning:
  cChannel Channel;
  {
    LOCK_CHANNELS_READ;
    const cChannel *c = Channels->GetByChannelID(channelID);
    if (!c) {
       Error = "the channel doesn't exist any more";
       return false;
       }
    Channel = *c;
  }
  vpid = Channel.Vpid();
  apid = FirstApid(&Channel);
  buffer = &Buffer;
  caDescriptors = CaDescriptors(&Channel); // the CAM gets these when the receiver is attached
  cDevice *Device = TunedDevice(&Channel, priority, Error);
  if (!Device)
     return false;
  receiver = new cPilotReceiver(&Channel, priority, Buffer);
  if (!Device->AttachReceiver(receiver)) {
     DELETENULL(receiver);
     Error = "the tuner doesn't accept another receiver";
     return false;
     }
  return true;
}

bool cVdrSource::Alive(void)
{
  if (!receiver || !receiver->IsAttached())
     return false; // e.g. a recording has started
  // Some stations change their PIDs, e.g. for regional programmes. The stream
  // has to be started again in this case.
  LOCK_CHANNELS_READ;
  const cChannel *Channel = Channels->GetByChannelID(channelID);
  if (!Channel || Channel->Vpid() != vpid || FirstApid(Channel) != apid)
     return false;
  // The CAM isn't told if the CA descriptors arrive or change later on. VDR
  // restarts its recordings in this case, so do the same with the stream:
  if (buffer->MostlyScrambled() && CaDescriptors(Channel) != caDescriptors) {
     dsyslog("vdrpilot: got new CA descriptors for '%s'", Channel->Name());
     return false;
     }
  return true;
}

// --- cTeletextSource -------------------------------------------------------

class cTeletextReceiver : public cReceiver {
private:
  TsBuffer &buffer;
protected:
  virtual void Receive(const uchar *Data, int Length) override;
public:
  cTeletextReceiver(int Pid, int Priority, TsBuffer &Buffer);
  virtual ~cTeletextReceiver() override { cReceiver::Detach(); }
  };

// Without a channel, because this would add all of its PIDs.
cTeletextReceiver::cTeletextReceiver(int Pid, int Priority, TsBuffer &Buffer)
:cReceiver(NULL, Priority)
,buffer(Buffer)
{
  AddPid(Pid);
}

void cTeletextReceiver::Receive(const uchar *Data, int Length)
{
  for ( ; Length >= TS_SIZE; Data += TS_SIZE, Length -= TS_SIZE) {
      if (*Data == TS_SYNC_BYTE)
         buffer.Put(Data);
      }
}

class cTeletextSource : public StreamSource {
private:
  tChannelID channelID;
  int priority;
  int tpid;
  cTeletextReceiver *receiver;
public:
  cTeletextSource(tChannelID ChannelID, int Priority, int Tpid) :channelID(ChannelID), priority(Priority), tpid(Tpid), receiver(NULL) {}
  virtual ~cTeletextSource() override { delete receiver; }
  virtual bool Start(TsBuffer &Buffer, std::string &Error) override;
  virtual bool Alive(void) override;
  };

bool cTeletextSource::Start(TsBuffer &Buffer, std::string &Error)
{
  cChannel Channel; // a copy, see above
  {
    LOCK_CHANNELS_READ;
    const cChannel *c = Channels->GetByChannelID(channelID);
    if (!c) {
       Error = "the channel doesn't exist any more";
       return false;
       }
    Channel = *c;
  }
  // The teletext of encrypted channels usually isn't encrypted. If it is, a CAM wouldn't
  // help, because VDR doesn't tell it about this PID. So any device will do:
  static const int NoCa[] = { 0 };
  Channel.SetNumber(0); // not to be logged as a change of this channel
  Channel.SetCaIds(NoCa);
  cDevice *Device = TunedDevice(&Channel, priority, Error);
  if (!Device)
     return false;
  receiver = new cTeletextReceiver(tpid, priority, Buffer);
  if (!Device->AttachReceiver(receiver)) {
     DELETENULL(receiver);
     Error = "the tuner doesn't accept another receiver";
     return false;
     }
  return true;
}

bool cTeletextSource::Alive(void)
{
  if (!receiver || !receiver->IsAttached())
     return false;
  LOCK_CHANNELS_READ;
  const cChannel *Channel = Channels->GetByChannelID(channelID);
  return Channel && Channel->Tpid() == tpid;
}

// --- cVdrSourceFactory -----------------------------------------------------

bool cVdrSourceFactory::Resolve(const std::string &Channel, std::string &Key, std::string &Name)
{
  LOCK_CHANNELS_READ;
  const cChannel *c = isnumber(Channel.c_str()) ? Channels->GetByNumber(atoi(Channel.c_str())) : Channels->GetByChannelID(tChannelID::FromString(Channel.c_str()));
  if (!c || c->GroupSep())
     return false;
  Key = *c->GetChannelID().ToString();
  Name = c->Name();
  return true;
}

std::string cVdrSourceFactory::Current(void)
{
  int n = cDevice::CurrentChannel();
  return n > 0 ? std::to_string(n) : "";
}

std::unique_ptr<StreamSource> cVdrSourceFactory::Create(const std::string &Key, int Priority)
{
  return std::unique_ptr<StreamSource>(new cVdrSource(tChannelID::FromString(Key.c_str()), Priority));
}

std::unique_ptr<StreamSource> cVdrSourceFactory::CreateTeletext(const std::string &Key, int Priority)
{
  const tChannelID ChannelID = tChannelID::FromString(Key.c_str());
  LOCK_CHANNELS_READ;
  const cChannel *Channel = Channels->GetByChannelID(ChannelID);
  if (!Channel || !Channel->Tpid())
     return NULL;
  return std::unique_ptr<StreamSource>(new cTeletextSource(ChannelID, Priority, Channel->Tpid()));
}
