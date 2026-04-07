#include "parse_args.h"

#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>

bool ArgvHasTelemetryFlag(int argc, char** argv) {
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--telemetry") == 0) return true;
  }
  return false;
}

static std::string norm_volume(std::string v) {
  if (v.size() >= 3 && (v[2] == '\\' || v[2] == '/')) v = v.substr(0, 2);
  if (v.size() != 2 || v[1] != ':') throw std::runtime_error("--volume must be like C:");
  if (v[0] >= 'a' && v[0] <= 'z') v[0] = (char)(v[0] - 'a' + 'A');
  return v;
}

LinuxRecoveryArgs ParseLinuxArgs(int argc, char** argv) {
  LinuxRecoveryArgs a;
  if (argc < 2) {
    a.help = true;
    return a;
  }
  a.cmd = argv[1];

  for (int i = 2; i < argc; ++i) {
    std::string k = argv[i];
    auto need = [&](const char* name) -> std::string {
      if (i + 1 >= argc) throw std::runtime_error(std::string("Missing value for ") + name);
      return std::string(argv[++i]);
    };

    if (k == "--help" || k == "-h") a.help = true;
    else if (k == "--telemetry") a.telemetry = true;
    else if (k == "--repo") a.repo = need("--repo");
    else if (k == "--volume") a.filterVolume = norm_volume(need("--volume"));
    else if (k == "--list-disks") a.listDisks = true;
    else throw std::runtime_error("Unknown option: " + k);
  }

  return a;
}

void PrintLinuxRecoveryHelp() {
  std::cout
      << "bsafe-recovery (Linux) - recovery subset; see docs/developer/bsafe/RECOVERY_LINUX_PORT.md\n"
         "\n"
         "Usage:\n"
         "  bsafe-recovery list --repo <path> [--volume C:] [--list-disks] [--telemetry]\n"
         "  bsafe-recovery repo-preview --repo <path>\n"
         "  bsafe-recovery version [--telemetry]\n"
         "  bsafe-recovery help\n";
}
