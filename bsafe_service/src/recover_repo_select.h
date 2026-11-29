// Copyright (C) BSAFE Software
//
// Select agent repos/snapshots that cover a mapped live file path for
// Flashback self-service list (see SHELL_SELF_SERVICE_RECOVER_PLAN.md).

#pragma once

#include "recover_path_map.h"

#include <cstdint>
#include <string>
#include <vector>

namespace bsafe::service {

struct RecoverSnapshotRow {
  std::wstring repo;
  std::string manifest;  // .bsm basename
  std::string ts;
  std::string machine;
  std::string volume;
  std::uint64_t size = 0;
};

struct RecoverListSnapshotCandidate {
  std::string manifest;
  std::string ts;
  std::string machine;
  std::string volume;
  std::uint64_t size = 0;
};

// Pure helpers (unit-tested without bsafe_core).

std::wstring NtfsParentDir(const std::wstring& ntfs_path);
std::wstring NtfsLeafName(const std::wstring& ntfs_path);

// Manifest volume field is typically "C:" (drive). Also accept GUID-ish strings.
bool ManifestVolumeMatches(const std::string& manifest_volume,
                           const std::wstring& drive_letter,
                           const std::wstring& volume_guid_path);

// Parse ENTRY lines from BsafeCore::ListSnapshots / list --telemetry.
// ENTRY\tfilename\tts\tmachine\tvolume\tmode\tfs\tsize\tstored
std::vector<RecoverListSnapshotCandidate> ParseListSnapshotsEntries(const std::string& list_output);

// DIR\tname\tpath\ttype\tsize\tmtime — type 0 = file, 1 = dir.
bool BrowseListContainsLeaf(const std::string& browse_output, const std::wstring& leaf_name);

// Newest-first by ts then manifest name; apply scan/return caps.
void SortSnapshotsNewestFirst(std::vector<RecoverListSnapshotCandidate>& rows);

constexpr size_t kSelfServiceMaxVolumeScan = 100;
constexpr size_t kSelfServiceMaxReturn = 50;

// Enumerate destinations + optional extra repos, list snapshots matching volume,
// and keep those whose browse parent listing contains the leaf. Caps applied.
// When backup_busy is true, returns empty with error_code error.repo.busy.
struct RecoverSelfListResult {
  bool ok = false;
  std::string error_code;
  std::string message;
  std::vector<RecoverSnapshotRow> rows;
};

RecoverSelfListResult ListSelfServiceFileSnapshots(
    const RecoverMappedPath& mapped,
    const std::vector<std::wstring>& extra_repos,
    bool backup_busy);

}  // namespace bsafe::service
