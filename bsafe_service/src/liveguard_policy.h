// Copyright (C) BSAFE Software
//
// LiveGuard policy (see docs/developer/LIVEGUARD_PLAN.md). Default disabled.

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace bsafe::service {

struct LiveGuardPolicy {
  bool enabled = false;
  // When true (and per-file ads_keep != -1), write previous capture(s) into
  // NTFS named streams `:BSAFE.LiveGuard` / `:BSAFE.LiveGuard.N`.
  bool ads_enabled = true;
  // Default count of ADS previous copies when per-file ads_keep is 0 (1–5).
  int ads_keep_default = 1;
  int max_versions = 3;
  std::uint64_t max_file_bytes = 100ull * 1024ull * 1024ull;
  std::uint64_t max_bytes_per_user = 1024ull * 1024ull * 1024ull;
  // Unused. Capture stores every disk write up to ads_keep; kept so older
  // registry values and meta.json still load.
  int interval_sec = 0;
  int close_grace_sec = 30;
  // Absolute roots for optional auto-watch (; -separated in registry).
  std::vector<std::wstring> roots;
  // Override store root (tests). Empty = %ProgramData%\BSAFE\LiveGuard
  std::wstring store_root_override;
};

LiveGuardPolicy LoadLiveGuardPolicy();

}  // namespace bsafe::service
