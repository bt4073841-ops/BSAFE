#pragma once

#include "engine_common.h"

namespace Engine {

struct BackupVolumeOptions {
  std::wstring repo;
  std::wstring volume; // "C:"
  uint32_t chunkKiB = 4096;
  uint32_t packMiB = 4096;
  bool noCompress = false;
  bool resumeBackup = false;
  bool rescueBackup = false;
  bool telemetryOutput = false;
  bool gcAfter = false;   // run gc after success (use config retention)
  bool noReg = false;     // do not use registry (e.g. skip config for gc-after)
  bool noDetails = false; // do not save machine details to bsafe.bst after backup

  // Encryption at rest
  bool encrypt = false;
  std::string passwordSource; // --password env:VAR | file:path | stdin | literal

  // Incremental / delta options
  bool fullBackup = false;
  bool deltaBackup = false;
  bool usnBackup = false;
  uint32_t syntheticFullEvery = 0;

  // Coexistence policy
  std::string coexist = "strict";

  // VSS options
  uint32_t vssTimeoutSec = 900;
  std::string vssProvider = "prefer-microsoft";
  bool vssNoWriters = false;
  bool vssAutoFallbackNoWriters = true;
  bool noVss = false;  // skip VSS; read volume live (for USB/removable drives)
};

// Volume backup only. Disk backup stays in cmd_backup_disk for now.
int BackupVolume(const BackupVolumeOptions& opt, Reporter* reporter = nullptr);

} // namespace Engine

