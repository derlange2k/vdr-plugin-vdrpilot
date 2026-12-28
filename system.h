/*
 * system.h: The state of the computer VDR is running on
 *
 * See the README file for copyright information and how to reach the author.
 */

#ifndef __VDRPILOT_SYSTEM_H
#define __VDRPILOT_SYSTEM_H

#include <chrono>
#include <stdint.h>
#include <string>
#include <vector>

// Everything comes from Linux' /proc and /sys. What isn't there is left out. Not to be
// used by several threads at the same time.
class SystemMonitor {
private:
  struct Times {
    uint64_t busy = 0, total = 0;
  };
  const std::string root;
  std::vector<Times> last;    // all CPUs together, followed by each of them
  uint64_t lastProcess = 0;   // CPU time of VDR
  std::chrono::steady_clock::time_point lastTime;
  std::string Read(const std::string &Path) const;
  std::vector<Times> ReadTimes(void) const;
  uint64_t ReadProcess(uint64_t *Started = NULL) const;
  double Temperature(void) const;
public:
  // Root is the directory that contains "proc" and "sys", for tests.
  explicit SystemMonitor(const std::string &Root = "") :root(Root) {}
  // Two JSON objects. The CPU load is that since the previous call, or of a short moment
  // if that was too long ago.
  void Get(std::string &System, std::string &Process);
};

#endif //__VDRPILOT_SYSTEM_H
