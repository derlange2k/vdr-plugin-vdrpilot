/*
 * log.c: Logging independent of VDR
 *
 * See the README file for copyright information and how to reach the author.
 */

#include <stdarg.h>
#include <stdio.h>
#include <syslog.h>
#include <iomanip>
#include <locale>
#include <sstream>
#include "pilotconfig.h"

bool PilotLogToStderr = false;

std::string Decimal(double Value, int Digits)
{
  std::ostringstream s;
  s.imbue(std::locale::classic());
  s << std::fixed << std::setprecision(Digits) << Value;
  return s.str();
}

void PilotLog(int Level, const char *Format, ...)
{
  char s[1024];
  va_list ap;
  va_start(ap, Format);
  vsnprintf(s, sizeof(s), Format, ap);
  va_end(ap);
  syslog(Level == PLOG_ERROR ? LOG_ERR : Level == PLOG_INFO ? LOG_INFO : LOG_DEBUG, "vdrpilot: %s", s);
  if (PilotLogToStderr)
     fprintf(stderr, "vdrpilot: %s\n", s);
}
