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
    (void)args;
    std::cout << "License activated.\n"
              << "  Plan: Community (community)\n"
              << "  Machine ID: (n/a)\n"
              << "  Max repo bytes: unlimited\n"
              << "  Features: remote=yes bare_metal=yes delta=yes encryption=yes\n"
              << "  Note: open-source / community build; no license portal.\n";
    return 0;
  } catch (const std::exception& ex) {
    Log::Error("license-activate", ex.what());
    std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}

int cmd_license_refresh(const Args& args) {
  try {
    (void)args;
    std::cout << "License refreshed.\n"
              << "  Plan: Community (community)\n"
              << "  Note: open-source / community build; no license portal.\n";
    return 0;
  } catch (const std::exception& ex) {
    Log::Error("license-refresh", ex.what());
    std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}

int cmd_license_status(const Args& args) {
  try {
    (void)args;
    std::cout << "License status\n"
              << "  Activated: yes\n"
              << "  Plan: Community (community)\n"
              << "  Server: (none - open source / no portal)\n"
              << "  Machine ID: (n/a)\n"
              << "  Max repo bytes: unlimited\n"
              << "  Features: remote=yes bare_metal=yes delta=yes encryption=yes\n";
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
