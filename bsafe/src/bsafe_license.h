#pragma once
#include "args.h"
#include "bsafe_common.h"

#include <cstdint>
#include <string>

namespace License {

struct Policy {
  bool activated = false;
  std::string licenseKey;
  std::string serverUrl;
  std::string machineId;
  std::string planId = "free_home";
  std::string planName = "Free Home";
  uint64_t maxRepoBytes = 250ull * 1024ull * 1024ull * 1024ull;
  bool canRemoteCommand = false;
  bool canBareMetal = false;
  bool canDelta = false;
  bool canEncryption = false;
  uint64_t tokenExpiryEpoch = 0;
  std::string tokenExpiryUtc;
  uint64_t nextCheckAtEpoch = 0;   // From licensing site nextCheckAt (activate/refresh JSON).
  uint32_t checkIntervalHours = 0; // From licensing site check_interval_hours / checkIntervalHours.
  // Real license expiry (e.g. trial deadline). Independent from tokenExpiry,
  // which is the short-lived JWT lifetime. Empty/0 means license has no
  // expiry (perpetual/subscription with active billing).
  uint64_t licenseExpiryEpoch = 0;
  std::string licenseExpiryUtc;
};

bool ReadCachedPolicy(const fs::path& repoRoot, Policy& out, bool allowExpired = false);
bool ActivateAndCache(const fs::path& repoRoot, const std::string& serverUrl,
                      const std::string& licenseKey, const std::string& machineId,
                      const std::string& machineName, bool skipCertVerify,
                      std::string& errorOut, Policy* outPolicy = nullptr);
bool RefreshAndCache(const fs::path& repoRoot, const std::string& serverUrlOverride,
                     bool skipCertVerify, std::string& errorOut, Policy* outPolicy = nullptr,
                     bool* outServerSaidExpired = nullptr);
// True when the licensing server's nextCheckAt (registry) or JWT lead time says refresh.
bool IsRefreshDue(const fs::path& repoRoot);
std::string FormatEpochUtc(uint64_t epoch);
bool ClearCachedPolicy(std::string& errorOut);
bool EnforceCommandPolicy(const Args& args, std::string& errorOut, Policy* outPolicy = nullptr);

} // namespace License
