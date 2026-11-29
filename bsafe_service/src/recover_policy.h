// Copyright (C) BSAFE Software
//
// HKLM policy for Explorer self-service recover (see
// docs/developer/SHELL_SELF_SERVICE_RECOVER_PLAN.md). Default is disabled.

#pragma once

#include <cstdint>

namespace bsafe::service {

struct SelfServiceRecoverPolicy {
  // Master switch. Default false until GA.
  bool enabled = false;
  // Global concurrent extract / browse jobs.
  int max_jobs = 4;
  // Per-user SID concurrent jobs.
  int max_jobs_per_user = 2;
  // Folder recover byte budget (0 = use product default in queue).
  std::uint64_t max_folder_bytes = 512ull * 1024ull * 1024ull;
  // Reject non-interactive tokens when true.
  bool require_interactive = true;
};

// Reads SOFTWARE\bsafe\Config\SelfServiceRecover* (REG_SZ / int-from-string).
// Missing values use the defaults above. Safe to call from any thread.
SelfServiceRecoverPolicy LoadSelfServiceRecoverPolicy();

}  // namespace bsafe::service
