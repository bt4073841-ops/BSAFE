#include "cmd_license.h"
#include "bsafe_common.h"
#include "bsafe_crypto.h"
#include "bsafe_license.h"
#include "bsafe_log.h"

#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>

// Resolve --dont-verify-cert across builds. Release builds (no
// BSAFE_DEV_TLS_BYPASS) ignore the flag and always verify TLS; only dev/CI
// builds compiled with -DBSAFE_DEV_TLS_BYPASS may actually disable
// verification, and they print a loud per-call warning. This means a
// production binary cannot be tricked into accepting a bogus licensing
// server cert by passing the flag, even via an admin script or installer.
static bool resolve_skip_cert_verify(const char* component, bool requested) {
#ifdef BSAFE_DEV_TLS_BYPASS
  if (requested) {
    Log::Warn(component, "TLS certificate verification disabled via --dont-verify-cert (dev/test build only).");
    std::cerr << "WARNING: TLS certificate verification is disabled (--dont-verify-cert). Dev/test build only.\n";
    return true;
  }
  return false;
#else
  if (requested) {
    Log::Warn(component, "--dont-verify-cert ignored: this build enforces TLS verification.");
    std::cerr << "[security] --dont-verify-cert ignored: this build enforces TLS verification (rebuild with -DBSAFE_DEV_TLS_BYPASS for lab use).\n";
  }
  (void) component;
  return false;
#endif
}

int cmd_license_activate(const Args& args) {
  try {
    fs::path repoRoot(args.repo);
    if (args.licenseServerUrl.empty()) throw std::runtime_error("--license-server is required");
    if (args.licenseKey.empty()) throw std::runtime_error("--license-key is required");
    const bool skipVerify = resolve_skip_cert_verify("license-activate", args.dontVerifyCert);

    std::string machineName = narrow(get_machine_name());
    if (machineName.empty()) machineName = "unknown-machine";
    std::string machineId = args.licenseMachineId.empty() ? get_stable_machine_id() : args.licenseMachineId;
    if (machineId.empty()) machineId = machineName;

    License::Policy p;
    std::string err;
    if (!License::ActivateAndCache(repoRoot, args.licenseServerUrl, args.licenseKey, machineId, machineName,
                                   skipVerify, err, &p)) {
      throw std::runtime_error(err);
    }

    std::cout << "License activated.\n"
              << "  Plan: " << p.planName << " (" << p.planId << ")\n"
              << "  Machine ID: " << p.machineId << "\n"
              << "  Max repo bytes: " << p.maxRepoBytes << "\n"
              << "  Features: remote=" << (p.canRemoteCommand ? "yes" : "no")
              << " bare_metal=" << (p.canBareMetal ? "yes" : "no")
              << " delta=" << (p.canDelta ? "yes" : "no")
              << " encryption=" << (p.canEncryption ? "yes" : "no") << "\n";
    return 0;
  } catch (const std::exception& ex) {
    Log::Error("license-activate", ex.what());
    std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}

int cmd_license_refresh(const Args& args) {
  try {
    fs::path repoRoot(args.repo);
    const bool skipVerify = resolve_skip_cert_verify("license-refresh", args.dontVerifyCert);
    License::Policy p;
    std::string err;
    if (!License::RefreshAndCache(repoRoot, args.licenseServerUrl, skipVerify, err, &p)) {
      throw std::runtime_error(err);
    }
    std::cout << "License refreshed.\n"
              << "  Plan: " << p.planName << " (" << p.planId << ")\n"
              << "  Token expiry: " << p.tokenExpiryUtc << "\n";
    return 0;
  } catch (const std::exception& ex) {
    Log::Error("license-refresh", ex.what());
    std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}

int cmd_license_status(const Args& args) {
  try {
    fs::path repoRoot(args.repo);
    License::Policy p;
    if (!License::ReadCachedPolicy(repoRoot, p) && !License::ReadCachedPolicy(repoRoot, p, true)) {
      std::cout << "No activated machine license cache found. Using default Free Home policy.\n";
      p = License::Policy{};
    }
    std::cout << "License status\n"
              << "  Activated: " << (p.activated ? "yes" : "no") << "\n"
              << "  Plan: " << p.planName << " (" << p.planId << ")\n"
              << "  Server: " << p.serverUrl << "\n"
              << "  Machine ID: " << p.machineId << "\n"
              << "  Max repo bytes: " << p.maxRepoBytes << "\n"
              << "  Features: remote=" << (p.canRemoteCommand ? "yes" : "no")
              << " bare_metal=" << (p.canBareMetal ? "yes" : "no")
              << " delta=" << (p.canDelta ? "yes" : "no")
              << " encryption=" << (p.canEncryption ? "yes" : "no") << "\n";
    if (!p.tokenExpiryUtc.empty()) std::cout << "  Token expiry: " << p.tokenExpiryUtc << "\n";
    if (p.checkIntervalHours > 0)
      std::cout << "  Check interval (hours, from server): " << p.checkIntervalHours << "\n";
    if (p.nextCheckAtEpoch > 0)
      std::cout << "  Next check: " << License::FormatEpochUtc(p.nextCheckAtEpoch) << "\n";
    return 0;
  } catch (const std::exception& ex) {
    Log::Error("license-status", ex.what());
    std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}

int cmd_license_clear_cache(const Args&) {
  try {
    std::string err;
    if (!License::ClearCachedPolicy(err)) throw std::runtime_error(err);
    std::cout << "Machine license cache cleared from registry.\n";
    return 0;
  } catch (const std::exception& ex) {
    Log::Error("license-clear-cache", ex.what());
    std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}
