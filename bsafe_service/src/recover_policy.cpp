// Copyright (C) BSAFE Software

#include "recover_policy.h"

#include "registry_settings.h"

namespace bsafe::service {

namespace {

constexpr wchar_t kConfigPath[] = L"SOFTWARE\\bsafe\\Config";
constexpr wchar_t kFlashbackPath[] = L"SOFTWARE\\bsafe\\Flashback";

bool FlashbackIsInstalled() {
  // MSI writes Installed=1 (REG_DWORD) while Flashback is present.
  const int v = registry::GetDword(HKEY_LOCAL_MACHINE, kFlashbackPath, L"Installed", 0);
  if (v == 1) return true;
  // Be tolerant of REG_SZ "1" if an older WIP wrote it that way.
  return registry::ParseBool(
      registry::GetString(HKEY_LOCAL_MACHINE, kFlashbackPath, L"Installed", "0"), false);
}

}  // namespace

SelfServiceRecoverPolicy LoadSelfServiceRecoverPolicy() {
  SelfServiceRecoverPolicy p;
  // Force-off wins (operator kill switch).
  if (registry::ParseBool(
          registry::GetString(HKEY_LOCAL_MACHINE, kConfigPath, L"SelfServiceRecoverForceOff", "0"),
          false)) {
    p.enabled = false;
  } else {
    // Flashback MSI ownership: enabling follows Flashback install marker OR an
    // explicit Config flag (lab/dev). Uninstall of Flashback removes Installed
    // and turns this off unless the operator set SelfServiceRecoverEnabled=1.
    const bool explicit_on = registry::ParseBool(
        registry::GetString(HKEY_LOCAL_MACHINE, kConfigPath, L"SelfServiceRecoverEnabled", "0"),
        false);
    p.enabled = FlashbackIsInstalled() || explicit_on;
  }
  p.max_jobs = registry::GetIntFromString(HKEY_LOCAL_MACHINE, kConfigPath,
                                          L"SelfServiceRecoverMaxJobs", p.max_jobs);
  p.max_jobs_per_user = registry::GetIntFromString(
      HKEY_LOCAL_MACHINE, kConfigPath, L"SelfServiceRecoverMaxJobsPerUser", p.max_jobs_per_user);
  const int folder_mib = registry::GetIntFromString(
      HKEY_LOCAL_MACHINE, kConfigPath, L"SelfServiceRecoverMaxFolderMiB", 512);
  if (folder_mib > 0) {
    p.max_folder_bytes = static_cast<std::uint64_t>(folder_mib) * 1024ull * 1024ull;
  }
  p.require_interactive = registry::ParseBool(
      registry::GetString(HKEY_LOCAL_MACHINE, kConfigPath, L"SelfServiceRecoverRequireInteractive",
                          "1"),
      true);
  if (p.max_jobs < 1) p.max_jobs = 1;
  if (p.max_jobs_per_user < 1) p.max_jobs_per_user = 1;
  if (p.max_jobs_per_user > p.max_jobs) p.max_jobs_per_user = p.max_jobs;
  return p;
}

}  // namespace bsafe::service
