/*
 * osd.c: Makes the menus visible on a VDR without an output device
 *
 * See the README file for copyright information and how to reach the author.
 */

#include "osd.h"
#include <atomic>
#include <strings.h>
#include <typeinfo>
#include <vdr/device.h>
#include <vdr/osd.h>

class cPilotOsd;

static std::mutex OsdMutex;           // protects Current and the images
static cPilotOsd *Current = NULL;     // the OSD that is visible

// --- cPilotOsd -------------------------------------------------------------

class cPilotOsd : public cOsd {
private:
  int imageWidth, imageHeight;
  std::vector<uint32_t> image;
  bool visible;
protected:
  virtual void SetActive(bool On) override;
public:
  cPilotOsd(int Left, int Top, uint Level);
  virtual ~cPilotOsd() override;
  virtual eOsdError SetAreas(const tArea *Areas, int NumAreas) override;
  virtual void Flush(void) override;
  bool Capture(OsdImage &Osd); // the caller must hold OsdMutex
  };

cPilotOsd::cPilotOsd(int Left, int Top, uint Level)
:cOsd(Left, Top, Level)
,imageWidth(0)
,imageHeight(0)
,visible(false)
{
}

cPilotOsd::~cPilotOsd()
{
  std::lock_guard<std::mutex> lock(OsdMutex);
  if (Current == this)
     Current = NULL;
}

void cPilotOsd::SetActive(bool On)
{
  cOsd::SetActive(On);
  std::lock_guard<std::mutex> lock(OsdMutex);
  if (On)
     Current = this;
  else if (Current == this)
     Current = NULL;
}

eOsdError cPilotOsd::SetAreas(const tArea *Areas, int NumAreas)
{
  eOsdError Result = cOsd::SetAreas(Areas, NumAreas);
  if (Result == oeOk) {
     // Unless this is a true color OSD, the areas may leave out some parts:
     int w = 0, h = 0;
     for (int i = 0; i < NumAreas; i++) {
         w = std::max(w, Areas[i].x2 + 1);
         h = std::max(h, Areas[i].y2 + 1);
         }
     std::lock_guard<std::mutex> lock(OsdMutex);
     imageWidth = w;
     imageHeight = h;
     image.assign(size_t(w) * h, 0);
     visible = false;
     }
  return Result;
}

void cPilotOsd::Flush(void)
{
  if (IsTrueColor()) {
     LOCK_PIXMAPS;
     while (cPixmapMemory *pm = dynamic_cast<cPixmapMemory *>(RenderPixmaps())) {
           const uint32_t *Data = (const uint32_t *)pm->Data();
           const int Width = pm->DrawPort().Width();
           const int Left = pm->ViewPort().X();
           const int Top = pm->ViewPort().Y();
           {
             std::lock_guard<std::mutex> lock(OsdMutex);
             for (int y = 0; y < pm->ViewPort().Height(); y++) {
                 if (Top + y < 0 || Top + y >= imageHeight)
                    continue;
                 for (int x = std::max(0, -Left); x < Width && Left + x < imageWidth; x++)
                     image[size_t(Top + y) * imageWidth + Left + x] = Data[size_t(y) * Width + x];
                 }
             visible = true;
           }
           DestroyPixmap(pm);
           }
     }
  else {
     std::lock_guard<std::mutex> lock(OsdMutex);
     cBitmap *Bitmap;
     for (int i = 0; (Bitmap = GetBitmap(i)) != NULL; i++) {
         int x1, y1, x2, y2;
         if (Bitmap->Dirty(x1, y1, x2, y2)) {
            for (int y = y1; y <= y2; y++) {
                for (int x = x1; x <= x2; x++) {
                    int ix = Bitmap->X0() + x, iy = Bitmap->Y0() + y;
                    if (ix >= 0 && ix < imageWidth && iy >= 0 && iy < imageHeight)
                       image[size_t(iy) * imageWidth + ix] = Bitmap->GetColor(x, y);
                    }
                }
            Bitmap->Clean();
            visible = true;
            }
         }
     }
}

bool cPilotOsd::Capture(OsdImage &Osd)
{
  if (!visible)
     return false;
  Osd.left = Left();
  Osd.top = Top();
  Osd.width = imageWidth;
  Osd.height = imageHeight;
  Osd.argb = image;
  return true;
}

// --- cPilotOsdProvider -----------------------------------------------------

class cPilotOsdProvider : public cOsdProvider {
protected:
  virtual cOsd *CreateOsd(int Left, int Top, uint Level) override { return new cPilotOsd(Left, Top, Level); }
  virtual bool ProvidesTrueColor(void) override { return true; }
  };

static std::atomic<bool> Active{ false };

bool PilotOsdActive(void)
{
  return Active;
}

void UpdatePilotOsd(int Mode)
{
  static const cDevice *LastDevice = NULL;
  static int LastMode = -1;
  const cDevice *Device = cDevice::PrimaryDevice();
  if (!Device || (Device == LastDevice && Mode == LastMode))
     return;
  if (cOsd::IsOpen())
     return; // try again later, the open menu still needs its provider
  LastDevice = Device;
  LastMode = Mode;
  if (Mode == OSD_NEVER)
     return; // an existing provider can't be given back, a restart is necessary
  if (Mode == OSD_AUTO) {
     // The dummydevice plugin pretends to have an output, but shows nothing:
     const char *Type = typeid(*Device).name();
     bool Dummy = strcasestr(Type, "dummy") != NULL;
     if (!Dummy && (Device->HasDecoder() || cOsdProvider::SupportsTrueColor()))
        return;
     }
  Active = true;
  new cPilotOsdProvider; // VDR deletes the previous one, and this one at the end
  isyslog("vdrpilot: the menus are shown in the pictures for VDR Pilot, because there is no output device");
}

bool CapturePilotOsd(OsdImage &Osd)
{
  cDevice *Device = cDevice::PrimaryDevice();
  if (!Device)
     return false;
  double Aspect;
  Device->GetOsdSize(Osd.screenWidth, Osd.screenHeight, Aspect);
  std::lock_guard<std::mutex> lock(OsdMutex);
  return Current && Current->Capture(Osd);
}
