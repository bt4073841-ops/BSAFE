#pragma once

#include "backup_state.h"
#include "bsafe_common.h"

#include <map>
#include <string>
#include <vector>

struct RepoLockInfo {
  bool present = false;
  bool parsed = false;
  DWORD pid = 0;
  std::string ts;
  bool running = false;
};

struct IncompleteAttempt {
  std::wstring baseManifest; // "<name>.bsm"
  fs::path statePath;
  fs::path tmpPath;
  std::vector<fs::path> orphanTemps; // known-safe temp leftovers
  BackupState st{};
  bool haveState = false;
};

struct CleanupAction {
  fs::path path;
  std::string reason;
  bool isDir = false; // if true, delete directory recursively
};

struct CleanupSummary {
  uint64_t deletedLock = 0;
  uint64_t deletedState = 0;
  uint64_t deletedTmp = 0;
  uint64_t deletedDirs = 0;
  uint64_t skipped = 0;
};

struct RepackTmpState {
  bool present = false;
  bool ready = false;
};

RepoLockInfo ReadRepoLockInfo(const fs::path& repoRoot);
std::map<std::wstring, IncompleteAttempt> ScanIncompleteAttempts(const fs::path& incompleteDir);

// Returns true if the snapshot device is probably still present.
// Conservative: access denied is treated as present (not stale).
bool SnapshotDeviceLooksPresent(const std::wstring& snapshotDeviceNoSlash);

// Determine which incomplete attempt files are safe to remove.
std::vector<CleanupAction> PlanStaleIncompleteCleanup(const fs::path& repoRoot,
                                                      const std::map<std::wstring, IncompleteAttempt>& inc);

RepackTmpState ScanRepackTmpState(const fs::path& repoRoot);
std::vector<CleanupAction> PlanStaleRepackTmpCleanup(const fs::path& repoRoot, const RepackTmpState& st);

CleanupSummary ExecuteCleanupPlan(const std::vector<CleanupAction>& plan, bool dryRun);

