#include "bsafe_preflight.h"

#include "bsafe_common.h"
#include "bsafe_log.h"
#include "bsafe_machine_output.h"

#include <algorithm>
#include <set>
#include <sstream>
#include <cwctype>

#include <windows.h>
#include <winsvc.h>

// Minifilter enumeration (optional, best-effort)
#if __has_include(<fltuser.h>)
  #include <fltuser.h>
  #pragma comment(lib, "FltLib.lib")
  #define BSAFE_HAVE_FLTUSER 1
#else
  #define BSAFE_HAVE_FLTUSER 0
#endif

// VSS provider enumeration (deep mode only)
#include <vss.h>
#include <vswriter.h>
#include <vsbackup.h>
#include <objbase.h>

namespace Preflight {

static std::string lower_ascii(std::string s) {
  for (char& c : s) {
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
  }
  return s;
}

static std::wstring to_lower_w(std::wstring s) {
  for (auto& c : s) c = (wchar_t)towlower(c);
  return s;
}

static bool icontains_w(const std::wstring& hay, const std::wstring& needle) {
  if (needle.empty()) return true;
  std::wstring h = to_lower_w(hay);
  std::wstring n = to_lower_w(needle);
  return h.find(n) != std::wstring::npos;
}

static bool icontains_w_any(const std::wstring& s, const std::vector<std::wstring>& needles) {
  for (const auto& n : needles) if (icontains_w(s, n)) return true;
  return false;
}

static std::wstring query_dos_device_best_effort(const std::wstring& dosName) {
  // dosName: "C:" or "D:" (no trailing slash)
  wchar_t buf[4096] = {};
  DWORD n = QueryDosDeviceW(dosName.c_str(), buf, (DWORD)std::size(buf));
  if (n == 0) return L"";
  // Multi-string; first entry is enough for our purpose.
  return std::wstring(buf);
}

static std::wstring get_system_drive_best_effort() {
  wchar_t winDir[MAX_PATH] = {};
  UINT n = GetWindowsDirectoryW(winDir, (UINT)std::size(winDir));
  if (n == 0) return L"";
  if (wcslen(winDir) >= 2 && winDir[1] == L':') {
    return std::wstring(winDir, winDir + 2);
  }
  return L"";
}

static std::wstring get_exe_path_best_effort() {
  wchar_t buf[MAX_PATH] = {};
  DWORD n = GetModuleFileNameW(nullptr, buf, (DWORD)std::size(buf));
  if (n == 0 || n >= std::size(buf)) return L"";
  return std::wstring(buf, buf + n);
}

static std::vector<std::wstring> enum_minifilters_best_effort() {
  std::vector<std::wstring> out;

#if !BSAFE_HAVE_FLTUSER
  return out;
#else
  HANDLE hFind = INVALID_HANDLE_VALUE;
  DWORD bytesReturned = 0;
  std::vector<uint8_t> buf(64 * 1024);

  HRESULT hr = FilterFindFirst(FilterFullInformation, buf.data(), (DWORD)buf.size(), &bytesReturned, &hFind);
  if (hr == HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER) && bytesReturned > buf.size()) {
    buf.resize(bytesReturned);
    hr = FilterFindFirst(FilterFullInformation, buf.data(), (DWORD)buf.size(), &bytesReturned, &hFind);
  }

  if (FAILED(hr) || hFind == INVALID_HANDLE_VALUE) {
    return out;
  }

  for (;;) {
    auto* info = reinterpret_cast<FILTER_FULL_INFORMATION*>(buf.data());
    if (info->FilterNameLength > 0) {
      // FILTER_FULL_INFORMATION stores the name inline as FilterNameBuffer.
      const wchar_t* name = info->FilterNameBuffer;
      size_t cch = info->FilterNameLength / sizeof(wchar_t);
      if (cch > 0) out.emplace_back(name, name + cch);
    }

    bytesReturned = 0;
    hr = FilterFindNext(hFind, FilterFullInformation, buf.data(), (DWORD)buf.size(), &bytesReturned);
    if (hr == HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER) && bytesReturned > buf.size()) {
      buf.resize(bytesReturned);
      hr = FilterFindNext(hFind, FilterFullInformation, buf.data(), (DWORD)buf.size(), &bytesReturned);
    }

    if (hr == HRESULT_FROM_WIN32(ERROR_NO_MORE_ITEMS)) break;
    if (FAILED(hr)) break;
  }

  if (FAILED(FilterFindClose(hFind))) {
    // Best-effort: do not fail preflight just because close failed.
    Log::Warn("preflight", "FilterFindClose failed");
  }

  // De-dupe and sort for stable output
  std::sort(out.begin(), out.end());
  out.erase(std::unique(out.begin(), out.end()), out.end());
  return out;
#endif
}

static bool service_exists_best_effort(const wchar_t* svcName) {
  SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
  if (!scm) return false;
  SC_HANDLE svc = OpenServiceW(scm, svcName, SERVICE_QUERY_STATUS);
  if (svc) CloseServiceHandle(svc);
  CloseServiceHandle(scm);
  return svc != nullptr;
}

static bool any_sql_service_exists_best_effort() {
  // Best-effort detection: check default instance, then enumerate services for MSSQL$*
  if (service_exists_best_effort(L"MSSQLSERVER")) return true;

  SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ENUMERATE_SERVICE);
  if (!scm) return false;

  DWORD bytesNeeded = 0, count = 0, resume = 0;
  BOOL ok0 = EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL,
                                  nullptr, 0, &bytesNeeded, &count, &resume, nullptr);
  DWORD e0 = ok0 ? ERROR_SUCCESS : GetLastError();
  if (ok0 || e0 != ERROR_MORE_DATA || bytesNeeded == 0) {
    CloseServiceHandle(scm);
    return false;
  }

  std::vector<uint8_t> buf(bytesNeeded);
  if (!EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL,
                             buf.data(), (DWORD)buf.size(), &bytesNeeded, &count, &resume, nullptr)) {
    CloseServiceHandle(scm);
    return false;
  }

  auto* arr = reinterpret_cast<ENUM_SERVICE_STATUS_PROCESSW*>(buf.data());
  bool found = false;
  for (DWORD i = 0; i < count; ++i) {
    const wchar_t* name = arr[i].lpServiceName;
    if (!name) continue;
    if (wcsncmp(name, L"MSSQL$", 6) == 0) { found = true; break; }
  }

  CloseServiceHandle(scm);
  return found;
}

static bool reg_get_string_best_effort(HKEY root, const wchar_t* subkey, const wchar_t* name, std::wstring& out) {
  out.clear();
  wchar_t buf[4096] = {};
  DWORD type = 0;
  DWORD cb = sizeof(buf);
  LONG r = RegGetValueW(root, subkey, name, RRF_RT_REG_SZ, &type, buf, &cb);
  if (r != ERROR_SUCCESS) return false;
  out = buf;
  return true;
}

static bool path_looks_redirected(const std::wstring& pathOrDevice) {
  static const std::vector<std::wstring> kMarkers = {
    L"stc_snapshot",                  // StorageCraft (various)
    L"harddiskvolumeshadowcopy",      // VSS shadow copy device
    L"\\?\\globalroot\\device\\harddiskvolumeshadowcopy",
    L"\\?\\stc_snapshot",
  };
  return icontains_w_any(pathOrDevice, kMarkers);
}

static bool file_final_path_has_marker_best_effort(const std::wstring& filePath) {
  if (filePath.empty()) return false;
  // Open files or directories; we only need a handle to resolve the final path.
  UniqueHandle h(CreateFileW(filePath.c_str(), 0,
    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
    nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
  if (!h) return false;
  wchar_t buf[4096] = {};
  DWORD n = GetFinalPathNameByHandleW(h.get(), buf, (DWORD)std::size(buf), FILE_NAME_NORMALIZED);
  if (n == 0 || n >= std::size(buf)) return false;
  return path_looks_redirected(buf);
}

static void add_warning(Report& r, const std::string& msg) {
  r.warnings.push_back(msg);
}
static void add_fatal(Report& r, const std::string& msg) {
  r.fatals.push_back(msg);
  r.safeForBackup = false;
}

static void compute_risk(Report& r) {
  int score = 0;
  if (r.redirectorFiltersPresent) score += 1;
  if (r.adDetected || r.sqlDetected) score += 1;
  if (r.targetVolumeRedirected || r.ntdsPathRedirected) score += 2;
  if (r.snapshotBootDetected) score += 3;

  if (score >= 3) r.risk = "HIGH";
  else if (score >= 1) r.risk = "MED";
  else r.risk = "LOW";
}

static void run_common_checks(Report& r, const Args& args, const std::wstring& volumeRootOrLabel, bool isDisk, uint32_t diskIndex) {
  (void)diskIndex;

  // Snapshot boot detection: if BSAFE itself is running from an overlay path, do not trust device mappings.
  std::wstring exe = get_exe_path_best_effort();
  if (path_looks_redirected(exe)) {
    r.snapshotBootDetected = true;
    add_fatal(r, "Process is running from a snapshot/overlay path: " + narrow(exe));
  }

  r.systemDrive = get_system_drive_best_effort();
  if (!r.systemDrive.empty()) {
    r.systemDevicePath = query_dos_device_best_effort(r.systemDrive);
    if (path_looks_redirected(r.systemDevicePath)) {
      r.snapshotBootDetected = true;
      add_fatal(r, "System drive resolves to snapshot/overlay device: " + narrow(r.systemDrive) + " -> " + narrow(r.systemDevicePath));
    }
  }

  // Target mapping (only meaningful for volume backups, disk backups are always raw physical reads)
  if (!isDisk) {
    // If the root path itself is in an overlay namespace, refuse.
    if (path_looks_redirected(volumeRootOrLabel)) {
      r.targetVolumeRedirected = true;
      add_fatal(r, "Target path is in a snapshot/overlay namespace: " + narrow(volumeRootOrLabel));
    }

    std::wstring v = volumeRootOrLabel;
    if (v.size() >= 2 && v[1] == L':') r.targetVolume = v.substr(0, 2);
    if (!r.targetVolume.empty()) {
      r.targetDevicePath = query_dos_device_best_effort(r.targetVolume);
      if (path_looks_redirected(r.targetDevicePath)) {
        r.targetVolumeRedirected = true;
        add_fatal(r, "Target volume resolves to snapshot/overlay device: " + narrow(r.targetVolume) + " -> " + narrow(r.targetDevicePath));
      }
    }
  }

  // Minifilter scan (best-effort, no admin required)
  r.loadedMinifilters = enum_minifilters_best_effort();
  if (!r.loadedMinifilters.empty()) {
    static const std::vector<std::wstring> kKnownRedirectors = {
      L"stcvsm", L"storagecraft", L"acronis", L"datto", L"veeam", L"cbfs", L"snap", L"snapshot"
    };
    for (const auto& f : r.loadedMinifilters) {
      if (icontains_w_any(f, kKnownRedirectors)) {
        r.redirectorFiltersPresent = true;
        break;
      }
    }
    if (r.redirectorFiltersPresent) {
      add_warning(r, "Snapshot or redirector minifilters are loaded. Consider running in STRICT mode and refusing snapshot-boot or redirected targets.");
    }
  }

  // AD detection + NTDS path mapping (best-effort)
  r.adDetected = service_exists_best_effort(L"NTDS");
  if (r.adDetected) {
    add_warning(r, "Active Directory role detected (NTDS service present). Enforce correct VSS writer behavior and refuse snapshot-boot or redirected storage.");
    std::wstring db, logs;
    if (reg_get_string_best_effort(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\NTDS\\Parameters", L"DSA Database file", db)) {
      r.ntdsDatabasePath = db;
      if (file_final_path_has_marker_best_effort(db) || path_looks_redirected(db)) r.ntdsPathRedirected = true;
    }
    if (reg_get_string_best_effort(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\NTDS\\Parameters", L"Database log files path", logs)) {
      r.ntdsLogsPath = logs;
      if (file_final_path_has_marker_best_effort(logs) || path_looks_redirected(logs)) r.ntdsPathRedirected = true;
    }
    if (r.ntdsPathRedirected) {
      add_fatal(r, "NTDS database/log path resolves into a snapshot/overlay namespace. Backing up this environment at block level is unsafe.");
    }
  }

  // SQL detection (best-effort)
  r.sqlDetected = any_sql_service_exists_best_effort();
  if (r.sqlDetected) {
    add_warning(r, "SQL Server services detected. Prefer VSS writer coordination and refuse snapshot-boot or redirected targets in STRICT mode.");
  }

  compute_risk(r);

  // Informational warnings for safe mode (no fatals).
  if (r.safeForBackup) {
    if (r.redirectorFiltersPresent) {
      add_warning(r, "Environment has snapshot/redirect layers. Backup may capture a virtualized disk state if the system is in virtual boot or overlay mode.");
    }
  }

  // If not safe, add a clear top-level reason.
  if (!r.safeForBackup && r.risk != "HIGH") r.risk = "HIGH";

  // If user requested rescue or resume, remind that these do not change snapshot safety.
  if ((args.resumeBackup || args.rescueBackup) && (r.snapshotBootDetected || r.targetVolumeRedirected || r.ntdsPathRedirected)) {
    add_warning(r, "Note: --resume/--rescue only affects read behavior. It does not make snapshot/overlay environments safe.");
  }
}

static void add_vss_provider_list_best_effort(Report& r) {
  // Best-effort provider enumeration. This should be used only in diagnostic contexts.
  struct ScopedCom {
    bool ok = false;
    bool uninit = false;
    ScopedCom() {
      HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
      if (hr == S_OK || hr == S_FALSE) { ok = true; uninit = true; }
      else if (hr == RPC_E_CHANGED_MODE) { ok = true; uninit = false; }
    }
    ~ScopedCom() {
      if (uninit) CoUninitialize();
    }
  } com;

  if (!com.ok) return;

  IVssBackupComponents* vss = nullptr;
  HRESULT hr = CreateVssBackupComponents(&vss);
  if (FAILED(hr) || !vss) return;
  hr = vss->InitializeForBackup();
  if (FAILED(hr)) { vss->Release(); return; }

  IVssEnumObject* en = nullptr;
  hr = vss->Query(GUID_NULL, VSS_OBJECT_NONE, VSS_OBJECT_PROVIDER, &en);
  if (FAILED(hr) || !en) { vss->Release(); return; }

  for (;;) {
    ULONG fetched = 0;
    VSS_OBJECT_PROP prop{};
    hr = en->Next(1, &prop, &fetched);
    if (hr != S_OK || fetched == 0) break;
    if (prop.Type == VSS_OBJECT_PROVIDER) {
      const auto& p = prop.Obj.Prov;
      if (p.m_pwszProviderName) r.vssProviders.push_back(narrow(p.m_pwszProviderName));
      if (p.m_pwszProviderName) CoTaskMemFree(p.m_pwszProviderName);
      if (p.m_pwszProviderVersion) CoTaskMemFree(p.m_pwszProviderVersion);
    }
  }

  en->Release();
  vss->Release();

  std::sort(r.vssProviders.begin(), r.vssProviders.end());
  r.vssProviders.erase(std::unique(r.vssProviders.begin(), r.vssProviders.end()), r.vssProviders.end());
}

CoexistMode ParseCoexistMode(const std::string& s) {
  std::string v = lower_ascii(s);
  if (v == "strict") return CoexistMode::Strict;
  if (v == "warn") return CoexistMode::Warn;
  if (v == "force") return CoexistMode::Force;
  throw std::runtime_error("Invalid --coexist value (use strict|warn|force): " + s);
}

const char* CoexistModeName(CoexistMode m) {
  switch (m) {
    case CoexistMode::Strict: return "strict";
    case CoexistMode::Warn: return "warn";
    case CoexistMode::Force: return "force";
    default: return "strict";
  }
}

Report RunQuick(const Args& args, const std::wstring& volumeRootOrLabel, bool isDisk, uint32_t diskIndex) {
  Report r{};
  run_common_checks(r, args, volumeRootOrLabel, isDisk, diskIndex);
  return r;
}

Report RunDeep(const Args& args, const std::wstring& volumeRootOrLabel, bool isDisk, uint32_t diskIndex) {
  Report r{};
  run_common_checks(r, args, volumeRootOrLabel, isDisk, diskIndex);
  add_vss_provider_list_best_effort(r);
  return r;
}

void EnforceOrThrow(const Report& r, CoexistMode mode) {
  if (r.safeForBackup) return;
  if (mode == CoexistMode::Force) return;
  if (mode == CoexistMode::Warn) return;

  // STRICT: refuse.
  std::ostringstream oss;
  oss << "Preflight refused backup (coexist=" << CoexistModeName(mode) << "). Risk=" << r.risk;
  if (!r.fatals.empty()) {
    oss << ". Reasons:\n";
    for (const auto& f : r.fatals) oss << " - " << f << "\n";
  }
  throw std::runtime_error(oss.str());
}

void EmitMachineKeys(const Report& r, bool telemetryOutput) {
  if (!telemetryOutput) return;
  Machine::key(true, "PREFLIGHT_SAFE", r.safeForBackup ? "1" : "0");
  Machine::key(true, "PREFLIGHT_RISK", r.risk);
  Machine::key(true, "PREFLIGHT_SNAPSHOT_BOOT", r.snapshotBootDetected ? "1" : "0");
  Machine::key(true, "PREFLIGHT_REDIRECTOR_FILTERS", r.redirectorFiltersPresent ? "1" : "0");
  Machine::key(true, "PREFLIGHT_TARGET_REDIRECTED", r.targetVolumeRedirected ? "1" : "0");
  if (!r.systemDrive.empty()) Machine::key(true, "PREFLIGHT_SYSTEM_DRIVE", narrow(r.systemDrive));
  if (!r.systemDevicePath.empty()) Machine::key(true, "PREFLIGHT_SYSTEM_DEVICE", narrow(r.systemDevicePath));
  if (!r.targetVolume.empty()) Machine::key(true, "PREFLIGHT_TARGET_VOLUME", narrow(r.targetVolume));
  if (!r.targetDevicePath.empty()) Machine::key(true, "PREFLIGHT_TARGET_DEVICE", narrow(r.targetDevicePath));
  Machine::key(true, "PREFLIGHT_AD_DETECTED", r.adDetected ? "1" : "0");
  Machine::key(true, "PREFLIGHT_SQL_DETECTED", r.sqlDetected ? "1" : "0");
  if (!r.ntdsDatabasePath.empty()) Machine::key(true, "PREFLIGHT_NTDS_DB", narrow(r.ntdsDatabasePath));
  if (!r.ntdsLogsPath.empty()) Machine::key(true, "PREFLIGHT_NTDS_LOGS", narrow(r.ntdsLogsPath));
  Machine::key(true, "PREFLIGHT_NTDS_REDIRECTED", r.ntdsPathRedirected ? "1" : "0");

  if (!r.loadedMinifilters.empty()) {
    std::ostringstream oss;
    for (size_t i = 0; i < r.loadedMinifilters.size(); ++i) {
      if (i) oss << ";";
      oss << narrow(r.loadedMinifilters[i]);
    }
    Machine::key(true, "PREFLIGHT_MINIFILTERS", oss.str());
  }

  if (!r.vssProviders.empty()) {
    std::ostringstream oss;
    for (size_t i = 0; i < r.vssProviders.size(); ++i) {
      if (i) oss << ";";
      oss << r.vssProviders[i];
    }
    Machine::key(true, "PREFLIGHT_VSS_PROVIDERS", oss.str());
  }
}

} // namespace Preflight

