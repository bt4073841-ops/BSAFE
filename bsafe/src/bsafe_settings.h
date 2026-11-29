#pragma once

#include "bsafe_common.h"

#include <string>
#include <vector>

// Registry root: HKLM\SOFTWARE\bsafe (requires admin to create/write)
// Subkeys: Config (values)

namespace Settings {

// Global application config (stored under BSAFE\Config)
struct Config {
  std::wstring defaultRepo;
  uint32_t defaultChunkKiB = 4096;
  uint32_t defaultPackMiB = 2048;
  uint32_t keepDays = 90;
  bool keepLatest = true;
  int logLevel = 1;           // 0=Debug, 1=Info, 2=Warn, 3=Error
  size_t logRotationMB = 10;
  size_t logBackupCount = 5;
};

// --- Config
bool LoadConfig(Config& out);

// --- Credentials (Windows Credential Manager; no secrets in registry)
// targetName: normalized path used as key, e.g. "\\\\server\\share" for UNC
bool StoreCredentials(const std::wstring& targetName, const std::wstring& user, const std::wstring& password);
bool GetCredentials(const std::wstring& targetName, std::wstring& outUser, std::wstring& outPassword);
bool DeleteCredentials(const std::wstring& targetName);

// Remove all BSAFE credentials from Credential Manager and registry fallback (for uninstall).
void DeleteAllBsafeCredentials();

// --- Registry path (for installers or diagnostics)
std::wstring GetRegistryRoot();

} // namespace Settings
