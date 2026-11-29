#pragma once
#include "bsafe_common.h"
#include <string>
#include <vector>

// Different Hardware Restore (DHR): inject boot-critical storage drivers into an
// offline restored Windows volume so it can boot on hardware different from the
// original machine.  Uses DISM (available in WinPE and full Windows) to add
// driver INFs to the offline volume's driver store and registry.

// Audit W11.3 / 3.1 P0: explicit tri-state outcome. The original code used
// `bool ok` and set it to `true` even when zero drivers were injected, which
// callers and operators read as "restore is bootable". On dissimilar hardware
// that almost always BSODs with INACCESSIBLE_BOOT_DEVICE on first boot. The
// status field forces every caller to deal with the "no drivers landed" case
// instead of relying on a comment that says "not a failure" while the disk on
// the target machine is, in fact, unbootable.
enum class DhrStatus {
  Ok,                    // at least one driver INF was added to the offline image
  NoDriversInjected,     // mount/find/dism ran but DISM added zero INFs
  PreflightFailed,       // could not even attempt injection (mount failure, etc.)
};

struct DhrResult {
  DhrStatus status = DhrStatus::PreflightFailed;
  // Legacy boolean: true iff status == Ok. Kept for source compatibility with
  // the W5.2 caller hardening; new code should branch on `status` directly.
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
