#pragma once
#include "bsafe_common.h"

#include <cstdint>
#include <vector>

namespace NtfsUsn {

struct UsnRepoState {
  uint64_t journalId = 0;
  uint64_t nextUsn = 0;
};

// Repo state is stored per-volume in bsafe.bst (<usn> section)
// Format: journal_id=<uint64>\nnext_usn=<uint64>\n
bool LoadRepoState(const fs::path& repoRoot, const std::wstring& safeVolumeName, UsnRepoState& out);
void SaveRepoStateAtomic(const fs::path& repoRoot, const std::wstring& safeVolumeName, const UsnRepoState& st);

// Query live NTFS USN journal. volumeDevice should be a volume handle path, for example:
// - \\.\C:
// - \\?\Volume{GUID}
bool QueryJournal(const std::wstring& volumeDevice, uint64_t& outJournalId, uint64_t& outNextUsn);

// Read USN records in [startUsn, endUsn) and collect 64-bit file reference numbers (FRN).
// Returns false if USN is not supported or journal id mismatch.
bool ReadChangedFileIds(const std::wstring& volumeDevice,
                        uint64_t expectedJournalId,
                        uint64_t startUsn,
                        uint64_t endUsn,
                        std::vector<uint64_t>& outFileIds);

// Given a snapshot volume device (for example \\?\GLOBALROOT\Device\HarddiskVolumeShadowCopyN),
// open files by id and collect their physical extents (LCN runs) in byte offsets on the volume.
// Sparse runs (LCN = -1) are ignored.
// Files that cannot be opened (deleted, locked) are silently skipped; their count is
// returned in outSkipped so the caller can log it.  Returns false only on hard failures
// (volume handle, aggregate limit breach).
bool CollectFileExtentsOnSnapshot(const std::wstring& snapshotVolumeDevice,
                                  uint32_t bytesPerCluster,
                                  const std::vector<uint64_t>& fileIds,
                                  std::vector<std::pair<uint64_t, uint64_t>>& outExtents,
                                  uint64_t& outSkipped);

} // namespace NtfsUsn

