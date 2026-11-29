// Copyright (C) BSAFE Software

#include "liveguard_policy.h"

#include "registry_settings.h"

#include <sstream>

namespace bsafe::service {

namespace {

constexpr wchar_t kConfigPath[] = L"SOFTWARE\\bsafe\\Config";
constexpr wchar_t kLiveGuardInstallPath[] = L"SOFTWARE\\bsafe\\LiveGuard";

bool LiveGuardIsInstalled() {
  // MSI writes Installed=1 (REG_DWORD) while LiveGuard UI package is present.
  const int v = registry::GetDword(HKEY_LOCAL_MACHINE, kLiveGuardInstallPath, L"Installed", 0);
  if (v != 0) return true;
  return registry::ParseBool(
      registry::GetString(HKEY_LOCAL_MACHINE, kLiveGuardInstallPath, L"Installed", "0"), false);
}

std::vector<std::wstring> SplitRoots(const std::string& utf8) {
  std::vector<std::wstring> out;
  std::string cur;
  auto flush = [&]() {
    while (!cur.empty() && (cur.front() == ' ' || cur.front() == '\t')) cur.erase(cur.begin());
    while (!cur.empty() && (cur.back() == ' ' || cur.back() == '\t')) cur.pop_back();
    if (cur.empty()) return;
    int n = MultiByteToWideChar(CP_UTF8, 0, cur.data(), (int)cur.size(), nullptr, 0);
    if (n <= 0) return;
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, cur.data(), (int)cur.size(), &w[0], n);
    out.push_back(std::move(w));
    cur.clear();
  };
  for (char c : utf8) {
    if (c == ';' || c == '|') flush();
    else cur.push_back(c);
  }
  flush();
  return out;
}

}  // namespace

LiveGuardPolicy LoadLiveGuardPolicy() {
  LiveGuardPolicy p;
  const bool force_off = registry::ParseBool(
      registry::GetString(HKEY_LOCAL_MACHINE, kConfigPath, L"LiveGuardForceOff", "0"), false);
  if (force_off) {
    p.enabled = false;
  } else {
    // LiveGuard MSI ownership: enabling follows LiveGuard install marker OR an
    // explicit Config flag (lab/dev). Uninstall removes Installed unless the
    // operator set LiveGuardEnabled=1.
    const bool explicit_on = registry::ParseBool(
        registry::GetString(HKEY_LOCAL_MACHINE, kConfigPath, L"LiveGuardEnabled", "0"), false);
    p.enabled = LiveGuardIsInstalled() || explicit_on;
  }
  p.ads_enabled = registry::ParseBool(
      registry::GetString(HKEY_LOCAL_MACHINE, kConfigPath, L"LiveGuardAdsEnabled", "1"), true);
  p.ads_keep_default = registry::GetIntFromString(HKEY_LOCAL_MACHINE, kConfigPath,
                                                  L"LiveGuardAdsKeep", p.ads_keep_default);
  p.max_versions = registry::GetIntFromString(HKEY_LOCAL_MACHINE, kConfigPath,
                                              L"LiveGuardMaxVersions", p.max_versions);
  p.interval_sec = registry::GetIntFromString(HKEY_LOCAL_MACHINE, kConfigPath,
                                              L"LiveGuardIntervalSec", p.interval_sec);
  p.close_grace_sec = registry::GetIntFromString(HKEY_LOCAL_MACHINE, kConfigPath,
                                                 L"LiveGuardCloseGraceSec", p.close_grace_sec);
  const int file_mib = registry::GetIntFromString(HKEY_LOCAL_MACHINE, kConfigPath,
                                                  L"LiveGuardMaxFileMiB", 100);
  if (file_mib > 0) p.max_file_bytes = (std::uint64_t)file_mib * 1024ull * 1024ull;
  const int user_mib = registry::GetIntFromString(HKEY_LOCAL_MACHINE, kConfigPath,
                                                  L"LiveGuardMaxBytesPerUserMiB", 1024);
  if (user_mib > 0) p.max_bytes_per_user = (std::uint64_t)user_mib * 1024ull * 1024ull;
  p.roots = SplitRoots(
      registry::GetString(HKEY_LOCAL_MACHINE, kConfigPath, L"LiveGuardRoots", ""));
  if (p.max_versions < 1) p.max_versions = 1;
  if (p.max_versions > 32) p.max_versions = 32;
  if (p.ads_keep_default < 0) p.ads_keep_default = 0;
  if (p.ads_keep_default > 5) p.ads_keep_default = 5;
  if (p.interval_sec < 0) p.interval_sec = 0;
  if (p.close_grace_sec < 0) p.close_grace_sec = 0;
  return p;
}

}  // namespace bsafe::service
