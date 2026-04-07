#pragma once

#include <string>

// True if argv contains --telemetry (for catch blocks when ParseLinuxArgs throws before assignment).
bool ArgvHasTelemetryFlag(int argc, char** argv);

struct LinuxRecoveryArgs {
  std::string cmd;
  bool help = false;
  bool telemetry = false;

  // list
  std::string repo; // native path, UTF-8 on Linux
  std::string filterVolume; // e.g. C: (optional)
  bool listDisks = false;
};

// Minimal argv parse for bsafe-recovery on Linux (expand as commands grow).
LinuxRecoveryArgs ParseLinuxArgs(int argc, char** argv);

void PrintLinuxRecoveryHelp();
