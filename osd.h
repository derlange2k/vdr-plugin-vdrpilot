/*
 * osd.h: Makes the menus visible on a VDR without an output device
 *
 * See the README file for copyright information and how to reach the author.
 */

#ifndef __VDRPILOT_OSD_H
#define __VDRPILOT_OSD_H

#include "picture.h"

enum { OSD_AUTO, OSD_NEVER, OSD_ALWAYS };

// Takes over the on screen display if the primary device has no output, so that
// nobody else would show it. Must be called from VDR's main thread.
void UpdatePilotOsd(int Mode);

// Returns true if the menus are shown in our pictures.
bool PilotOsdActive(void);

// Returns false if there currently is no menu, or somebody else displays it.
bool CapturePilotOsd(OsdImage &Osd);

#endif //__VDRPILOT_OSD_H
