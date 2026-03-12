#pragma once

#include "args.h"

#include <cstdint>
#include <string>
#include <vector>

namespace Preflight {

enum class CoexistMode {
  Strict,
  Warn,
  Force,
};

CoexistMode ParseCoexistMode(const std::string& s);
const char* CoexistModeName(CoexistMode m);

struct Report {
  bool safeForBackup = true;        // best-effort determination (may be false in WARN/FORCE modes too)
  std::string risk = "LOW";         // LOW | MED | HIGH

  // High-signal flags
  bool snapshotBootDetected = false;      // system appears to be running from a snapshot/overlay device
  bool redirectorFiltersPresent = false;  // known minifilter redirectors are loaded
  bool targetVolumeRedirected = false;    // target volume resolves to a snapshot/overlay device

  // Context (best-effort, may be empty)
  std::wstring systemDrive;         // e.g. "C:"
  std::wstring systemDevicePath;    // e.g. "\Device\HarddiskVolume3" or "\Device\STC_SnapShot_..."
  std::wstring targetVolume;        // e.g. "C:"
  std::wstring targetDevicePath;    // QueryDosDevice result for target volume

  // Detected roles (best-effort)
  bool adDetected = false;
  bool sqlDetected = false;
  std::wstring ntdsDatabasePath;    // from registry if available
  std::wstring ntdsLogsPath;        // from registry if available
  bool ntdsPathRedirected = false;  // any NTDS path resolved into snapshot/overlay

  // Enumerations
  std::vector<std::wstring> loadedMinifilters;
  std::vector<std::string> vssProviders;  // provider names (deep mode only)

  // Findings for display
  std::vector<std::string> warnings;
  std::vector<std::string> fatals;
};

// Quick checks for production backup start. Avoids VSS metadata gathering.
Report RunQuick(const Args& args, const std::wstring& volumeRootOrLabel, bool isDisk, uint32_t diskIndex);

// Deep checks for diagnostics (may call VSS provider enumeration).
Report RunDeep(const Args& args, const std::wstring& volumeRootOrLabel, bool isDisk, uint32_t diskIndex);

// Enforce STRICT/WARN/FORCE behavior. STRICT throws on unsafe conditions.
void EnforceOrThrow(const Report& r, CoexistMode mode);

// Emit machine output keys (only if enabled).
void EmitMachineKeys(const Report& r, bool telemetryOutput);

} // namespace Preflight

