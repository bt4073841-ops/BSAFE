#pragma once
#include "bsafe_common.h"
#include <cstdint>

struct BackupState {
  uint32_t extentIndex = 0;
  uint64_t extentOffset = 0; // bytes into current extent

  // Strict resume fields: allow resuming only if we can reopen the original VSS snapshot.
  std::wstring snapshotDevice;     // e.g. \\?\GLOBALROOT\Device\HarddiskVolumeShadowCopyN
  std::wstring snapshotSetId;      // GUID string (with braces)
  std::wstring snapshotId;         // GUID string (with braces)
};

bool LoadBackupState(const fs::path& statePath, BackupState& st);
void SaveBackupStateAtomic(const fs::path& statePath, const BackupState& st);
