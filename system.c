/*
 * system.c: The state of the computer VDR is running on
 *
 * See the README file for copyright information and how to reach the author.
 */

#include "system.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/utsname.h>
#include <unistd.h>
#include <algorithm>
#include <fstream>
#include <sstream>
#include <thread>
#include "pilotconfig.h"
#include "session.h"

#define MIN_INTERVAL 800   // ms, a shorter one gives no reliable CPU load
#define MAX_INTERVAL 15000 // ms
#define SAMPLE_TIME  300   // ms

// --- Tools -----------------------------------------------------------------

static void AddMember(std::string &Object, const char *Name, const std::string &Json)
{
  Object += (Object.empty() ? "\"" : ",\"") + std::string(Name) + "\":" + Json;
}

static void AddText(std::string &Object, const char *Name, const std::string &Value)
{
  if (!Value.empty())
     AddMember(Object, Name, JsonString(ValidUtf8(Value)));
}

static std::string Trim(const std::string &s)
{
  size_t First = s.find_first_not_of(" \t\r\n");
  return First == std::string::npos ? "" : s.substr(First, s.find_last_not_of(" \t\r\n") - First + 1);
}

// The value of a line like "MemTotal:  16315868 kB" or "NAME=value".
static std::string Value(const std::string &Text, const std::string &Name, char Delimiter)
{
  std::istringstream s(Text);
  std::string line;
  while (std::getline(s, line)) {
        size_t p = line.find(Delimiter);
        if (p != std::string::npos && Trim(line.substr(0, p)) == Name)
           return Trim(line.substr(p + 1));
        }
  return "";
}

static std::string MemoryJson(const std::string &Info, const char *Total, const char *Free)
{
  int64_t total = strtoll(Value(Info, Total, ':').c_str(), NULL, 10) * 1024;
  if (total <= 0)
     return "";
  int64_t free = strtoll(Value(Info, Free, ':').c_str(), NULL, 10) * 1024;
  return "{\"total\":" + std::to_string(total) + ",\"free\":" + std::to_string(std::min(std::max(free, int64_t(0)), total)) + "}";
}

// --- SystemMonitor ---------------------------------------------------------

std::string SystemMonitor::Read(const std::string &Path) const
{
  std::ifstream f(root + Path);
  std::ostringstream s;
  if (f)
     s << f.rdbuf();
  return s.str();
}

std::vector<SystemMonitor::Times> SystemMonitor::ReadTimes(void) const
{
  std::vector<Times> List;
  std::istringstream s(Read("/proc/stat"));
  std::string line;
  while (std::getline(s, line) && line.compare(0, 3, "cpu") == 0) {
        std::istringstream l(line);
        std::string name;
        l >> name;
        Times t;
        uint64_t v;
        // user nice system idle iowait irq softirq steal; the guests are part of user and nice
        for (int i = 0; i < 8 && l >> v; i++) {
            t.total += v;
            if (i != 3 && i != 4)
               t.busy += v;
            }
        List.push_back(t);
        }
  return List;
}

// User and system time of this process, in ticks like Started.
uint64_t SystemMonitor::ReadProcess(uint64_t *Started) const
{
  std::string Stat = Read("/proc/self/stat");
  size_t p = Stat.rfind(')'); // the name may contain anything
  if (p == std::string::npos)
     return 0;
  std::istringstream s(Stat.substr(p + 1));
  std::string v;
  uint64_t Time = 0;
  for (int i = 3; i <= 22 && s >> v; i++) {
      if (i == 14 || i == 15)
         Time += strtoull(v.c_str(), NULL, 10);
      else if (i == 22 && Started)
         *Started = strtoull(v.c_str(), NULL, 10);
      }
  return Time;
}

static std::vector<std::string> Entries(const std::string &Directory)
{
  std::vector<std::string> List;
  if (DIR *d = opendir(Directory.c_str())) {
     while (struct dirent *e = readdir(d)) {
           if (e->d_name[0] != '.')
              List.push_back(e->d_name);
           }
     closedir(d);
     }
  std::sort(List.begin(), List.end());
  return List;
}

// Of the CPU in degrees Celsius, 0 if unknown.
double SystemMonitor::Temperature(void) const
{
  static const char *Drivers[] = { "coretemp", "k10temp", "zenpower", "cpu_thermal", "cpu-thermal", "soc_thermal" };
  const std::string Hwmon = "/sys/class/hwmon/", Thermal = "/sys/class/thermal/";
  double Highest = 0;
  auto Use = [&](const std::string &Path) {
    double t = atoi(Read(Path).c_str()) / 1000.0;
    if (t > Highest && t < 150)
       Highest = t;
    };
  for (const std::string &e : Entries(root + Hwmon)) {
      std::string Name = Trim(Read(Hwmon + e + "/name"));
      if (std::find(std::begin(Drivers), std::end(Drivers), Name) != std::end(Drivers))
         Use(Hwmon + e + "/temp1_input"); // the whole CPU
      }
  if (Highest > 0)
     return Highest;
  for (const std::string &e : Entries(root + Thermal)) {
      std::string Type = Trim(Read(Thermal + e + "/type"));
      if (Type == "x86_pkg_temp" || Type.compare(0, 3, "cpu") == 0 || Type.compare(0, 3, "soc") == 0)
         Use(Thermal + e + "/temp");
      }
  return Highest;
}

void SystemMonitor::Get(std::string &System, std::string &Process)
{
  using std::chrono::duration_cast;
  using std::chrono::milliseconds;
  std::string s, p;
  // The CPU load is the difference between two moments:
  auto Age = duration_cast<milliseconds>(std::chrono::steady_clock::now() - lastTime).count();
  if (last.empty() || Age < MIN_INTERVAL || Age > MAX_INTERVAL) {
     last = ReadTimes();
     lastProcess = ReadProcess();
     lastTime = std::chrono::steady_clock::now();
     if (!last.empty())
        std::this_thread::sleep_for(milliseconds(SAMPLE_TIME));
     }
  std::vector<Times> Now = ReadTimes();
  uint64_t Started = 0;
  uint64_t ProcessTime = ReadProcess(&Started);
  double Seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - lastTime).count();
  lastTime = std::chrono::steady_clock::now();
  auto Load = [&](size_t i) {
    if (i >= last.size() || Now[i].total <= last[i].total || Now[i].busy < last[i].busy)
       return 0.0;
    return std::min(100.0 * (Now[i].busy - last[i].busy) / (Now[i].total - last[i].total), 100.0);
    };
  const double Ticks = sysconf(_SC_CLK_TCK) > 0 ? sysconf(_SC_CLK_TCK) : 100;
  const size_t Cores = Now.size() > 1 ? Now.size() - 1 : 0;

  char Host[256] = "";
  gethostname(Host, sizeof(Host) - 1);
  AddText(s, "host", Host);
  std::string Os = Value(Read("/etc/os-release"), "PRETTY_NAME", '=');
  Os.erase(std::remove(Os.begin(), Os.end(), '"'), Os.end());
  AddText(s, "os", Os);
  struct utsname u;
  if (uname(&u) == 0)
     AddText(s, "kernel", std::string(u.sysname) + " " + u.release);
  std::string CpuInfo = Read("/proc/cpuinfo");
  std::string Model = Value(CpuInfo, "model name", ':');
  AddText(s, "cpu", Model.empty() ? Value(CpuInfo, "Model", ':') : Model);
  if (!Now.empty())
     AddMember(s, "load", Decimal(Load(0), 1));
  if (Cores) {
     std::string List;
     for (size_t i = 1; i <= Cores; i++)
         List += (List.empty() ? "" : ",") + Decimal(Load(i), 1);
     AddMember(s, "cores", "[" + List + "]");
     }
  double Average = 0;
  std::istringstream l(Read("/proc/loadavg"));
  l.imbue(std::locale::classic());
  std::string Averages;
  for (int i = 0; i < 3 && l >> Average; i++)
      Averages += (Averages.empty() ? "" : ",") + Decimal(Average, 2);
  if (!Averages.empty())
     AddMember(s, "average", "[" + Averages + "]");
  double Celsius = Temperature();
  if (Celsius > 0)
     AddMember(s, "temperature", Decimal(Celsius, 1));
  std::string Info = Read("/proc/meminfo");
  std::string Memory = MemoryJson(Info, "MemTotal", "MemAvailable");
  if (!Memory.empty())
     AddMember(s, "memory", Memory);
  std::string Swap = MemoryJson(Info, "SwapTotal", "SwapFree");
  if (!Swap.empty())
     AddMember(s, "swap", Swap);
  long long Uptime = strtoll(Read("/proc/uptime").c_str(), NULL, 10);
  if (Uptime > 0)
     AddMember(s, "uptime", std::to_string(Uptime));

  // Of all CPUs together, like the load of the whole computer:
  if (Cores && ProcessTime >= lastProcess && Seconds > 0)
     AddMember(p, "load", Decimal(std::min(100.0 * (ProcessTime - lastProcess) / Ticks / Seconds / Cores, 100.0), 1));
  long long Resident = strtoll(Value(Read("/proc/self/status"), "VmRSS", ':').c_str(), NULL, 10);
  if (Resident > 0)
     AddMember(p, "memory", std::to_string(Resident * 1024));
  if (Started && Uptime > (long long)(Started / Ticks))
     AddMember(p, "uptime", std::to_string(Uptime - (long long)(Started / Ticks)));

  last = Now;
  lastProcess = ProcessTime;
  System = "{" + s + "}";
  Process = "{" + p + "}";
}
