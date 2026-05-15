#pragma once

#include <cstdint>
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
  // Optional single-manifest filter (parity with Windows list/browse manifest selection)
  std::string manifestArg;
  std::string atPrefix;
  bool useLatest = false;
  // Whole-disk restore (WinPE parity): .bdm under repo/disks, exclusive with manifest/at/latest.
  std::string diskManifestArg;

  // browse --list-dir / get --path (volume-root path uses Windows-style backslashes in catalog)
  bool listDir = false;
  std::string pathArg;

  // get
  std::string outPath;
  std::string passwordSource;
  // Offline escrow (BSFRKE1); envelope via --recovery-password or --password when non-empty.
  bool recoveryEscrowOptionGiven = false; // true if argv contained --recovery-escrow or --escrow-file
  std::string recoveryEscrowPath;
  std::string recoveryPasswordSource;
  // Optional UTF-8 path string: credential-normalized repo key from recovery_kit.txt if binding fails.
  std::string escrowBindingRepoPath;
  bool bestEffort = false;

  // restore
  uint64_t outSizeBytes = 0;
  uint64_t extraFreeBytes = 0;
  uint32_t restoreWorkers = 0;
  bool restorePackOrder = false;
  bool iKnowThisWillEraseTheDisk = false;
  // Output container format: raw | vhd | vhd-dynamic | vhdx | vhdx-dynamic.
  // Empty = pick from the --out file extension (defaults to raw).
  std::string format;

  // verify
  bool verifyQuick = false;
  bool verifyCheckSeal = false;
};

LinuxRecoveryArgs ParseLinuxArgs(int argc, char** argv);

void PrintLinuxRecoveryHelp();
