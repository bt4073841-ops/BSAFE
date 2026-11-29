#include "engine_backup.h"

#include "backup_internal.h"
#include "args.h"

namespace Engine {

int BackupVolume(const BackupVolumeOptions& opt, Reporter* reporter) {
  if (opt.repo.empty()) throw std::runtime_error("BackupVolume: repo is required");
  if (opt.volume.empty()) throw std::runtime_error("BackupVolume: volume is required");

  Args args;
  args.repo = opt.repo;
  args.volume = opt.volume;
  args.chunkKiB = opt.chunkKiB;
  args.packMiB = opt.packMiB;
  args.noCompress = opt.noCompress;
  args.resumeBackup = opt.resumeBackup;
  args.rescueBackup = opt.rescueBackup;
  args.telemetryOutput = opt.telemetryOutput;
  args.gcAfter = opt.gcAfter;
  args.noReg = opt.noReg;
  args.noDetails = opt.noDetails;

  // Encryption
  args.encrypt = opt.encrypt;
  args.passwordSource = opt.passwordSource;

  // Incremental / delta
  args.fullBackup = opt.fullBackup;
  args.deltaBackup = opt.deltaBackup;
  args.usnBackup = opt.usnBackup;
  args.syntheticFullEvery = opt.syntheticFullEvery;

  // Coexistence
  args.coexist = opt.coexist;

  // VSS
  args.vssTimeoutSec = opt.vssTimeoutSec;
  args.vssProvider = opt.vssProvider;
  args.vssNoWriters = opt.vssNoWriters;
  args.vssAutoFallbackNoWriters = opt.vssAutoFallbackNoWriters;
  args.noVss = opt.noVss;

  std::wstring volumeRoot = args.volume;
  if (volumeRoot.size() == 2 && volumeRoot[1] == L':') volumeRoot += L"\\";

  return backup_one_volume_internal(args, volumeRoot, args.volume, nullptr, nullptr, true, nullptr, reporter);
}

} // namespace Engine

