// Prints how a measurement was made, so that saved output explains itself.
#pragma once

#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>

#include <sys/sysctl.h>

inline std::string sysctl_string(const char* name) {
  char buf[256] = {};
  size_t len = sizeof(buf);
  if (sysctlbyname(name, buf, &len, nullptr, 0) != 0) return "?";
  return buf;
}

inline long long sysctl_int(const char* name) {
  long long v = 0;
  size_t len = sizeof(v);
  if (sysctlbyname(name, &v, &len, nullptr, 0) != 0) return -1;
  if (len == sizeof(int)) return *reinterpret_cast<int*>(&v);
  return v;
}

inline void print_run_info(int argc, char** argv) {
  std::printf("command:");
  for (int i = 0; i < argc; ++i) std::printf(" %s", argv[i]);
  char date[64];
  const std::time_t now = std::time(nullptr);
  std::strftime(date, sizeof(date), "%Y-%m-%d %H:%M:%S %z", std::localtime(&now));
  double load[3];
  getloadavg(load, 3);
  std::printf("\ndate: %s\n", date);
  std::printf("machine: %s, %lld cores (%lld performance + %lld efficiency), %lld GiB, macOS %s\n",
              sysctl_string("machdep.cpu.brand_string").c_str(), sysctl_int("hw.ncpu"),
              sysctl_int("hw.perflevel0.physicalcpu"), sysctl_int("hw.perflevel1.physicalcpu"),
              sysctl_int("hw.memsize") >> 30, sysctl_string("kern.osproductversion").c_str());
  std::printf("load average at start: %.2f %.2f %.2f\n", load[0], load[1], load[2]);
}
