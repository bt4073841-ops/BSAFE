#pragma once
#include "bsafe_common.h"
#include <string>
#include <vector>

// Different Hardware Restore (DHR): inject boot-critical storage drivers into an
// offline restored Windows volume so it can boot on hardware different from the
// original machine.  Uses DISM (available in WinPE and full Windows) to add
// driver INFs to the offline volume's driver store and registry.

struct DhrResult {
  bool ok = false;
  std::string message;
  int driversInjected = 0;
};

// Top-level orchestrator: mount the restored image, detect target storage
// hardware, find matching drivers, inject them with DISM, and unmount.
// Non-fatal errors produce warnings; the restore itself is never rolled back.
DhrResult PerformDhr(const std::wstring& outPath,
                     const std::string& format,
                     const std::vector<std::wstring>& driverPaths,
                     bool forceUnsigned);
