#pragma once
#include "args.h"
#include "bsafe_common.h"

#include <cstdint>
#include <string>

namespace License {

struct Policy {
  bool activated = true;
  std::string licenseKey;
  std::string serverUrl;
  std::string machineId;
  // Open-source / community: no portal. All features unlocked, no size cap.
  std::string planId = "community";
  std::string planName = "Community";
  uint64_t maxRepoBytes = 0;
  bool canRemoteCommand = true;
  bool canBareMetal = true;
  bool canDelta = true;
  bool canEncryption = true;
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
