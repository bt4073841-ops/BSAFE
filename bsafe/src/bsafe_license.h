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
  uint64_t nextCheckAtEpoch = 0;  // Server-driven: when to check again; 0 = use tokenExpiryEpoch - 12h
};

bool ReadCachedPolicy(const fs::path& repoRoot, Policy& out, bool allowExpired = false);
bool ActivateAndCache(const fs::path& repoRoot, const std::string& serverUrl,
                      const std::string& licenseKey, const std::string& machineId,
                      const std::string& machineName, bool skipCertVerify,
                      std::string& errorOut, Policy* outPolicy = nullptr);
bool RefreshAndCache(const fs::path& repoRoot, const std::string& serverUrlOverride,
                     bool skipCertVerify, std::string& errorOut, Policy* outPolicy = nullptr);
bool ClearCachedPolicy(std::string& errorOut);
bool EnforceCommandPolicy(const Args& args, std::string& errorOut, Policy* outPolicy = nullptr);

} // namespace License
