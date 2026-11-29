// Copyright (C) BSAFE Software
//
// Maps a live filesystem path to volume identity + in-snapshot NTFS path
// (drive letter stripped). Plan/repo selection is Phase 2.

#pragma once

#include <string>

namespace bsafe::service {

struct RecoverMappedPath {
  bool ok = false;
  std::string error_code;
  std::string message;
  // Canonical live path (same rules as RecoverAuthz).
  std::wstring canonical_live;
  // Volume mount point (e.g. C:\).
  std::wstring volume_root;
  // \\?\Volume{GUID}\ when available.
  std::wstring volume_guid_path;
  // In-volume NTFS path with leading backslash, e.g. \Users\alice\f.txt
  std::wstring ntfs_path;
  // Drive letter uppercased without colon, or empty for GUID-only mounts.
  std::wstring drive_letter;
};

// Resolves live_path to volume + NTFS relative path. Rejects UNC (v1).
RecoverMappedPath MapLivePathToSnapshotAddress(const std::wstring& live_path);

}  // namespace bsafe::service
