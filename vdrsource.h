/*
 * vdrsource.h: Receiving a channel from one of VDR's devices
 *
 * See the README file for copyright information and how to reach the author.
 */

#ifndef __VDRPILOT_VDRSOURCE_H
#define __VDRPILOT_VDRSOURCE_H

#include "session.h"

class cVdrSourceFactory : public SourceFactory {
public:
  virtual bool Resolve(const std::string &Channel, std::string &Key, std::string &Name) override;
  virtual std::string Current(void) override;
  virtual std::unique_ptr<StreamSource> Create(const std::string &Key, int Priority) override;
  virtual std::unique_ptr<StreamSource> CreateTeletext(const std::string &Key, int Priority) override;
  };

#endif //__VDRPILOT_VDRSOURCE_H
