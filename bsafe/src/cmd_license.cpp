#include "cmd_license.h"
#include "bsafe_common.h"
#include "bsafe_crypto.h"
#include "bsafe_license.h"
#include "bsafe_log.h"

#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>

static void warn_if_tls_verify_disabled(const char* component, bool disabled) {
  if (!disabled) return;
  Log::Warn(component, "TLS certificate verification disabled via --dont-verify-cert (dev/test only).");
  std::cerr << "WARNING: TLS certificate verification is disabled (--dont-verify-cert). Dev/test only.\n";
}

int cmd_license_activate(const Args& args) {
  try {
    fs::path repoRoot(args.repo);
    if (args.licenseServerUrl.empty()) throw std::runtime_error("--license-server is required");
    if (args.licenseKey.empty()) throw std::runtime_error("--license-key is required");
    warn_if_tls_verify_disabled("license-activate", args.dontVerifyCert);

    std::string machineName = narrow(get_machine_name());
    std::string machineId = args.licenseMachineId.empty() ? machineName : args.licenseMachineId;

    License::Policy p;
    std::string err;
    if (!License::ActivateAndCache(repoRoot, args.licenseServerUrl, args.licenseKey, machineId, machineName,
                                   args.dontVerifyCert, err, &p)) {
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
    warn_if_tls_verify_disabled("license-refresh", args.dontVerifyCert);
    License::Policy p;
    std::string err;
    if (!License::RefreshAndCache(repoRoot, args.licenseServerUrl, args.dontVerifyCert, err, &p)) {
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
    if (!License::ReadCachedPolicy(repoRoot, p)) {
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

int cmd_license_load_emergency(const Args& args) {
  try {
    if (args.repo.empty()) throw std::runtime_error("--repo is required.");
    fs::path repoRoot(args.repo);
    std::string err;
    if (!License::LoadEmergencyTokenAndCache(repoRoot, args.emergencyTokenSource, err)) {
      throw std::runtime_error(err);
    }
    std::cout << "Emergency token loaded into license cache (for PE or planned offline backup use).\n";
    return 0;
  } catch (const std::exception& ex) {
    Log::Error("license-load-emergency", ex.what());
    std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}
