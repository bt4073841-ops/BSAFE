#include "bsafe_vss.h"
#include "bsafe_common.h"
#include "bsafe_log.h"

#include <comdef.h>
#include <stdexcept>
#include <sstream>

#include <windows.h>
#include <winsvc.h>

#include <vss.h>
#include <vswriter.h>
#include <vsbackup.h>
#include <objbase.h>

#pragma comment(lib, "VssApi.lib")
#pragma comment(lib, "Ole32.lib")
#pragma comment(lib, "OleAut32.lib")
#pragma comment(lib, "Advapi32.lib")

static void wait_vss_async(ComPtr<IVssAsync>& async, const char* op, uint32_t timeoutSec);

static std::string hresult_to_string(HRESULT hr) {
  _com_error err(hr);
  const wchar_t* msg = err.ErrorMessage();
  return narrow(msg ? msg : L"");
}

static std::string ws2utf8(const std::wstring& w) { return narrow(w); }

static std::wstring guid_to_wstring(const GUID& g) {
  wchar_t buf[64] = {};
  if (StringFromGUID2(g, buf, (int)std::size(buf)) == 0) return L"";
  return buf;
}

static std::string writer_state_to_string(VSS_WRITER_STATE s) {
  switch (s) {
    case VSS_WS_STABLE: return "STABLE";
    case VSS_WS_WAITING_FOR_FREEZE: return "WAITING_FOR_FREEZE";
    case VSS_WS_WAITING_FOR_THAW: return "WAITING_FOR_THAW";
    case VSS_WS_WAITING_FOR_POST_SNAPSHOT: return "WAITING_FOR_POST_SNAPSHOT";
    case VSS_WS_WAITING_FOR_BACKUP_COMPLETE: return "WAITING_FOR_BACKUP_COMPLETE";
    case VSS_WS_FAILED_AT_IDENTIFY: return "FAILED_AT_IDENTIFY";
    case VSS_WS_FAILED_AT_PREPARE_BACKUP: return "FAILED_AT_PREPARE_BACKUP";
    case VSS_WS_FAILED_AT_PREPARE_SNAPSHOT: return "FAILED_AT_PREPARE_SNAPSHOT";
    case VSS_WS_FAILED_AT_FREEZE: return "FAILED_AT_FREEZE";
    case VSS_WS_FAILED_AT_THAW: return "FAILED_AT_THAW";
    case VSS_WS_FAILED_AT_POST_SNAPSHOT: return "FAILED_AT_POST_SNAPSHOT";
    case VSS_WS_FAILED_AT_BACKUP_COMPLETE: return "FAILED_AT_BACKUP_COMPLETE";
    case VSS_WS_FAILED_AT_PRE_RESTORE: return "FAILED_AT_PRE_RESTORE";
    case VSS_WS_FAILED_AT_POST_RESTORE: return "FAILED_AT_POST_RESTORE";
    default: return "UNKNOWN";
  }
}

static std::string gather_writer_report(IVssBackupComponents* vss) {
  ComPtr<IVssAsync> async;
  HRESULT hr = vss->GatherWriterStatus(async.put());
  if (FAILED(hr)) return "GatherWriterStatus failed: " + hresult_to_string(hr);
  try {
    wait_vss_async(async, "GatherWriterStatus", 120);
  } catch (const std::exception& e) {
    return std::string("GatherWriterStatus failed: ") + e.what();
  }

  UINT cWriters = 0;
  hr = vss->GetWriterStatusCount(&cWriters);
  if (FAILED(hr)) return "GetWriterStatusCount failed: " + hresult_to_string(hr);

  std::ostringstream oss;
  bool anyFail = false;
  for (UINT i = 0; i < cWriters; ++i) {
    VSS_ID idInst = GUID_NULL, idWriter = GUID_NULL;
    VSS_WRITER_STATE state = VSS_WS_UNKNOWN;
    HRESULT hrWriter = S_OK;
    VSS_PWSZ name = nullptr;
    hr = vss->GetWriterStatus(i, &idInst, &idWriter, &name, &state, &hrWriter);
    std::wstring wname;
    if (name) {
      wname = name;
      CoTaskMemFree(name);
      name = nullptr;
    }
    if (FAILED(hr)) continue;

    bool fail = FAILED(hrWriter) || (state >= VSS_WS_FAILED_AT_IDENTIFY && state <= VSS_WS_FAILED_AT_POST_RESTORE);
    if (fail) anyFail = true;

    oss << (fail ? "FAIL\t" : "OK\t")
        << ws2utf8(wname) << "\t"
        << writer_state_to_string(state) << "\t"
        << "hr=" << std::hex << (unsigned long)hrWriter << std::dec << "\n";
  }
  vss->FreeWriterStatus();
  if (!anyFail) return "";
  return oss.str();
}

static void enforce_writers(IVssBackupComponents* vss, VssWriterPolicy policy, const char* stage) {
  if (policy == VssWriterPolicy::Ignore) {
    Log::Info("vss", std::string("Writer status check skipped at ") + stage);
    return;
  }
  Log::Info("vss", std::string("Checking writer status at ") + stage + "...");
  std::string rep = gather_writer_report(vss);
  if (rep.empty()) {
    Log::Info("vss", std::string("Writer status OK at ") + stage);
    return;
  }
  if (policy == VssWriterPolicy::Warn) {
    Log::Warn("vss", std::string("VSS writers reported issues at ") + stage + ": " + rep);
    return;
  }
  throw std::runtime_error(std::string("VSS writers reported issues at ") + stage + ":\n" + rep);
}

// Map known VSS HRESULTs to a clear message for the user.
static std::string vss_error_message(HRESULT hr) {
  switch (hr) {
    case 0x80070005: return "E_ACCESSDENIED: access denied. VSS snapshot creation typically requires running BSAFE as Administrator (elevated).";
    case 0x80042316: return "VSS_E_SNAPSHOT_SET_IN_PROGRESS: a snapshot is already in progress (often from a previous run that was killed or crashed). If no other backup is running, restart the 'Volume Shadow Copy' service (services.msc) or reboot, then try again.";
    case 0x80042306: return "VSS_E_MAXIMUM_NUMBER_OF_SNAPSHOTS_REACHED: maximum shadow copies reached for this volume. Delete old shadow copies in Disk Management.";
    case 0x80042302: return "VSS_E_BAD_STATE: VSS is in the wrong state (e.g. not initialized for backup).";
    case 0x80042301: return "VSS_E_UNEXPECTED: unexpected VSS error. Check Application event log for details.";
    case 0x80042304: return "VSS_E_PROVIDER_NOT_REGISTERED: no VSS provider. Ensure Volume Shadow Copy service is running.";
    case 0x8004230C: return "VSS_E_VOLUME_NOT_SUPPORTED: volume does not support shadow copies.";
    case 0x8004230E: return "VSS_E_VOLUME_NOT_SUPPORTED_BY_PROVIDER: volume (e.g. USB stick, removable drive) does not support VSS. Use --no-vss to read the volume live instead.";
    case 0x8004231E: return "VSS_E_INSUFFICIENT_STORAGE: not enough storage for shadow copy.";
    default: return hresult_to_string(hr);
  }
}

static void throw_if_failed(HRESULT hr, const char* what) {
  if (FAILED(hr)) {
    std::ostringstream oss;
    oss << what << " (hr=0x" << std::hex << (uint32_t)hr << std::dec << "): " << vss_error_message(hr);
    throw std::runtime_error(oss.str());
  }
}

static void wait_vss_async(ComPtr<IVssAsync>& async, const char* op, uint32_t timeoutSec) {
  if (!async) throw std::runtime_error(std::string(op) + ": IVssAsync was null");

  // Some systems hang inside IVssAsync::Wait(). Poll QueryStatus() with a heartbeat and allow Ctrl+C cancellation.
  const ULONGLONG start = GetTickCount64();
  ULONGLONG lastBeat = start;
  while (true) {
    if (g_cancel.load()) {
      async.reset();
      throw std::runtime_error(std::string(op) + ": Cancelled");
    }

    HRESULT hrOp = S_OK;
    HRESULT hrQS = async->QueryStatus(&hrOp, nullptr);
    if (FAILED(hrQS)) {
      async.reset();
      throw std::runtime_error(std::string(op) + " QueryStatus: " + hresult_to_string(hrQS));
    }

    if (hrOp == VSS_S_ASYNC_PENDING) {
      const ULONGLONG now = GetTickCount64();
      if (timeoutSec != 0) {
        const ULONGLONG elapsedMs = now - start;
        if (elapsedMs >= (ULONGLONG)timeoutSec * 1000ull) {
          async.reset();
          std::ostringstream oss;
          oss << op << " timed out after " << timeoutSec << "s. "
              << "A VSS writer or provider may be stuck. "
              << "Try: 'vssadmin list writers' (if it hangs, VSS is wedged), check any writer not STABLE, "
              << "and review Application event log (VSS, VolSnap). ";

          // Best-effort provider list for troubleshooting. This can help identify third-party providers.
          try {
            auto prov = VssListProvidersBestEffort();
            if (!prov.empty()) {
              oss << "Providers: ";
              for (size_t i = 0; i < prov.size(); ++i) {
                if (i) oss << " | ";
                oss << "'" << prov[i].name << "'";
              }
              oss << ". ";
            }
          } catch (...) {
          }

          oss << "Workarounds: prefer the Microsoft provider (default), or explicitly set --vss-provider microsoft. "
              << "If writer enumeration is broken and the workload is not AD/SQL, you can use --vss-no-writers for a crash-consistent snapshot.";
          throw std::runtime_error(oss.str());
        }
      }
      if (now - lastBeat >= 10000) {
        const uint64_t sec = (uint64_t)((now - start) / 1000);
        Log::Info("vss", std::string(op) + " still pending... (" + std::to_string(sec) + "s)");
        lastBeat = now;
      }
      Sleep(500);
      continue;
    }

    async.reset();
    throw_if_failed(hrOp, op);
    return;
  }
}

// Start the Volume Shadow Copy service if it is not running (e.g. when set to Manual).
// Requires admin or sufficient privilege to start services. Logs and returns without throwing if we cannot start it.
static void ensure_vss_service_running() {
  Log::Info("vss", "Checking Volume Shadow Copy service...");
  SC_HANDLE hSCM = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
  if (!hSCM) {
    Log::Info("vss", "OpenSCManager failed (need admin to start service); continuing.");
    return;
  }

  const wchar_t* serviceNames[] = { L"VSS", L"VSSVC" };
  SC_HANDLE hSvc = nullptr;
  DWORD lastErr = 0;
  for (const wchar_t* name : serviceNames) {
    hSvc = OpenServiceW(hSCM, name, SERVICE_QUERY_STATUS | SERVICE_START);
    if (hSvc) break;
    lastErr = GetLastError();
  }
  if (!hSvc) {
    CloseServiceHandle(hSCM);
    if (lastErr == ERROR_ACCESS_DENIED) {
      Log::Info("vss", "OpenService(VSS) access denied (need admin to start/query service); continuing.");
    } else {
      Log::Info("vss", "Volume Shadow Copy service not found; continuing.");
    }
    return;
  }

  SERVICE_STATUS status = {};
  if (QueryServiceStatus(hSvc, &status)) {
    if (status.dwCurrentState == SERVICE_RUNNING) {
      CloseServiceHandle(hSvc);
      CloseServiceHandle(hSCM);
      Log::Info("vss", "Volume Shadow Copy service already running.");
      return;
    }
    if (StartServiceW(hSvc, 0, nullptr)) {
      Log::Info("vss", "Volume Shadow Copy service was not running; started it.");
      // SCM provides no completion callback for "service reached RUNNING"; short-interval poll is the only option.
      for (int i = 0; i < 30; ++i) {
        Sleep(500);
        if (QueryServiceStatus(hSvc, &status) && status.dwCurrentState == SERVICE_RUNNING)
          break;
      }
    }
  }

  CloseServiceHandle(hSvc);
  CloseServiceHandle(hSCM);
  Log::Info("vss", "Volume Shadow Copy service check done.");
}

VssComInit::VssComInit() {
  HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  throw_if_failed(hr, "CoInitializeEx");

  hr = CoInitializeSecurity(nullptr, -1, nullptr, nullptr,
      RPC_C_AUTHN_LEVEL_PKT_PRIVACY, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE, nullptr);
  if (FAILED(hr) && hr != RPC_E_TOO_LATE) {
    CoUninitialize();  // Constructor is throwing; destructor won't run.
    throw_if_failed(hr, "CoInitializeSecurity");
  }
}
VssComInit::~VssComInit() { CoUninitialize(); }

struct VssSnapshot::Impl {
  IVssBackupComponents* vss = nullptr;
  VssWriterPolicy writerPolicy = VssWriterPolicy::Fail;
  int retries = 1;
  uint32_t timeoutSec = 900;
  GUID providerId = GUID_NULL;
  bool noWriters = false;

  VSS_ID snapshotSetId = GUID_NULL;
  VSS_ID snapshotId = GUID_NULL;
  std::wstring snapshotDevice;
  bool keepSnapshot = false;

  ~Impl() { cleanup_noexcept(); }

  void cleanup_noexcept() noexcept {
    if (!vss) return;
    if (!keepSnapshot) {
      if (snapshotId != GUID_NULL) {
        ComPtr<IVssAsync> async;
        HRESULT hr = vss->BackupComplete(async.put());
        if (SUCCEEDED(hr) && async) {
          try { wait_vss_async(async, "BackupComplete", timeoutSec); }
          catch (...) {}
        }
      }
      if (snapshotSetId != GUID_NULL) {
        LONG deleted = 0;
        VSS_ID nonDeletedId = GUID_NULL;
        (void)vss->DeleteSnapshots(snapshotSetId, VSS_OBJECT_SNAPSHOT_SET, TRUE, &deleted, &nonDeletedId);
      }
    }
    vss->Release();
    vss = nullptr;
  }

  void create(const std::wstring& volumeRoot) {
    Log::Info("vss", "VSS create() started");
    // Accept drive letter form (C:\) or volume GUID form (\\?\Volume{GUID}\) for backup --disk.
    std::wstring path = volumeRoot;
    // Trim whitespace (defensive; should not occur in normal code paths)
    while (!path.empty() && (path.front() == L' ' || path.front() == L'\t' || path.front() == L'\r' || path.front() == L'\n')) path.erase(path.begin());
    while (!path.empty() && (path.back()  == L' ' || path.back()  == L'\t' || path.back()  == L'\r' || path.back()  == L'\n')) path.pop_back();

    const bool driveLetter = (path.size() >= 3 && path[1] == L':' && path[2] == L'\\');
    // FindFirstVolumeW returns \\?\Volume{GUID}\ but casing can vary; accept case-insensitive prefix.
    const wchar_t* kVolPrefix = L"\\\\?\\Volume{";
    const size_t kVolPrefixLen = 11; // length of "\\?\Volume{"
    const bool volumeGuid = (path.size() >= kVolPrefixLen && _wcsnicmp(path.c_str(), kVolPrefix, kVolPrefixLen) == 0);
    if (!driveLetter && !volumeGuid) {
      throw std::runtime_error("volumeRoot must be like C:\\ or \\\\?\\Volume{GUID}\\ (got: " + narrow(path) + ")");
    }
    if (volumeGuid && (!path.empty() && path.back() != L'\\'))
      path += L'\\';

    ensure_vss_service_running();

    Log::Info("vss", "CreateVssBackupComponents...");
    HRESULT hr = CreateVssBackupComponents(&vss);
    throw_if_failed(hr, "CreateVssBackupComponents");
    Log::Info("vss", "CreateVssBackupComponents OK");

    Log::Info("vss", "InitializeForBackup...");
    hr = vss->InitializeForBackup();
    throw_if_failed(hr, "InitializeForBackup");

    hr = vss->SetContext(VSS_CTX_BACKUP);
    throw_if_failed(hr, "SetContext");

    hr = vss->SetBackupState(FALSE, TRUE, VSS_BT_FULL, FALSE);
    throw_if_failed(hr, "SetBackupState");

    ComPtr<IVssAsync> async;

    bool haveWriterMetadata = false;
    struct WriterMetadataGuard {
      IVssBackupComponents* vss = nullptr;
      bool* armed = nullptr;
      ~WriterMetadataGuard() {
        if (vss && armed && *armed) vss->FreeWriterMetadata();
      }
    } writerMdGuard{vss, &haveWriterMetadata};

    if (!noWriters) {
      Log::Info("vss", "GatherWriterMetadata...");
      hr = vss->GatherWriterMetadata(async.put());
      throw_if_failed(hr, "GatherWriterMetadata");
      wait_vss_async(async, "GatherWriterMetadata", timeoutSec);
      Log::Info("vss", "GatherWriterMetadata OK");
      haveWriterMetadata = true;
    } else {
      Log::Warn("vss", "VSS no-writers mode enabled: skipping GatherWriterMetadata and PrepareForBackup (crash-consistent snapshot)");
    }

    // When another snapshot is in progress, VSS gives no callback; we poll until we can start.
    // Use short intervals so we continue as soon as the other snapshot completes, not a long timeout.
    const int maxSnapshotSetRetries = 60;  // 60 * 2s = up to 2 min wait
    const DWORD pollIntervalMs = 2000;
    for (int attempt = 0; attempt <= maxSnapshotSetRetries; ++attempt) {
      if (attempt > 0) {
        Log::Info("vss", "Another snapshot in progress; waiting " + std::to_string(pollIntervalMs / 1000) + "s then retrying StartSnapshotSet (" + std::to_string(attempt) + "/" + std::to_string(maxSnapshotSetRetries) + ").");
        Sleep(pollIntervalMs);
      }
      Log::Info("vss", "StartSnapshotSet...");
      hr = vss->StartSnapshotSet(&snapshotSetId);
      Log::Info("vss", "StartSnapshotSet returned");
      if (SUCCEEDED(hr)) break;
      if (hr != 0x80042316 || attempt == maxSnapshotSetRetries)
        throw_if_failed(hr, "StartSnapshotSet");
    }
    Log::Info("vss", "StartSnapshotSet OK");

    Log::Info("vss", "AddToSnapshotSet...");
    hr = vss->AddToSnapshotSet(const_cast<VSS_PWSZ>(path.c_str()), providerId, &snapshotId);
    throw_if_failed(hr, "AddToSnapshotSet");
    Log::Info("vss", "AddToSnapshotSet OK");

    // PrepareForBackup and DoSnapshotSet return IVssAsync; wait for completion then QueryStatus for result.
    if (!noWriters) {
      Log::Info("vss", "PrepareForBackup...");
      hr = vss->PrepareForBackup(async.put());
      throw_if_failed(hr, "PrepareForBackup");
      wait_vss_async(async, "PrepareForBackup", timeoutSec);
      Log::Info("vss", "PrepareForBackup OK");
      enforce_writers(vss, writerPolicy, "PrepareForBackup");
    }

    Log::Info("vss", "DoSnapshotSet...");
    hr = vss->DoSnapshotSet(async.put());
    throw_if_failed(hr, "DoSnapshotSet");
    wait_vss_async(async, "DoSnapshotSet", timeoutSec);
    Log::Info("vss", "DoSnapshotSet OK");
    if (!noWriters) enforce_writers(vss, writerPolicy, "DoSnapshotSet");

    // Get snapshot device path so we can read from it. BackupComplete is NOT called here;
    // it is called in the destructor after the backup has finished reading.
    VSS_SNAPSHOT_PROP prop = {};
    hr = vss->GetSnapshotProperties(snapshotId, &prop);
    throw_if_failed(hr, "GetSnapshotProperties");
    if (prop.m_pwszSnapshotDeviceObject) snapshotDevice = prop.m_pwszSnapshotDeviceObject;
    VssFreeSnapshotProperties(&prop);

    if (snapshotDevice.empty()) throw std::runtime_error("Snapshot device path was empty");

    // Success; do not call BackupComplete until destructor.
    if (haveWriterMetadata) {
      haveWriterMetadata = false;
      vss->FreeWriterMetadata();
    }
  }
};

VssSnapshot::VssSnapshot(const std::wstring& volumeRoot, VssWriterPolicy policy, int retries, uint32_t timeoutSec, const GUID& providerId, bool noWriters) : p_(std::make_unique<Impl>()) {
  p_->writerPolicy = policy;
  p_->retries = retries;
  p_->timeoutSec = timeoutSec;
  p_->providerId = providerId;
  p_->noWriters = noWriters;

  p_->create(volumeRoot);
}
VssSnapshot::~VssSnapshot() = default;
std::wstring VssSnapshot::SnapshotDevice() const { return p_ ? p_->snapshotDevice : L""; }
std::wstring VssSnapshot::SnapshotSetId() const { return p_ ? guid_to_wstring(p_->snapshotSetId) : L""; }
std::wstring VssSnapshot::SnapshotId() const { return p_ ? guid_to_wstring(p_->snapshotId) : L""; }

void VssSnapshot::KeepSnapshotOnDestruct(bool keep) { if (p_) p_->keepSnapshot = keep; }
void VssSnapshot::DeleteNow() {
  if (!p_ || !p_->vss) return;
  p_->keepSnapshot = false;
  p_->cleanup_noexcept();
}

void VssDeleteSnapshotSet(const std::wstring& snapshotSetIdStr) {
  GUID setId = GUID_NULL;
  HRESULT hr = CLSIDFromString(snapshotSetIdStr.c_str(), &setId);
  if (FAILED(hr)) throw std::runtime_error("Invalid snapshotSetId: " + narrow(snapshotSetIdStr));

  VssComInit com;
  IVssBackupComponents* vss = nullptr;
  hr = CreateVssBackupComponents(&vss);
  throw_if_failed(hr, "CreateVssBackupComponents");
  hr = vss->InitializeForBackup();
  if (FAILED(hr)) { vss->Release(); throw_if_failed(hr, "InitializeForBackup"); }

  LONG deleted = 0;
  VSS_ID nonDeletedId = GUID_NULL;
  hr = vss->DeleteSnapshots(setId, VSS_OBJECT_SNAPSHOT_SET, TRUE, &deleted, &nonDeletedId);
  vss->Release();
  throw_if_failed(hr, "DeleteSnapshots");
}

void VssDeleteAllSnapshotsOnVolume(const std::wstring& volumeRoot) {
  Log::Info("vss", "Deleting all existing VSS snapshots on " + narrow(volumeRoot) + " ...");

  IVssBackupComponents* vss = nullptr;
  IVssEnumObject* en = nullptr;
  HRESULT hr = CreateVssBackupComponents(&vss);
  if (FAILED(hr) || !vss) {
    Log::Warn("vss", "CreateVssBackupComponents failed during pre-cleanup; skipping.");
    return;
  }
  hr = vss->InitializeForBackup();
  if (FAILED(hr)) {
    vss->Release();
    Log::Warn("vss", "InitializeForBackup failed during pre-cleanup; skipping.");
    return;
  }
  hr = vss->SetContext(VSS_CTX_ALL);
  if (FAILED(hr)) {
    vss->Release();
    Log::Warn("vss", "SetContext failed during pre-cleanup; skipping.");
    return;
  }

  hr = vss->Query(GUID_NULL, VSS_OBJECT_NONE, VSS_OBJECT_SNAPSHOT, &en);
  if (FAILED(hr) || !en) {
    vss->Release();
    Log::Warn("vss", "Query snapshots failed during pre-cleanup; skipping.");
    return;
  }

  std::wstring rootNorm = volumeRoot;
  if (!rootNorm.empty() && rootNorm.back() != L'\\') rootNorm += L'\\';
  for (auto& ch : rootNorm) ch = towupper(ch);

  int deleted = 0;
  int failed  = 0;
  for (;;) {
    ULONG fetched = 0;
    VSS_OBJECT_PROP prop{};
    hr = en->Next(1, &prop, &fetched);
    if (hr != S_OK || fetched == 0) break;
    if (prop.Type != VSS_OBJECT_SNAPSHOT) continue;

    std::wstring origin;
    if (prop.Obj.Snap.m_pwszOriginalVolumeName)
      origin = prop.Obj.Snap.m_pwszOriginalVolumeName;

    if (prop.Obj.Snap.m_pwszOriginalVolumeName) CoTaskMemFree(prop.Obj.Snap.m_pwszOriginalVolumeName);
    if (prop.Obj.Snap.m_pwszSnapshotDeviceObject) CoTaskMemFree(prop.Obj.Snap.m_pwszSnapshotDeviceObject);
    if (prop.Obj.Snap.m_pwszExposedName) CoTaskMemFree(prop.Obj.Snap.m_pwszExposedName);
    if (prop.Obj.Snap.m_pwszExposedPath) CoTaskMemFree(prop.Obj.Snap.m_pwszExposedPath);
    if (prop.Obj.Snap.m_pwszOriginatingMachine) CoTaskMemFree(prop.Obj.Snap.m_pwszOriginatingMachine);
    if (prop.Obj.Snap.m_pwszServiceMachine) CoTaskMemFree(prop.Obj.Snap.m_pwszServiceMachine);

    if (!origin.empty() && origin.back() != L'\\') origin += L'\\';
    for (auto& ch : origin) ch = towupper(ch);

    if (origin != rootNorm) continue;

    LONG del = 0;
    VSS_ID nonDel = GUID_NULL;
    HRESULT hrDel = vss->DeleteSnapshots(prop.Obj.Snap.m_SnapshotId, VSS_OBJECT_SNAPSHOT, TRUE, &del, &nonDel);
    if (SUCCEEDED(hrDel)) {
      ++deleted;
    } else {
      ++failed;
      Log::Warn("vss", "Failed to delete snapshot " + narrow(guid_to_wstring(prop.Obj.Snap.m_SnapshotId))
                        + ": " + hresult_to_string(hrDel));
    }
  }

  en->Release();
  vss->Release();

  if (deleted > 0 || failed > 0) {
    Log::Info("vss", "Pre-cleanup: deleted " + std::to_string(deleted) + " snapshot(s), "
                     + std::to_string(failed) + " failed.");
  } else {
    Log::Info("vss", "Pre-cleanup: no existing snapshots found on volume.");
  }
}

static std::string service_state_string(DWORD state) {
  switch (state) {
    case SERVICE_STOPPED: return "STOPPED";
    case SERVICE_START_PENDING: return "START_PENDING";
    case SERVICE_STOP_PENDING: return "STOP_PENDING";
    case SERVICE_RUNNING: return "RUNNING";
    case SERVICE_CONTINUE_PENDING: return "CONTINUE_PENDING";
    case SERVICE_PAUSE_PENDING: return "PAUSE_PENDING";
    case SERVICE_PAUSED: return "PAUSED";
    default: return "UNKNOWN(" + std::to_string(state) + ")";
  }
}

static bool is_elevated() {
  HANDLE token = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
  TOKEN_ELEVATION elev{};
  DWORD size = sizeof(elev);
  BOOL ok = GetTokenInformation(token, TokenElevation, &elev, sizeof(elev), &size);
  CloseHandle(token);
  return ok && elev.TokenIsElevated != 0;
}

std::vector<VssProviderInfo> VssListProvidersBestEffort() {
  std::vector<VssProviderInfo> out;

  HRESULT hrCom = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  const bool uninit = (hrCom == S_OK || hrCom == S_FALSE);
  if (FAILED(hrCom) && hrCom != RPC_E_CHANGED_MODE) return out;

  auto guard = [&]() {
    if (uninit) CoUninitialize();
  };

  IVssBackupComponents* vss = nullptr;
  IVssEnumObject* en = nullptr;
  try {
    HRESULT hr = CreateVssBackupComponents(&vss);
    if (FAILED(hr) || !vss) { guard(); return out; }
    hr = vss->InitializeForBackup();
    if (FAILED(hr)) { vss->Release(); guard(); return out; }

    hr = vss->Query(GUID_NULL, VSS_OBJECT_NONE, VSS_OBJECT_PROVIDER, &en);
    if (FAILED(hr) || !en) { vss->Release(); guard(); return out; }

    for (;;) {
      ULONG fetched = 0;
      VSS_OBJECT_PROP prop{};
      hr = en->Next(1, &prop, &fetched);
      if (hr != S_OK || fetched == 0) break;
      if (prop.Type == VSS_OBJECT_PROVIDER) {
        VssProviderInfo pi{};
        pi.id = prop.Obj.Prov.m_ProviderId;
        if (prop.Obj.Prov.m_pwszProviderName) pi.name = narrow(prop.Obj.Prov.m_pwszProviderName);
        if (!pi.name.empty()) out.push_back(std::move(pi));

        if (prop.Obj.Prov.m_pwszProviderName) CoTaskMemFree(prop.Obj.Prov.m_pwszProviderName);
        if (prop.Obj.Prov.m_pwszProviderVersion) CoTaskMemFree(prop.Obj.Prov.m_pwszProviderVersion);
      }
    }

    en->Release();
    en = nullptr;
    vss->Release();
    vss = nullptr;
  } catch (...) {
    if (en) { en->Release(); en = nullptr; }
    if (vss) { vss->Release(); vss = nullptr; }
  }

  guard();

  std::sort(out.begin(), out.end(), [](const VssProviderInfo& a, const VssProviderInfo& b) { return a.name < b.name; });
  out.erase(std::unique(out.begin(), out.end(), [](const VssProviderInfo& a, const VssProviderInfo& b) {
    return a.name == b.name;
  }), out.end());
  return out;
}

VssDiagInfo GatherVssDiagInfo() {
  VssDiagInfo info{};
  info.elevated = is_elevated();

  SC_HANDLE hSCM = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
  info.scmAccessible = (hSCM != nullptr);
  if (!hSCM) return info;

  const wchar_t* serviceNames[] = { L"VSS", L"VSSVC" };
  SC_HANDLE hSvc = nullptr;
  for (const wchar_t* name : serviceNames) {
    hSvc = OpenServiceW(hSCM, name, SERVICE_QUERY_STATUS);
    if (hSvc) { info.serviceName = narrow(name); info.serviceFound = true; break; }
  }
  if (!hSvc) { CloseServiceHandle(hSCM); return info; }

  SERVICE_STATUS status = {};
  if (QueryServiceStatus(hSvc, &status)) {
    info.serviceState = service_state_string(status.dwCurrentState);
  }
  CloseServiceHandle(hSvc);
  CloseServiceHandle(hSCM);

  // Gather writer metadata (requires COM + VSS init)
  try {
    VssComInit com;
    IVssBackupComponents* vss = nullptr;
    HRESULT hr = CreateVssBackupComponents(&vss);
    if (SUCCEEDED(hr)) {
      hr = vss->InitializeForBackup();
      if (SUCCEEDED(hr)) {
        ComPtr<IVssAsync> async;
        hr = vss->GatherWriterMetadata(async.put());
        if (SUCCEEDED(hr) && async) {
          wait_vss_async(async, "GatherWriterMetadata(diag)", 120);
          // Count writers
          UINT count = 0;
          hr = vss->GetWriterMetadataCount(&count);
          info.writerCount = SUCCEEDED(hr) ? (int)count : 0;
          vss->FreeWriterMetadata();
        }
        // Check writer status
        info.writerReport = gather_writer_report(vss);
        // Count failures in report
        std::istringstream iss(info.writerReport);
        std::string line;
        while (std::getline(iss, line)) {
          if (line.find("FAIL\t") == 0) info.writerFailCount++;
        }
      }
      vss->Release();
    }
  } catch (...) {
    // Writer check is best-effort for diagnostics
  }

  return info;
}
