// Copyright (C) BSAFE Software
//
// Reads the LiveGuard store the same way bsafe_service writes it, so the
// Explorer context menu can list restore points without an IPC round trip.
// Enumeration only: the actual restore is performed by bsafe_liveguard.exe,
// which is the process the service trusts for liveguard_* verbs.

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace bsafe::shell {

struct LiveGuardVersion {
  // Restore points are ADS only (:BSAFE.LiveGuard[.N]).
  std::wstring kind;
  int index = 0;
  std::uint64_t bytes = 0;
  // When this copy's content was saved, from meta.json. Not the stream's own
  // timestamp: NTFS keeps times per file, so every stream reports the live
  // file's write time. 0 when the service has not recorded one.
  std::uint64_t mtime_ft = 0;
};

// Canonical form used for the store path hash (matches the service).
std::wstring NormalizeLivePath(std::wstring path);

// Newest first, capped at max_items. Empty when LiveGuard has nothing for the path.
std::vector<LiveGuardVersion> ListLiveGuardVersions(const std::wstring& live_path, size_t max_items);

// "Today 07:20:14 (12 KB)" style label for a menu entry. Seconds are shown
// because saves are often less than a minute apart.
std::wstring DescribeVersion(const LiveGuardVersion& v);

}  // namespace bsafe::shell
