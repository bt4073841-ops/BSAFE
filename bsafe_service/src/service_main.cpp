#include <winsock2.h>
#include <windows.h>
#include <winhttp.h>
#ifndef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
#define WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3 0x00002000
#endif
#include <wintrust.h>
#include <softpub.h>
#include <bcrypt.h>
#include <sddl.h>

#pragma comment(lib, "wintrust.lib")

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <ctime>
#include <cstring>
#include <cwctype>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#include "../../bsafe_core/include/bsafe_core.h"
#include "../../bsafe_service_common/ipc_protocol.h"
#include "../../bsafe_service_common/local_gui_notify_protocol.h"
#include "../../bsafe_service_common/structured_log.h"
#include "../../bsafe_service_common/bsafe_corr.h"
#include "../../bsafe_service_common/health_registry.h"
#include "../../bsafe_service_common/ipc_verbs.h"
#include "../../bsafe_service_common/json_helpers.h"
#include "../../bsafe_service_common/metrics_registry.h"
#include "../../bsafe_service_common/registry_secret.h"
#include "agent_auth_state.h"
#include "audit_logger.h"
#include "backup_slot.h"
#include "backup_watchdog.h"
#include "command_dedup.h"
#include "ipc_request_reader.h"
#include "ipc_server.h"
#include "manager_health_monitor.h"
#include "manager_http_client.h"
#include "manager_session.h"
#include "manager_transport.h"
#include "manager_ws_client.h"
#include "liveguard_engine.h"
#include "liveguard_policy.h"
#include "liveguard_store.h"
#include "liveguard_watch.h"
#include "recover_authz.h"
#include "recover_job_queue.h"
#include "recover_path_map.h"
#include "recover_policy.h"
#include "recover_repo_select.h"
#include "registry_settings.h"
#include "update_status_tracker.h"
#include "updater_service.h"
#include "updater_state.h"
#include "ws_handle_gate.h"
#include "bsafe_smtp.h"
#include "bsafe_ct.h"

#ifndef BSAFE_VERSION_DEFAULT
#define BSAFE_VERSION_DEFAULT "0.1.0.0"
#endif

namespace fs = std::filesystem;

static std::wstring widen_utf8(const std::string& s);
static std::string narrow_utf8(const std::wstring& w);

static const wchar_t* kServiceName = L"BSAFEService";
static const wchar_t* kPipeName = L"\\\\.\\pipe\\BSAFE.LocalControl";
static const char* kUpdateApiVersion = "2026-02-20";
static const char* kUpdateCheckContract = "updates.check.v1";
static const char* kUpdateReportContract = "updates.report.v1";

static SERVICE_STATUS_HANDLE g_statusHandle = nullptr;
static SERVICE_STATUS g_serviceStatus{};
static std::atomic<bool> g_stopping{false};
static std::atomic<bool> g_backupCancelRequested{false};
static std::atomic<bool> g_cliCancelRequested{false};

// Backup / GC / repack mutual exclusion. See backup_slot.h for design notes.
// One instance per service process; every code path that mutates a repo
// (scheduled backup, plan_run IPC, run_cli backup|gc|repack IPC, remote
// command worker) goes through this slot so two writers can never race.
static bsafe::service::BackupSlot g_backupSlot;

// Compatibility wrappers around g_backupSlot. Kept as free functions because
// there are call sites scattered through this file; once the rest of the
// service is decomposed into proper services, these wrappers can be deleted
// and call sites can refer to g_backupSlot directly.
static bool try_reserve_backup_slot(const std::string& ownerLabel) {
  return g_backupSlot.try_reserve(ownerLabel);
}
static void release_backup_slot() { g_backupSlot.release(); }
static std::string current_backup_slot_owner() {
  return g_backupSlot.current_owner();
}

// Local alias so the existing `BackupSlotGuard guard(true);` style at call
// sites keeps reading naturally. The new guard binds explicitly to the slot
// instance, which is now a constructor argument rather than a hidden global.
struct BackupSlotGuard : public bsafe::service::BackupSlotGuard {
  BackupSlotGuard() noexcept = default;
  explicit BackupSlotGuard(bool acquired) noexcept
      : bsafe::service::BackupSlotGuard(g_backupSlot, acquired) {}
};
static std::mutex g_pauseMtx;
static std::string g_pauseToken;
static HANDLE g_pausePauseRequested = nullptr;
static HANDLE g_pauseResumeRequested = nullptr;
static HANDLE g_pauseWeArePaused = nullptr;
static std::atomic<uint64_t> g_pauseTokenCounter{0};
// Manager link health. See manager_health_monitor.h for design notes.
// Compatibility wrappers below keep the existing call sites unchanged; the
// member function names are what the rest of the codebase will migrate to.
static bsafe::service::ManagerHealthMonitor g_managerHealth;

static void set_manager_comm_error(std::string s) {
  g_managerHealth.record_comm_error(std::move(s));
}

// Constant-time string equality, used for agent token comparisons and
// SHA-256 hex compares. Delegates to the vetted shared implementation
// in bsafe::ct so the manager and service share one canonical primitive
// (BENDOC Task 7). Length is not a secret in any of our callers.
static bool ct_str_equal(const std::string& a, const std::string& b) {
  return bsafe::ct::eq(a, b);
}

static std::string get_manager_comm_error() {
  return g_managerHealth.last_comm_error();
}

static void touch_manager_heartbeat_ok_tick() {
  g_managerHealth.touch_heartbeat_ok();
}

static std::wstring widen_utf8(const std::string& s);

static std::string make_pause_token() {
  return std::to_string(GetTickCount64()) + "-" + std::to_string(g_pauseTokenCounter.fetch_add(1));
}
static std::wstring pause_event_name(const std::string& token, const char* suffix) {
  std::string s = "BSAFE_Pause_";
  s += suffix;
  s += "_";
  s += token;
  return widen_utf8(s);
}
static bool create_pause_events(const std::string& token) {
  std::lock_guard<std::mutex> lock(g_pauseMtx);
  if (!g_pauseToken.empty()) return false;  // already have a run
  g_pausePauseRequested = CreateEventW(nullptr, TRUE, FALSE, pause_event_name(token, "PauseRequested").c_str());
  g_pauseResumeRequested = CreateEventW(nullptr, TRUE, FALSE, pause_event_name(token, "ResumeRequested").c_str());
  g_pauseWeArePaused = CreateEventW(nullptr, TRUE, FALSE, pause_event_name(token, "WeArePaused").c_str());
  if (!g_pausePauseRequested || !g_pauseResumeRequested || !g_pauseWeArePaused) {
    if (g_pausePauseRequested) { CloseHandle(g_pausePauseRequested); g_pausePauseRequested = nullptr; }
    if (g_pauseResumeRequested) { CloseHandle(g_pauseResumeRequested); g_pauseResumeRequested = nullptr; }
    if (g_pauseWeArePaused) { CloseHandle(g_pauseWeArePaused); g_pauseWeArePaused = nullptr; }
    return false;
  }
  g_pauseToken = token;
  return true;
}
static void clear_pause_events() {
  std::lock_guard<std::mutex> lock(g_pauseMtx);
  g_pauseToken.clear();
  if (g_pausePauseRequested) { CloseHandle(g_pausePauseRequested); g_pausePauseRequested = nullptr; }
  if (g_pauseResumeRequested) { CloseHandle(g_pauseResumeRequested); g_pauseResumeRequested = nullptr; }
  if (g_pauseWeArePaused) { CloseHandle(g_pauseWeArePaused); g_pauseWeArePaused = nullptr; }
}
static std::thread g_pipeThread;
static std::thread g_notifyPipeThread;
static std::thread g_schedulerThread;
static std::thread g_agentCommThread;
static std::thread g_updateCheckThread;
static std::thread g_licenseMaintenanceThread;
// Live WebSocket handle gate. See ws_handle_gate.h for design notes.
static bsafe::service::WsHandleGate g_wsHandleGate;
// IPC worker pool now lives inside bsafe::service::IpcServer. The acceptor
// loop instance is constructed in pipe_server_loop() so its lifetime is
// scoped to the thread that runs it.
static ULONGLONG g_serviceStartTick = 0;
static std::mutex g_stateMtx;
static std::string g_lastOutput;
// Self-update status string + sticky correlation id used by the IPC
// update_* verbs and the auto-poll loop. Moved into a single
// UpdateStatusTracker so the tracker can also be passed into the new
// UpdaterService (see updater_service.h) without exposing the raw
// globals to the extracted module.
static bsafe::service::UpdateStatusTracker& update_status_tracker() {
  static bsafe::service::UpdateStatusTracker tracker;
  return tracker;
}

// Wrappers keep every existing call site (set_update_status("idle"),
// get_update_status(), set_update_correlation(reqId), ...) working
// without churn. New code should call update_status_tracker() directly.
static void set_update_status(const std::string& s) {
  update_status_tracker().SetStatus(s);
}
static std::string get_update_status() {
  return update_status_tracker().Status();
}
static void set_update_correlation(const std::string& s) {
  update_status_tracker().SetCorrelation(s);
}
static std::string get_update_correlation() {
  return update_status_tracker().Correlation();
}
static std::mutex g_schedulerMtx;
static std::set<std::wstring> g_knownScheduleRepos;
static std::map<std::string, std::string> g_lastScheduleFireMinute;

// Waitable timer used to wake the system from sleep/hibernate before a scheduled backup.
// Created once at service start; updated each scheduler loop pass; closed at service stop.
static HANDLE g_wakeTimer = NULL;

// RAII: hold a power request that prevents the system from sleeping or
// entering away mode for the lifetime of a backup.  Both scheduled and
// manual plan runs own one of these; the destructor always clears.
struct SleepGuard {
  SleepGuard()  { SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_AWAYMODE_REQUIRED); }
  ~SleepGuard() { SetThreadExecutionState(ES_CONTINUOUS); }
  SleepGuard(const SleepGuard&) = delete;
  SleepGuard& operator=(const SleepGuard&) = delete;
};
struct ScheduleRunState {
  std::string lastRunUtc;
  std::string lastResult;
  int lastExitCode = 0;
  std::string lastError;
};
static std::map<std::string, ScheduleRunState> g_lastScheduleRun;

struct ActivityState {
  std::string operation;
  std::string status;
  std::string phase;
  std::string planName;
  std::string repoPath;
  std::string source;
  int progressPct = -1;
  uint64_t bytesProcessed = 0;
  uint64_t bytesTotal = 0;
  uint64_t avgBps = 0;
  uint64_t winBps = 0;
  uint64_t etaSec = 0;
  uint64_t elapsedSec = 0;
  std::string lastError;
  int diskVolCount = 0;
  int diskVolIndex = 0;
  std::string diskVolLabel;
  int diskPhysCount = 0;
  int diskPhysIndex = 0;
};
static std::mutex g_activityMtx;
static ActivityState g_activity;
static std::atomic<uint64_t> g_licenseStateEpoch{0};
static std::mutex g_notifyClientsMtx;
static std::vector<HANDLE> g_notifyPipeClients;

static void notify_broadcast_to_gui_clients(const std::string& payload) {
  if (payload.empty()) return;
  std::lock_guard<std::mutex> lock(g_notifyClientsMtx);
  std::vector<HANDLE> alive;
  alive.reserve(g_notifyPipeClients.size());
  for (HANDLE h : g_notifyPipeClients) {
    DWORD written = 0;
    if (WriteFile(h, payload.data(), (DWORD)payload.size(), &written, nullptr) && written == payload.size()) {
      FlushFileBuffers(h);
      alive.push_back(h);
    } else {
      CloseHandle(h);
    }
  }
  g_notifyPipeClients.swap(alive);
}

static void try_push_manager_heartbeat_async();
static void maybe_run_manager_sync_from_response(const std::string& server,
                                                 const std::string& apiKey,
                                                 const std::string& responseBody);
static void sync_manager_status_async(std::string server, std::string apiKey);

static void bump_license_state_epoch() {
  uint64_t v = g_licenseStateEpoch.fetch_add(1, std::memory_order_relaxed) + 1;
  notify_broadcast_to_gui_clients(BsafeLocalGuiNotify::serialize_license_state_frame(v));
  try_push_manager_heartbeat_async();
}

static void notify_manager_gui_event(const std::string& source, const std::string& detail, const std::string& status) {
  notify_broadcast_to_gui_clients(BsafeLocalGuiNotify::serialize_manager_event_frame(source, detail, status));
}

static std::string narrow_utf8(const std::wstring& w);
static std::string lower_ascii_copy(std::string s);

static void wake_pipe_server_for_shutdown() {
  HANDLE h = CreateFileW(kPipeName, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
  if (h == INVALID_HANDLE_VALUE) return;
  const char* req = "verb=status\n\n";
  DWORD written = 0;
  WriteFile(h, req, (DWORD)strlen(req), &written, nullptr);
  FlushFileBuffers(h);
  CloseHandle(h);
}

static void wake_notify_pipe_for_shutdown() {
  HANDLE h = CreateFileW(BsafeLocalGuiNotify::kPipePathW, GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
  if (h == INVALID_HANDLE_VALUE) return;
  CloseHandle(h);
}

// reap_pipe_client_workers moved into bsafe::service::IpcServer::reap_workers.

// UpdateState lives in updater_state.h alongside its store. The using-alias
// keeps existing call sites in this file unchanged while letting the type
// own its persistence concerns.
using UpdateState = bsafe::service::UpdateState;

static fs::path updater_dir() {
  wchar_t p[MAX_PATH] = {};
  DWORD n = GetEnvironmentVariableW(L"ProgramData", p, MAX_PATH);
  fs::path base = (n > 0) ? fs::path(p) : fs::path(L"C:\\ProgramData");
  base /= L"BSAFE";
  base /= L"Updater";
  std::error_code ec;
  fs::create_directories(base, ec);
  return base;
}

static fs::path updater_state_file() {
  return updater_dir() / L"updater_state.txt";
}

static std::string trim_copy(std::string s) {
  auto notWs = [](unsigned char c) { return c != ' ' && c != '\t' && c != '\r' && c != '\n'; };
  auto b = std::find_if(s.begin(), s.end(), notWs);
  auto e = std::find_if(s.rbegin(), s.rend(), notWs).base();
  if (b >= e) return {};
  return std::string(b, e);
}

static std::string now_iso_utc() {
  SYSTEMTIME st{};
  GetSystemTime(&st);
  char buf[64];
  snprintf(buf, sizeof(buf), "%04u-%02u-%02uT%02u:%02u:%02uZ",
           (unsigned)st.wYear, (unsigned)st.wMonth, (unsigned)st.wDay,
           (unsigned)st.wHour, (unsigned)st.wMinute, (unsigned)st.wSecond);
  return buf;
}

static std::string random_hex(size_t nBytes) {
  std::random_device rd;
  std::mt19937_64 gen(rd());
  std::uniform_int_distribution<unsigned> dist(0, 255);
  std::ostringstream o;
  for (size_t i = 0; i < nBytes; ++i) {
    o << std::hex << std::setw(2) << std::setfill('0') << dist(gen);
  }
  return o.str();
}

static void append_audit_log(const std::string& line,
                             BsafeStructuredLog::Level level = BsafeStructuredLog::Level::Info) {
  BsafeStructuredLog::write_line(
      updater_dir() / L"service_audit.log",
      level,
      "service",
      "runtime",
      line);
}

// Forward decl: defined further down (next to the HklmAuthBackend
// shim). The manager.auth health check below captures auth_state()
// by reference inside a lambda body, which requires the symbol to
// be visible at parse time even though the call only happens at
// scrape time. Keeping the FSM wiring near the other registry
// helpers (where it logically belongs) means we need this prototype
// here rather than reordering the whole file.
static bsafe::service::auth::AgentAuthState& auth_state();

// Registers the process-wide default metrics + health checks. Called
// once at service startup (both the SCM path and --console path) so
// the `metrics` and `health` IPC verbs return useful values from the
// moment the service is up. Each producer is intentionally tiny and
// cheap: the health verb evaluates every check on every call.
static void register_default_observability() {
  auto& health = bsafe::observability::HealthRegistry::Default();

  // service.uptime - reports the wall-clock uptime in seconds.
  // Always kOk; this is a "yes, the service is running" signal that
  // an external monitor can rely on without poking the service
  // process itself.
  health.Register("service.uptime", []() {
    bsafe::observability::HealthCheckResult r;
    r.status = bsafe::observability::HealthStatus::kOk;
    if (g_serviceStartTick != 0) {
      const ULONGLONG ms = GetTickCount64() - g_serviceStartTick;
      r.message = "up " + std::to_string(ms / 1000) + " s";
    }
    return r;
  });

  // manager.auth - reports the current state of the agent->manager
  // authentication FSM (Task 5). Maps:
  //   token_active        -> kOk        (steady state)
  //   pairing_presented   -> kOk        (operator just re-enrolled)
  //   unenrolled          -> kDegraded  (not actively wrong, but no
  //                                      backups will reach manager
  //                                      until pairing arrives)
  //   token_rejected_...  -> kDown      (the manager is actively
  //                                      rejecting us; operator must
  //                                      rotate to recover; staying
  //                                      this way for hours is the
  //                                      original BENDOC complaint)
  //   blocked             -> kDown      (administratively blocked)
  health.Register("manager.auth", []() {
    bsafe::observability::HealthCheckResult r;
    const auto s = auth_state().Current();
    r.message = bsafe::service::auth::StateText(s);
    switch (s) {
      case bsafe::service::auth::AuthState::kTokenActive:
      case bsafe::service::auth::AuthState::kPairingPresented:
        r.status = bsafe::observability::HealthStatus::kOk;
        break;
      case bsafe::service::auth::AuthState::kUnenrolled:
        r.status = bsafe::observability::HealthStatus::kDegraded;
        break;
      case bsafe::service::auth::AuthState::kTokenRejectedNeedsOperator:
      case bsafe::service::auth::AuthState::kBlocked:
        r.status = bsafe::observability::HealthStatus::kDown;
        break;
    }
    return r;
  });

  // updater.status - reflects the last-observed updater status. We
  // map: "applied" / "up_to_date" / "idle" / "update_available" -> kOk,
  // "checking" / "downloading" / "installing" / "health_check" /
  // "rolling_back" -> kOk (operation in flight, no problem),
  // anything ending in "_failed" -> kDegraded so an operator sees a
  // sticky non-success state without it killing the aggregate.
  health.Register("updater.status", []() {
    bsafe::observability::HealthCheckResult r;
    const std::string st = get_update_status();
    r.message = st;
    if (st.size() >= 7 && st.compare(st.size() - 7, 7, "_failed") == 0) {
      r.status = bsafe::observability::HealthStatus::kDegraded;
    } else {
      r.status = bsafe::observability::HealthStatus::kOk;
    }
    return r;
  });

  // Seed the metrics registry so the first metrics scrape sees the
  // standard counters even if nothing has incremented them yet.
  // (Otherwise the absence of a metric is indistinguishable from
  // "never started", which makes alerting awkward.)
  auto& m = bsafe::observability::MetricsRegistry::Default();
  m.IncrementCounter("bsafe_service_starts_total",
                     "BSAFE service start events since install (process scope)",
                     1);
  m.SetGauge("bsafe_service_up", "1 while the service is running", 1.0);
}

// Forward decls for the registry helpers used by HklmAuthBackend
// below. The full definitions live further down the file (next to
// the other registry helpers, kept together for readability). We
// must declare them here because class-member function bodies are
// parsed in order and would otherwise see undefined-symbol errors
// for delete_registry_value (the get/set pair is already forward-
// declared further down with the other helpers, but earlier;
// duplicating the prototype is harmless and keeps this block self
// contained).
static std::string get_registry_string(HKEY root, const wchar_t* path,
                                       const wchar_t* name,
                                       const std::string& fallback);
static bool set_registry_string(HKEY root, const wchar_t* path,
                                const wchar_t* name,
                                const std::string& value);
static bool delete_registry_value(HKEY root, const wchar_t* path,
                                  const wchar_t* name);

// HKLM-backed Backend that wires AgentAuthState's pure FSM to the
// real registry. Centralising the key + value-name constants here
// (rather than re-typing them in three places like the legacy code
// did) means a future migration to e.g. a tamper-evident store only
// has to change this struct.
//
// Audit follow-up: routes through bsafe::service::secret::*Protected
// so the persisted bytes are DPAPI-wrapped (CRYPTPROTECT_LOCAL_MACHINE).
// ReadProtectedString transparently upgrades any legacy plaintext
// REG_SZ value (left over from an older service version or from the
// MSI's seed of PairingSecret) by writing the encrypted variant and
// deleting the plaintext one in the same call. The FSM contract is
// unchanged because the wrapper preserves the empty-string-on-miss
// semantics get_registry_string had.
struct HklmAuthBackend final : public bsafe::service::auth::Backend {
  std::string GetAgentToken() override {
    return bsafe::service::secret::ReadProtectedString(
        HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"AgentToken", "");
  }
  void SetAgentToken(const std::string& v) override {
    bsafe::service::secret::WriteProtectedString(
        HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"AgentToken", v);
  }
  void DeleteAgentToken() override {
    bsafe::service::secret::DeleteProtectedString(
        HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"AgentToken");
  }
  std::string GetPairingSecret() override {
    return bsafe::service::secret::ReadProtectedString(
        HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"PairingSecret", "");
  }
  void SetPairingSecret(const std::string& v) override {
    bsafe::service::secret::WriteProtectedString(
        HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"PairingSecret", v);
  }
};

// Process-wide auth FSM. Lazy-initialised on first call so the
// service start-up order (registry helpers come up via static
// init; this FSM is wired into them) is the operator's expectation.
// Lifetime is the process; the underlying Backend is a singleton
// stateless adapter so re-entry is safe.
static bsafe::service::auth::AgentAuthState& auth_state() {
  static HklmAuthBackend backend;
  static bsafe::service::auth::AgentAuthState fsm(
      backend,
      [](const std::string& msg) { append_audit_log(msg); },
      [](const std::string& metric_name) {
        bsafe::observability::MetricsRegistry::Default().IncrementCounter(
            metric_name, "Agent auth FSM response classifications", 1);
      });
  return fsm;
}

// Shared logger callback that new modules (IpcServer, ManagerSession, etc.)
// accept as a constructor argument. Forwards to append_audit_log() so the
// single audit destination is preserved. The wrapper is captured by value
// (cheap; std::function holds two pointers in the typical fast-path SBO);
// each module gets its own copy bound to this lambda so callers do not
// race over the std::function instance itself.
static bsafe::service::log::Logger make_service_audit_logger() {
  return [](std::string msg, bsafe::service::log::LogLevel lvl) {
    BsafeStructuredLog::Level translated;
    switch (lvl) {
      case bsafe::service::log::LogLevel::Info: translated = BsafeStructuredLog::Level::Info; break;
      case bsafe::service::log::LogLevel::Warn: translated = BsafeStructuredLog::Level::Warn; break;
      default: translated = BsafeStructuredLog::Level::Error; break;
    }
    append_audit_log(std::move(msg), translated);
  };
}

// Forward decl: defined further below alongside other registry helpers.
static std::string get_registry_string(HKEY root, const wchar_t* path, const wchar_t* name, const std::string& fallback);
static bool set_registry_string(HKEY root, const wchar_t* path, const wchar_t* name, const std::string& value);

// Hostname (NetBIOS) is human-friendly but it can be renamed at any time and
// it collides between joined/unjoined clones. We keep it for display only via
// get_machine_label(); the canonical identity is get_machine_id() below.
static std::string get_machine_label() {
  wchar_t name[256] = {};
  DWORD n = (DWORD)std::size(name);
  if (!GetComputerNameW(name, &n)) return "unknown-machine";
  return narrow_utf8(name);
}

// SECURITY (D6): stable per-machine identity.
//
// History: every agent->manager call used the NetBIOS computer name as
// `machine`. Two failure modes followed:
//   1. Renaming the host (sysprep, AD join, hand-edit) silently created a new
//      "machine" on the manager and orphaned the prior history.
//   2. A cloned VM presented the same name as its parent and could overwrite
//      activity / inherit the parent's agent_token.
//
// New behaviour: the service generates a v4 GUID on first start, encrypts it
// with DPAPI (CRYPTPROTECT_LOCAL_MACHINE) so it is tied to this Windows
// install (a registry-only clone to another box won't decrypt), and stores
// the ciphertext in HKLM\SOFTWARE\bsafe\Config\MachineIdProtected. The
// plaintext GUID becomes the canonical `machine` value sent on every
// X-Machine header / register / heartbeat. The NetBIOS name is still sent in
// payloads as `label` so dashboards can show a friendly name.
static std::string base64_encode_bytes(const std::vector<uint8_t>& in) {
  static const char* tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((in.size() + 2) / 3) * 4);
  size_t i = 0;
  while (i + 3 <= in.size()) {
    uint32_t v = (uint32_t)in[i] << 16 | (uint32_t)in[i+1] << 8 | (uint32_t)in[i+2];
    out += tbl[(v >> 18) & 0x3F];
    out += tbl[(v >> 12) & 0x3F];
    out += tbl[(v >> 6) & 0x3F];
    out += tbl[v & 0x3F];
    i += 3;
  }
  if (i < in.size()) {
    uint32_t v = (uint32_t)in[i] << 16;
    if (i + 1 < in.size()) v |= (uint32_t)in[i+1] << 8;
    out += tbl[(v >> 18) & 0x3F];
    out += tbl[(v >> 12) & 0x3F];
    out += (i + 1 < in.size()) ? tbl[(v >> 6) & 0x3F] : '=';
    out += '=';
  }
  return out;
}
static std::vector<uint8_t> base64_decode_bytes(const std::string& s) {
  static int8_t inv[256];
  static bool initd = false;
  if (!initd) {
    for (int i = 0; i < 256; ++i) inv[i] = -1;
    const char* tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (int i = 0; i < 64; ++i) inv[(unsigned char)tbl[i]] = (int8_t)i;
    initd = true;
  }
  std::vector<uint8_t> out;
  out.reserve(s.size() * 3 / 4);
  uint32_t buf = 0;
  int bits = 0;
  for (char c : s) {
    if (c == '=' || c == '\r' || c == '\n' || c == ' ') continue;
    int v = inv[(unsigned char)c];
    if (v < 0) return {};
    buf = (buf << 6) | (uint32_t)v;
    bits += 6;
    if (bits >= 8) { bits -= 8; out.push_back((uint8_t)((buf >> bits) & 0xFF)); }
  }
  return out;
}

#include <dpapi.h>
#pragma comment(lib, "crypt32.lib")

static bool dpapi_protect(const std::string& plaintext, std::string& cipherB64) {
  DATA_BLOB in{};
  in.pbData = (BYTE*)plaintext.data();
  in.cbData = (DWORD)plaintext.size();
  DATA_BLOB out{};
  if (!CryptProtectData(&in, L"bsafe-machine-id", nullptr, nullptr, nullptr,
                        CRYPTPROTECT_LOCAL_MACHINE, &out)) return false;
  std::vector<uint8_t> v(out.pbData, out.pbData + out.cbData);
  LocalFree(out.pbData);
  cipherB64 = base64_encode_bytes(v);
  return true;
}
static bool dpapi_unprotect(const std::string& cipherB64, std::string& plaintext) {
  std::vector<uint8_t> raw = base64_decode_bytes(cipherB64);
  if (raw.empty()) return false;
  DATA_BLOB in{};
  in.pbData = raw.data();
  in.cbData = (DWORD)raw.size();
  DATA_BLOB out{};
  if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr,
                          CRYPTPROTECT_LOCAL_MACHINE, &out)) return false;
  plaintext.assign((char*)out.pbData, out.cbData);
  LocalFree(out.pbData);
  return true;
}

static std::string format_guid(const GUID& g) {
  wchar_t buf[64] = {};
  StringFromGUID2(g, buf, (int)std::size(buf));
  std::wstring w(buf);
  if (w.size() >= 2 && w.front() == L'{' && w.back() == L'}')
    w = w.substr(1, w.size() - 2);
  std::string s;
  s.reserve(w.size());
  for (wchar_t wc : w) {
    char c = (char)towlower(wc);
    s.push_back(c);
  }
  return s;
}

static std::string generate_machine_guid_locked() {
  GUID g{};
  if (CoCreateGuid(&g) != S_OK) return std::string();
  return format_guid(g);
}

static bool looks_like_uuid(const std::string& s) {
  // accept lowercase 8-4-4-4-12
  if (s.size() != 36) return false;
  for (size_t i = 0; i < s.size(); ++i) {
    char c = s[i];
    if (i == 8 || i == 13 || i == 18 || i == 23) {
      if (c != '-') return false;
    } else {
      if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
  }
  return true;
}

static std::string get_machine_id() {
  static std::mutex mtx;
  static std::string cached;
  std::lock_guard<std::mutex> lock(mtx);
  if (!cached.empty()) return cached;

  // 1. Try DPAPI-protected GUID first.
  std::string protectedB64 = get_registry_string(
      HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"MachineIdProtected", "");
  if (!protectedB64.empty()) {
    std::string plaintext;
    if (dpapi_unprotect(protectedB64, plaintext) && looks_like_uuid(plaintext)) {
      cached = plaintext;
      return cached;
    }
    append_audit_log("[security] MachineIdProtected failed to decrypt; regenerating",
                     BsafeStructuredLog::Level::Warn);
  }

  // 2. Generate a new GUID and persist it (DPAPI-protected). Fall back to a
  //    plain registry value only if DPAPI is genuinely unavailable so the
  //    service can still function on first boot before crypt32 is up.
  std::string fresh = generate_machine_guid_locked();
  if (fresh.empty()) {
    // Last-resort identity so we don't crash; will retry next start.
    cached = get_machine_label();
    return cached;
  }
  std::string cipherB64;
  if (dpapi_protect(fresh, cipherB64) && !cipherB64.empty()) {
    set_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"MachineIdProtected", cipherB64);
    append_audit_log("[security] generated stable machine id");
  } else {
    set_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"MachineIdPlain", fresh);
    append_audit_log("[security] DPAPI unavailable; stored MachineIdPlain (less safe against host clones)",
                     BsafeStructuredLog::Level::Warn);
  }
  cached = fresh;
  return cached;
}

// SECURITY (D5): wire-protocol version that this service speaks to the
// manager. Mirrors Report::kAgentProtocolVersion in bsafe_report.h. Bump on
// any breaking JSON / WS frame change. The manager rejects out-of-range
// versions with HTTP 426 instead of letting an old service silently drift.
static constexpr int kAgentProtocolVersion = 1;

// SECURITY (D1): every /api/* call from the agent must include the X-Machine
// Delegates to manager_session.h. Wrapper kept because the per-call apiKey
// argument is convenient at the existing call sites; manager_session's
// BuildHeaderBundle takes the machine_id and protocol version explicitly
// so that module has no dependency on get_machine_id() in this file.
static std::string build_agent_header_bundle(const std::string& apiKey) {
  return bsafe::service::manager::BuildHeaderBundle(
      apiKey, get_machine_id(), kAgentProtocolVersion);
}

// Single store instance for updater_state.txt. The lambda lets us defer
// path construction until first use so it picks up the latest ProgramData
// after the service has impersonated SYSTEM (matching the historical
// behavior of updater_state_file()).
static bsafe::service::UpdaterStateStore& updater_state_store() {
  static bsafe::service::UpdaterStateStore store(updater_state_file());
  return store;
}

// Compatibility wrappers around updater_state_store(). Failures from save()
// flow back through *err so we can attribute the audit log line to the call
// site that triggered the write (background poll vs IPC verb).
static bool read_update_state(UpdateState& s) {
  return updater_state_store().load(s);
}

static bool write_update_state(const UpdateState& s) {
  std::string err;
  if (updater_state_store().save(s, &err)) return true;
  append_audit_log("update: " + err, BsafeStructuredLog::Level::Error);
  return false;
}

// Registry helpers live in registry_settings.h. These wrappers preserve the
// historical call-site spellings (the codebase has 100+ uses) until the
// rest of the file is decomposed into proper services that can take a
// Settings interface as a constructor argument.
static std::string get_registry_string(HKEY root,
                                       const wchar_t* path,
                                       const wchar_t* name,
                                       const std::string& fallback = "") {
  return bsafe::service::registry::GetString(root, path, name, fallback);
}

static int get_registry_int(HKEY root, const wchar_t* path, const wchar_t* name, int fallback) {
  return bsafe::service::registry::GetIntFromString(root, path, name, fallback);
}

static int get_registry_dword(HKEY root, const wchar_t* path, const wchar_t* name, int fallback) {
  return bsafe::service::registry::GetDword(root, path, name, fallback);
}

static bool set_registry_string(HKEY root, const wchar_t* path, const wchar_t* name, const std::string& value) {
  return bsafe::service::registry::SetString(root, path, name, value);
}

static bool delete_registry_value(HKEY root, const wchar_t* path, const wchar_t* name) {
  return bsafe::service::registry::DeleteValue(root, path, name);
}

static bool parse_registry_bool(const std::string& v, bool fallback) {
  return bsafe::service::registry::ParseBool(v, fallback);
}

// -----------------------------------------------------------------------------
// Filesystem browse policy
//
// browse_filesystem, find_bsafe_bst, and create_directory are reachable from
// the manager (over HTTPS) via the IPC relay and therefore from any operator
// who can authenticate to the manager. Without restriction the service
// (running as LocalSystem) will happily list or mkdir under any path it can
// reach, which is an enterprise-grade data exposure / tamper surface. We
// default to "fixed local drives only", with explicit denylist for
// system-protected directories. Operators can opt back into the previous
// "anywhere" behaviour with a registry flag.
//
// Registry: HKLM\SOFTWARE\bsafe\Service
//   BrowseFilesystemPolicy   REG_SZ    "restricted" (default) | "permissive" | "disabled"
//   BrowseExtraAllowedRoots  REG_SZ    semicolon-separated extra paths to allow
//                                       (e.g. "\\\\nas01\\backups;E:\\Repos")
// -----------------------------------------------------------------------------

enum class BrowsePolicy { Restricted, Permissive, Disabled };

static BrowsePolicy load_browse_policy() {
  std::string s = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Service",
                                      L"BrowseFilesystemPolicy", "restricted");
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
  if (s == "permissive" || s == "off" || s == "legacy") return BrowsePolicy::Permissive;
  if (s == "disabled" || s == "deny") return BrowsePolicy::Disabled;
  return BrowsePolicy::Restricted;
}

static std::vector<std::wstring> load_browse_extra_roots() {
  std::vector<std::wstring> out;
  std::string raw = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Service",
                                        L"BrowseExtraAllowedRoots", "");
  if (raw.empty()) return out;
  std::wstring w = widen_utf8(raw);
  size_t start = 0;
  while (start <= w.size()) {
    size_t end = w.find(L';', start);
    if (end == std::wstring::npos) end = w.size();
    std::wstring tok = w.substr(start, end - start);
    while (!tok.empty() && (tok.front() == L' ' || tok.front() == L'\t')) tok.erase(0, 1);
    while (!tok.empty() && (tok.back() == L' ' || tok.back() == L'\t')) tok.pop_back();
    if (!tok.empty()) {
      std::error_code ec;
      auto canon = std::filesystem::weakly_canonical(std::filesystem::path(tok), ec);
      if (!ec) out.push_back(canon.wstring());
      else out.push_back(tok);
    }
    if (end == w.size()) break;
    start = end + 1;
  }
  return out;
}

static bool wstr_iequal(const std::wstring& a, const std::wstring& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    if (towlower(a[i]) != towlower(b[i])) return false;
  }
  return true;
}

static bool wstr_istarts_with(const std::wstring& a, const std::wstring& prefix) {
  if (a.size() < prefix.size()) return false;
  for (size_t i = 0; i < prefix.size(); ++i) {
    if (towlower(a[i]) != towlower(prefix[i])) return false;
  }
  return true;
}

// Collect roots that are safe to browse. Used both for "What is allowed?" and
// for the empty-path "This PC" listing in restricted mode.
static std::vector<std::wstring> enumerate_safe_browse_roots() {
  std::vector<std::wstring> out;
  DWORD need = GetLogicalDriveStringsW(0, nullptr);
  if (need > 0 && need < 65536) {
    std::vector<wchar_t> dbuf(need + 1);
    if (GetLogicalDriveStringsW((DWORD)dbuf.size(), dbuf.data()) != 0) {
      for (const wchar_t* p = dbuf.data(); *p;) {
        std::wstring drive(p);
        UINT t = GetDriveTypeW(drive.c_str());
        // Allow fixed disks. Removable + remote + CDROM are intentionally excluded
        // in restricted mode. Operators can re-add specific paths via
        // BrowseExtraAllowedRoots.
        if (t == DRIVE_FIXED) out.push_back(drive);
        p += drive.size() + 1;
      }
    }
  }
  for (auto& extra : load_browse_extra_roots()) out.push_back(extra);
  return out;
}

// System paths that contain credential material, registry hives, EFS keys,
// etc. Even on local fixed drives we refuse to browse these. This is a
// pragmatic blocklist rather than a complete one; the goal is "do not make
// it trivial for a remote operator to walk every user's profile".
static const wchar_t* kSensitiveSystemPathSubstrings[] = {
  L"\\Windows\\System32\\config",
  L"\\Windows\\System32\\Microsoft\\Protect",
  L"\\Windows\\Repair",
  L"\\System Volume Information",
  L"\\$Recycle.Bin",
  L"\\AppData\\Local\\Microsoft\\Credentials",
  L"\\AppData\\Roaming\\Microsoft\\Credentials",
  L"\\AppData\\Roaming\\Microsoft\\Crypto",
  L"\\AppData\\Roaming\\Microsoft\\Protect",
  nullptr
};

static bool path_is_sensitive_system(const std::wstring& path) {
  for (int i = 0; kSensitiveSystemPathSubstrings[i]; ++i) {
    std::wstring needle = kSensitiveSystemPathSubstrings[i];
    auto it = std::search(path.begin(), path.end(), needle.begin(), needle.end(),
                          [](wchar_t a, wchar_t b) { return towlower(a) == towlower(b); });
    if (it != path.end()) return true;
  }
  return false;
}

// Returns true if `resolved` is allowed under the current policy. On deny,
// emits an audit log entry so we can spot scanning behaviour.
static bool browse_path_is_allowed(const std::wstring& resolved, BrowsePolicy pol,
                                   std::string* outReasonCode) {
  if (pol == BrowsePolicy::Disabled) {
    if (outReasonCode) *outReasonCode = "error.browse.disabled";
    return false;
  }
  if (pol == BrowsePolicy::Permissive) return true;

  if (path_is_sensitive_system(resolved)) {
    if (outReasonCode) *outReasonCode = "error.browse.sensitive_path";
    return false;
  }

  // UNC paths (\\server\share\...) are network shares, not local system
  // directories. They are a primary backup destination and safe to browse
  // in restricted mode (the agent only sees what the service account or
  // stored credentials can reach). Do not treat Windows device namespaces
  // such as \\?\C:\ or \\.\GLOBALROOT as UNC shares.
  const bool isUncShare =
      resolved.size() >= 5 &&
      resolved[0] == L'\\' && resolved[1] == L'\\' &&
      resolved[2] != L'?' && resolved[2] != L'.' &&
      resolved.find(L'\\', 2) != std::wstring::npos;
  const bool isExtendedUncShare =
      resolved.size() > 8 &&
      wstr_istarts_with(resolved, L"\\\\?\\UNC\\");
  if (isUncShare || isExtendedUncShare)
    return true;

  auto roots = enumerate_safe_browse_roots();
  for (const auto& r : roots) {
    // wstr_istarts_with handles "C:\\" as a prefix correctly. Also accept the
    // root itself (e.g. user passed "C:" -> canonical "C:\\").
    if (wstr_iequal(resolved, r)) return true;
    if (wstr_istarts_with(resolved + L"\\", r)) return true; // resolved is below r
    if (wstr_istarts_with(resolved, r)) return true;
  }
  if (outReasonCode) *outReasonCode = "error.browse.not_allowed";
  return false;
}

static void browse_audit_deny(const std::string& verb, const std::string& path,
                              const std::string& reason) {
  std::ostringstream os;
  os << "deny " << verb << " path=\"" << path << "\" reason=" << reason;
  append_audit_log(os.str(), BsafeStructuredLog::Level::Warn);
}

struct ReportEmailNotifyFlags {
  bool backupSuccess = true;
  bool backupFailure = true;
  bool configChanges = false;
  bool updatesAvailable = false;
  bool planAdded = false;
  bool planDeleted = false;
  bool scheduleChange = false;
  bool licenseExpiry = false;
};

static bool load_report_email_runtime_config(std::string& toOut, Smtp::Config& cfgOut, ReportEmailNotifyFlags& notifyOut) {
  const wchar_t* rootPath = L"SOFTWARE\\bsafe\\Config";
  std::string to = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportEmailTo", "");
  std::string host = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpHost", "");
  if (to.empty() || host.empty()) return false;
  cfgOut.host = host;
  cfgOut.port = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpPort", "587");
  cfgOut.from = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportEmailFrom", "");
  cfgOut.user = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpUser", "");
  // DPAPI-wrapped (...Enc) with transparent upgrade of legacy plaintext REG_SZ.
  cfgOut.password = bsafe::service::secret::ReadProtectedString(
      HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpPassword", "");
  cfgOut.useTls = parse_registry_bool(get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpUseTls", "1"), true);
  std::string auth = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpAuth", "password");
  if (auth == "oauth2") {
    cfgOut.authMethod        = Smtp::AuthMethod::OAuth2;
    cfgOut.oauthProvider     = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpOAuthProvider", "microsoft");
    cfgOut.oauthClientId     = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpOAuthClientId", "");
    cfgOut.oauthClientSecret = bsafe::service::secret::ReadProtectedString(
        HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpOAuthClientSecret", "");
    cfgOut.oauthTenantId     = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpOAuthTenantId", "");
  }
  notifyOut.backupSuccess = parse_registry_bool(get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportNotifyBackupSuccess", "1"), true);
  notifyOut.backupFailure = parse_registry_bool(get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportNotifyBackupFailure", "1"), true);
  notifyOut.configChanges = parse_registry_bool(get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportNotifyConfigChanges", "0"), false);
  notifyOut.updatesAvailable = parse_registry_bool(get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportNotifyUpdatesAvailable", "0"), false);
  notifyOut.planAdded = parse_registry_bool(get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportNotifyPlanAdded", "0"), false);
  notifyOut.planDeleted = parse_registry_bool(get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportNotifyPlanDeleted", "0"), false);
  notifyOut.scheduleChange = parse_registry_bool(get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportNotifyScheduleChange", "0"), false);
  notifyOut.licenseExpiry = parse_registry_bool(get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportNotifyLicenseExpiry", "0"), false);
  toOut = to;
  return true;
}

static void send_report_email_async(const std::string& to, const Smtp::Config& cfg,
                                    const std::string& subject, const std::string& body) {
  std::thread([to, cfg, subject, body]() {
    (void)Smtp::send(cfg, to, subject, body);
  }).detach();
}

static constexpr int kLicenseExpiryWarningDays = 30;

static bool parse_iso_date_utc_prefix(const std::string& s, int& y, int& mo, int& d) {
  if (s.size() < 10) return false;
  return sscanf_s(s.c_str(), "%d-%d-%d", &y, &mo, &d) == 3;
}

static int calendar_days_from_today_utc_to(int y, int mo, int d) {
  std::tm expMid{};
  expMid.tm_year = y - 1900;
  expMid.tm_mon = mo - 1;
  expMid.tm_mday = d;
  expMid.tm_hour = 12;
  expMid.tm_min = 0;
  expMid.tm_sec = 0;
  std::time_t tExp = _mkgmtime(&expMid);
  if (tExp == (std::time_t)-1) return 9999;
  std::time_t now = std::time(nullptr);
  std::tm n{};
  if (gmtime_s(&n, &now) != 0) return 9999;
  std::tm todayMid{};
  todayMid.tm_year = n.tm_year;
  todayMid.tm_mon = n.tm_mon;
  todayMid.tm_mday = n.tm_mday;
  todayMid.tm_hour = 12;
  todayMid.tm_min = 0;
  todayMid.tm_sec = 0;
  std::time_t tToday = _mkgmtime(&todayMid);
  if (tToday == (std::time_t)-1) return 9999;
  const double diff = std::difftime(tExp, tToday);
  return (int)std::llround(diff / 86400.0);
}

static void maybe_send_license_expiry_warning_email() {
  std::string to;
  Smtp::Config cfg;
  ReportEmailNotifyFlags nf{};
  if (!load_report_email_runtime_config(to, cfg, nf) || !nf.licenseExpiry) return;

  const BsafeCore::LicensePolicySnapshot pol = BsafeCore::GetLicensePolicy(L"");
  if (!pol.activated || pol.licenseExpiresAt.empty()) return;

  int y, mo, d;
  if (!parse_iso_date_utc_prefix(pol.licenseExpiresAt, y, mo, d)) return;
  const int daysLeft = calendar_days_from_today_utc_to(y, mo, d);
  if (daysLeft < 0 || daysLeft > kLicenseExpiryWarningDays) return;

  const wchar_t* rootPath = L"SOFTWARE\\bsafe\\Config";
  const std::string sentFor = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportLicenseExpiryWarnSentFor", "");
  if (sentFor == pol.licenseExpiresAt) return;

  std::ostringstream body;
  body << "Your BSAFE license on this machine is approaching its expiry date.\n\n";
  body << "License expires: " << pol.licenseExpiresAt << "\n";
  body << "Approximate days remaining: " << daysLeft << "\n";
  body << "Plan: " << pol.planName << " (" << pol.planId << ")\n";
  body << "Machine: " << get_machine_id() << "\n";
  body << "Time (UTC): " << now_iso_utc() << "\n\n";
  body << "Renew or refresh the license before it expires to avoid backup interruptions.\n";
  send_report_email_async(to, cfg, "BSAFE License Expiring Soon", body.str());
  set_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportLicenseExpiryWarnSentFor", pol.licenseExpiresAt);
}

static void ensure_update_registry_defaults() {
  std::string schema = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ConfigSchemaVersion", "");
  if (schema.empty()) set_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ConfigSchemaVersion", "1");
  std::string iv = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"InstalledVersion", "");
  if (iv.empty()) set_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"InstalledVersion", BSAFE_VERSION_DEFAULT);
  std::string rec = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ServiceFailureActionsEnabled", "");
  if (rec.empty()) set_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ServiceFailureActionsEnabled", "1");
  std::string delay = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ServiceFailureRestartDelaySec", "");
  if (delay.empty()) set_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ServiceFailureRestartDelaySec", "60");
  std::string catchup = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"SchedulerCatchupMinutes", "");
  if (catchup.empty()) set_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"SchedulerCatchupMinutes", "5");
  std::string notifySuccess = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ReportNotifyBackupSuccess", "");
  if (notifySuccess.empty()) set_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ReportNotifyBackupSuccess", "1");
  std::string notifyFailure = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ReportNotifyBackupFailure", "");
  if (notifyFailure.empty()) set_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ReportNotifyBackupFailure", "1");
  std::string notifyCfg = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ReportNotifyConfigChanges", "");
  if (notifyCfg.empty()) set_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ReportNotifyConfigChanges", "0");
  std::string notifyUpdates = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ReportNotifyUpdatesAvailable", "");
  if (notifyUpdates.empty()) set_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ReportNotifyUpdatesAvailable", "0");
  std::string npa = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ReportNotifyPlanAdded", "");
  if (npa.empty()) set_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ReportNotifyPlanAdded", "0");
  std::string npd = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ReportNotifyPlanDeleted", "");
  if (npd.empty()) set_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ReportNotifyPlanDeleted", "0");
  std::string nsc = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ReportNotifyScheduleChange", "");
  if (nsc.empty()) set_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ReportNotifyScheduleChange", "0");
  std::string nle = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ReportNotifyLicenseExpiry", "");
  if (nle.empty()) set_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ReportNotifyLicenseExpiry", "0");
}

struct ScheduledPlan {
  std::wstring repo;
  std::string name;
  std::string mode;
  std::string timeSpec;
};

static const wchar_t* kSchedulerReposPath = L"SOFTWARE\\bsafe\\Scheduler\\Repos";

static std::wstring normalize_repo_path(std::wstring path);

static void load_known_schedule_repos() {
  std::lock_guard<std::mutex> lock(g_schedulerMtx);
  std::set<std::wstring> fromReg;
  HKEY h = nullptr;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kSchedulerReposPath, 0, KEY_READ, &h) == ERROR_SUCCESS) {
    wchar_t buf[32768] = {};
    DWORD type = 0, cb = sizeof(buf);
    if (RegQueryValueExW(h, L"Repos", nullptr, &type, (BYTE*)buf, &cb) == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ)) {
      std::wistringstream in(buf);
      std::wstring line;
      while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == L'\r' || line.back() == L'\n' || line.back() == L' ' || line.back() == L'\t')) line.pop_back();
        while (!line.empty() && (line.front() == L' ' || line.front() == L'\t')) line.erase(0, 1);
        if (!line.empty()) fromReg.insert(normalize_repo_path(line));
      }
    }
    RegCloseKey(h);
  }
  g_knownScheduleRepos = std::move(fromReg);
}

static void save_known_schedule_repos_locked() {
  HKEY hScheduler = nullptr;
  if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Scheduler", 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr, &hScheduler, nullptr) != ERROR_SUCCESS) return;
  RegCloseKey(hScheduler);
  std::ostringstream o;
  for (const auto& repo : g_knownScheduleRepos) {
    o << narrow_utf8(repo) << "\n";
  }
  set_registry_string(HKEY_LOCAL_MACHINE, kSchedulerReposPath, L"Repos", o.str());
}

// Persisted per-plan last-run state. Without this the in-memory g_lastScheduleRun
// is lost on every service restart, after which scheduler_status reports "never"
// and the GUI plan list falls back to the repo's bsafe.bst record - which is
// stale (showing the previous success) for a watchdog-killed run. Persisting the
// state keeps the agent's view of the last result truthful across restarts and
// upgrades. Stored in HKLM\SOFTWARE\bsafe\Scheduler\RunState as one record per
// line, fields separated by the unit-separator (0x1f) so repo paths and error
// text cannot collide with the delimiter.
static const wchar_t* kSchedulerRunStatePath = L"SOFTWARE\\bsafe\\Scheduler";

static std::string sanitize_runstate_field(std::string s) {
  for (char& c : s) {
    if (c == '\r' || c == '\n' || c == '\x1f') c = ' ';
  }
  if (s.size() > 800) s = s.substr(0, 800);
  return s;
}

static void save_schedule_run_state() {
  std::ostringstream o;
  {
    std::lock_guard<std::mutex> lock(g_schedulerMtx);
    for (const auto& kv : g_lastScheduleRun) {
      // Do not persist transient "running" rows; they are meaningless after a
      // restart and would otherwise mask the previous terminal result.
      if (kv.second.lastResult == "running" || kv.second.lastResult.empty()) continue;
      o << sanitize_runstate_field(kv.first) << '\x1f'
        << sanitize_runstate_field(kv.second.lastResult) << '\x1f'
        << kv.second.lastExitCode << '\x1f'
        << sanitize_runstate_field(kv.second.lastRunUtc) << '\x1f'
        << sanitize_runstate_field(kv.second.lastError) << '\n';
    }
  }
  HKEY h = nullptr;
  if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, kSchedulerRunStatePath, 0, nullptr, REG_OPTION_NON_VOLATILE,
                      KEY_WRITE, nullptr, &h, nullptr) != ERROR_SUCCESS)
    return;
  RegCloseKey(h);
  set_registry_string(HKEY_LOCAL_MACHINE, kSchedulerRunStatePath, L"RunState", o.str());
}

static void load_schedule_run_state() {
  const std::string blob =
      get_registry_string(HKEY_LOCAL_MACHINE, kSchedulerRunStatePath, L"RunState", "");
  if (blob.empty()) return;
  std::lock_guard<std::mutex> lock(g_schedulerMtx);
  std::istringstream in(blob);
  std::string line;
  while (std::getline(in, line)) {
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
    if (line.empty()) continue;
    std::vector<std::string> f;
    size_t start = 0;
    for (;;) {
      size_t sep = line.find('\x1f', start);
      if (sep == std::string::npos) {
        f.push_back(line.substr(start));
        break;
      }
      f.push_back(line.substr(start, sep - start));
      start = sep + 1;
    }
    if (f.size() < 4) continue;
    ScheduleRunState rs;
    rs.lastResult = f[1];
    try {
      rs.lastExitCode = std::stoi(f[2]);
    } catch (...) {
      rs.lastExitCode = 0;
    }
    rs.lastRunUtc = f[3];
    rs.lastError = f.size() > 4 ? f[4] : "";
    if (!f[0].empty()) g_lastScheduleRun[f[0]] = rs;
  }
}

static std::wstring normalize_repo_path(std::wstring path) {
  while (path.size() > 1 && (path.back() == L'\\' || path.back() == L'/')) path.pop_back();
  return path;
}

static void remember_schedule_repo(const std::wstring& repo) {
  if (repo.empty()) return;
  std::wstring norm = normalize_repo_path(repo);
  if (norm.empty()) return;
  std::lock_guard<std::mutex> lock(g_schedulerMtx);
  if (g_knownScheduleRepos.insert(norm).second) {
    save_known_schedule_repos_locked();
  }
}

static void forget_schedule_repo(const std::wstring& repo) {
  if (repo.empty()) return;
  std::wstring norm = normalize_repo_path(repo);
  if (norm.empty()) return;
  const std::string prefix = narrow_utf8(norm) + "|";
  std::lock_guard<std::mutex> lock(g_schedulerMtx);
  const size_t erased = g_knownScheduleRepos.erase(norm);
  for (auto it = g_lastScheduleFireMinute.begin(); it != g_lastScheduleFireMinute.end();) {
    if (it->first.rfind(prefix, 0) == 0) it = g_lastScheduleFireMinute.erase(it);
    else ++it;
  }
  for (auto it = g_lastScheduleRun.begin(); it != g_lastScheduleRun.end();) {
    if (it->first.rfind(prefix, 0) == 0) it = g_lastScheduleRun.erase(it);
    else ++it;
  }
  if (erased > 0) save_known_schedule_repos_locked();
}

static std::wstring find_destination_repo_by_name(const std::wstring& name) {
  if (name.empty()) return L"";
  auto r = BsafeCore::ListDestinations();
  if (r.exitCode != 0 || r.output.empty()) return L"";
  std::istringstream in(r.output);
  std::string line;
  while (std::getline(in, line)) {
    line = trim_copy(line);
    if (line.empty()) continue;
    size_t tab = line.find('\t');
    if (tab == std::string::npos || tab + 1 >= line.size()) continue;
    std::wstring n = widen_utf8(trim_copy(line.substr(0, tab)));
    std::wstring p = widen_utf8(trim_copy(line.substr(tab + 1)));
    if (!_wcsicmp(n.c_str(), name.c_str())) return p;
  }
  return L"";
}

static void ipc_read_unc_creds(const BsafeIpc::Message& req, std::wstring& outUser, std::wstring& outPass) {
  outUser = widen_utf8(BsafeIpc::get(req, "unc_user"));
  outPass = widen_utf8(BsafeIpc::get(req, "unc_password"));
}

static void ipc_resolve_unc_creds(const BsafeIpc::Message& req, const std::wstring& repo, std::wstring& outUser,
                                  std::wstring& outPass) {
  std::wstring u, p;
  ipc_read_unc_creds(req, u, p);
  BsafeCore::ResolveUncCredentials(repo, u, p, widen_utf8(BsafeIpc::get(req, "destination")), outUser, outPass);
}

static bool ipc_path_is_unc(const std::wstring& p) { return p.size() >= 2 && p[0] == L'\\' && p[1] == L'\\'; }

// \\\\server\\share from a UNC repo path (same semantics as bsafe UncShareRoot).
static std::wstring unc_share_root_from_repo(const std::wstring& repo) {
  if (repo.size() < 3 || repo[0] != L'\\' || repo[1] != L'\\') return L"";
  const size_t afterHost = repo.find(L'\\', 2);
  if (afterHost == std::wstring::npos) return L"";
  const size_t afterShare = repo.find(L'\\', afterHost + 1);
  if (afterShare == std::wstring::npos) return repo;
  return repo.substr(0, afterShare);
}

static void append_unc_cli_args(std::vector<std::wstring>& args, const std::wstring& repo,
                                const std::wstring& uncUser, const std::wstring& uncPass) {
  if (uncUser.empty()) return;
  std::wstring root = unc_share_root_from_repo(repo);
  if (root.empty()) return;
  args.push_back(L"--connect");
  args.push_back(std::move(root));
  args.push_back(L"--user");
  args.push_back(uncUser);
  args.push_back(L"--pass");
  args.push_back(uncPass);
}

// BSFRKE1 v1 escrow artifact size (repo_recovery_escrow.cpp).
static constexpr size_t kEscrowFileBytes = 124;

class IpcEscrowTempFile {
 public:
  fs::path path;
  ~IpcEscrowTempFile() {
    std::error_code ec;
    if (!path.empty()) fs::remove(path, ec);
  }
};

static bool ipc_validate_escrow_file_path(const fs::path& p, std::string& err) {
  std::error_code ec;
  if (p.empty() || !fs::is_regular_file(p, ec) || ec) {
    err = "recovery escrow file not found or not readable on the agent";
    return false;
  }
  const auto sz = fs::file_size(p, ec);
  if (ec || sz != kEscrowFileBytes) {
    err = "recovery escrow file must be a BSFRKE1 v1 .bsescrow file (" + std::to_string(kEscrowFileBytes) +
          " bytes)";
    return false;
  }
  return true;
}

static bool ipc_parse_repo_crypto_unlock(const BsafeIpc::Message& req, BsafeCore::RepoCryptoUnlockParams& out,
                                         IpcEscrowTempFile& tempEscrow, std::string& err) {
  out = {};
  out.passwordUtf8 = BsafeIpc::get(req, "password");
  out.recoveryPasswordUtf8 = BsafeIpc::get(req, "recovery_password");
  out.escrowBindingRepoPath = widen_utf8(BsafeIpc::get(req, "escrow_binding_repo_path"));

  const std::string b64 = BsafeIpc::get(req, "recovery_escrow_b64");
  const std::string escPathUtf8 = BsafeIpc::get(req, "recovery_escrow");
  if (!b64.empty()) {
    const std::vector<uint8_t> raw = base64_decode_bytes(b64);
    if (raw.size() != kEscrowFileBytes) {
      err = "recovery_escrow_b64 must decode to a BSFRKE1 v1 escrow file (" + std::to_string(kEscrowFileBytes) +
            " bytes)";
      return false;
    }
    fs::path dir = updater_dir().parent_path() / L"Agent" / L"EscrowUpload";
    std::error_code ec;
    fs::create_directories(dir, ec);
    wchar_t name[64];
    swprintf(name, 64, L"upload_%08x.bsescrow", (unsigned)GetTickCount());
    tempEscrow.path = dir / name;
    {
      std::ofstream f(tempEscrow.path, std::ios::binary | std::ios::trunc);
      if (!f) {
        err = "failed to write uploaded escrow file on the agent";
        tempEscrow.path.clear();
        return false;
      }
      f.write(reinterpret_cast<const char*>(raw.data()), (std::streamsize)raw.size());
      if (!f.good()) {
        err = "failed to write uploaded escrow file on the agent";
        fs::remove(tempEscrow.path, ec);
        tempEscrow.path.clear();
        return false;
      }
    }
    out.escrowFilePath = tempEscrow.path.wstring();
    return true;
  }
  if (!escPathUtf8.empty()) {
    out.escrowFilePath = widen_utf8(escPathUtf8);
    return ipc_validate_escrow_file_path(fs::path(out.escrowFilePath), err);
  }
  return true;
}

static void append_escrow_cli_args(std::vector<std::wstring>& args, const BsafeCore::RepoCryptoUnlockParams& crypto) {
  if (crypto.escrowFilePath.empty()) return;
  args.push_back(L"--recovery-escrow");
  args.push_back(crypto.escrowFilePath);
  std::string rpw = crypto.recoveryPasswordUtf8;
  if (rpw.empty()) rpw = crypto.passwordUtf8;
  if (!rpw.empty()) {
    args.push_back(L"--recovery-password");
    args.push_back(widen_utf8(rpw));
  }
  if (!crypto.escrowBindingRepoPath.empty()) {
    args.push_back(L"--escrow-binding-repo-path");
    args.push_back(crypto.escrowBindingRepoPath);
  }
}

static void append_repo_crypto_cli_args(std::vector<std::wstring>& args, const std::wstring& repo,
                                        const BsafeCore::RepoCryptoUnlockParams& crypto) {
  append_escrow_cli_args(args, crypto);
  if (!crypto.escrowFilePath.empty()) return;
  if (!crypto.passwordUtf8.empty()) {
    args.push_back(L"--password");
    args.push_back(widen_utf8(crypto.passwordUtf8));
    return;
  }
  if (BsafeCore::RepoHasEncryptionMarker(repo)) {
    std::wstring storedPw;
    if (BsafeCore::GetRepoEncryptPassword(repo, storedPw) && !storedPw.empty()) {
      args.push_back(L"--password");
      args.push_back(std::move(storedPw));
    }
  }
}

static bool parse_hhmm(const std::string& s, int& hh, int& mm) {
  if (s.size() != 5 || s[2] != ':') return false;
  if (!isdigit((unsigned char)s[0]) || !isdigit((unsigned char)s[1]) ||
      !isdigit((unsigned char)s[3]) || !isdigit((unsigned char)s[4])) return false;
  hh = (s[0] - '0') * 10 + (s[1] - '0');
  mm = (s[3] - '0') * 10 + (s[4] - '0');
  return hh >= 0 && hh <= 23 && mm >= 0 && mm <= 59;
}

static std::string utc_weekday_short(const SYSTEMTIME& st) {
  static const char* days[7] = {"sun", "mon", "tue", "wed", "thu", "fri", "sat"};
  return days[(st.wDayOfWeek < 7) ? st.wDayOfWeek : 0];
}

static std::string utc_minute_key(const SYSTEMTIME& st) {
  char b[32];
  snprintf(b, sizeof(b), "%04u-%02u-%02uT%02u:%02uZ",
           (unsigned)st.wYear, (unsigned)st.wMonth, (unsigned)st.wDay,
           (unsigned)st.wHour, (unsigned)st.wMinute);
  return b;
}

static std::string local_minute_key_from_day_and_minute(const SYSTEMTIME& st, int minuteOfDay) {
  if (minuteOfDay < 0) minuteOfDay = 0;
  if (minuteOfDay > (23 * 60 + 59)) minuteOfDay = (23 * 60 + 59);
  char b[40];
  snprintf(b, sizeof(b), "%04u-%02u-%02uT%02d:%02dL",
           (unsigned)st.wYear, (unsigned)st.wMonth, (unsigned)st.wDay,
           minuteOfDay / 60, minuteOfDay % 60);
  return b;
}

static std::string utc_second_key(const SYSTEMTIME& st) {
  char b[40];
  snprintf(b, sizeof(b), "%04u-%02u-%02uT%02u:%02u:%02uZ",
           (unsigned)st.wYear, (unsigned)st.wMonth, (unsigned)st.wDay,
           (unsigned)st.wHour, (unsigned)st.wMinute, (unsigned)st.wSecond);
  return b;
}

static uint64_t to_filetime_u64(const SYSTEMTIME& st) {
  FILETIME ft{};
  if (!SystemTimeToFileTime(&st, &ft)) return 0;
  ULARGE_INTEGER u{};
  u.LowPart = ft.dwLowDateTime;
  u.HighPart = ft.dwHighDateTime;
  return u.QuadPart;
}

static bool from_filetime_u64(uint64_t v, SYSTEMTIME& stOut) {
  ULARGE_INTEGER u{};
  u.QuadPart = v;
  FILETIME ft{};
  ft.dwLowDateTime = u.LowPart;
  ft.dwHighDateTime = u.HighPart;
  return FileTimeToSystemTime(&ft, &stOut) == TRUE;
}

static bool add_days_utc(const SYSTEMTIME& base, int days, SYSTEMTIME& out) {
  const uint64_t ft = to_filetime_u64(base);
  if (ft == 0) return false;
  const uint64_t dayTicks = 24ull * 60ull * 60ull * 10000000ull;
  return from_filetime_u64(ft + (uint64_t)days * dayTicks, out);
}

static bool weekday_index(const std::string& day, int& idx) {
  const std::string d = lower_ascii_copy(trim_copy(day));
  if (d == "sun") { idx = 0; return true; }
  if (d == "mon") { idx = 1; return true; }
  if (d == "tue") { idx = 2; return true; }
  if (d == "wed") { idx = 3; return true; }
  if (d == "thu") { idx = 4; return true; }
  if (d == "fri") { idx = 5; return true; }
  if (d == "sat") { idx = 6; return true; }
  return false;
}

static bool day_in_list(const std::string& dayList, const std::string& today) {
  if (dayList.empty() || dayList == "daily") return true;
  std::istringstream in(dayList);
  std::string d;
  while (std::getline(in, d, ',')) {
    d = trim_copy(lower_ascii_copy(d));
    if (d == today) return true;
  }
  return false;
}

static bool parse_window(const std::string& window, int& startMin, int& endMin) {
  size_t dash = window.find('-');
  if (dash == std::string::npos) return false;
  int sh = 0, sm = 0, eh = 0, em = 0;
  if (!parse_hhmm(trim_copy(window.substr(0, dash)), sh, sm)) return false;
  if (!parse_hhmm(trim_copy(window.substr(dash + 1)), eh, em)) return false;
  startMin = sh * 60 + sm;
  endMin = eh * 60 + em;
  return true;
}

static bool compute_next_run_utc(const std::string& modeIn, const std::string& timeSpecIn, const SYSTEMTIME& nowUtc, std::string& outIso) {
  outIso.clear();
  const std::string mode = lower_ascii_copy(trim_copy(modeIn));
  const std::string spec = lower_ascii_copy(trim_copy(timeSpecIn));
  int hh = 0, mm = 0;
  SYSTEMTIME candidate = nowUtc;
  candidate.wSecond = 0;
  candidate.wMilliseconds = 0;

  if (mode == "daily") {
    if (!parse_hhmm(spec, hh, mm)) return false;
    candidate.wHour = (WORD)hh;
    candidate.wMinute = (WORD)mm;
    if (to_filetime_u64(candidate) <= to_filetime_u64(nowUtc)) {
      SYSTEMTIME next{};
      if (!add_days_utc(candidate, 1, next)) return false;
      candidate = next;
    }
    outIso = utc_second_key(candidate);
    return true;
  }
  if (mode == "weekly") {
    const size_t at = spec.find('@');
    if (at == std::string::npos) return false;
    const std::string day = trim_copy(spec.substr(0, at));
    const std::string hhmm = trim_copy(spec.substr(at + 1));
    if (!parse_hhmm(hhmm, hh, mm)) return false;
    int targetDow = 0;
    if (!weekday_index(day, targetDow)) return false;
    const int nowDow = (nowUtc.wDayOfWeek <= 6) ? (int)nowUtc.wDayOfWeek : 0;
    int deltaDays = (targetDow - nowDow + 7) % 7;
    SYSTEMTIME dayCandidate{};
    if (!add_days_utc(candidate, deltaDays, dayCandidate)) return false;
    dayCandidate.wHour = (WORD)hh;
    dayCandidate.wMinute = (WORD)mm;
    dayCandidate.wSecond = 0;
    dayCandidate.wMilliseconds = 0;
    if (to_filetime_u64(dayCandidate) <= to_filetime_u64(nowUtc)) {
      SYSTEMTIME next{};
      if (!add_days_utc(dayCandidate, 7, next)) return false;
      dayCandidate = next;
    }
    outIso = utc_second_key(dayCandidate);
    return true;
  }
  if (mode == "custom") {
    size_t at1 = spec.find('@');
    if (at1 == std::string::npos) return false;
    size_t at2 = spec.find('@', at1 + 1);
    if (at2 == std::string::npos) return false;
    std::string daysStr = trim_copy(spec.substr(0, at1));
    std::string interval = trim_copy(spec.substr(at1 + 1, at2 - (at1 + 1)));
    std::string window = trim_copy(spec.substr(at2 + 1));
    int startMin = 0, endMin = 0;
    if (!parse_window(window, startMin, endMin)) return false;
    int nowMin = nowUtc.wHour * 60 + nowUtc.wMinute;
    SYSTEMTIME next = nowUtc;
    next.wSecond = 0;
    next.wMilliseconds = 0;
    next.wMinute = (WORD)(startMin % 60);
    next.wHour = (WORD)(startMin / 60);
    if (nowMin >= endMin) {
      SYSTEMTIME tomorrow{};
      if (!add_days_utc(next, 1, tomorrow)) return false;
      next = tomorrow;
    } else if (nowMin < startMin) {
      // before window today
    } else {
      std::string iv = lower_ascii_copy(interval);
      if (iv != "24h" && iv != "once" && iv.size() >= 2 && iv[iv.size() - 1] == 'h') {
        int intervalHours = 0;
        try { intervalHours = std::stoi(iv.substr(0, iv.size() - 1)); } catch (...) {}
        if (intervalHours > 0 && intervalHours <= 24) {
          int minutesFromStart = nowMin - startMin;
          int nextOffset = ((minutesFromStart / (intervalHours * 60)) + 1) * (intervalHours * 60);
          if (nextOffset + startMin <= endMin) {
            int nextMin = startMin + nextOffset;
            next.wMinute = (WORD)(nextMin % 60);
            next.wHour = (WORD)(nextMin / 60);
          } else {
            SYSTEMTIME tomorrow{};
            next.wMinute = (WORD)(startMin % 60);
            next.wHour = (WORD)(startMin / 60);
            if (!add_days_utc(next, 1, tomorrow)) return false;
            next = tomorrow;
          }
        }
      }
    }
    for (int skip = 0; skip < 8; skip++) {
      SYSTEMTIME cand{};
      if (skip == 0) cand = next;
      else if (!add_days_utc(next, skip, cand)) break;
      if (day_in_list(daysStr, utc_weekday_short(cand))) {
        outIso = utc_second_key(cand);
        return true;
      }
    }
    outIso = utc_second_key(next);
    return true;
  }
  return false;
}

static std::string schedule_plan_key(const ScheduledPlan& p) {
  return narrow_utf8(p.repo) + "|" + p.name;
}

static std::string schedule_plan_key(const std::wstring& repo, const std::string& name) {
  return narrow_utf8(repo) + "|" + name;
}

static constexpr int kSchedulerCatchupMinutesDefault = 5;
static constexpr int kSchedulerCatchupMinutesMin = 0;
static constexpr int kSchedulerCatchupMinutesMax = 30;

static int get_scheduler_catchup_minutes() {
  int v = get_registry_int(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"SchedulerCatchupMinutes",
                           kSchedulerCatchupMinutesDefault);
  if (v < kSchedulerCatchupMinutesMin) v = kSchedulerCatchupMinutesMin;
  if (v > kSchedulerCatchupMinutesMax) v = kSchedulerCatchupMinutesMax;
  return v;
}

static bool get_due_schedule_slot(const std::string& modeIn, const std::string& timeSpecIn, const SYSTEMTIME& nowLocal,
                                  int catchupMinutes, std::string& outSlotKey, bool& outExactMinute) {
  outSlotKey.clear();
  outExactMinute = false;
  const std::string mode = lower_ascii_copy(trim_copy(modeIn));
  const std::string timeSpec = lower_ascii_copy(trim_copy(timeSpecIn));
  const int nowMin = nowLocal.wHour * 60 + nowLocal.wMinute;
  int hh = 0, mm = 0;

  if (mode == "daily") {
    if (!parse_hhmm(timeSpec, hh, mm)) return false;
    const int dueMin = hh * 60 + mm;
    if (nowMin < dueMin) return false;
    const int delta = nowMin - dueMin;
    if (delta > catchupMinutes) return false;
    outExactMinute = (delta == 0);
    outSlotKey = local_minute_key_from_day_and_minute(nowLocal, dueMin);
    return true;
  }

  if (mode == "weekly") {
    size_t at = timeSpec.find('@');
    if (at == std::string::npos) return false;
    std::string day = trim_copy(timeSpec.substr(0, at));
    std::string hhmm = trim_copy(timeSpec.substr(at + 1));
    if (day != utc_weekday_short(nowLocal)) return false;
    if (!parse_hhmm(hhmm, hh, mm)) return false;
    const int dueMin = hh * 60 + mm;
    if (nowMin < dueMin) return false;
    const int delta = nowMin - dueMin;
    if (delta > catchupMinutes) return false;
    outExactMinute = (delta == 0);
    outSlotKey = local_minute_key_from_day_and_minute(nowLocal, dueMin);
    return true;
  }

  if (mode == "custom") {
    size_t at1 = timeSpec.find('@');
    if (at1 == std::string::npos) return false;
    size_t at2 = timeSpec.find('@', at1 + 1);
    if (at2 == std::string::npos) return false;
    std::string days = trim_copy(timeSpec.substr(0, at1));
    std::string interval = trim_copy(timeSpec.substr(at1 + 1, at2 - (at1 + 1)));
    std::string window = trim_copy(timeSpec.substr(at2 + 1));
    if (!day_in_list(days, utc_weekday_short(nowLocal))) return false;
    int startMin = 0, endMin = 0;
    if (!parse_window(window, startMin, endMin)) return false;
    if (nowMin < startMin || nowMin > endMin) return false;

    int dueMin = startMin;
    std::string iv = lower_ascii_copy(interval);
    if (iv != "24h" && iv != "once") {
      int intervalHours = 0;
      if (iv.size() >= 2 && iv[iv.size() - 1] == 'h') {
        try { intervalHours = std::stoi(iv.substr(0, iv.size() - 1)); } catch (...) { return false; }
      }
      if (intervalHours <= 0 || intervalHours > 24) return false;
      const int stepMin = intervalHours * 60;
      const int minutesFromStart = nowMin - startMin;
      const int dueOffset = (minutesFromStart / stepMin) * stepMin;
      dueMin = startMin + dueOffset;
      if (dueMin > endMin) return false;
    }

    if (nowMin < dueMin) return false;
    const int delta = nowMin - dueMin;
    if (delta > catchupMinutes) return false;
    outExactMinute = (delta == 0);
    outSlotKey = local_minute_key_from_day_and_minute(nowLocal, dueMin);
    return true;
  }

  return false;
}

static std::vector<std::wstring> collect_destination_repos() {
  std::vector<std::wstring> repos;
  auto r = BsafeCore::ListDestinations();
  if (r.exitCode != 0) return repos;
  std::istringstream in(r.output);
  std::string line;
  while (std::getline(in, line)) {
    line = trim_copy(line);
    if (line.empty()) continue;
    size_t tab = line.find('\t');
    if (tab == std::string::npos || tab + 1 >= line.size()) continue;
    std::string repo = trim_copy(line.substr(tab + 1));
    if (!repo.empty()) repos.push_back(widen_utf8(repo));
  }
  return repos;
}

static std::vector<ScheduledPlan> list_scheduled_plans_for_repo(const std::wstring& repo) {
  std::vector<ScheduledPlan> out;
  if (!BsafeCore::EnsureRepoConnected(repo)) {
    append_audit_log("scheduler: repo unreachable " + narrow_utf8(repo) + " (UNC/network); no plans run", BsafeStructuredLog::Level::Warn);
    return out;
  }
  auto r = BsafeCore::PlanList(repo);
  if (r.exitCode != 0) {
    append_audit_log("scheduler: plan-list exit " + std::to_string(r.exitCode) + " repo=" + narrow_utf8(repo), BsafeStructuredLog::Level::Warn);
    return out;
  }
  std::istringstream in(r.output);
  std::string line;
  while (std::getline(in, line)) {
    line = trim_copy(line);
    if (line.empty()) continue;
    std::istringstream ls(line);
    std::string token;
    ScheduledPlan p;
    p.repo = repo;
    bool first = true;
    while (std::getline(ls, token, '\t')) {
      token = trim_copy(token);
      if (first) {
        p.name = token;
        first = false;
      } else if (token.rfind("schedule=", 0) == 0) {
        p.mode = token.substr(9);
      } else if (token.rfind("time=", 0) == 0) {
        p.timeSpec = token.substr(5);
      }
    }
    p.mode = lower_ascii_copy(trim_copy(p.mode));
    p.timeSpec = lower_ascii_copy(trim_copy(p.timeSpec));
    if (!p.name.empty() && p.mode != "none" && !p.timeSpec.empty()) out.push_back(std::move(p));
  }
  return out;
}

static bool run_scheduled_plan(const ScheduledPlan& p);

// Audit W10.1: regression coverage for the scheduler arithmetic. The audit
// flagged "scheduler uses GetLocalTime, no DST or sleep/resume regression
// tests" and the only protection we had was that the scheduler is exercised
// every time a customer runs a plan, which fails closed (no run) rather than
// loud (visible test break). This self-test runs deterministic SYSTEMTIME
// inputs through the same compute_next_run_utc / get_due_schedule_slot
// helpers the live scheduler uses, so a future refactor that quietly breaks
// the catch-up window (e.g. flipping > to >= on the delta check) trips a
// CI red light. It does not cover the live "machine wakes from sleep" path
// because that requires an actual suspend/resume cycle; the bsafe.exe CLI
// already records the activity timestamp in audit_log so an operator can
// see whether the run happened, and the registry knob
// SchedulerCatchupMinutes lets them widen the window if their workload
// genuinely needs it.
//
// Returns 0 on success, 1 on first failed assertion (with a message
// printed to stderr including which case failed and the actual values).
// Designed to be run via `bsafe_service.exe --self-test-scheduler` from
// CI; a developer can also run it locally before touching anything in
// the schedule helpers.
static int run_scheduler_self_test() {
  int failures = 0;
  auto fail = [&](const char* tag, const std::string& detail) {
    std::cerr << "[scheduler self-test] FAIL " << tag << ": " << detail << "\n";
    ++failures;
  };

  auto mk_utc = [](WORD y, WORD mo, WORD d, WORD h, WORD m, WORD s, WORD dow) {
    SYSTEMTIME st{};
    st.wYear = y; st.wMonth = mo; st.wDay = d;
    st.wHour = h; st.wMinute = m; st.wSecond = s;
    st.wDayOfWeek = dow;
    return st;
  };

  // ---- compute_next_run_utc: daily ----------------------------------
  // 1) "now is before today's slot" -> next run is today at slot.
  {
    SYSTEMTIME now = mk_utc(2026, 4, 27, 1, 30, 0, 1 /* Mon */);
    std::string outIso;
    bool ok = compute_next_run_utc("daily", "02:30", now, outIso);
    if (!ok || outIso != "2026-04-27T02:30:00Z")
      fail("daily-before", "got ok=" + std::string(ok ? "true" : "false") + " iso=" + outIso);
  }
  // 2) "now is exactly at slot" -> still treated as <= now, so next is tomorrow.
  //    This matters for the dashboard preview: when a plan just fired we want
  //    the "next run" UI to say "tomorrow", not the slot we are currently in.
  {
    SYSTEMTIME now = mk_utc(2026, 4, 27, 2, 30, 0, 1);
    std::string outIso;
    bool ok = compute_next_run_utc("daily", "02:30", now, outIso);
    if (!ok || outIso != "2026-04-28T02:30:00Z")
      fail("daily-equal", "iso=" + outIso);
  }
  // 3) "now is after today's slot" -> next is tomorrow.
  {
    SYSTEMTIME now = mk_utc(2026, 4, 27, 14, 0, 0, 1);
    std::string outIso;
    bool ok = compute_next_run_utc("daily", "02:30", now, outIso);
    if (!ok || outIso != "2026-04-28T02:30:00Z")
      fail("daily-after", "iso=" + outIso);
  }
  // 4) Month rollover: 30 April 23:00 + daily@02:30 -> 1 May 02:30.
  {
    SYSTEMTIME now = mk_utc(2026, 4, 30, 23, 0, 0, 4);
    std::string outIso;
    bool ok = compute_next_run_utc("daily", "02:30", now, outIso);
    if (!ok || outIso != "2026-05-01T02:30:00Z")
      fail("daily-month-rollover", "iso=" + outIso);
  }

  // ---- compute_next_run_utc: weekly ---------------------------------
  // Wednesday now, mon@03:00 -> next Monday.
  {
    SYSTEMTIME now = mk_utc(2026, 4, 29, 10, 0, 0, 3 /* Wed */);
    std::string outIso;
    bool ok = compute_next_run_utc("weekly", "mon@03:00", now, outIso);
    if (!ok || outIso != "2026-05-04T03:00:00Z")
      fail("weekly-wed-to-next-mon", "iso=" + outIso);
  }
  // Same day before slot.
  {
    SYSTEMTIME now = mk_utc(2026, 5, 4, 1, 0, 0, 1 /* Mon */);
    std::string outIso;
    bool ok = compute_next_run_utc("weekly", "mon@03:00", now, outIso);
    if (!ok || outIso != "2026-05-04T03:00:00Z")
      fail("weekly-mon-before", "iso=" + outIso);
  }

  // ---- get_due_schedule_slot: daily catch-up window ------------------
  // We feed the helper a synthetic "local now" because that is what the
  // live loop does. Catch-up window = 5 minutes.
  // NOTE: get_due_schedule_slot reads a registry knob at call time, but
  // the catch-up minutes is passed in explicitly, so this exercises the
  // arithmetic without registry side effects.
  {
    SYSTEMTIME now = mk_utc(2026, 4, 27, 14, 30, 0, 1);
    std::string slot; bool exact = false;
    bool due = get_due_schedule_slot("daily", "14:30", now, /*catchup=*/5, slot, exact);
    if (!due || !exact) fail("due-exact", "due=" + std::string(due ? "1" : "0") + " exact=" + std::string(exact ? "1" : "0"));
  }
  {
    // 4 minutes late, inside catch-up window: should still fire.
    SYSTEMTIME now = mk_utc(2026, 4, 27, 14, 34, 0, 1);
    std::string slot; bool exact = false;
    bool due = get_due_schedule_slot("daily", "14:30", now, 5, slot, exact);
    if (!due || exact) fail("due-late-inside-window", "due=" + std::string(due ? "1" : "0"));
  }
  {
    // 6 minutes late, outside catch-up window: must NOT fire (historical
    // bug we are guarding against was a stale plan firing minutes-to-hours
    // after the wallclock moved past the slot, e.g. after a long suspend).
    SYSTEMTIME now = mk_utc(2026, 4, 27, 14, 36, 0, 1);
    std::string slot; bool exact = false;
    bool due = get_due_schedule_slot("daily", "14:30", now, 5, slot, exact);
    if (due) fail("due-late-outside-window", "should not fire");
  }
  {
    // Before slot.
    SYSTEMTIME now = mk_utc(2026, 4, 27, 14, 25, 0, 1);
    std::string slot; bool exact = false;
    bool due = get_due_schedule_slot("daily", "14:30", now, 5, slot, exact);
    if (due) fail("due-before-slot", "should not fire");
  }
  {
    // Long miss (1h late): must NOT fire even with the maximum catch-up
    // (30). Customers who hibernate over a daily slot get a missed run,
    // by design; the activity log records it.
    SYSTEMTIME now = mk_utc(2026, 4, 27, 15, 30, 0, 1);
    std::string slot; bool exact = false;
    bool due = get_due_schedule_slot("daily", "14:30", now, 30, slot, exact);
    if (due) fail("due-long-miss", "1h late should not fire");
  }

  // ---- get_due_schedule_slot: weekly day mismatch --------------------
  {
    // mon@14:30 evaluated on a Tuesday at the same wallclock minute.
    SYSTEMTIME now = mk_utc(2026, 4, 28, 14, 30, 0, 2 /* Tue */);
    std::string slot; bool exact = false;
    bool due = get_due_schedule_slot("weekly", "mon@14:30", now, 5, slot, exact);
    if (due) fail("weekly-wrong-day", "Tue should not satisfy mon@");
  }

  if (failures == 0) {
    std::cout << "[scheduler self-test] OK\n";
  } else {
    std::cerr << "[scheduler self-test] " << failures << " failure(s)\n";
  }
  return failures == 0 ? 0 : 1;
}

// Arm (or cancel) the global wake timer so the system resumes from sleep or
// hibernate in time for the next scheduled backup.
// nextRunFt is an absolute UTC FILETIME (100-ns intervals since Jan 1 1601).
// Pass 0 to cancel any pending wake alarm.
static void update_wake_timer(ULONGLONG nextRunFt) {
  if (!g_wakeTimer) return;
  if (nextRunFt == 0) {
    CancelWaitableTimer(g_wakeTimer);
    return;
  }
  // Wake 60 s before the scheduled slot so the system is fully resumed by start time.
  constexpr ULONGLONG k60Sec = 60ULL * 10'000'000ULL;
  const ULONGLONG wakeAt = (nextRunFt > k60Sec) ? (nextRunFt - k60Sec) : nextRunFt;
  LARGE_INTEGER li;
  li.QuadPart = static_cast<LONGLONG>(wakeAt); // positive = absolute FILETIME
  // fResume=TRUE: this is a wake timer; the system resumes from sleep/hibernate when it fires.
  if (!SetWaitableTimer(g_wakeTimer, &li, 0, nullptr, nullptr, TRUE)) {
    append_audit_log("scheduler: SetWaitableTimer (wake) failed err=" + std::to_string(GetLastError()),
                     BsafeStructuredLog::Level::Warn);
  }
}

static void scheduler_loop() {
  while (!g_stopping.load()) {
    try {
      // Reload repos from file so schedules set via bsafe.exe (GUI/CLI) are picked up without restarting the service.
      load_known_schedule_repos();

      // Schedule evaluation uses LOCAL time so "2 PM" in the GUI runs at 2 PM on this machine. Stored window is local.
      //
      // Audit W10.1 / 3.1 P2: DST and sleep/resume behaviour, made explicit:
      //
      //   * Spring-forward (e.g. Australia 2026-10-04 02:00 -> 03:00):
      //     a daily plan scheduled for 02:30 cannot run, because 02:30
      //     local does not exist on that date. The next run fires the
      //     following day at 02:30 local. We do NOT auto-shift to 03:30
      //     to "make up" the missed slot; doing so would surprise
      //     customers whose plan was deliberately scheduled outside
      //     business hours.
      //   * Fall-back (e.g. 2026-04-05 03:00 -> 02:00):
      //     a daily plan scheduled for 02:30 fires twice in wallclock
      //     terms. local_minute_key_from_day_and_minute() builds the slot
      //     key from (year, month, day, hh:mm) WITHOUT a UTC offset, so
      //     both 02:30 occurrences look identical and the second one is
      //     suppressed by the g_lastScheduleRun de-duper. Customers who
      //     genuinely need the second pass should use the "custom" mode
      //     with a window that spans the duplicated hour.
      //   * Suspend over a slot:
      //     get_due_schedule_slot's catch-up window (registry
      //     SchedulerCatchupMinutes, default 5, max 30) covers a brief
      //     resume gap. A laptop that hibernates for hours misses the
      //     run; the activity log records the miss and the customer can
      //     either widen SchedulerCatchupMinutes or schedule outside
      //     hibernation hours. We deliberately do not auto-fire stale
      //     missed runs because customers using the scheduler for tape
      //     rotation expect "fired during overnight window" not "fired
      //     when I logged in next morning".
      //
      // The compute_next_run_utc / get_due_schedule_slot helpers are
      // exercised end-to-end by `bsafe_service.exe --self-test-scheduler`
      // (covered in CI by ManagerHttpSmokeTests-adjacent BuildIntegrity
      // suite).
      SYSTEMTIME nowLocal{};
      GetLocalTime(&nowLocal);
      const int catchupMinutes = get_scheduler_catchup_minutes();
      std::set<std::wstring> repos;
      {
        std::lock_guard<std::mutex> lock(g_schedulerMtx);
        repos.insert(g_knownScheduleRepos.begin(), g_knownScheduleRepos.end());
      }
      for (const auto& r : collect_destination_repos()) repos.insert(r);

      // Track the earliest future backup time so we can arm a wake timer.
      ULONGLONG earliestNextFt = 0;

      for (const auto& repo : repos) {
        if (repo.empty()) continue;
        for (const auto& p : list_scheduled_plans_for_repo(repo)) {
          // For every plan (due or not) compute its next run and keep the minimum
          // across all plans; this is used to arm the wake timer below.
          {
            std::string nextIso;
            if (compute_next_run_utc(p.mode, p.timeSpec, nowLocal, nextIso)) {
              // compute_next_run_utc returns local time encoded as ISO; convert to UTC FILETIME.
              SYSTEMTIME nextLocal{};
              if (sscanf_s(nextIso.c_str(), "%4hu-%2hu-%2huT%2hu:%2hu:%2huZ",
                           &nextLocal.wYear, &nextLocal.wMonth, &nextLocal.wDay,
                           &nextLocal.wHour, &nextLocal.wMinute, &nextLocal.wSecond) == 6) {
                SYSTEMTIME nextUtc{};
                FILETIME ft{};
                if (TzSpecificLocalTimeToSystemTime(nullptr, &nextLocal, &nextUtc) &&
                    SystemTimeToFileTime(&nextUtc, &ft)) {
                  const ULONGLONG val =
                      (static_cast<ULONGLONG>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
                  if (earliestNextFt == 0 || val < earliestNextFt) earliestNextFt = val;
                }
              }
            }
          }

          std::string dueSlotKey;
          bool exactMinute = false;
          if (!get_due_schedule_slot(p.mode, p.timeSpec, nowLocal, catchupMinutes, dueSlotKey, exactMinute)) continue;
          const std::string planKey = narrow_utf8(p.repo) + "|" + p.name;
          {
            std::lock_guard<std::mutex> lock(g_schedulerMtx);
            auto runIt = g_lastScheduleRun.find(planKey);
            if (runIt != g_lastScheduleRun.end() && runIt->second.lastResult == "running") {
              continue;
            }
            auto it = g_lastScheduleFireMinute.find(planKey);
            if (it != g_lastScheduleFireMinute.end() && it->second == dueSlotKey) continue;
            // Audit H1 (was: TOCTOU between fire-minute stamp and slot
            // reservation). Previously this stamped
            // g_lastScheduleFireMinute = dueSlotKey unconditionally
            // before calling run_scheduled_plan(), which only THEN
            // tried to acquire the exclusive backup slot. If the slot
            // was busy (manual plan_run, remote backup, run_cli) the
            // plan was silently dropped for that minute and never
            // retried, because the next tick would see the stamp and
            // skip the slot the moment it became free. We now leave
            // the stamp unset on the busy-slot path so the next tick
            // re-evaluates and fires once the busy work finishes.
            // The success path stamps below after run_scheduled_plan
            // has actually reserved the slot.
          }
          append_audit_log("scheduler: start plan=" + p.name + " repo=" + narrow_utf8(p.repo) +
                           (exactMinute ? " on-time" : " catch-up"),
                           BsafeStructuredLog::Level::Info);
          if (run_scheduled_plan(p)) {
            std::lock_guard<std::mutex> lock(g_schedulerMtx);
            g_lastScheduleFireMinute[planKey] = dueSlotKey;
          }
          if (g_stopping.load()) break;
        }
        if (g_stopping.load()) break;
      }

      // Arm (or refresh) the system wake timer so the PC resumes from sleep
      // in time for the next scheduled backup.
      update_wake_timer(earliestNextFt);

    } catch (const std::exception& ex) {
      append_audit_log(std::string("scheduler exception: ") + ex.what(), BsafeStructuredLog::Level::Error);
    } catch (...) {
      append_audit_log("scheduler exception: unknown", BsafeStructuredLog::Level::Error);
    }

    for (int i = 0; i < 5 && !g_stopping.load(); ++i) Sleep(1000);
  }
}

static void apply_service_recovery_policy() {
  int enabled = get_registry_int(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ServiceFailureActionsEnabled", 1);
  if (enabled == 0) return;
  int delaySec = get_registry_int(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ServiceFailureRestartDelaySec", 60);
  if (delaySec < 5) delaySec = 5;
  if (delaySec > 3600) delaySec = 3600;

  SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
  if (!scm) return;
  SC_HANDLE svc = OpenServiceW(scm, kServiceName, SERVICE_CHANGE_CONFIG);
  if (!svc) {
    CloseServiceHandle(scm);
    return;
  }

  SC_ACTION acts[3] = {};
  acts[0].Type = SC_ACTION_RESTART;
  acts[0].Delay = (DWORD)(delaySec * 1000);
  acts[1].Type = SC_ACTION_RESTART;
  acts[1].Delay = (DWORD)(delaySec * 1000);
  acts[2].Type = SC_ACTION_RESTART;
  acts[2].Delay = (DWORD)(delaySec * 1000);

  SERVICE_FAILURE_ACTIONSW sfa{};
  sfa.dwResetPeriod = 24 * 60 * 60;
  sfa.cActions = 3;
  sfa.lpsaActions = acts;
  ChangeServiceConfig2W(svc, SERVICE_CONFIG_FAILURE_ACTIONS, &sfa);

  SERVICE_FAILURE_ACTIONS_FLAG flag{};
  flag.fFailureActionsOnNonCrashFailures = FALSE;
  ChangeServiceConfig2W(svc, SERVICE_CONFIG_FAILURE_ACTIONS_FLAG, &flag);

  CloseServiceHandle(svc);
  CloseServiceHandle(scm);
}

static constexpr size_t kMaxRunProcessCapture = 256u * 1024u;
static constexpr size_t kMaxIpcStatusResponseBytes = 64u * 1024u;

static void append_output_capped(std::string* output, const char* p, size_t len) {
  if (!output || len == 0 || output->size() >= kMaxRunProcessCapture) return;
  size_t take = len;
  if (output->size() + take > kMaxRunProcessCapture) take = kMaxRunProcessCapture - output->size();
  output->append(p, take);
}

static int run_process(const std::wstring& exe, const std::wstring& args, DWORD timeoutMs, std::string* output = nullptr) {
  std::wstring cmd = L"\"" + exe + L"\" " + args;
  std::wstring mutableCmd = cmd;
  SECURITY_ATTRIBUTES sa{ sizeof(sa), nullptr, TRUE };
  HANDLE outR = nullptr, outW = nullptr;
  if (!CreatePipe(&outR, &outW, &sa, 0)) return 2;
  if (!SetHandleInformation(outR, HANDLE_FLAG_INHERIT, 0)) {
    CloseHandle(outW);
    CloseHandle(outR);
    return 2;
  }
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  si.hStdOutput = outW;
  si.hStdError = outW;
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(nullptr, &mutableCmd[0], nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
    CloseHandle(outW);
    CloseHandle(outR);
    return 2;
  }
  CloseHandle(outW);
  DWORD wr = WaitForSingleObject(pi.hProcess, timeoutMs);
  if (wr == WAIT_TIMEOUT) {
    TerminateProcess(pi.hProcess, 124);
  }
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  if (output) {
    char buf[2048];
    DWORD n = 0;
    while (ReadFile(outR, buf, sizeof(buf), &n, nullptr) && n > 0) append_output_capped(output, buf, n);
  }
  CloseHandle(outR);
  CloseHandle(pi.hProcess);
  CloseHandle(pi.hThread);
  return (int)code;
}


static bool sha256_file_hex(const fs::path& p, std::string& outHex, std::string& err) {
  outHex.clear();
  BCRYPT_ALG_HANDLE hAlg = nullptr;
  BCRYPT_HASH_HANDLE hHash = nullptr;
  DWORD cbObj = 0, cbRes = 0, cbHash = 0;
  if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) {
    err = "BCryptOpenAlgorithmProvider failed";
    return false;
  }
  if (BCryptGetProperty(hAlg, BCRYPT_OBJECT_LENGTH, (PUCHAR)&cbObj, sizeof(cbObj), &cbRes, 0) < 0 ||
      BCryptGetProperty(hAlg, BCRYPT_HASH_LENGTH, (PUCHAR)&cbHash, sizeof(cbHash), &cbRes, 0) < 0) {
    BCryptCloseAlgorithmProvider(hAlg, 0);
    err = "BCryptGetProperty failed";
    return false;
  }
  std::vector<unsigned char> obj(cbObj), digest(cbHash);
  if (BCryptCreateHash(hAlg, &hHash, obj.data(), (ULONG)obj.size(), nullptr, 0, 0) < 0) {
    BCryptCloseAlgorithmProvider(hAlg, 0);
    err = "BCryptCreateHash failed";
    return false;
  }
  std::ifstream f(p, std::ios::binary);
  if (!f.good()) {
    BCryptDestroyHash(hHash);
    BCryptCloseAlgorithmProvider(hAlg, 0);
    err = "Could not open file for hash";
    return false;
  }
  char buf[8192];
  while (f.good()) {
    f.read(buf, sizeof(buf));
    auto n = (ULONG)f.gcount();
    if (n > 0 && BCryptHashData(hHash, (PUCHAR)buf, n, 0) < 0) {
      BCryptDestroyHash(hHash);
      BCryptCloseAlgorithmProvider(hAlg, 0);
      err = "BCryptHashData failed";
      return false;
    }
  }
  if (BCryptFinishHash(hHash, digest.data(), (ULONG)digest.size(), 0) < 0) {
    BCryptDestroyHash(hHash);
    BCryptCloseAlgorithmProvider(hAlg, 0);
    err = "BCryptFinishHash failed";
    return false;
  }
  std::ostringstream o;
  for (unsigned char b : digest) o << std::hex << std::setw(2) << std::setfill('0') << (unsigned)b;
  outHex = o.str();
  BCryptDestroyHash(hHash);
  BCryptCloseAlgorithmProvider(hAlg, 0);
  return true;
}

// Verify that a file carries a valid Authenticode signature trusted by the OS certificate store.
// Optionally checks that the signer subject contains `expectedSubject` (e.g. "BSAFE" or your company name).
static bool verify_authenticode(const fs::path& file, std::string& err, const std::string& expectedSubject = "") {
  GUID policyGuid = WINTRUST_ACTION_GENERIC_VERIFY_V2;
  WINTRUST_FILE_INFO fi{};
  fi.cbStruct = sizeof(fi);
  fi.pcwszFilePath = file.c_str();

  WINTRUST_DATA wd{};
  wd.cbStruct = sizeof(wd);
  wd.dwUIChoice = WTD_UI_NONE;
  wd.fdwRevocationChecks = WTD_REVOKE_WHOLECHAIN;
  wd.dwUnionChoice = WTD_CHOICE_FILE;
  wd.pFile = &fi;
  wd.dwStateAction = WTD_STATEACTION_VERIFY;
  wd.dwProvFlags = WTD_SAFER_FLAG;

  LONG status = WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &policyGuid, &wd);

  // Clean up state regardless of result.
  wd.dwStateAction = WTD_STATEACTION_CLOSE;
  WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &policyGuid, &wd);

  if (status != ERROR_SUCCESS) {
    if (status == (LONG)TRUST_E_NOSIGNATURE)
      err = "file is not signed";
    else if (status == (LONG)TRUST_E_SUBJECT_NOT_TRUSTED)
      err = "signature is not trusted";
    else if (status == (LONG)TRUST_E_EXPLICIT_DISTRUST)
      err = "signature is explicitly distrusted";
    else if (status == (LONG)CRYPT_E_SECURITY_SETTINGS)
      err = "blocked by local security settings";
    else
      err = "Authenticode verification failed (0x" + ([&]{
        std::ostringstream o; o << std::hex << (unsigned long)status; return o.str();
      })() + ")";
    return false;
  }

  if (!expectedSubject.empty()) {
    HCERTSTORE hStore = nullptr;
    HCRYPTMSG hMsg = nullptr;
    if (!CryptQueryObject(CERT_QUERY_OBJECT_FILE, file.c_str(),
                          CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED_EMBED,
                          CERT_QUERY_FORMAT_FLAG_BINARY, 0,
                          nullptr, nullptr, nullptr, &hStore, &hMsg, nullptr)) {
      err = "failed to read signer info";
      return false;
    }
    DWORD signerSize = 0;
    CryptMsgGetParam(hMsg, CMSG_SIGNER_INFO_PARAM, 0, nullptr, &signerSize);
    std::vector<BYTE> signerBuf(signerSize);
    bool gotSigner = CryptMsgGetParam(hMsg, CMSG_SIGNER_INFO_PARAM, 0, signerBuf.data(), &signerSize) != FALSE;
    bool subjectOk = false;
    if (gotSigner) {
      auto* si = reinterpret_cast<CMSG_SIGNER_INFO*>(signerBuf.data());
      CERT_INFO ci{};
      ci.Issuer = si->Issuer;
      ci.SerialNumber = si->SerialNumber;
      PCCERT_CONTEXT cert = CertFindCertificateInStore(hStore, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING,
                                                        0, CERT_FIND_SUBJECT_CERT, &ci, nullptr);
      if (cert) {
        char subj[512] = {};
        CertNameToStrA(X509_ASN_ENCODING, &cert->pCertInfo->Subject, CERT_X500_NAME_STR, subj, sizeof(subj));
        std::string subjStr(subj);
        std::string needle = expectedSubject;
        std::transform(subjStr.begin(), subjStr.end(), subjStr.begin(), ::tolower);
        std::transform(needle.begin(), needle.end(), needle.begin(), ::tolower);
        subjectOk = subjStr.find(needle) != std::string::npos;
        CertFreeCertificateContext(cert);
      }
    }
    if (hMsg) CryptMsgClose(hMsg);
    if (hStore) CertCloseStore(hStore, 0);
    if (!subjectOk) {
      err = "signer subject does not match expected value";
      return false;
    }
  }

  return true;
}

// Audit MEDIUM-15: this TU used to carry full copies of `json_field`
// and `json_escape` alongside the canonical implementations in
// bsafe_service_common/json_helpers.h. That meant two slightly
// different implementations could (and did) drift over time. The
// duplicates are gone; we now `using`-pull the shared versions into
// file scope so existing unqualified call sites compile unchanged.
using bsafe::jsonhelp::json_field;

// Delegates to the shared, string-aware implementation in
// bsafe_service_common/json_helpers.h::extract_object_field. See the
// comment there for the substring-injection bug this guards against
// (mirror of bsafe_manager Audit W6.3 / `jget_object`).
static std::string json_field_object(const std::string& json, const std::string& key) {
  return bsafe::jsonhelp::extract_object_field(json, key);
}

static std::vector<std::string> split_tab_fields(const std::string& line) {
  std::vector<std::string> parts;
  size_t i = 0;
  while (i < line.size()) {
    size_t t = line.find('\t', i);
    if (t == std::string::npos) {
      parts.push_back(line.substr(i));
      break;
    }
    parts.push_back(line.substr(i, t - i));
    i = t + 1;
  }
  return parts;
}

static std::string json_unescape(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '\\' && i + 1 < s.size()) {
      char n = s[++i];
      switch (n) {
        case '"':  out.push_back('"');  break;
        case '\\': out.push_back('\\'); break;
        case '/':  out.push_back('/');  break;
        case 'n':  out.push_back('\n'); break;
        case 'r':  out.push_back('\r'); break;
        case 't':  out.push_back('\t'); break;
        case 'b':  out.push_back('\b'); break;
        case 'f':  out.push_back('\f'); break;
        default:   out.push_back(n);    break;
      }
    } else {
      out.push_back(s[i]);
    }
  }
  return out;
}

// Audit MEDIUM-15: pull the canonical escaper from json_helpers.h so
// the in-file static no longer drifts. See the `using bsafe::jsonhelp
// ::json_field;` declaration above for the matching pattern on the
// parse side.
using bsafe::jsonhelp::json_escape;

// Agent UI reads JSON lines from ProgramData\BSAFE\Agent\agent_events.jsonl (shared schema with bsafe_ui AgentEventLog):
// time, level, kind, title, detail, suggestion, repoPath, planName, outputExcerpt.
static std::mutex g_agentUiEventLogMtx;

static fs::path agent_event_log_dir() {
  wchar_t p[MAX_PATH] = {};
  DWORD n = GetEnvironmentVariableW(L"ProgramData", p, MAX_PATH);
  fs::path base = (n > 0) ? fs::path(p) : fs::path(L"C:\\ProgramData");
  base /= L"BSAFE";
  base /= L"Agent";
  std::error_code ec;
  fs::create_directories(base, ec);
  return base;
}

static std::string now_iso_local_time() {
  SYSTEMTIME st{};
  GetLocalTime(&st);
  char buf[64];
  snprintf(buf, sizeof(buf), "%04u-%02u-%02uT%02u:%02u:%02u",
           (unsigned)st.wYear, (unsigned)st.wMonth, (unsigned)st.wDay,
           (unsigned)st.wHour, (unsigned)st.wMinute, (unsigned)st.wSecond);
  return std::string(buf);
}

static std::string agent_activity_kind_for_op(const std::string& op) {
  if (op == "backup") return "Backup";
  if (op == "restore") return "Restore";
  if (op == "gc" || op == "repack") return "Cleanup";
  return "General";
}

static std::string agent_activity_label(const std::string& op) {
  if (op == "backup") return "Backup";
  if (op == "restore") return "Restore";
  if (op == "gc" || op == "repack") return "Cleanup";
  if (op.empty()) return "Operation";
  return std::string(1, (char)std::toupper((unsigned char)op[0])) + op.substr(1);
}

static std::string agent_activity_title(const std::string& op, const std::string& status) {
  const std::string label = agent_activity_label(op);
  if (status == "success") return label + " completed successfully.";
  if (status == "cancelled") return label + " was cancelled.";
  return label + " failed.";
}

static std::string agent_log_tail_excerpt(const std::string& combined, size_t maxLen) {
  if (combined.empty() || maxLen < 8) return {};
  std::string s = trim_copy(combined);
  if (s.size() <= maxLen) return s;
  const char* ell = "...";
  const size_t elln = 3;
  return std::string(ell) + s.substr(s.size() - (maxLen - elln));
}

// Sentinel exit codes from RunBsafeStream / our own backup runner.
static constexpr int kExitCodeWatchdogTimeout = 124;  // service-side watchdog killed bsafe.exe
static constexpr int kExitCodeUserCancelled = 130;

// Backup watchdog thresholds (absolute run time, snapshot stall, no-progress,
// flush-phase stall). Defaults favour slow SMB/NAS weekend backups; override in
// HKLM\SOFTWARE\bsafe\Config:
//   BackupAbsoluteTimeoutHours     (default 168, range 24-336)
//   BackupSnapshotPhaseStallMinutes (default 30, range 5-120)
//   BackupNoProgressKillMinutes    (default 240, range 30-2880)
//   BackupFlushPhaseStallMinutes   (default 360, range 60-2880)
static uint64_t read_registry_uint_clamped(const wchar_t* name, uint64_t def,
                                           uint64_t minVal, uint64_t maxVal) {
  const std::string s =
      trim_copy(get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", name, ""));
  if (s.empty()) return def;
  uint64_t v = 0;
  try {
    v = std::stoull(s);
  } catch (...) {
    return def;
  }
  if (v < minVal) return minVal;
  if (v > maxVal) return maxVal;
  return v;
}

static bsafe::service::WatchdogConfig load_backup_watchdog_config() {
  const uint64_t absH = read_registry_uint_clamped(L"BackupAbsoluteTimeoutHours", 168, 24, 336);
  const uint64_t snapM = read_registry_uint_clamped(L"BackupSnapshotPhaseStallMinutes", 30, 5, 120);
  const uint64_t stallM = read_registry_uint_clamped(L"BackupNoProgressKillMinutes", 240, 30, 2880);
  const uint64_t flushM = read_registry_uint_clamped(L"BackupFlushPhaseStallMinutes", 360, 60, 2880);
  return bsafe::service::WatchdogConfig{
      std::chrono::hours(absH),
      std::chrono::minutes(snapM),
      std::chrono::minutes(stallM),
      std::chrono::minutes(flushM),
  };
}

// Format an integer duration in seconds as "Nh Mm Ss" (skips zero pieces). Used in agent event
// detail to make watchdog timeouts unambiguous ("Backup timed out after 6h 0m 38s").
static std::string format_duration_hms(uint64_t sec) {
  if (sec == 0) return "0s";
  std::ostringstream o;
  uint64_t h = sec / 3600;
  uint64_t m = (sec % 3600) / 60;
  uint64_t s = sec % 60;
  bool any = false;
  if (h) { o << h << "h"; any = true; }
  if (m) { if (any) o << " "; o << m << "m"; any = true; }
  if (s || !any) { if (any) o << " "; o << s << "s"; }
  return o.str();
}

static bool is_watchdog_flush_stall_phase(const std::string& phase) {
  if (phase.empty()) return false;
  if (phase == "seal" || phase == "commit" || phase == "pack_store") return true;
  if (phase.rfind("smb_", 0) == 0) return true;
  return phase.find("flush") != std::string::npos;
}

static void append_agent_ui_activity_jsonl(const std::string& op, const std::string& status, const std::string& lastError,
                                           const std::string& repoPathUtf8, const std::string& planNameUtf8,
                                           const std::string& combinedOutput,
                                           int exitCode, bool timedOut, uint64_t elapsedSec,
                                           const std::string& lastPhase = {}) {
  std::string level = "Info";
  if (status == "success")
    level = "Success";
  else if (status == "cancelled")
    level = "Warning";
  else if (status == "failure" || status == "failed")
    level = "Error";
  const std::string kind = agent_activity_kind_for_op(op);
  const std::string title = agent_activity_title(op, status);

  // Build the operator-facing detail. Order of preference:
  //   1) explicit watchdog timeout (most common gotcha on slow SMB shares)
  //   2) lastError from telemetry / stderr summary
  //   3) blank
  std::string detail;
  const bool failed = (status == "failure" || status == "failed");
  if (failed && (timedOut || exitCode == kExitCodeWatchdogTimeout)) {
    // NOTE: elapsedSec is the engine's total run time, NOT the watchdog
    // threshold. Earlier wording said "watchdog limit (<elapsed>)" which read
    // as if the limit itself were e.g. 60h. Make clear that the run lasted
    // <elapsed> and was then stopped, and which guard fired.
    if (exitCode == kExitCodeWatchdogTimeout) {
      detail = std::string("Backup ran for ") + format_duration_hms(elapsedSec) +
               " and was stopped because it exceeded the maximum allowed run time. "
               "Typical cause: the repository share/network is very slow. "
               "Check repo throughput (SMB/NAS), share credentials, and any antivirus scanning the repo.";
    } else {
      const bool flushStall = is_watchdog_flush_stall_phase(lastPhase);
      const uint64_t stallMin = flushStall
                                    ? read_registry_uint_clamped(L"BackupFlushPhaseStallMinutes", 360, 60, 2880)
                                    : read_registry_uint_clamped(L"BackupNoProgressKillMinutes", 240, 30, 2880);
      detail = std::string("Backup ran for ") + format_duration_hms(elapsedSec) +
               " and was then stopped by the safety watchdog because PROGRESS bytes did not advance for about " +
               std::to_string(stallMin) +
               " minutes" + (flushStall ? " during a slow repository flush/recovery phase" : " (stalled)") +
               ". "
               "Typical cause: the repository share/network is very slow or has dropped. "
               "For slow SMB backups you can raise BackupAbsoluteTimeoutHours, "
               "BackupNoProgressKillMinutes, and BackupFlushPhaseStallMinutes under HKLM\\SOFTWARE\\bsafe\\Config. "
               "Check repo throughput (SMB/NAS), share credentials, and any antivirus scanning the repo.";
    }
  } else if (failed && !lastError.empty()) {
    detail = trim_copy(lastError);
    if (detail.size() > 220) detail = detail.substr(0, 217) + "...";
  }
  const std::string excerpt =
      (status == "success" || status == "cancelled") ? agent_log_tail_excerpt(combinedOutput, 320)
                                                     : agent_log_tail_excerpt(combinedOutput, 520);
  std::ostringstream json;
  json << "{\"time\":\"" << now_iso_local_time() << "\",\"level\":\"" << level << "\",\"kind\":\"" << kind << "\",\"title\":\""
       << json_escape(title) << "\"";
  if (detail.empty())
    json << ",\"detail\":null,\"suggestion\":null";
  else
    json << ",\"detail\":\"" << json_escape(detail) << "\",\"suggestion\":null";
  if (repoPathUtf8.empty())
    json << ",\"repoPath\":null";
  else
    json << ",\"repoPath\":\"" << json_escape(repoPathUtf8) << "\"";
  if (planNameUtf8.empty())
    json << ",\"planName\":null";
  else
    json << ",\"planName\":\"" << json_escape(planNameUtf8) << "\"";
  // Machine-readable post-mortem fields. The Agent / Manager can read these to
  // show e.g. "Timed out after 6h 0m" or "Exit code 2" instead of guessing from
  // a raw log excerpt.
  json << ",\"exitCode\":" << exitCode;
  json << ",\"timedOut\":" << (timedOut ? "true" : "false");
  json << ",\"elapsedSec\":" << (unsigned long long)elapsedSec;
  if (excerpt.empty())
    json << ",\"outputExcerpt\":null";
  else {
    std::string ex = excerpt;
    if (ex.size() > 600) ex = ex.substr(0, 597) + "...";
    json << ",\"outputExcerpt\":\"" << json_escape(ex) << "\"";
  }
  json << "}\n";
  const std::string payload = json.str();
  std::lock_guard<std::mutex> lock(g_agentUiEventLogMtx);
  std::error_code ec;
  const fs::path dir = agent_event_log_dir();
  fs::create_directories(dir, ec);
  std::ofstream f(dir / L"agent_events.jsonl", std::ios::app | std::ios::binary);
  if (!f.good()) return;
  f.write(payload.data(), (std::streamsize)payload.size());
}

// Build JSON array of destinations from Core output (name\tpath per line). For structured IPC response.
static std::string build_destinations_json(const std::string& output) {
  std::string out = "[";
  bool first = true;
  std::istringstream is(output);
  std::string line;
  while (std::getline(is, line)) {
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
    if (line.empty()) continue;
    size_t tab = line.find('\t');
    std::string name = (tab == std::string::npos) ? line : line.substr(0, tab);
    std::string path = (tab == std::string::npos) ? "" : line.substr(tab + 1);
    if (!first) out += ",";
    first = false;
    out += "{\"name\":\"" + json_escape(name) + "\",\"path\":\"" + json_escape(path) + "\"}";
  }
  out += "]";
  return out;
}

// Build JSON array of plans from Core output (name\tkey=value per line). For structured IPC response.
static std::string build_plans_json(const std::string& output) {
  std::string out = "[";
  bool first = true;
  std::istringstream is(output);
  std::string line;
  while (std::getline(is, line)) {
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
    if (line.empty()) continue;
    std::vector<std::string> parts;
    for (size_t i = 0; i < line.size(); ) {
      size_t t = line.find('\t', i);
      if (t == std::string::npos) { parts.push_back(line.substr(i)); break; }
      parts.push_back(line.substr(i, t - i));
      i = t + 1;
    }
    if (parts.empty()) continue;
    std::string obj = "{\"name\":\"" + json_escape(parts[0]) + "\"";
    for (size_t i = 1; i < parts.size(); ++i) {
      size_t eq = parts[i].find('=');
      if (eq == std::string::npos) continue;
      std::string k = parts[i].substr(0, eq);
      std::string v = eq + 1 < parts[i].size() ? parts[i].substr(eq + 1) : "";
      obj += ",\"" + json_escape(k) + "\":\"" + json_escape(v) + "\"";
    }
    obj += "}";
    if (!first) out += ",";
    first = false;
    out += obj;
  }
  out += "]";
  return out;
}

// Parse status --telemetry KEY\tvalue lines into a JSON object.
static std::string build_status_json(const std::string& output) {
  std::string out = "{";
  bool first = true;
  std::istringstream is(output);
  std::string line;
  while (std::getline(is, line)) {
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
    if (line.empty()) continue;
    size_t tab = line.find('\t');
    if (tab == std::string::npos) continue;
    std::string key = line.substr(0, tab);
    std::string value = tab + 1 < line.size() ? line.substr(tab + 1) : "";
    if (!first) out += ",";
    first = false;
    out += "\"" + json_escape(key) + "\":\"" + json_escape(value) + "\"";
  }
  out += "}";
  return out;
}

// Build JSON from in-process GetRepoStatus result (same keys as CLI telemetry for GUI).
static std::string build_status_json_from_result(const BsafeCore::RepoStatusResult& r) {
  std::string out = "{";
  out += "\"MANIFEST_COUNT\":\"" + std::to_string(r.manifestCount) + "\"";
  out += ",\"DISK_MANIFEST_COUNT\":\"" + std::to_string(r.diskManifestCount) + "\"";
  if (!r.lastOp.empty()) out += ",\"LAST_OP\":\"" + json_escape(r.lastOp) + "\"";
  if (!r.lastResult.empty()) out += ",\"LAST_RESULT\":\"" + json_escape(r.lastResult) + "\"";
  if (!r.lastStarted.empty()) out += ",\"LAST_STARTED\":\"" + json_escape(r.lastStarted) + "\"";
  if (!r.lastFinished.empty()) out += ",\"LAST_FINISHED\":\"" + json_escape(r.lastFinished) + "\"";
  if (!r.lastDuration.empty()) out += ",\"LAST_DURATION\":\"" + json_escape(r.lastDuration) + "\"";
  if (!r.lastError.empty()) out += ",\"LAST_ERROR\":\"" + json_escape(r.lastError) + "\"";
  out += "}";
  return out;
}

// All three HTTP helpers (post_json, get_json, download_to_file_winhttp)
// and the error formatters now live in manager_http_client.h, behind the
// ManagerHttpClient class. The free-function wrappers below keep existing
// call sites in this file unchanged while the rest of agent_comm_loop is
// being decomposed.
static bsafe::service::ManagerHttpClient make_manager_http_client() {
  bsafe::service::ManagerHttpClient::Config cfg;
  cfg.skip_cert_verify = bsafe::service::manager::ShouldSkipCertVerify();
  return bsafe::service::ManagerHttpClient(std::move(cfg));
}

// ManagerSkipCertVerify registry flag: allows agents to connect to managers
// using self-signed or private-CA certificates (common on internal networks).
// The flag is set via the Agent UI "Do not verify TLS" checkbox + Save, which
// writes to HKLM\SOFTWARE\bsafe\Config\ManagerSkipCertVerify. An operator
// must actively enable it per-machine.
// Both helpers now live in manager_session.h alongside related session
// concerns. Wrappers preserve the historical call sites.
static bool get_manager_skip_cert_verify() {
  return bsafe::service::manager::ShouldSkipCertVerify();
}
static std::string ensure_manager_https(std::string url) {
  return bsafe::service::manager::EnsureHttps(std::move(url));
}

// NOTE: winhttp_apply_cert_bypass, extract_json_error_reason, and
// format_http_error used to be free-function wrappers in this file.
// They were the last residue of the pre-ManagerHttpClient era and had
// no remaining call sites after the Task 1 extraction; new code should
// call bsafe::service::WinhttpApplyCertBypass / ExtractJsonErrorReason /
// FormatHttpError directly.

static bool post_json(const std::string& url, const std::string& body, std::string& response, std::string& err,
                      const std::string& extraHeaders = "") {
  // The legacy free function used a "BSAFEUpdater/1.0" UA on POST; preserve
  // that here so manager-side request logs continue to identify these calls.
  bsafe::service::ManagerHttpClient::Config cfg;
  cfg.skip_cert_verify = bsafe::service::manager::ShouldSkipCertVerify();
  cfg.user_agent = L"BSAFEUpdater/1.0";
  bsafe::service::ManagerHttpClient client(std::move(cfg));
  auto r = client.PostJson(url, body, extraHeaders);
  response = std::move(r.body);
  if (!r.err.empty()) {
    err = std::move(r.err);
    return false;
  }
  err.clear();
  return true;
}

static bool get_json(const std::string& url, std::string& response, std::string& err,
                     const std::string& extraHeaders = "") {
  bsafe::service::ManagerHttpClient client = make_manager_http_client();
  auto r = client.GetJson(url, extraHeaders);
  response = std::move(r.body);
  if (!r.err.empty()) {
    err = std::move(r.err);
    return false;
  }
  err.clear();
  return true;
}

// Download URL to file using WinHTTP (TLS 1.2, optional cert bypass for self-signed Manager).
// DATA INTEGRITY: the helper writes to <outFile>.part and only renames to
// outFile after a confirmed clean read; on any failure the partial file is
// deleted so a later caller never observes a half-written payload at outFile.
// See ManagerHttpClient::DownloadToFile for the full streaming/atomic-rename
// implementation. The free function retains the same signature so the update
// path in run_self_update_loop and elsewhere keeps working unchanged.
static bool download_to_file_winhttp(const std::string& url, const fs::path& outFile, std::string& err,
                                     const std::string& extraHeaders = "", bool skipCertVerify = false) {
  bsafe::service::ManagerHttpClient::Config cfg;
  cfg.skip_cert_verify = skipCertVerify;
  bsafe::service::ManagerHttpClient client(std::move(cfg));
  return client.DownloadToFile(url, outFile, err, extraHeaders);
}

static std::wstring get_arg_value(const std::vector<std::wstring>& args, const std::wstring& key) {
  auto lower = [](std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) { return (wchar_t)towlower(c); });
    return s;
  };
  const std::wstring want = lower(key);
  for (size_t i = 0; i < args.size(); ++i) {
    if (lower(args[i]) == want) {
      if (i + 1 < args.size()) return args[i + 1];
      return {};
    }
  }
  return {};
}

static void post_activity_event(const std::string& operation,
                                const std::string& status,
                                const std::string& phase,
                                const std::string& planName,
                                const std::string& volume,
                                int progressPct,
                                uint64_t bytesProcessed,
                                const std::string& errorMsg = "",
                                uint64_t avgBps = 0,
                                uint64_t winBps = 0,
                                uint64_t etaSec = 0,
                                uint64_t elapsedSec = 0) {
  std::string server = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ManagerServerUrl", "");
  std::string apiKey = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ManagerApiKey", "");
  if (server.empty() || apiKey.empty()) return;
  if (!server.empty() && server.back() == '/') server.pop_back();
  server = ensure_manager_https(server);

  std::ostringstream b;
  b << "{"
    << "\"operation\":\"" << json_escape(operation) << "\","
    << "\"status\":\"" << json_escape(status) << "\","
    << "\"machine\":\"" << json_escape(get_machine_id()) << "\","
    << "\"plan_name\":\"" << json_escape(planName.empty() ? "default" : planName) << "\","
    << "\"volume\":\"" << json_escape(volume) << "\","
    << "\"phase\":\"" << json_escape(phase) << "\","
    << "\"timestamp\":\"" << json_escape(now_iso_utc()) << "\","
    << "\"bytes_processed\":" << bytesProcessed << ","
    << "\"progress_pct\":" << progressPct << ","
    << "\"avg_bps\":" << avgBps << ","
    << "\"win_bps\":" << winBps << ","
    << "\"eta_sec\":" << etaSec << ","
    << "\"elapsed_sec\":" << elapsedSec;
  if (!errorMsg.empty()) b << ",\"error\":\"" << json_escape(errorMsg) << "\"";
  b << "}";

  std::string resp, err;
  const std::string hdr = build_agent_header_bundle(apiKey);
  (void)post_json(server + "/api/activity", b.str(), resp, err, hdr);
}

static std::string first_line_clamp_utf8(const std::string& s, size_t maxChars) {
  std::string t = trim_copy(s);
  auto nl = t.find('\n');
  if (nl != std::string::npos) t = t.substr(0, nl);
  if (t.size() > maxChars) t = t.substr(0, maxChars);
  return t;
}

// Durable log line on the Manager (survives agent offline). Fire-and-forget.
static void post_manager_agent_log(const std::string& eventType,
                                   const std::string& level,
                                   const std::string& operation,
                                   const std::string& planName,
                                   const std::string& source,
                                   const std::string& message,
                                   const std::string& repo,
                                   int exitCode,
                                   const std::string& scheduleMode,
                                   const std::string& scheduleTimeSpec,
                                   const std::string& errSnippet) {
  std::string server = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ManagerServerUrl", "");
  std::string apiKey = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ManagerApiKey", "");
  if (server.empty() || apiKey.empty()) return;
  if (!server.empty() && server.back() == '/') server.pop_back();
  server = ensure_manager_https(server);

  std::ostringstream b;
  b << "{\"machine\":\"" << json_escape(get_machine_id()) << "\""
    << ",\"plan_name\":\"" << json_escape(planName.empty() ? std::string("default") : planName) << "\""
    << ",\"event_type\":\"" << json_escape(eventType) << "\""
    << ",\"level\":\"" << json_escape(level) << "\""
    << ",\"operation\":\"" << json_escape(operation) << "\""
    << ",\"source\":\"" << json_escape(source) << "\""
    << ",\"message\":\"" << json_escape(message) << "\""
    << ",\"timestamp\":\"" << json_escape(now_iso_utc()) << "\""
    << ",\"exit_code\":" << exitCode;
  if (!repo.empty()) b << ",\"repo\":\"" << json_escape(repo) << "\"";
  if (!scheduleMode.empty()) b << ",\"schedule_mode\":\"" << json_escape(scheduleMode) << "\"";
  if (!scheduleTimeSpec.empty()) b << ",\"schedule_time_spec\":\"" << json_escape(scheduleTimeSpec) << "\"";
  if (!errSnippet.empty()) b << ",\"error_snippet\":\"" << json_escape(errSnippet) << "\"";
  b << "}";

  std::string resp, err;
  const std::string hdr = build_agent_header_bundle(apiKey);
  (void)post_json(server + "/api/agent_log", b.str(), resp, err, hdr);
}

static void notify_update_available(const std::string& currentVersion,
                                    const UpdateState& st,
                                    const std::string& channel,
                                    const std::string& source) {
  std::string to;
  Smtp::Config cfg;
  ReportEmailNotifyFlags nf{};
  if (load_report_email_runtime_config(to, cfg, nf) && nf.updatesAvailable) {
    std::ostringstream body;
    body << "A new BSAFE update is available.\n\n";
    body << "Current version: " << currentVersion << "\n";
    body << "Available version: " << st.pendingVersion << "\n";
    if (!channel.empty()) body << "Channel: " << channel << "\n";
    if (!st.pendingNotes.empty()) body << "Notes: " << st.pendingNotes << "\n";
    body << "Detected by: " << source << "\n";
    body << "Time (UTC): " << now_iso_utc() << "\n";
    send_report_email_async(to, cfg, "BSAFE Updates Available", body.str());
  }

  const std::string msg = st.pendingVersion.empty()
      ? "BSAFE update available."
      : "BSAFE update available: " + st.pendingVersion;
  post_manager_agent_log("update_available", "warning", "update", "default", source,
                         msg, "", 0, "", "", st.pendingNotes);
}

// Auto-update interval helper. Same clamp range [1, 168] hours the
// historical implementation enforced; preserved as a free function so
// the lambda we hand to UpdaterService stays a one-liner.
static int auto_update_interval_hours() {
  int h = get_registry_int(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"AutoUpdateCheckIntervalHours", 24);
  if (h < 1) h = 1;
  if (h > 168) h = 168;
  return h;
}

// Process-wide UpdaterService. Built lazily so the singleton picks up
// the post-impersonation ProgramData layout (matches updater_state_store)
// and so test/console mode never spins up an HTTP client it won't use.
//
// Composition:
//   * state         -> updater_state_store() (existing singleton)
//   * status        -> update_status_tracker() (new singleton above)
//   * http          -> a dedicated ManagerHttpClient with the legacy
//                      "BSAFEUpdater/1.0" UA preserved so manager-side
//                      logs continue to identify auto-update traffic.
//                      Cert verify policy is read here so an operator
//                      toggle takes effect on the NEXT poll without a
//                      service restart.
//   * provider lambdas / logger / notifier - thin shims over the
//                      existing helpers in this file.
struct UpdateServerConfig {
  std::string url;
  std::string apiKey;
  std::string licenseKey;
  bool managed = false;
  bool github = false;
  bool valid = false;
};

static std::string normalize_update_server_url(std::string url) {
  url = trim_copy(url);
  while (!url.empty() && url.back() == '/') url.pop_back();
  if (url.size() >= 7 && url.compare(0, 7, "http://") == 0)
    url = "https://" + url.substr(7);
  return url;
}

static bool update_server_urls_equal(const std::string& a, const std::string& b) {
  return _stricmp(normalize_update_server_url(a).c_str(),
                  normalize_update_server_url(b).c_str()) == 0;
}

// BSAFE builds use GitHub Releases. Override with UpdateServerUrl registry.
static UpdateServerConfig config_for_update_server_url(std::string serverUrl) {
  UpdateServerConfig cfg;
  cfg.url = normalize_update_server_url(std::move(serverUrl));
  if (cfg.url.empty()) return cfg;
  const std::string lower = lower_ascii_copy(cfg.url);
  if (lower.find("api.github.com/repos/") != std::string::npos) {
    cfg.github = true;
    cfg.managed = false;
    cfg.valid = true;
  }
  return cfg;
}

static UpdateServerConfig resolve_update_server_config() {
  std::string updateUrl = trim_copy(get_registry_string(
      HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"UpdateServerUrl", ""));
  if (updateUrl.empty())
    updateUrl = "https://api.github.com/repos/bt4073841-ops/bsafe-backup";
  return config_for_update_server_url(updateUrl);
}

static bool version_newer_than(const std::string& candidate, const std::string& current) {
  auto parts = [](std::string v) {
    while (!v.empty() && (v[0] == 'v' || v[0] == 'V')) v.erase(v.begin());
    const size_t cut = v.find_first_of("-+");
    if (cut != std::string::npos) v = v.substr(0, cut);
    std::vector<int> out;
    size_t i = 0;
    while (i < v.size()) {
      size_t j = i;
      while (j < v.size() && v[j] >= '0' && v[j] <= '9') ++j;
      if (j == i) break;
      out.push_back(atoi(v.substr(i, j - i).c_str()));
      i = j;
      if (i < v.size() && v[i] == '.') ++i;
    }
    while (out.size() < 4) out.push_back(0);
    return out;
  };
  const auto a = parts(candidate);
  const auto b = parts(current);
  for (size_t i = 0; i < 4; ++i) {
    if (a[i] > b[i]) return true;
    if (a[i] < b[i]) return false;
  }
  return false;
}

static bool github_find_agent_msi_asset(const std::string& releaseJson, std::string& urlOut) {
  urlOut.clear();
  const char* keys[] = {"bsafe_agent.msi", "BSAFE_Installer_"};
  for (const char* key : keys) {
    size_t pos = 0;
    while ((pos = releaseJson.find(key, pos)) != std::string::npos) {
      size_t urlKey = releaseJson.rfind("\"browser_download_url\"", pos);
      size_t urlFwd = releaseJson.find("\"browser_download_url\"", pos);
      size_t useUrl = std::string::npos;
      if (urlKey != std::string::npos && pos >= urlKey && pos - urlKey < 500) useUrl = urlKey;
      else if (urlFwd != std::string::npos && urlFwd - pos < 500) useUrl = urlFwd;
      if (useUrl == std::string::npos) { pos += 4; continue; }
      size_t q1 = releaseJson.find('"', releaseJson.find(':', useUrl) + 1);
      size_t q2 = (q1 == std::string::npos) ? std::string::npos : releaseJson.find('"', q1 + 1);
      if (q1 == std::string::npos || q2 == std::string::npos) { pos += 4; continue; }
      urlOut = releaseJson.substr(q1 + 1, q2 - q1 - 1);
      if (urlOut.find("http") == 0) return true;
      pos += 4;
    }
  }
  return false;
}

static bool github_releases_update_check(const UpdateServerConfig& cfg,
                                         const std::string& currentVersion,
                                         const std::string& channel,
                                         const std::string& source,
                                         std::string& errOut,
                                         bool* outAvailable) {
  errOut.clear();
  if (outAvailable) *outAvailable = false;
  if (!cfg.valid || !cfg.github || cfg.url.empty()) {
    errOut = "GitHub updates API not configured.";
    return false;
  }
  std::string latestUrl = cfg.url;
  while (!latestUrl.empty() && latestUrl.back() == '/') latestUrl.pop_back();
  if (latestUrl.find("/releases/latest") == std::string::npos) {
    if (latestUrl.find("/releases") == std::string::npos) latestUrl += "/releases/latest";
    else latestUrl += "/latest";
  }
  std::string resp, err;
  const std::string headers =
      "Accept: application/vnd.github+json\r\nUser-Agent: BSAFE-Agent\r\nX-GitHub-Api-Version: 2022-11-28\r\n";
  if (!get_json(latestUrl, resp, err, headers)) {
    errOut = err.empty() ? "GitHub releases request failed" : err;
    return false;
  }
  using bsafe::jsonhelp::json_field;
  std::string tag = json_field(resp, "tag_name");
  if (tag.empty()) tag = json_field(resp, "name");
  if (tag.empty()) {
    errOut = "GitHub release missing tag_name";
    return false;
  }
  std::string assetUrl;
  if (!github_find_agent_msi_asset(resp, assetUrl)) {
    errOut = "GitHub release has no bsafe_agent.msi asset yet";
    return false;
  }
  const bool newer = version_newer_than(tag, currentVersion);
  UpdateState st;
  read_update_state(st);
  if (newer) {
    st.pendingVersion = tag;
    while (!st.pendingVersion.empty() && (st.pendingVersion[0] == 'v' || st.pendingVersion[0] == 'V'))
      st.pendingVersion.erase(st.pendingVersion.begin());
    st.pendingChannel = channel.empty() ? "stable" : channel;
    st.pendingUrl = assetUrl;
    st.pendingSha256.clear();
    st.pendingNotes = json_field(resp, "body");
    st.lastPolicyMode = "github_releases";
    st.lastScheduleUtc.clear();
  } else {
    st.pendingVersion.clear();
    st.pendingUrl.clear();
    st.pendingSha256.clear();
    st.pendingNotes.clear();
  }
  write_update_state(st);
  if (outAvailable) *outAvailable = newer;
  if (newer) {
    const std::string previousStatus = get_update_status();
    set_update_status("update_available");
    if (previousStatus != "update_available")
      notify_update_available(currentVersion, st, st.pendingChannel, source);
  } else {
    set_update_status("up_to_date");
  }
  return true;
}

static void post_update_install_report(const UpdateServerConfig& cfg,
                                       const std::string& fromVersion,
                                       const std::string& toVersion,
                                       const std::string& correlationId) {
  if (!cfg.valid || cfg.url.empty() || cfg.github) return;
  std::ostringstream b;
  b << "{\"licenseKey\":\"" << json_escape(cfg.managed ? std::string() : cfg.licenseKey)
    << "\",\"machineId\":\"" << json_escape(get_machine_id())
    << "\",\"eventType\":\"install_ok\",\"status\":\"ok\",\"fromVersion\":\"" << json_escape(fromVersion)
    << "\",\"toVersion\":\"" << json_escape(toVersion)
    << "\",\"correlationId\":\"" << json_escape(correlationId)
    << "\",\"apiVersion\":\"" << json_escape(kUpdateApiVersion) << "\"}";
  std::string rep, err;
  std::string reportHeaders;
  if (cfg.managed && !cfg.apiKey.empty()) reportHeaders = build_agent_header_bundle(cfg.apiKey);
  (void)post_json(cfg.url + "/api/updates/report", b.str(), rep, err, reportHeaders);
}

static bsafe::service::UpdaterService& updater_service() {
  static bsafe::service::ManagerHttpClient http = []() {
    bsafe::service::ManagerHttpClient::Config c;
    c.skip_cert_verify = bsafe::service::manager::ShouldSkipCertVerify();
    c.user_agent = L"BSAFEUpdater/1.0";
    return bsafe::service::ManagerHttpClient(std::move(c));
  }();

  static bsafe::service::UpdaterService svc{
      bsafe::service::UpdaterService::Deps{
          updater_state_store(),
          update_status_tracker(),
          http,
          [](std::string m, bsafe::service::log::LogLevel lvl) {
            // Map the module-local log level to the BsafeStructuredLog
            // level the rest of service_main writes through. Note: Info
            // is the audit default so we drop the level argument there.
            switch (lvl) {
              case bsafe::service::log::LogLevel::Warn:
                append_audit_log(std::move(m), BsafeStructuredLog::Level::Warn);
                return;
              case bsafe::service::log::LogLevel::Error:
                append_audit_log(std::move(m), BsafeStructuredLog::Level::Error);
                return;
              case bsafe::service::log::LogLevel::Info:
              default:
                append_audit_log(std::move(m));
                return;
            }
          },
          []() {
            bsafe::service::UpdaterService::AttemptInputs in;
            const UpdateServerConfig cfg = resolve_update_server_config();
            if (!cfg.valid) return in;
            in.server_url = cfg.url;
            in.api_key = cfg.apiKey;
            in.license_key = cfg.licenseKey;
            in.managed = cfg.managed;
            in.machine_id = get_machine_id();
            in.current_version = get_registry_string(
                HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config",
                L"InstalledVersion", BSAFE_VERSION_DEFAULT);
            in.channel = get_registry_string(
                HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config",
                L"UpdateChannel", "stable");
            in.api_version = kUpdateApiVersion;
            in.contract = kUpdateCheckContract;
            if (cfg.managed && !cfg.apiKey.empty())
              in.header_bundle = build_agent_header_bundle(cfg.apiKey);
            return in;
          },
          []() {
            return parse_registry_bool(
                get_registry_string(HKEY_LOCAL_MACHINE,
                                    L"SOFTWARE\\bsafe\\Config",
                                    L"AutoUpdateChecksEnabled", "1"),
                true);
          },
          []() { return auto_update_interval_hours(); },
          [](const std::string& curVer, const UpdateState& pending,
             const std::string& channel, const std::string& source) {
            notify_update_available(curVer, pending, channel, source);
          }}};
  return svc;
}

// Compatibility wrappers so the existing call sites (today: only
// update_check_loop and the future "manual trigger" code path) don't
// need to know about the UpdaterService singleton.
static void perform_manager_update_check(const std::string& source) {
  UpdateServerConfig cfg = resolve_update_server_config();
  if (cfg.github) {
    const std::string currentVersion = get_registry_string(
        HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"InstalledVersion", BSAFE_VERSION_DEFAULT);
    const std::string channel = get_registry_string(
        HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"UpdateChannel", "stable");
    std::string err;
    bool available = false;
    if (!github_releases_update_check(cfg, currentVersion, channel, source, err, &available)) {
      append_audit_log("auto update check failed: " + err, BsafeStructuredLog::Level::Warn);
    }
    return;
  }
  (void)updater_service().PerformCheck(source);
}

static void update_check_loop() {
  updater_service().RunBackgroundLoop(g_stopping);
}

struct MachineTelemetryState {
  uint64_t currentBytes = 0;
  uint64_t totalBytes = 0;
  uint64_t avgBps = 0;
  uint64_t winBps = 0;
  uint64_t etaSec = 0;
  uint64_t elapsedSec = 0;
  std::string phase = "running";
  std::string lastError;
  int diskVolCount = 0;
  int diskVolIndex = 0;
  std::string diskVolLabel;
  uint64_t diskCumulativeBytes = 0;
  int diskPhysCount = 0;
  int diskPhysIndex = 0;
  uint32_t diskPhysId = 0;
};

static std::vector<std::string> split_tabs(const std::string& s) {
  std::vector<std::string> out;
  size_t p = 0;
  for (;;) {
    size_t t = s.find('\t', p);
    if (t == std::string::npos) {
      out.push_back(s.substr(p));
      break;
    }
    out.push_back(s.substr(p, t - p));
    p = t + 1;
  }
  return out;
}

static uint64_t parse_u64_or_zero(const std::string& s) {
  try { return (uint64_t)std::stoull(s); } catch (...) { return 0; }
}

static std::string read_text_file_best_effort(const fs::path& p) {
  HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return "";
  std::string out;
  char buf[512];
  for (;;) {
    DWORD got = 0;
    if (!ReadFile(h, buf, (DWORD)sizeof(buf), &got, nullptr) || got == 0) break;
    out.append(buf, buf + got);
    if (out.size() > 4096) break;
  }
  CloseHandle(h);
  return out;
}

static bool try_parse_lock_field(const std::string& s, const char* key, std::string& out) {
  std::istringstream iss(s);
  std::string line;
  const size_t klen = strlen(key);
  while (std::getline(iss, line)) {
    if (line.size() >= klen && line.compare(0, klen, key) == 0 &&
        (line.size() == klen || line[klen] == '=')) {
      out = (line.size() > klen + 1) ? line.substr(klen + 1) : "";
      while (!out.empty() && (out.back() == '\r' || out.back() == '\n')) out.pop_back();
      return true;
    }
  }
  return false;
}

static bool try_parse_lock_pid(const std::string& s, DWORD& pidOut) {
  std::string v;
  if (!try_parse_lock_field(s, "pid", v)) return false;
  try {
    unsigned long pid = std::stoul(v);
    pidOut = (DWORD)pid;
    return true;
  } catch (...) {
    return false;
  }
}

static uint64_t process_start_time_100ns(DWORD pid) {
  HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!h) return 0;
  FILETIME ftCreate{}, ftExit{}, ftKernel{}, ftUser{};
  const bool ok = GetProcessTimes(h, &ftCreate, &ftExit, &ftKernel, &ftUser) != FALSE;
  CloseHandle(h);
  if (!ok) return 0;
  ULARGE_INTEGER u{};
  u.LowPart = ftCreate.dwLowDateTime;
  u.HighPart = ftCreate.dwHighDateTime;
  return (uint64_t)u.QuadPart;
}

static bool lock_mtime_is_stale(const fs::path& lockPath) {
  std::error_code ec;
  auto t = fs::last_write_time(lockPath, ec);
  if (ec) return false;
  auto now = decltype(t)::clock::now();
  auto age = std::chrono::duration_cast<std::chrono::seconds>(now - t).count();
  return age > 5 * 60;
}

static bool lock_owner_is_live(const std::string& lockText, const fs::path& lockPath) {
  std::string host;
  if (try_parse_lock_field(lockText, "host", host) && !host.empty()) {
    if (lower_ascii_copy(host) != lower_ascii_copy(get_machine_label())) {
      return !lock_mtime_is_stale(lockPath);
    }
  }

  DWORD pid = 0;
  if (!try_parse_lock_pid(lockText, pid)) return false;
  HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!h) return false;
  DWORD code = 0;
  const bool running = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
  CloseHandle(h);
  if (!running) return false;
  std::string startText;
  if (!try_parse_lock_field(lockText, "start", startText)) return true;
  const uint64_t recordedStart = parse_u64_or_zero(startText);
  const uint64_t actualStart = process_start_time_100ns(pid);
  return actualStart == 0 || actualStart == recordedStart;
}

static bool is_backup_data_phase(const std::string& phase) {
  return (phase.find("backup_data") != std::string::npos ||
          phase == "disk_raw" || phase == "disk_raw_volume" || phase == "disk_meta_read" ||
          phase == "pack_store" || phase == "enumerate_extents" ||
          phase == "seal" || phase == "commit" || phase == "restore" ||
          phase.rfind("smb_", 0) == 0);
}

// Retention (gc) and repack phases emitted by the CLI: gc_lock, gc_scan,
// gc_liveset, gc_index, gc_packs, gc_manifests, gc_finalize (and future repack_*
// phases). These are treated as "active work" by the watchdog so a long but
// healthy retention run is not misread as a stalled snapshot phase, while its
// throttled PROGRESS heartbeats still reset the no-progress timer. Without this,
// GC ran completely dark and looked identical to a hung process.
static bool is_retention_phase(const std::string& phase) {
  return phase == "gc" || phase == "retention" || phase == "index_checksum" ||
         phase == "finalize" ||
         phase.rfind("gc_", 0) == 0 || phase.rfind("repack_", 0) == 0;
}

// True when the watchdog should consider the child to be doing monitored work
// (either a backup data phase or a retention phase). Used to latch
// reached_data_phase_ so the pre-data snapshot-stall guard does not fire on a
// legitimately long gc/repack.
static bool is_monitored_work_phase(const std::string& phase) {
  return is_backup_data_phase(phase) || is_retention_phase(phase);
}

static bool is_backup_activity_without_bytes(const std::vector<std::string>& parts,
                                             const std::string& phase) {
  // STATS2 only proves liveness during an active data-phase backup. Pre-snapshot
  // STATS2 must not defer the snapshot-stall guard (snapshot stall uses start_tick,
  // but this keeps flush/no-progress semantics tight).
  if (!parts.empty() && parts[0] == "STATS2") return is_backup_data_phase(phase);
  return phase.rfind("smb_", 0) == 0;
}

static uint64_t watchdog_stall_minutes(const bsafe::service::BackupProgressWatchdog& wd) {
  return wd.last_stall_was_flush_phase() ? wd.flush_phase_threshold().count() / 60000ULL
                                         : wd.no_progress_threshold().count() / 60000ULL;
}

static void parse_telemetry_line(MachineTelemetryState& mt, const std::vector<std::string>& parts) {
  if (parts.empty()) return;
  const std::string& tag = parts[0];
  if (tag == "PROGRESS" && parts.size() >= 3) {
    mt.currentBytes = parse_u64_or_zero(parts[1]);
    mt.totalBytes = parse_u64_or_zero(parts[2]);
  } else if (tag == "STATS2" && parts.size() >= 5) {
    mt.avgBps = parse_u64_or_zero(parts[1]);
    mt.winBps = parse_u64_or_zero(parts[2]);
    mt.etaSec = parse_u64_or_zero(parts[3]);
    mt.elapsedSec = parse_u64_or_zero(parts[4]);
  } else if (tag == "PHASE" && parts.size() >= 2) {
    mt.phase = parts[1];
  } else if (tag == "DISK_PHYS" && parts.size() >= 2) {
    mt.diskPhysCount = (int)parse_u64_or_zero(parts[1]);
    mt.diskPhysIndex = 0;
    mt.diskPhysId = 0;
    mt.diskVolCount = 0;
    mt.diskVolIndex = 0;
    mt.diskCumulativeBytes = 0;
  } else if (tag == "DISK_PHYS_IDX" && parts.size() >= 4) {
    mt.diskPhysIndex = (int)parse_u64_or_zero(parts[1]);
    mt.diskPhysCount = (int)parse_u64_or_zero(parts[2]);
    mt.diskPhysId = (uint32_t)parse_u64_or_zero(parts[3]);
    mt.diskVolCount = 0;
    mt.diskVolIndex = 0;
    mt.diskCumulativeBytes = 0;
  } else if (tag == "DISK_INFO" && parts.size() >= 2) {
    mt.diskVolCount = (int)parse_u64_or_zero(parts[1]);
    mt.diskVolIndex = 0;
    mt.diskCumulativeBytes = 0;
  } else if (tag == "DISK_VOL" && parts.size() >= 4) {
    int newIdx = (int)parse_u64_or_zero(parts[1]);
    if (newIdx > mt.diskVolIndex && mt.diskVolIndex > 0)
      mt.diskCumulativeBytes += mt.totalBytes;
    mt.diskVolIndex = newIdx;
    mt.diskVolLabel = parts[3];
    mt.currentBytes = 0;
    mt.totalBytes = 0;
  } else if (tag == "ERROR" && parts.size() >= 2) {
    mt.lastError = parts[1];
  }
}

static void update_activity_from_telemetry(const MachineTelemetryState& mt) {
  // Retention/repack phases reuse PROGRESS purely as a liveness heartbeat: its
  // "bytes" are really record/file counters, and gc/repack never emit STATS2, so
  // avgBps/winBps/etaSec would otherwise carry the PRIOR backup's now-stale
  // values (the frozen "~60 h left"). Present cleanup as byte-less, speed-less,
  // ETA-less work; the phase label is what tells the operator what is happening.
  // The watchdog reads the raw MachineTelemetryState (not g_activity), so zeroing
  // these display fields does not affect stall detection.
  const bool retentionPhase = is_retention_phase(mt.phase);
  g_activity.bytesProcessed = retentionPhase ? 0 : mt.currentBytes;
  g_activity.bytesTotal = retentionPhase ? 0 : mt.totalBytes;
  g_activity.avgBps = retentionPhase ? 0 : mt.avgBps;
  g_activity.winBps = retentionPhase ? 0 : mt.winBps;
  g_activity.etaSec = retentionPhase ? 0 : mt.etaSec;
  g_activity.elapsedSec = mt.elapsedSec;
  g_activity.phase = mt.phase.empty() ? "running" : mt.phase;
  g_activity.lastError = mt.lastError;
  g_activity.diskVolCount = mt.diskVolCount;
  g_activity.diskVolIndex = mt.diskVolIndex;
  g_activity.diskVolLabel = mt.diskVolLabel;
  g_activity.diskPhysCount = mt.diskPhysCount;
  g_activity.diskPhysIndex = mt.diskPhysIndex;
  if (mt.phase == "paused") g_activity.status = "paused";
  else if (mt.phase == "resumed") g_activity.status = "running";
  bool isDataPhase = is_backup_data_phase(mt.phase);
  if (isDataPhase && mt.totalBytes > 0) {
    int volPct = (int)((mt.currentBytes * 100ULL) / mt.totalBytes);
    if (mt.diskPhysCount > 1 && mt.diskVolCount > 1) {
      const int pctPerPhys = 100 / mt.diskPhysCount;
      const int pctPerVol = pctPerPhys / mt.diskVolCount;
      const int completedPhys = mt.diskPhysIndex > 0 ? mt.diskPhysIndex - 1 : 0;
      const int completedVols = mt.diskVolIndex > 0 ? mt.diskVolIndex - 1 : 0;
      g_activity.progressPct =
          (completedPhys * pctPerPhys) + (completedVols * pctPerVol) + (volPct * pctPerVol / 100);
    } else if (mt.diskPhysCount > 1) {
      const int pctPerPhys = 100 / mt.diskPhysCount;
      const int completedPhys = mt.diskPhysIndex > 0 ? mt.diskPhysIndex - 1 : 0;
      g_activity.progressPct = (completedPhys * pctPerPhys) + (volPct * pctPerPhys / 100);
    } else if (mt.diskVolCount > 1) {
      int completedVols = mt.diskVolIndex > 0 ? mt.diskVolIndex - 1 : 0;
      int pctPerVol = 100 / mt.diskVolCount;
      g_activity.progressPct = (completedVols * pctPerVol) + (volPct * pctPerVol / 100);
    } else {
      g_activity.progressPct = volPct;
    }
  } else {
    g_activity.progressPct = -1;
  }
}

// USN acceleration often logs recoverable fallbacks to stderr (human WARN lines). Those must not
// mask the real failure line when summarizing for the Manager (first line of error_snippet).
//
// Audit (alerts page showing "Scheduled backup failed for plan default" with the
// USN WARN as the apparent cause): the previous filter required the literal
// substring "Falling back" (capital F), but the engine emits at least one
// recoverable USN WARN as a wrapped sentence: "... Disabling USN acceleration/
// delta for this run and falling back to full used-block enumeration..."
// (lowercase 'falling'). That line slipped through, was returned as the
// failure summary, and got pushed to the Manager as the operator-visible
// reason. Make the match case-insensitive AND accept any of the well-known
// recoverable phrases used by the engine so any USN-fallback WARN is treated
// as non-fatal noise.
static bool stderr_line_is_recoverable_usn_noise(const std::string& lineIn) {
  const std::string line = trim_copy(lineIn);
  if (line.empty()) return true;
  std::string lower = line;
  for (char& c : lower) {
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
  }
  if (lower.find("warn [backup] usn:") == std::string::npos) return false;
  return lower.find("falling back") != std::string::npos ||
         lower.find("full used-block enumeration") != std::string::npos ||
         lower.find("disabling usn acceleration") != std::string::npos;
}

// Several other backup WARNs are recoverable/cosmetic and must not be reported
// to the operator as "the reason backup failed". The canonical example: a
// scheduled run is killed by the service watchdog at the 6h limit because the
// SMB link to the repo was crawling. Earlier in the same run, the engine may
// have logged a single WARN such as "machine details: save to repo failed"
// (because writing bsafe.bst over the bad link timed out). The watchdog kill
// surfaces no stderr, so without this list the operator would see the harmless
// WARN as the apparent cause instead of "timed out".
static bool stderr_line_is_recoverable_backup_warn(const std::string& lineIn) {
  const std::string line = trim_copy(lineIn);
  if (line.find("WARN [backup]") == std::string::npos) return false;
  static const char* kPatterns[] = {
      // bsafe.bst best-effort writes (network/permission flakiness, lock contention)
      "machine details: save to repo failed",
      "machine details: capture failed",
      "Could not persist backup excludes to bsafe.bst",
      // Best-effort post-run housekeeping
      "vss: post-backup snapshot delete failed",
      "vss: post-backup resumed snapshot delete failed",
      // PE drivers capture is informational; backup is independent
      "pe-drivers:",
      // Volume bitmap / catalog cache failures are recoverable
      "Could not read volume bitmap",
      "Bitmap cache save failed",
      // Slow but non-fatal SMB / disk samples (info-grade)
      "Snapshot ReadFile took",
      "PackStore::Put took",
  };
  for (const char* p : kPatterns) {
    if (line.find(p) != std::string::npos) return true;
  }
  return false;
}

static bool stderr_line_is_nonfatal_backup_noise(const std::string& lineIn) {
  const std::string line = trim_copy(lineIn);
  if (line.empty()) return true;
  if (stderr_line_is_recoverable_usn_noise(line)) return true;
  if (stderr_line_is_recoverable_backup_warn(line)) return true;
  return line.find("WARNING: Literal --password on the command line is visible") != std::string::npos ||
         line.find("WARN [backup] WARNING: Literal --password on the command line is visible") != std::string::npos;
}

static std::string pick_backup_failure_stderr_summary(const std::string& stderrText) {
  const std::string t = trim_copy(stderrText);
  if (t.empty()) return {};
  std::vector<std::string> lines;
  {
    std::istringstream in(t);
    std::string line;
    while (std::getline(in, line)) {
      line = trim_copy(line);
      if (!line.empty()) lines.push_back(std::move(line));
    }
  }
  if (lines.empty()) return {};
  if (lines.size() == 1) {
    if (stderr_line_is_nonfatal_backup_noise(lines[0])) return {};
    return lines[0];
  }

  auto ascii_upper = [](std::string s) {
    for (char& c : s) {
      if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    }
    return s;
  };
  // Stderr lines from Log::Warn / Log::Error look like:
  //   "[<ts>] WARN [component] msg"
  //   "[<ts>] ERROR [component] msg"
  // A WARN-level line is, by the engine's convention, a recoverable event:
  // it tells the operator that something unexpected happened but the run
  // continued. It should NEVER be promoted as "this is why the backup
  // failed", because the real fatal cause has to be either an ERROR line
  // or an external kill (watchdog / OOM / OS) that stderr didn't capture.
  auto line_is_warn_level = [](const std::string& s) {
    if (s.compare(0, 5, "WARN ") == 0) return true;
    return s.find("] WARN ") != std::string::npos;
  };
  for (int i = (int)lines.size() - 1; i >= 0; --i) {
    const std::string u = ascii_upper(lines[i]);
    // An ERROR-level prefix is the strongest signal; check it explicitly so
    // we don't false-match a WARN whose message text happens to contain
    // the word "error".
    if (u.find("] ERROR ") != std::string::npos || u.compare(0, 6, "ERROR ") == 0) return lines[i];
    if (u.find("BACKUP FAILED") != std::string::npos) return lines[i];
    if (u.find("RUNTIME_ERROR") != std::string::npos || u.find("STD::EXCEPTION") != std::string::npos) return lines[i];
  }
  // No explicit ERROR / exception line. Look for a non-noise, non-WARN line
  // as the apparent cause. A non-WARN, non-noise line could be e.g. an
  // unstructured panic or a stderr write from a child the engine spawned.
  for (int i = (int)lines.size() - 1; i >= 0; --i) {
    if (stderr_line_is_nonfatal_backup_noise(lines[i])) continue;
    if (line_is_warn_level(lines[i])) continue;
    return lines[i];
  }
  // Audit (alerts page: "Scheduled backup failed for plan default" with a
  // benign USN WARN as the apparent cause): the previous fallback returned
  // `lines.back()` when the picker found nothing - which surfaced a
  // recoverable WARN to the operator as if it were the fatal cause. Drop
  // that fallback: return empty here so backup_final_error_message gives a
  // truthful "exit N, no fatal error captured" message and the operator
  // knows to check the agent log for the actual killer (watchdog / OOM /
  // external kill) instead of chasing the WARN.
  return {};
}

// bsafe stderr is often empty when the process is terminated mid-flight. When
// the raw log stops at a flush marker, the child was last observed waiting in
// Windows file durability code; that can be slow on SMB without the share being
// generally unreachable.
static std::string backup_final_error_message(const BsafeCore::ExecResult& r, const std::string& stderrText,
                                              const std::string& telemetryError) {
  const std::string tel = trim_copy(telemetryError);
  const std::string stderrTrim = trim_copy(stderrText);
  if (!tel.empty()) return tel;
  if (!stderrTrim.empty()) {
    const std::string summary = pick_backup_failure_stderr_summary(stderrText);
    if (!summary.empty()) return summary;
    // Stderr was only recoverable USN fallback lines (or unparsed); do not treat as root cause.
  }
  if (r.exitCode == 0 || r.exitCode == 130) return {};
  if (r.timedOut || r.exitCode == 124)
    return "Backup wait limit was reached or the process was stopped (exit 124). If the Raw log ends at "
           "\"SMB pack flush\" or \"index flush\", the backup was last observed waiting for Windows to make "
           "repository writes durable. This can happen during SMB/NAS flushes even when ordinary share tests pass.";
  return std::string("Backup exited with code ") + std::to_string(r.exitCode) +
         " and no error text was captured. Check the Logs Raw tab for the last JSON line.";
}

// Best-effort removal of repo.lock after the bsafe.exe child process has
// exited.  When the service cancels/terminates the child, C++ destructors
// in the child do not run so RepoLock::~RepoLock never deletes the file.
// The service knows the child is gone at this point, so it is safe to
// remove the lock.  Retries briefly in case SMB/AV holds on the file.
static void try_remove_repo_lock(const std::wstring& repoPath) {
  if (repoPath.empty()) return;
  try {
    fs::path lockPath = fs::path(repoPath) / L"repo" / L"repo.lock";
    for (int i = 0; i < 5; ++i) {
      std::error_code ec;
      if (!fs::exists(lockPath, ec)) return;
      const std::string lockText = read_text_file_best_effort(lockPath);
      if (lock_owner_is_live(lockText, lockPath)) {
        append_audit_log("try_remove_repo_lock: repo.lock owner is still running; leaving lock in place",
                         BsafeStructuredLog::Level::Warn);
        return;
      }
      if (fs::remove(lockPath, ec)) {
        append_audit_log("try_remove_repo_lock: removed stale repo.lock");
        return;
      }
      Sleep(100);
    }
  } catch (...) {}
}

static void try_remove_bst_lock(const std::wstring& repoPath) {
  if (repoPath.empty()) return;
  try {
    fs::path lockPath = fs::path(repoPath) / L"bsafe.bst.lock";
    for (int i = 0; i < 5; ++i) {
      std::error_code ec;
      if (!fs::exists(lockPath, ec)) return;
      if (fs::remove(lockPath, ec)) {
        append_audit_log("try_remove_bst_lock: removed stale bsafe.bst.lock");
        return;
      }
      Sleep(100);
    }
  } catch (...) {}
}

static void try_remove_repo_locks(const std::wstring& repoPath) {
  try_remove_repo_lock(repoPath);
  try_remove_bst_lock(repoPath);
}

static bool store_repo_encrypt_password_from_ipc(const BsafeIpc::Message& req, const std::wstring& repo) {
  if (repo.empty()) return false;
  const std::string passwordUtf8 = BsafeIpc::get(req, "password");
  if (passwordUtf8.empty()) return false;
  return BsafeCore::SetRepoEncryptPassword(repo, widen_utf8(passwordUtf8));
}

static BsafeIpc::Message make_result(bool ok, const std::string& msg, const std::string& out,
                                     int exitCode, const std::string& errorCode);

static bool encrypted_plan_password_available(const BsafeIpc::Message& req, const std::wstring& repo) {
  if (!BsafeIpc::get(req, "password").empty()) return true;
  return !repo.empty() && BsafeCore::HasRepoEncryptPassword(repo);
}

static BsafeIpc::Message encrypted_plan_password_required_result() {
  return make_result(false,
                     "Encryption is enabled but no password is stored on this agent. Enter the encryption password "
                     "when saving the plan so scheduled and manager-run backups can unlock the repo.",
                     "", 2, "error.backup.encryption_password_missing");
}

static void run_scheduled_plan_worker(ScheduledPlan p) {
  // Caller (scheduler dispatch) acquires the slot; worker owns release.
  BackupSlotGuard backupGuard(true);
  SleepGuard sleepGuard; // prevent system sleep/hibernate for the duration of this backup
  const std::string planKey = schedule_plan_key(p);
  const std::string planName = p.name;
  const std::string volume;
  const std::string runStartedUtc = now_iso_utc();
  {
    std::lock_guard<std::mutex> lock(g_schedulerMtx);
    auto& rs = g_lastScheduleRun[planKey];
    rs.lastRunUtc = now_iso_utc();
    rs.lastResult = "running";
    rs.lastExitCode = 0;
    rs.lastError.clear();
  }
  append_audit_log("scheduler launching plan repo=" + narrow_utf8(p.repo) + " plan=" + p.name +
                   " mode=" + p.mode + " time=" + p.timeSpec,
                   BsafeStructuredLog::Level::Info);
  g_backupCancelRequested.store(false);
  std::string pauseToken = make_pause_token();
  if (!create_pause_events(pauseToken)) pauseToken.clear();
  {
    std::lock_guard<std::mutex> lock(g_activityMtx);
    g_activity = {};
    g_activity.operation = "backup";
    g_activity.status = "running";
    g_activity.phase = "starting";
    g_activity.planName = planName;
    g_activity.repoPath = narrow_utf8(p.repo);
    g_activity.source = "scheduler";
  }
  post_activity_event("backup", "running", "starting", planName, volume, 0, 0);
  MachineTelemetryState mt;
  std::vector<std::wstring> args{
      L"backup", L"--repo", p.repo, L"--plan", widen_utf8(p.name), L"--telemetry", L"--gc-after"};
  args.push_back(L"--vss-provider");
  args.push_back(L"microsoft");
  args.push_back(L"--vss-timeout-sec");
  args.push_back(L"180");
  if (!pauseToken.empty()) {
    args.push_back(L"--pause-token");
    args.push_back(widen_utf8(pauseToken));
  }
  // Single shared state machine for both the initial attempt and the
  // post-snapshot-stall retry. See backup_watchdog.h for the full design
  // notes; the constants below are the historical thresholds.
  const bsafe::service::WatchdogConfig kWatchdogCfg = load_backup_watchdog_config();

  auto run_with_watchdog = [&](const std::vector<std::wstring>& runArgs,
                               bsafe::service::BackupProgressWatchdog& wd) {
    ULONGLONG lastEmitTick = GetTickCount64();
    return BsafeCore::RunBsafeStream(
        runArgs,
        [&](const std::string& line) {
          if (line.empty()) return;
          auto parts = split_tabs(line);
          parse_telemetry_line(mt, parts);
          wd.on_progress(mt.currentBytes, is_monitored_work_phase(mt.phase), mt.phase,
                         is_backup_activity_without_bytes(parts, mt.phase));
          {
            std::lock_guard<std::mutex> lock(g_activityMtx);
            update_activity_from_telemetry(mt);
          }
          ULONGLONG nowTick = GetTickCount64();
          if (nowTick - lastEmitTick < 1500) return;
          lastEmitTick = nowTick;
          int pct = g_activity.progressPct;
          std::string phaseText = mt.phase.empty() ? "running" : mt.phase;
          std::string evStatus = (mt.phase == "paused") ? "paused" : "running";
          post_activity_event("backup", evStatus, phaseText, planName, volume, pct, mt.currentBytes, "",
                              mt.avgBps, mt.winBps, mt.etaSec, mt.elapsedSec);
        },
        (uint32_t)wd.absolute_timeout().count(),
        [&]() {
          if (g_stopping.load() || g_backupCancelRequested.load()) return true;
          return wd.check().kill;
        });
  };
  bsafe::service::BackupProgressWatchdog wd(kWatchdogCfg, /*enable_snapshot_stall=*/true);
  auto r = run_with_watchdog(args, wd);
  bool snapshotStallTriggered = wd.snapshot_stall_triggered();
  bool progressStallTriggered = wd.progress_stall_triggered();
  const bsafe::service::BackupProgressWatchdog* stallWd =
      progressStallTriggered ? &wd : nullptr;
  if (snapshotStallTriggered && !g_backupCancelRequested.load() && !g_stopping.load()) {
    append_audit_log("scheduler: snapshot stalled; retry --vss-no-writers", BsafeStructuredLog::Level::Warn);
    {
      std::lock_guard<std::mutex> lock(g_activityMtx);
      g_activity.status = "running";
      g_activity.phase = "retrying_snapshot";
      g_activity.lastError.clear();
    }
    post_activity_event("backup", "running", "retrying_snapshot", planName, volume, 1, 0);
    std::vector<std::wstring> retryArgs;
    for (size_t i = 0; i < args.size(); ++i) {
      if (args[i] == L"--vss-provider" || args[i] == L"--vss-timeout-sec") { ++i; continue; }
      retryArgs.push_back(args[i]);
    }
    retryArgs.push_back(L"--vss-no-writers");
    retryArgs.push_back(L"--vss-provider");
    retryArgs.push_back(L"microsoft");
    retryArgs.push_back(L"--vss-timeout-sec");
    retryArgs.push_back(L"120");
    mt = MachineTelemetryState{};
    // Fresh watchdog for the retry. Snapshot-stall kill is disabled here
    // because we have explicitly told VSS to skip writers; if the retry still
    // hangs on the snapshot phase the no-progress kill will catch it later.
    bsafe::service::BackupProgressWatchdog wdRetry(kWatchdogCfg, /*enable_snapshot_stall=*/false);
    r = run_with_watchdog(retryArgs, wdRetry);
    if (wdRetry.progress_stall_triggered()) {
      progressStallTriggered = true;
      stallWd = &wdRetry;
    }
  }
  clear_pause_events();
  try_remove_repo_locks(p.repo);
  {
    std::lock_guard<std::mutex> lock(g_stateMtx);
    g_lastOutput = r.output + (r.error.empty() ? "" : ("\n" + r.error));
  }
  g_backupCancelRequested.store(false);
  // A watchdog stall kill terminates the child with exit 130, but that is *not*
  // a user cancel. Surface it as a timeout for reporting and audit logs so the
  // operator does not think they pressed Cancel.
  if (progressStallTriggered && stallWd) {
    r.timedOut = true;
    append_audit_log(std::string("scheduler: backup made no PROGRESS for ") +
                         std::to_string(watchdog_stall_minutes(*stallWd)) +
                         " min on plan=" + p.name +
                         (stallWd->last_stall_was_flush_phase() ? "; killed (flush-phase watchdog)."
                                                                : "; killed (no-progress watchdog)."),
                     BsafeStructuredLog::Level::Warn);
  }
  const bool cancelled = (r.exitCode == 130) && !progressStallTriggered;
  const std::string finalErr = backup_final_error_message(r, r.error, mt.lastError);
  // Truthful repo record: when WE killed the child (watchdog / absolute
  // timeout), the engine was force-terminated before it could write its own
  // bsafe.bst <last_run>, so the repo would otherwise keep reporting the
  // previous successful run. Stamp a failure record so status/Recover/Manager
  // and the GUI plan list all agree with the durable event log.
  const bool serviceKilled =
      (r.exitCode != 0) && !cancelled && (r.timedOut || r.exitCode == kExitCodeWatchdogTimeout);
  if (serviceKilled) {
    try {
      BsafeCore::RecordBackupOutcomeToBst(p.repo, "backup", "failure", planName, volume,
                                          runStartedUtc, now_iso_utc(), mt.elapsedSec,
                                          mt.currentBytes, finalErr);
    } catch (...) {
      append_audit_log("scheduler: failed to stamp killed-backup outcome into bsafe.bst for plan=" + p.name,
                       BsafeStructuredLog::Level::Warn);
    }
  }
  {
    std::lock_guard<std::mutex> lock(g_schedulerMtx);
    auto& rs = g_lastScheduleRun[planKey];
    rs.lastRunUtc = now_iso_utc();
    rs.lastResult = (r.exitCode == 0) ? "success" : (cancelled ? "cancelled" : "failure");
    rs.lastExitCode = r.exitCode;
    rs.lastError = (r.exitCode == 0) ? std::string() : finalErr;
  }
  save_schedule_run_state();
  {
    std::lock_guard<std::mutex> lock(g_activityMtx);
    g_activity.status = (r.exitCode == 0) ? "success" : (cancelled ? "cancelled" : "failure");
    g_activity.phase = (r.exitCode == 0) ? "completed" : (cancelled ? "cancelled" : "failed");
    if (r.exitCode == 0) g_activity.progressPct = 100;
    if (r.exitCode != 0) g_activity.lastError = finalErr;
  }
  std::string st = (r.exitCode == 0) ? "success" : (cancelled ? "cancelled" : "failure");
  std::string endPhase = (r.exitCode == 0) ? "completed" : (cancelled ? "cancelled" : "failed");
  int pct = (r.exitCode == 0) ? 100 : (mt.totalBytes > 0 ? (int)((mt.currentBytes * 100ULL) / mt.totalBytes) : -1);
  post_activity_event("backup", st, endPhase, planName, volume, pct, mt.currentBytes, finalErr, mt.avgBps, mt.winBps,
                      mt.etaSec, mt.elapsedSec);
  append_audit_log(std::string("scheduler plan finished plan=") + p.name +
                   " exit=" + std::to_string(r.exitCode) + (cancelled ? " (cancelled)" : ""),
                   r.exitCode == 0 ? BsafeStructuredLog::Level::Info : BsafeStructuredLog::Level::Error);
  {
    const std::string combined = r.output + (r.error.empty() ? "" : ("\n" + r.error));
    append_agent_ui_activity_jsonl("backup", st, (st == "success" || st == "cancelled") ? std::string() : finalErr,
                                   narrow_utf8(p.repo), planName, combined,
                                   r.exitCode, r.timedOut, mt.elapsedSec, mt.phase);
  }
  {
    const std::string level = (st == "success") ? "info" : (st == "cancelled" ? "warning" : "error");
    const std::string msg =
        (st == "success")
            ? (std::string("Scheduled backup completed for plan ") + p.name + ".")
            : (st == "cancelled")
                  ? (std::string("Scheduled backup cancelled for plan ") + p.name + ".")
                  : (std::string("Scheduled backup failed for plan ") + p.name + ".");
    const std::string errS =
        (st == "success" || st == "cancelled") ? std::string() : first_line_clamp_utf8(finalErr, 900);
    post_manager_agent_log("backup_schedule", level, "backup", planName, "scheduler", msg, narrow_utf8(p.repo),
                           r.exitCode, p.mode, p.timeSpec, errS);
  }

}

// Audit H1 + H2: returns true iff the worker thread was successfully
// spawned (i.e. the backup slot was reserved). The caller uses this
// to decide whether to stamp g_lastScheduleFireMinute, so that a
// busy-slot reject re-fires on the next tick instead of getting
// silently skipped for the rest of the minute.
static bool run_scheduled_plan(const ScheduledPlan& p) {
  // Reserve the exclusive backup slot before spawning the worker so a manual
  // plan_run or remote backup that arrives between this dispatch and the
  // worker actually starting cannot win the race. The worker takes ownership
  // and releases on completion.
  if (!try_reserve_backup_slot("scheduled:" + p.name)) {
    append_audit_log("scheduler: skip plan=" + p.name +
                         " (backup slot busy with " + current_backup_slot_owner() + ")",
                     BsafeStructuredLog::Level::Warn);
    return false;
  }
  std::thread t([p]() {
    try {
      run_scheduled_plan_worker(p);
    } catch (const std::exception& ex) {
      // Audit H2: previously a worker exception left lastResult ==
      // "running" indefinitely. The scheduler dispatch tick reads
      // lastResult before deciding whether to fire and silently
      // skipped any plan stuck in that state, so a single bad
      // throw permanently disabled the plan until service restart.
      // Mark the run as failed so the next tick can re-evaluate.
      {
        std::lock_guard<std::mutex> lock(g_schedulerMtx);
        auto& rs = g_lastScheduleRun[schedule_plan_key(p)];
        if (rs.lastResult == "running") {
          rs.lastResult = "fail";
          rs.lastExitCode = -1;
          rs.lastError = std::string("worker threw: ") + ex.what();
        }
      }
      save_schedule_run_state();
      append_audit_log(std::string("scheduler: worker threw for plan=") + p.name +
                           " : " + ex.what(),
                       BsafeStructuredLog::Level::Error);
    } catch (...) {
      // Unknown-exception path: same recovery as above, with a
      // generic reason string. run_scheduled_plan_worker owns its
      // BackupSlotGuard which releases on unwind, so the lock isn't
      // held; we only need to clear the sticky lastResult.
      {
        std::lock_guard<std::mutex> lock(g_schedulerMtx);
        auto& rs = g_lastScheduleRun[schedule_plan_key(p)];
        if (rs.lastResult == "running") {
          rs.lastResult = "fail";
          rs.lastExitCode = -1;
          rs.lastError = "worker threw (unknown exception)";
        }
      }
      save_schedule_run_state();
      append_audit_log("scheduler: worker threw for plan=" + p.name +
                           " (unknown exception)",
                       BsafeStructuredLog::Level::Error);
    }
  });
  t.detach();
  return true;
}

static void run_plan_run_worker(std::wstring repo, std::string planName) {
  // Caller (plan_run IPC handler) acquires the slot; worker owns release.
  BackupSlotGuard backupGuard(true);
  SleepGuard sleepGuard; // prevent system sleep/hibernate for the duration of this backup
  const std::string planNameCopy = planName;
  const std::string volume;
  const std::string runStartedUtc = now_iso_utc();
  {
    std::lock_guard<std::mutex> lock(g_activityMtx);
    g_activity = {};
    g_activity.operation = "backup";
    g_activity.status = "running";
    g_activity.phase = "starting";
    g_activity.planName = planNameCopy;
    g_activity.repoPath = narrow_utf8(repo);
    g_activity.source = "manual";
  }
  post_activity_event("backup", "running", "starting", planNameCopy, volume, 0, 0);
  append_audit_log("manual plan_run repo=" + narrow_utf8(repo) + " plan=" + planNameCopy,
                   BsafeStructuredLog::Level::Info);
  g_backupCancelRequested.store(false);
  std::string pauseToken = make_pause_token();
  if (!create_pause_events(pauseToken)) pauseToken.clear();
  MachineTelemetryState mt;
  std::vector<std::wstring> args{
      L"backup", L"--repo", repo, L"--plan", widen_utf8(planNameCopy), L"--telemetry", L"--gc-after"};
  args.push_back(L"--vss-provider");
  args.push_back(L"microsoft");
  args.push_back(L"--vss-timeout-sec");
  args.push_back(L"180");
  if (!pauseToken.empty()) {
    args.push_back(L"--pause-token");
    args.push_back(widen_utf8(pauseToken));
  }
  // Single shared state machine for both attempts. See backup_watchdog.h.
  const bsafe::service::WatchdogConfig kWatchdogCfg = load_backup_watchdog_config();

  auto run_with_watchdog = [&](const std::vector<std::wstring>& runArgs,
                               bsafe::service::BackupProgressWatchdog& wd) {
    ULONGLONG lastEmitTick = GetTickCount64();
    return BsafeCore::RunBsafeStream(
        runArgs,
        [&](const std::string& line) {
          if (line.empty()) return;
          auto parts = split_tabs(line);
          parse_telemetry_line(mt, parts);
          wd.on_progress(mt.currentBytes, is_monitored_work_phase(mt.phase), mt.phase,
                         is_backup_activity_without_bytes(parts, mt.phase));
          {
            std::lock_guard<std::mutex> lock(g_activityMtx);
            update_activity_from_telemetry(mt);
          }
          ULONGLONG nowTick = GetTickCount64();
          if (nowTick - lastEmitTick < 1500) return;
          lastEmitTick = nowTick;
          int pct = g_activity.progressPct;
          std::string phaseText = mt.phase.empty() ? "running" : mt.phase;
          std::string evStatus = (mt.phase == "paused") ? "paused" : "running";
          post_activity_event("backup", evStatus, phaseText, planNameCopy, volume, pct, mt.currentBytes, "",
                              mt.avgBps, mt.winBps, mt.etaSec, mt.elapsedSec);
        },
        (uint32_t)wd.absolute_timeout().count(),
        [&]() {
          if (g_stopping.load() || g_backupCancelRequested.load()) return true;
          return wd.check().kill;
        });
  };
  bsafe::service::BackupProgressWatchdog wd(kWatchdogCfg, /*enable_snapshot_stall=*/true);
  auto r = run_with_watchdog(args, wd);
  bool snapshotStallTriggered = wd.snapshot_stall_triggered();
  bool progressStallTriggered = wd.progress_stall_triggered();
  const bsafe::service::BackupProgressWatchdog* stallWd =
      progressStallTriggered ? &wd : nullptr;
  if (snapshotStallTriggered && !g_backupCancelRequested.load() && !g_stopping.load()) {
    append_audit_log("manual: snapshot stalled; retry --vss-no-writers", BsafeStructuredLog::Level::Warn);
    {
      std::lock_guard<std::mutex> lock(g_activityMtx);
      g_activity.status = "running";
      g_activity.phase = "retrying_snapshot";
      g_activity.lastError.clear();
    }
    post_activity_event("backup", "running", "retrying_snapshot", planNameCopy, volume, 1, 0);
    std::vector<std::wstring> retryArgs;
    for (size_t i = 0; i < args.size(); ++i) {
      if (args[i] == L"--vss-provider" || args[i] == L"--vss-timeout-sec") { ++i; continue; }
      retryArgs.push_back(args[i]);
    }
    retryArgs.push_back(L"--vss-no-writers");
    retryArgs.push_back(L"--vss-provider");
    retryArgs.push_back(L"microsoft");
    retryArgs.push_back(L"--vss-timeout-sec");
    retryArgs.push_back(L"120");
    mt = MachineTelemetryState{};
    bsafe::service::BackupProgressWatchdog wdRetry(kWatchdogCfg, /*enable_snapshot_stall=*/false);
    r = run_with_watchdog(retryArgs, wdRetry);
    if (wdRetry.progress_stall_triggered()) {
      progressStallTriggered = true;
      stallWd = &wdRetry;
    }
  }
  clear_pause_events();
  try_remove_repo_locks(repo);
  {
    std::lock_guard<std::mutex> lock(g_stateMtx);
    g_lastOutput = r.output + (r.error.empty() ? "" : ("\n" + r.error));
  }
  g_backupCancelRequested.store(false);
  if (progressStallTriggered && stallWd) {
    r.timedOut = true;
    append_audit_log(std::string("manual: backup made no PROGRESS for ") +
                         std::to_string(watchdog_stall_minutes(*stallWd)) +
                         " min on plan=" + planNameCopy +
                         (stallWd->last_stall_was_flush_phase() ? "; killed (flush-phase watchdog)."
                                                                : "; killed (no-progress watchdog)."),
                     BsafeStructuredLog::Level::Warn);
  }
  const bool cancelled = (r.exitCode == 130) && !progressStallTriggered;
  const std::string finalErr = backup_final_error_message(r, r.error, mt.lastError);
  // See run_scheduled_plan_worker: stamp a truthful failure into bsafe.bst when
  // WE killed the child, since the engine never got to write its own record.
  const bool serviceKilled =
      (r.exitCode != 0) && !cancelled && (r.timedOut || r.exitCode == kExitCodeWatchdogTimeout);
  if (serviceKilled) {
    try {
      BsafeCore::RecordBackupOutcomeToBst(repo, "backup", "failure", planNameCopy, volume,
                                          runStartedUtc, now_iso_utc(), mt.elapsedSec,
                                          mt.currentBytes, finalErr);
    } catch (...) {
      append_audit_log("manual: failed to stamp killed-backup outcome into bsafe.bst for plan=" + planNameCopy,
                       BsafeStructuredLog::Level::Warn);
    }
  }
  {
    std::lock_guard<std::mutex> lock(g_activityMtx);
    g_activity.status = (r.exitCode == 0) ? "success" : (cancelled ? "cancelled" : "failure");
    g_activity.phase = (r.exitCode == 0) ? "completed" : (cancelled ? "cancelled" : "failed");
    if (r.exitCode == 0) g_activity.progressPct = 100;
    if (r.exitCode != 0) g_activity.lastError = finalErr;
  }
  const std::string planKey = schedule_plan_key(repo, planNameCopy);
  {
    std::lock_guard<std::mutex> lock(g_schedulerMtx);
    auto& rs = g_lastScheduleRun[planKey];
    rs.lastRunUtc = now_iso_utc();
    rs.lastResult = (r.exitCode == 0) ? "success" : (cancelled ? "cancelled" : "failure");
    rs.lastExitCode = r.exitCode;
    rs.lastError = (r.exitCode == 0) ? std::string() : finalErr;
  }
  save_schedule_run_state();
  std::string st = (r.exitCode == 0) ? "success" : (cancelled ? "cancelled" : "failure");
  std::string endPhase = (r.exitCode == 0) ? "completed" : (cancelled ? "cancelled" : "failed");
  int pct = (r.exitCode == 0) ? 100 : (mt.totalBytes > 0 ? (int)((mt.currentBytes * 100ULL) / mt.totalBytes) : -1);
  post_activity_event("backup", st, endPhase, planNameCopy, volume, pct, mt.currentBytes, finalErr, mt.avgBps, mt.winBps,
                      mt.etaSec, mt.elapsedSec);
  append_audit_log(std::string("manual plan_run finished plan=") + planNameCopy + " exit=" + std::to_string(r.exitCode),
                   r.exitCode == 0 ? BsafeStructuredLog::Level::Info : BsafeStructuredLog::Level::Error);
  {
    const std::string combined = r.output + (r.error.empty() ? "" : ("\n" + r.error));
    append_agent_ui_activity_jsonl("backup", st, (st == "success" || st == "cancelled") ? std::string() : finalErr,
                                   narrow_utf8(repo), planNameCopy, combined,
                                   r.exitCode, r.timedOut, mt.elapsedSec, mt.phase);
  }
  {
    const std::string level = (st == "success") ? "info" : (st == "cancelled" ? "warning" : "error");
    const std::string msg =
        (st == "success")
            ? (std::string("Manual backup completed for plan ") + planNameCopy + ".")
            : (st == "cancelled")
                  ? (std::string("Manual backup cancelled for plan ") + planNameCopy + ".")
                  : (std::string("Manual backup failed for plan ") + planNameCopy + ".");
    const std::string errS =
        (st == "success" || st == "cancelled") ? std::string() : first_line_clamp_utf8(finalErr, 900);
    post_manager_agent_log("backup_manual", level, "backup", planNameCopy, "manual", msg, narrow_utf8(repo), r.exitCode,
                           "", "", errS);
  }
}

static std::wstring lower_wide_copy(std::wstring s);

static uint32_t operation_timeout_ms(const std::string& op, uint32_t fallbackMs) {
  const std::string l = lower_ascii_copy(op);
  if (l == "backup" || l == "restore") return 6u * 60u * 60u * 1000u;
  if (l == "verify" || l == "gc" || l == "repack") return 2u * 60u * 60u * 1000u;
  if (l == "get-details" || l == "store-bitlocker") return 10u * 60u * 1000u;
  if (l == "recovery-kit") return 20u * 60u * 1000u;
  return fallbackMs;
}

// Service / Manager remote CLI: recovery-kit is allowed only in tight subsets so secrets are
// not passed on argv (repo passphrase / recovery passphrase come from CredMan or generation).
static bool is_recovery_kit_cli_allowed(const std::vector<std::wstring>& args, std::string& reason) {
  if (args.size() < 3) {
    reason = "recovery-kit requires a subcommand";
    return false;
  }
  if (lower_wide_copy(args[0]) != L"recovery-kit") {
    reason = "unexpected command";
    return false;
  }
  const std::wstring sub = lower_wide_copy(args[1]);
  if (sub != L"export" && sub != L"escrow-create") {
    reason = "recovery-kit subcommand must be export or escrow-create";
    return false;
  }

  size_t repoCount = 0, outCount = 0, labelCount = 0, genCount = 0;
  for (size_t i = 2; i < args.size(); ++i) {
    const std::wstring& t = args[i];
    if (t.empty() || t[0] != L'-') {
      reason = "recovery-kit unexpected positional argument";
      return false;
    }
    const std::wstring tl = lower_wide_copy(t);
    const bool takesValue = (tl == L"--repo" || tl == L"--out" || tl == L"--recovery-label");
    bool allowed = false;
    if (tl == L"--repo" || tl == L"--out") allowed = true;
    else if (sub == L"export" && tl == L"--recovery-label") allowed = true;
    else if (sub == L"escrow-create" && tl == L"--recovery-password-generate") allowed = true;
    if (!allowed) {
      reason = "recovery-kit flag not allowed via service";
      return false;
    }
    if (tl == L"--recovery-password-generate") {
      ++genCount;
      continue;
    }
    if (takesValue) {
      if (i + 1 >= args.size() || args[i + 1].empty() || args[i + 1][0] == L'-') {
        reason = "recovery-kit missing flag value";
        return false;
      }
      if (tl == L"--repo") ++repoCount;
      if (tl == L"--out") ++outCount;
      if (tl == L"--recovery-label") ++labelCount;
      ++i;
    }
  }

  if (repoCount != 1 || outCount != 1) {
    reason = "recovery-kit requires exactly one --repo and one --out";
    return false;
  }
  if (labelCount > 1) {
    reason = "recovery-kit: at most one --recovery-label";
    return false;
  }
  if (sub == L"escrow-create") {
    if (genCount != 1) {
      reason = "recovery-kit escrow-create requires --recovery-password-generate";
      return false;
    }
  } else if (genCount != 0) {
    reason = "recovery-kit export must not use --recovery-password-generate";
    return false;
  }
  return true;
}

static bool is_cli_allowed(const std::vector<std::wstring>& args, std::string& reason) {
  static const std::set<std::wstring> kAllow = {
      L"backup", L"restore", L"export-wim",
      L"list", L"status", L"diag",
      L"plan-add", L"plan-update", L"plan-delete", L"plan-list", L"plan-run",
      L"get-details", L"put-details", L"store-bitlocker",
      L"license-status", L"license-refresh", L"license-clear-cache", L"license-activate",
      L"set-server", L"unset-server", L"gc", L"repack", L"verify", L"get", L"browse",
      L"report-email-get", L"report-email-set", L"report-email-clear", L"report-email-test"};
  if (args.empty()) {
    reason = "empty command";
    return false;
  }
  std::wstring cmd = args[0];
  std::transform(cmd.begin(), cmd.end(), cmd.begin(), [](wchar_t c) { return (wchar_t)towlower(c); });
  if (cmd == L"recovery-kit") return is_recovery_kit_cli_allowed(args, reason);
  if (kAllow.find(cmd) == kAllow.end()) {
    reason = "command not allowed in service mode";
    return false;
  }
  for (const auto& a : args) {
    if (a.size() > 4096) {
      reason = "argument too long";
      return false;
    }
  }
  return true;
}

static std::string lower_ascii_copy(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
  return s;
}

static std::string redact_license_key_args(std::string args) {
  auto mask_after_token = [&](const std::string& token) {
    size_t pos = 0;
    while ((pos = args.find(token, pos)) != std::string::npos) {
      size_t start = pos + token.size();
      while (start < args.size() && std::isspace((unsigned char)args[start])) ++start;
      if (start >= args.size()) break;
      size_t end = start;
      bool quoted = (args[start] == '"' || args[start] == '\'');
      char quote = quoted ? args[start] : '\0';
      if (quoted) {
        ++start;
        end = start;
        while (end < args.size() && args[end] != quote) ++end;
      } else {
        while (end < args.size() && !std::isspace((unsigned char)args[end])) ++end;
      }
      if (end > start) args.replace(start, end - start, "***REDACTED***");
      pos = start + 12;
    }
  };
  auto mask_after_equals = [&](const std::string& token) {
    size_t pos = 0;
    while ((pos = args.find(token, pos)) != std::string::npos) {
      size_t start = pos + token.size();
      if (start >= args.size()) break;
      size_t end = start;
      while (end < args.size() && !std::isspace((unsigned char)args[end])) ++end;
      if (end > start) args.replace(start, end - start, "***REDACTED***");
      pos = start + 12;
    }
  };
  mask_after_token("--license-key");
  mask_after_equals("--license-key=");
  mask_after_token("--password");
  mask_after_equals("--password=");
  mask_after_token("--api-key");
  mask_after_equals("--api-key=");
  mask_after_token("--pairing-secret");
  mask_after_equals("--pairing-secret=");
  mask_after_token("--pass");
  mask_after_equals("--pass=");
  mask_after_token("--recovery-password");
  mask_after_equals("--recovery-password=");
  return args;
}

static bool is_sensitive_field_name(const std::string& name) {
  std::string lower = lower_ascii_copy(name);
  return lower.find("password") != std::string::npos ||
         lower.find("secret") != std::string::npos ||
         lower.find("apikey") != std::string::npos ||
         lower.find("api_key") != std::string::npos ||
         lower.find("licensekey") != std::string::npos ||
         lower.find("license_key") != std::string::npos ||
         lower.find("token") != std::string::npos ||
         lower.find("credential") != std::string::npos ||
         lower.find("accesskey") != std::string::npos ||
         lower.find("access_key") != std::string::npos ||
         lower.find("managerkey") != std::string::npos;
}

static std::string redact_remote_field_value(const std::string& name, const std::string& value) {
  if (value.empty() || !is_sensitive_field_name(name)) return value;
  return "********(len=" + std::to_string(value.size()) + ")";
}

static std::wstring lower_wide_copy(std::wstring s) {
  std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) { return (wchar_t)towlower(c); });
  return s;
}

static std::wstring get_process_image_path(DWORD pid, std::string& reason) {
  HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!hProc) {
    reason = "OpenProcess failed";
    return {};
  }
  wchar_t buf[2048] = {};
  DWORD n = (DWORD)std::size(buf);
  if (!QueryFullProcessImageNameW(hProc, 0, buf, &n) || n == 0) {
    CloseHandle(hProc);
    reason = "QueryFullProcessImageNameW failed";
    return {};
  }
  CloseHandle(hProc);
  return std::wstring(buf, buf + n);
}

static bool path_has_prefix_ci(const std::wstring& imageLower, std::wstring rootLower) {
  if (rootLower.empty()) return false;
  if (rootLower.back() != L'\\' && rootLower.back() != L'/') rootLower.push_back(L'\\');
  return imageLower.rfind(rootLower, 0) == 0;
}

static bool is_under_program_files(const std::wstring& imagePath) {
  const std::wstring imageLower = lower_wide_copy(imagePath);

  // Env roots (often C:\ even when Agent was installed to D:\Program Files\...).
  wchar_t pf[MAX_PATH] = {};
  wchar_t pfx86[MAX_PATH] = {};
  DWORD nPf = GetEnvironmentVariableW(L"ProgramFiles", pf, MAX_PATH);
  DWORD nPf86 = GetEnvironmentVariableW(L"ProgramFiles(x86)", pfx86, MAX_PATH);
  if (nPf > 0 && path_has_prefix_ci(imageLower, lower_wide_copy(pf))) return true;
  if (nPf86 > 0 && path_has_prefix_ci(imageLower, lower_wide_copy(pfx86))) return true;

  // Service install directory (siblings: bsafe_ui.exe next to bsafe_service.exe).
  wchar_t mod[MAX_PATH * 2] = {};
  const DWORD nMod = GetModuleFileNameW(nullptr, mod, (DWORD)std::size(mod));
  if (nMod > 0 && nMod < std::size(mod)) {
    std::wstring serviceDir = lower_wide_copy(fs::path(mod).parent_path().wstring());
    if (path_has_prefix_ci(imageLower, serviceDir)) return true;
  }

  // Registry InstallDir when present (custom layout / redirected Program Files).
  {
    const std::string installDirUtf8 =
        get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe", L"InstallDir", "");
    if (!installDirUtf8.empty()) {
      int n = MultiByteToWideChar(CP_UTF8, 0, installDirUtf8.data(), (int)installDirUtf8.size(),
                                  nullptr, 0);
      if (n > 0) {
        std::wstring installDir(n, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, installDirUtf8.data(), (int)installDirUtf8.size(),
                            &installDir[0], n);
        if (path_has_prefix_ci(imageLower, lower_wide_copy(installDir))) return true;
      }
    }
  }

  // Any drive's "\Program Files\" or "\Program Files (x86)\" (D:\Program Files\BSAFE\...).
  // Still gated by the allowlisted exe name check in is_trusted_pipe_client.
  if (imageLower.size() > 3 && imageLower[1] == L':' &&
      (imageLower[2] == L'\\' || imageLower[2] == L'/')) {
    const wchar_t* rest = imageLower.c_str() + 3;
    if (wcsncmp(rest, L"program files\\", 14) == 0) return true;
    if (wcsncmp(rest, L"program files (x86)\\", 20) == 0) return true;
  }
  return false;
}

static bool is_self_service_recover_verb(const std::string& verb) {
  // Exact allowlist only — never a prefix. New verbs must be added deliberately
  // so they do not inherit the non-Admin trust skip by accident.
  return verb == "recover_self_probe" || verb == "recover_self_list" ||
         verb == "recover_self_get" || verb == "recover_self_job_status" ||
         verb == "recover_self_job_cancel";
}

static bool is_liveguard_ui_verb(const std::string& verb) {
  return verb == "liveguard_status" || verb == "liveguard_list" ||
         verb == "liveguard_get_config" || verb == "liveguard_configure" ||
         verb == "liveguard_capture" || verb == "liveguard_track" ||
         verb == "liveguard_untrack" || verb == "liveguard_purge" ||
         verb == "liveguard_list_versions" || verb == "liveguard_restore";
}

static bool requires_trusted_local_client(const std::string& verb) {
  return !(verb == "status");
}

// Token-based identity check on the impersonated pipe client. Returns true if
// the caller is LocalSystem or a member of the local Administrators group.
// On failure, populates `reason`. This is the cryptographic-grade identity
// signal that the path-based exe allowlist cannot provide on its own (any
// process injected into bsafe_ui.exe would pass the path check; it cannot
// also forge a SYSTEM token).
static bool client_token_is_privileged(HANDLE pipe, std::string& reason) {
  if (!ImpersonateNamedPipeClient(pipe)) {
    DWORD err = GetLastError();
    reason = "ImpersonateNamedPipeClient failed (" + std::to_string(err) + ")";
    return false;
  }
  bool isPrivileged = false;
  HANDLE hTok = nullptr;
  if (OpenThreadToken(GetCurrentThread(), TOKEN_QUERY | TOKEN_DUPLICATE, TRUE, &hTok)) {
    HANDLE hImp = nullptr;
    if (DuplicateToken(hTok, SecurityImpersonation, &hImp)) {
      // LocalSystem (S-1-5-18)
      SID_IDENTIFIER_AUTHORITY ntAuth = SECURITY_NT_AUTHORITY;
      PSID systemSid = nullptr;
      if (AllocateAndInitializeSid(&ntAuth, 1, SECURITY_LOCAL_SYSTEM_RID,
                                   0, 0, 0, 0, 0, 0, 0, &systemSid)) {
        BOOL isMember = FALSE;
        if (CheckTokenMembership(hImp, systemSid, &isMember) && isMember) {
          isPrivileged = true;
        }
        FreeSid(systemSid);
      }
      // BUILTIN\Administrators (S-1-5-32-544)
      if (!isPrivileged) {
        PSID adminSid = nullptr;
        if (AllocateAndInitializeSid(&ntAuth, 2, SECURITY_BUILTIN_DOMAIN_RID,
                                     DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &adminSid)) {
          BOOL isMember = FALSE;
          // CheckTokenMembership honours UAC's filtered token; for admin
          // processes that have not been elevated this returns FALSE, which
          // is what we want: privileged IPC requires an elevated caller.
          if (CheckTokenMembership(hImp, adminSid, &isMember) && isMember) {
            isPrivileged = true;
          }
          FreeSid(adminSid);
        }
      }
      CloseHandle(hImp);
    } else {
      reason = "DuplicateToken failed (" + std::to_string(GetLastError()) + ")";
    }
    CloseHandle(hTok);
  } else {
    reason = "OpenThreadToken failed (" + std::to_string(GetLastError()) + ")";
  }
  RevertToSelf();
  if (!isPrivileged && reason.empty()) {
    reason = "caller is not LocalSystem and not a member of Administrators";
  }
  return isPrivileged;
}

static bool is_trusted_pipe_client(HANDLE pipe, const std::string& verb, std::string& reason) {
  std::string trustMode = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"LocalIpcTrustMode", "");
  if (trustMode.empty()) {
    char buf[64] = {};
    DWORD n = GetEnvironmentVariableA("BSAFE_LOCAL_IPC_TRUST_MODE", buf, (DWORD)sizeof(buf));
    if (n > 0 && n < sizeof(buf)) trustMode.assign(buf, buf + n);
  }
  trustMode = lower_ascii_copy(trim_copy(trustMode));
  if (trustMode.empty()) trustMode = "enforced";
  if (trustMode == "off") return true;
  // Trust modes:
  //   off                 - no checks (dev only)
  //   permissive          - exe path check, token check is best-effort
  //   path-only           - exe path check only (legacy default, logs warning)
  //   enforced (default)  - exe path check + caller must be LocalSystem or
  //                         elevated Administrator
  if (trustMode != "enforced" && trustMode != "permissive" && trustMode != "path-only") {
    trustMode = "enforced";
  }

  DWORD pid = 0;
  if (!GetNamedPipeClientProcessId(pipe, &pid) || pid == 0) {
    reason = "could not resolve client process id";
    return trustMode == "permissive";
  }
  std::string why;
  std::wstring imagePath = get_process_image_path(pid, why);
  if (imagePath.empty()) {
    reason = why;
    return trustMode == "permissive";
  }

  const std::wstring base = lower_wide_copy(fs::path(imagePath).filename().wstring());
  const bool exeAllowlisted =
      (base == L"bsafe_ui.exe" || base == L"bsafe.exe" || base == L"bsafe_service.exe" ||
       base == L"bsafe_flashback.exe" || base == L"bsafe_liveguard.exe");
  if (!exeAllowlisted) {
    reason = "client executable not allowlisted";
    if (trustMode == "permissive") return true;
    return false;
  }
  if (!is_under_program_files(imagePath)) {
    reason = "client executable not under Program Files";
    if (trustMode == "permissive") return true;
    return false;
  }

  // Defense in depth: path check alone is bypassable by injection into an
  // allowlisted exe. In enforced mode, Admin/SYSTEM is required — except for
  // the exact self-service recover verbs, and only when the caller image is
  // bsafe_flashback.exe (AccessCheck is the real authZ). Elevated Agent UI /
  // CLI can still call those verbs via the privileged path below. LiveGuard
  // UI (bsafe_liveguard.exe) uses the same pattern for liveguard_* verbs.
  if (trustMode == "enforced") {
    if (is_self_service_recover_verb(verb) && base == L"bsafe_flashback.exe") {
      return true;
    }
    if (is_liveguard_ui_verb(verb) && base == L"bsafe_liveguard.exe") {
      return true;
    }
    std::string tokenReason;
    if (!client_token_is_privileged(pipe, tokenReason)) {
      reason = "token check failed: " + tokenReason;
      return false;
    }
    return true;
  }
  if (trustMode == "path-only" || trustMode == "permissive") {
    static std::atomic<bool> warnedWeak{false};
    if (!warnedWeak.exchange(true)) {
      append_audit_log(
          "WARNING: LocalIpcTrustMode=" + trustMode +
              " - caller token is NOT being checked. Set to 'enforced' for production.",
          BsafeStructuredLog::Level::Warn);
    }
    return true;
  }
  return true;
}

static std::wstring widen_utf8(const std::string& s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
  std::wstring w(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
  return w;
}

static std::string narrow_utf8(const std::wstring& w) {
  if (w.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  std::string s(n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
  return s;
}

static DWORD g_svcCheckpoint = 0;

static void set_service_state(DWORD state, DWORD win32Exit = NO_ERROR, DWORD waitHint = 0) {
  if (!g_statusHandle) return;
  g_serviceStatus.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
  g_serviceStatus.dwCurrentState = state;
  g_serviceStatus.dwControlsAccepted = (state == SERVICE_RUNNING) ? (SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN) : 0;
  g_serviceStatus.dwWin32ExitCode = win32Exit;
  g_serviceStatus.dwWaitHint = waitHint;
  if (state == SERVICE_START_PENDING || state == SERVICE_STOP_PENDING)
    g_serviceStatus.dwCheckPoint = ++g_svcCheckpoint;
  else
    g_serviceStatus.dwCheckPoint = 0;
  SetServiceStatus(g_statusHandle, &g_serviceStatus);
}

static bool check_license_active(const std::wstring& repo, std::string& errOut) {
  // Open-source BSAFE: no license portal. Always allowed.
  (void)repo;
  errOut.clear();
  return true;
}

static bool check_remote_commands_allowed(const std::wstring& repo, std::string& errOut) {
  auto pol = BsafeCore::GetLicensePolicy(repo);
  if (pol.activated && pol.canRemoteCommand) return true;
  if (!repo.empty()) {
    auto status = BsafeCore::LicenseStatus(repo);
    if (status.exitCode == 0) {
      auto polRetry = BsafeCore::GetLicensePolicy(repo);
      if (polRetry.activated && polRetry.canRemoteCommand) return true;
    }
  }
  errOut = pol.activated
      ? "Current license does not allow remote commands from Manager."
      : "No active license. Activate a license before accepting remote commands from Manager.";
  return false;
}

static BsafeIpc::Message make_result(bool ok, const std::string& msg, const std::string& out = "", int exitCode = 0,
                                     const std::string& errorCode = "") {
  BsafeIpc::Message resp;
  resp.verb = "response";
  resp.fields["ok"] = ok ? "1" : "0";
  resp.fields["message"] = msg;
  resp.fields["output"] = out;
  resp.fields["exitCode"] = std::to_string(exitCode);
  resp.fields["errorCode"] = errorCode.empty() ? (ok ? "ok" : "error.internal") : errorCode;
  return resp;
}

// Audit W9.3: emit a single, structured "license_state" field on every
// license_* IPC response so the UI never has to substring-search the free-
// text message / output to figure out whether the license is active. Values:
//   "active"   - policy says activated and no expired/revoked signal
//   "expired"  - bsafe.exe printed an expiry message
//   "revoked"  - bsafe.exe printed a revocation message
//   "inactive" - everything else (no license, activation refused, cleared)
// Also fills the existing flat fields (license_plan, license_activated, ...)
// so older UI builds that read those continue to work.
static void populate_license_state_fields(BsafeIpc::Message& resp,
                                          const BsafeCore::LicensePolicySnapshot& pol,
                                          const BsafeCore::ExecResult& cliResult,
                                          const std::wstring& repo = L"") {
  resp.fields["license_plan"] = pol.planName;
  resp.fields["license_plan_id"] = pol.planId;
  resp.fields["license_activated"] = pol.activated ? "1" : "0";
  resp.fields["can_remote_command"] = pol.canRemoteCommand ? "1" : "0";
  resp.fields["can_bare_metal"] = pol.canBareMetal ? "1" : "0";
  resp.fields["can_delta"] = pol.canDelta ? "1" : "0";
  resp.fields["can_encryption"] = pol.canEncryption ? "1" : "0";
  if (!pol.renewalDate.empty()) resp.fields["renewal_date"] = pol.renewalDate;
  if (!pol.licenseExpiresAt.empty()) resp.fields["license_expires_at"] = pol.licenseExpiresAt;
  if (!pol.nextCheckAtUtc.empty()) resp.fields["next_check_at"] = pol.nextCheckAtUtc;
  if (pol.checkIntervalHours > 0)
    resp.fields["license_check_interval_hours"] = std::to_string(pol.checkIntervalHours);

  std::string state;
  const std::string blob = lower_ascii_copy(cliResult.output + "\n" + cliResult.error);
  const bool serverRejected =
      blob.find("activation_revoked") != std::string::npos ||
      blob.find("license_expired") != std::string::npos ||
      blob.find("license_inactive") != std::string::npos ||
      blob.find("\"code\":\"activation_revoked\"") != std::string::npos ||
      blob.find("\"code\":\"license_expired\"") != std::string::npos ||
      blob.find("\"code\":\"license_inactive\"") != std::string::npos;
  std::string enforceErr;
  const bool backupsAllowed = BsafeCore::IsLicenseEnforcementPassing(repo, &enforceErr);
  const std::string enforceBlob = lower_ascii_copy(enforceErr);

  if (serverRejected || blob.find("revoked") != std::string::npos) {
    state = "revoked";
  } else if (!backupsAllowed) {
    // Cached policy may still read as activated (allowExpired) while backup is blocked.
    if (enforceBlob.find("grace period") != std::string::npos ||
        enforceBlob.find("cannot reach server") != std::string::npos ||
        enforceBlob.find("expired") != std::string::npos ||
        blob.find("expired") != std::string::npos) {
      state = "expired";
    } else {
      state = "inactive";
    }
  } else if (pol.activated) {
    state = "active";
  } else if (blob.find("expired") != std::string::npos) {
    state = "expired";
  } else {
    state = "inactive";
  }
  resp.fields["license_state"] = state;
  resp.fields["license_backups_allowed"] = backupsAllowed ? "1" : "0";
  if (!backupsAllowed && !enforceErr.empty())
    resp.fields["license_enforcement_error"] = enforceErr;
}

// Process-wide self-service recover queue (Phase 1: reservation only).
static bsafe::service::RecoverJobQueue& recover_job_queue() {
  static bsafe::service::RecoverJobQueue q;
  return q;
}

static std::string sid_string_from_token(HANDLE token) {
  DWORD needed = 0;
  GetTokenInformation(token, TokenUser, nullptr, 0, &needed);
  if (needed == 0) return {};
  std::vector<unsigned char> buf(needed);
  if (!GetTokenInformation(token, TokenUser, buf.data(), needed, &needed)) return {};
  auto* tu = reinterpret_cast<TOKEN_USER*>(buf.data());
  LPSTR sidStr = nullptr;
  if (!ConvertSidToStringSidA(tu->User.Sid, &sidStr) || !sidStr) return {};
  std::string out(sidStr);
  LocalFree(sidStr);
  return out;
}

// Best-effort per-SID soft limit so a buggy or hostile Flashback client cannot
// flood AccessCheck / path map work. Fail closed only when the token SID is
// unknown (treat as one anonymous bucket).
static bool recover_probe_rate_limit_allow(const std::string& sid) {
  static std::mutex mtx;
  static std::map<std::string, std::deque<ULONGLONG>> hits;
  constexpr size_t kMaxHits = 20;
  constexpr ULONGLONG kWindowMs = 10000;
  const ULONGLONG now = GetTickCount64();
  const std::string key = sid.empty() ? std::string("(unknown)") : sid;
  std::lock_guard<std::mutex> lock(mtx);
  auto& q = hits[key];
  while (!q.empty() && now - q.front() > kWindowMs) q.pop_front();
  if (q.size() >= kMaxHits) return false;
  q.push_back(now);
  // Bound map growth for transient SIDs.
  if (hits.size() > 4096) {
    for (auto it = hits.begin(); it != hits.end();) {
      while (!it->second.empty() && now - it->second.front() > kWindowMs) it->second.pop_front();
      if (it->second.empty()) it = hits.erase(it);
      else ++it;
    }
  }
  return true;
}

static bool token_is_interactive_logon(HANDLE token) {
  HANDLE check = token;
  HANDLE owned = nullptr;
  TOKEN_TYPE typ = TokenPrimary;
  DWORD len = sizeof(typ);
  if (GetTokenInformation(token, TokenType, &typ, sizeof(typ), &len) && typ == TokenPrimary) {
    if (!DuplicateToken(token, SecurityImpersonation, &owned)) return false;
    check = owned;
  }
  SID_IDENTIFIER_AUTHORITY ntAuth = SECURITY_NT_AUTHORITY;
  PSID interactiveSid = nullptr;
  bool ok = false;
  if (AllocateAndInitializeSid(&ntAuth, 1, SECURITY_INTERACTIVE_RID, 0, 0, 0, 0, 0, 0, 0,
                               &interactiveSid)) {
    BOOL member = FALSE;
    if (CheckTokenMembership(check, interactiveSid, &member) && member) ok = true;
    FreeSid(interactiveSid);
  }
  if (owned) CloseHandle(owned);
  return ok;
}

static BsafeIpc::Message handle_recover_self_probe(const BsafeIpc::Message& req, HANDLE pipe) {
  auto policy = bsafe::service::LoadSelfServiceRecoverPolicy();
  if (!policy.enabled) {
    return make_result(false, "self-service recover is disabled by policy", "", 403,
                       "error.recover.disabled");
  }
  const std::string pathUtf8 = trim_copy(BsafeIpc::get(req, "path", ""));
  if (pathUtf8.empty()) {
    return make_result(false, "path is required", "", 2, "error.recover.path_invalid");
  }
  if (pathUtf8.size() > 32000) {
    return make_result(false, "path is too long", "", 2, "error.recover.path_invalid");
  }
  if (!pipe || pipe == INVALID_HANDLE_VALUE) {
    return make_result(false, "no pipe client for AccessCheck", "", 2, "error.recover.token_failed");
  }
  if (!ImpersonateNamedPipeClient(pipe)) {
    return make_result(false,
                       "ImpersonateNamedPipeClient failed (" + std::to_string(GetLastError()) + ")",
                       "", 2, "error.recover.token_failed");
  }
  HANDLE hTok = nullptr;
  const BOOL opened = OpenThreadToken(
      GetCurrentThread(), TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_IMPERSONATE, TRUE, &hTok);
  const DWORD openErr = opened ? 0 : GetLastError();
  RevertToSelf();
  if (!opened || !hTok) {
    return make_result(false, "OpenThreadToken failed (" + std::to_string(openErr) + ")", "", 2,
                       "error.recover.token_failed");
  }
  if (policy.require_interactive && !token_is_interactive_logon(hTok)) {
    CloseHandle(hTok);
    return make_result(false, "interactive logon required", "", 403, "error.recover.access_denied");
  }

  const std::string sid = sid_string_from_token(hTok);
  if (!recover_probe_rate_limit_allow(sid)) {
    CloseHandle(hTok);
    append_audit_log("recover_self_probe rate_limited sid=" + sid, BsafeStructuredLog::Level::Warn);
    return make_result(false, "too many recover probes; try again shortly", "", 429,
                       "error.recover.rate_limited");
  }

  const std::wstring live = widen_utf8(pathUtf8);
  auto access = bsafe::service::CheckLiveWriteAccess(hTok, live);
  CloseHandle(hTok);
  if (!access.allowed) {
    // Do not echo raw paths for denials beyond the request id correlation.
    append_audit_log("recover_self_probe deny sid=" + sid + " code=" + access.error_code,
                     BsafeStructuredLog::Level::Warn);
    return make_result(false, access.message, "", 403,
                       access.error_code.empty() ? "error.recover.access_denied" : access.error_code);
  }

  auto mapped = bsafe::service::MapLivePathToSnapshotAddress(access.canonical_path.empty()
                                                                 ? live
                                                                 : access.canonical_path);
  if (!mapped.ok) {
    return make_result(false, mapped.message, "", 2,
                       mapped.error_code.empty() ? "error.recover.path_invalid" : mapped.error_code);
  }

  append_audit_log("recover_self_probe allow sid=" + sid + " ntfs=" + narrow_utf8(mapped.ntfs_path),
                   BsafeStructuredLog::Level::Info);
  BsafeIpc::Message resp = make_result(true, "ok", "", 0);
  resp.fields["allowed"] = "1";
  resp.fields["canonicalPath"] = narrow_utf8(mapped.canonical_live);
  resp.fields["ntfsPath"] = narrow_utf8(mapped.ntfs_path);
  resp.fields["volumeRoot"] = narrow_utf8(mapped.volume_root);
  // Volume GUID is useful for matching plans; omit on create-missing probes if desired later.
  resp.fields["volumeGuid"] = narrow_utf8(mapped.volume_guid_path);
  resp.fields["driveLetter"] = narrow_utf8(mapped.drive_letter);
  resp.fields["targetExists"] = access.target_exists ? "1" : "0";
  resp.fields["checkedAsCreate"] = access.checked_as_create ? "1" : "0";
  return resp;
}

// Shared gate for Flashback self-service verbs: policy, impersonation, interactive,
// rate limit, AccessCheck, path map. On success, out.token is a duplicated primary
// token the caller must CloseHandle (or transfer into the job queue).
struct RecoverSelfAuthzOk {
  std::string sid;
  bsafe::service::RecoverLiveAccessResult access;
  bsafe::service::RecoverMappedPath mapped;
  HANDLE token = nullptr;
};

static BsafeIpc::Message recover_self_authz_begin(const BsafeIpc::Message& req, HANDLE pipe,
                                                  RecoverSelfAuthzOk& out, bool rate_limit) {
  out = {};
  auto policy = bsafe::service::LoadSelfServiceRecoverPolicy();
  recover_job_queue().SetPolicy(policy);
  if (!policy.enabled) {
    return make_result(false, "self-service recover is disabled by policy", "", 403,
                       "error.recover.disabled");
  }
  const std::string pathUtf8 = trim_copy(BsafeIpc::get(req, "path", ""));
  if (pathUtf8.empty()) {
    return make_result(false, "path is required", "", 2, "error.recover.path_invalid");
  }
  if (pathUtf8.size() > 32000) {
    return make_result(false, "path is too long", "", 2, "error.recover.path_invalid");
  }
  if (!pipe || pipe == INVALID_HANDLE_VALUE) {
    return make_result(false, "no pipe client for AccessCheck", "", 2, "error.recover.token_failed");
  }
  if (!ImpersonateNamedPipeClient(pipe)) {
    return make_result(false,
                       "ImpersonateNamedPipeClient failed (" + std::to_string(GetLastError()) + ")",
                       "", 2, "error.recover.token_failed");
  }
  HANDLE hTok = nullptr;
  const BOOL opened = OpenThreadToken(
      GetCurrentThread(), TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_IMPERSONATE, TRUE, &hTok);
  const DWORD openErr = opened ? 0 : GetLastError();
  RevertToSelf();
  if (!opened || !hTok) {
    return make_result(false, "OpenThreadToken failed (" + std::to_string(openErr) + ")", "", 2,
                       "error.recover.token_failed");
  }
  if (policy.require_interactive && !token_is_interactive_logon(hTok)) {
    CloseHandle(hTok);
    return make_result(false, "interactive logon required", "", 403, "error.recover.access_denied");
  }
  out.sid = sid_string_from_token(hTok);
  if (rate_limit && !recover_probe_rate_limit_allow(out.sid)) {
    CloseHandle(hTok);
    append_audit_log("recover_self rate_limited sid=" + out.sid, BsafeStructuredLog::Level::Warn);
    return make_result(false, "too many recover probes; try again shortly", "", 429,
                       "error.recover.rate_limited");
  }

  const std::wstring live = widen_utf8(pathUtf8);
  out.access = bsafe::service::CheckLiveWriteAccess(hTok, live);
  if (!out.access.allowed) {
    CloseHandle(hTok);
    append_audit_log("recover_self deny sid=" + out.sid + " code=" + out.access.error_code,
                     BsafeStructuredLog::Level::Warn);
    return make_result(false, out.access.message, "", 403,
                       out.access.error_code.empty() ? "error.recover.access_denied"
                                                     : out.access.error_code);
  }

  out.mapped = bsafe::service::MapLivePathToSnapshotAddress(
      out.access.canonical_path.empty() ? live : out.access.canonical_path);
  if (!out.mapped.ok) {
    CloseHandle(hTok);
    return make_result(false, out.mapped.message, "", 2,
                       out.mapped.error_code.empty() ? "error.recover.path_invalid"
                                                     : out.mapped.error_code);
  }

  // Primary token so ImpersonateLoggedOnUser in the get worker is reliable.
  HANDLE dup = nullptr;
  if (!DuplicateTokenEx(hTok, TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_IMPERSONATE | TOKEN_ASSIGN_PRIMARY,
                        nullptr, SecurityImpersonation, TokenPrimary, &dup) ||
      !dup) {
    CloseHandle(hTok);
    return make_result(false, "DuplicateTokenEx failed (" + std::to_string(GetLastError()) + ")", "",
                       2, "error.recover.token_failed");
  }
  CloseHandle(hTok);
  out.token = dup;
  return make_result(true, "ok", "", 0);
}

static bool live_path_is_directory(const std::wstring& path) {
  const DWORD attr = GetFileAttributesW(path.c_str());
  if (attr == INVALID_FILE_ATTRIBUTES) return false;
  return (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

static bool backup_slot_is_busy() { return !g_backupSlot.current_owner().empty(); }

static std::vector<std::wstring> known_schedule_repos_copy() {
  std::lock_guard<std::mutex> lock(g_schedulerMtx);
  return std::vector<std::wstring>(g_knownScheduleRepos.begin(), g_knownScheduleRepos.end());
}

static const char* recover_job_state_name(bsafe::service::RecoverJobState s) {
  switch (s) {
    case bsafe::service::RecoverJobState::kQueued:
      return "queued";
    case bsafe::service::RecoverJobState::kRunning:
      return "running";
    case bsafe::service::RecoverJobState::kSucceeded:
      return "succeeded";
    case bsafe::service::RecoverJobState::kFailed:
      return "failed";
    case bsafe::service::RecoverJobState::kCancelled:
      return "cancelled";
    default:
      return "unknown";
  }
}

static bool copy_file_impersonated(HANDLE token, const std::wstring& src, const std::wstring& dst,
                                   bool overwrite, std::string& err) {
  if (!ImpersonateLoggedOnUser(token)) {
    err = "ImpersonateLoggedOnUser failed (" + std::to_string(GetLastError()) + ")";
    return false;
  }
  DWORD flags = 0;
  if (!overwrite) flags |= COPY_FILE_FAIL_IF_EXISTS;
  const BOOL ok = CopyFileExW(src.c_str(), dst.c_str(), nullptr, nullptr, nullptr, flags);
  const DWORD gle = ok ? 0 : GetLastError();
  RevertToSelf();
  if (!ok) {
    err = "CopyFileExW failed (" + std::to_string(gle) + ")";
    return false;
  }
  return true;
}

static void recover_self_get_worker(bsafe::service::RecoverJob jobSnapshot) {
  auto& q = recover_job_queue();
  const std::string jobId = jobSnapshot.id;
  if (!q.MarkRunning(jobId)) {
    // Cancelled (or otherwise left Queued) before the worker started; token
    // ownership stays with the queue / Cancel path.
    return;
  }

  void* tokenPtr = nullptr;
  q.TakeOwnerToken(jobId, &tokenPtr);
  HANDLE token = static_cast<HANDLE>(tokenPtr);

  auto fail = [&](const std::string& code, const std::string& msg) {
    if (token) {
      CloseHandle(token);
      token = nullptr;
    }
    q.Complete(jobId, false, code, msg);
  };

  if (backup_slot_is_busy()) {
    fail("error.repo.busy", "A backup or other repo writer is in progress; try again shortly");
    return;
  }
  if (jobSnapshot.repo.empty() || jobSnapshot.manifest.empty() || jobSnapshot.ntfs_path.empty() ||
      jobSnapshot.dest_path.empty()) {
    fail("error.recover.path_invalid", "job is missing repo, manifest, path, or dest");
    return;
  }
  if (!token) {
    fail("error.recover.token_failed", "missing caller token for destination write");
    return;
  }

  wchar_t tempRoot[MAX_PATH] = {};
  if (!GetTempPathW(MAX_PATH, tempRoot)) {
    fail("error.recover.copy_failed", "GetTempPathW failed");
    return;
  }
  const std::wstring workDir =
      std::wstring(tempRoot) + L"BSAFE\\Flashback\\" + widen_utf8(jobId);
  std::error_code ec;
  fs::create_directories(workDir, ec);
  if (ec) {
    fail("error.recover.copy_failed", "could not create temp work directory");
    return;
  }
  const std::wstring leaf = bsafe::service::NtfsLeafName(jobSnapshot.ntfs_path);
  const std::wstring tempOut =
      workDir + L"\\" + (leaf.empty() ? L"recovered.bin" : leaf);

  std::wstring uncU, uncP;
  BsafeCore::ResolveUncCredentials(jobSnapshot.repo, L"", L"", L"", uncU, uncP);
  BsafeCore::RepoCryptoUnlockParams crypto;
  std::vector<std::wstring> args = {L"get",
                                    L"--repo",
                                    jobSnapshot.repo,
                                    L"--manifest",
                                    widen_utf8(jobSnapshot.manifest),
                                    L"--path",
                                    jobSnapshot.ntfs_path,
                                    L"--out",
                                    tempOut};
  append_unc_cli_args(args, jobSnapshot.repo, uncU, uncP);
  append_repo_crypto_cli_args(args, jobSnapshot.repo, crypto);

  auto br = BsafeCore::RunBsafe(args, 300000);
  if (br.timedOut) {
    fs::remove_all(workDir, ec);
    fail("error.recover.copy_failed", "get timed out");
    return;
  }
  if (br.exitCode != 0) {
    fs::remove_all(workDir, ec);
    const std::string detail = br.error.empty() ? br.output : br.error;
    fail("error.recover.copy_failed",
         detail.empty() ? "get failed" : detail.substr(0, 500));
    return;
  }
  if (!fs::exists(tempOut, ec)) {
    fs::remove_all(workDir, ec);
    fail("error.recover.copy_failed", "get produced no output file");
    return;
  }

  if (!jobSnapshot.overwrite) {
    const DWORD attr = GetFileAttributesW(jobSnapshot.dest_path.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES) {
      // Still check under impersonation for TOCTOU; CopyFileEx FAIL_IF_EXISTS below.
    }
  }

  std::string copyErr;
  if (!copy_file_impersonated(token, tempOut, jobSnapshot.dest_path, jobSnapshot.overwrite,
                              copyErr)) {
    fs::remove_all(workDir, ec);
    fail(jobSnapshot.overwrite ? "error.recover.copy_failed" : "error.recover.access_denied",
         copyErr);
    return;
  }

  CloseHandle(token);
  token = nullptr;
  fs::remove_all(workDir, ec);
  append_audit_log("recover_self_get ok job=" + jobId + " sid=" + jobSnapshot.owner_sid,
                   BsafeStructuredLog::Level::Info);
  q.Complete(jobId, true, "", "ok");
}

static BsafeIpc::Message handle_recover_self_list(const BsafeIpc::Message& req, HANDLE pipe) {
  RecoverSelfAuthzOk authz;
  auto gate = recover_self_authz_begin(req, pipe, authz, true);
  if (BsafeIpc::get(gate, "ok", "0") != "1") {
    if (authz.token) CloseHandle(authz.token);
    return gate;
  }
  // Token not needed for list beyond AccessCheck; close immediately.
  if (authz.token) {
    CloseHandle(authz.token);
    authz.token = nullptr;
  }

  if (live_path_is_directory(authz.mapped.canonical_live)) {
    return make_result(false, "folder recover is not supported in this Flashback release", "", 2,
                       "error.recover.not_a_file");
  }

  auto listed = bsafe::service::ListSelfServiceFileSnapshots(
      authz.mapped, known_schedule_repos_copy(), backup_slot_is_busy());
  if (!listed.ok) {
    append_audit_log("recover_self_list sid=" + authz.sid + " code=" + listed.error_code,
                     BsafeStructuredLog::Level::Info);
    return make_result(false, listed.message, "", 2, listed.error_code);
  }

  std::ostringstream body;
  for (const auto& row : listed.rows) {
    body << "{\"repo\":\"" << json_escape(narrow_utf8(row.repo)) << "\","
         << "\"manifest\":\"" << json_escape(row.manifest) << "\","
         << "\"ts\":\"" << json_escape(row.ts) << "\","
         << "\"machine\":\"" << json_escape(row.machine) << "\","
         << "\"volume\":\"" << json_escape(row.volume) << "\","
         << "\"size\":" << row.size << ","
         << "\"ntfsPath\":\"" << json_escape(narrow_utf8(authz.mapped.ntfs_path)) << "\"}\n";
  }
  append_audit_log("recover_self_list allow sid=" + authz.sid +
                       " count=" + std::to_string(listed.rows.size()),
                   BsafeStructuredLog::Level::Info);
  BsafeIpc::Message resp = make_result(true, "ok", body.str(), 0);
  resp.fields["count"] = std::to_string(listed.rows.size());
  resp.fields["canonicalPath"] = narrow_utf8(authz.mapped.canonical_live);
  resp.fields["ntfsPath"] = narrow_utf8(authz.mapped.ntfs_path);
  return resp;
}

static BsafeIpc::Message handle_recover_self_get(const BsafeIpc::Message& req, HANDLE pipe) {
  RecoverSelfAuthzOk authz;
  auto gate = recover_self_authz_begin(req, pipe, authz, true);
  if (BsafeIpc::get(gate, "ok", "0") != "1") {
    if (authz.token) CloseHandle(authz.token);
    return gate;
  }

  if (live_path_is_directory(authz.mapped.canonical_live)) {
    if (authz.token) CloseHandle(authz.token);
    return make_result(false, "folder recover is not supported in this Flashback release", "", 2,
                       "error.recover.not_a_file");
  }

  const std::string repoUtf8 = trim_copy(BsafeIpc::get(req, "repo", ""));
  const std::string manifest = trim_copy(BsafeIpc::get(req, "manifest", ""));
  if (repoUtf8.empty() || manifest.empty()) {
    if (authz.token) CloseHandle(authz.token);
    return make_result(false, "repo and manifest are required", "", 2, "error.recover.path_invalid");
  }
  if (manifest.find('\\') != std::string::npos || manifest.find('/') != std::string::npos ||
      manifest.find("..") != std::string::npos) {
    if (authz.token) CloseHandle(authz.token);
    return make_result(false, "manifest must be a basename", "", 2, "error.recover.path_invalid");
  }

  std::string destUtf8 = trim_copy(BsafeIpc::get(req, "dest", ""));
  if (destUtf8.empty()) destUtf8 = narrow_utf8(authz.mapped.canonical_live);
  const bool overwrite = parse_registry_bool(BsafeIpc::get(req, "overwrite", "1"), true);
  const std::wstring dest = widen_utf8(destUtf8);

  // AccessCheck destination (may differ from live path for Save As).
  auto destAccess = bsafe::service::CheckLiveWriteAccess(authz.token, dest);
  if (!destAccess.allowed) {
    if (authz.token) CloseHandle(authz.token);
    return make_result(false, destAccess.message, "", 403,
                       destAccess.error_code.empty() ? "error.recover.access_denied"
                                                     : destAccess.error_code);
  }

  if (backup_slot_is_busy()) {
    if (authz.token) CloseHandle(authz.token);
    return make_result(false, "A backup or other repo writer is in progress; try again shortly", "",
                       2, "error.repo.busy");
  }

  bsafe::service::RecoverJobRequest jr;
  jr.owner_sid = authz.sid;
  jr.kind = bsafe::service::RecoverJobKind::kGet;
  jr.live_path = authz.mapped.canonical_live;
  jr.dest_path = destAccess.canonical_path.empty() ? dest : destAccess.canonical_path;
  jr.repo = widen_utf8(repoUtf8);
  jr.manifest = manifest;
  jr.ntfs_path = authz.mapped.ntfs_path;
  jr.snapshot_id = repoUtf8 + "|" + manifest;
  jr.overwrite = overwrite;
  jr.owner_token = authz.token;
  authz.token = nullptr;

  bsafe::service::RecoverJob job;
  auto enq = recover_job_queue().TryEnqueue(std::move(jr), job);
  if (enq != bsafe::service::RecoverEnqueueResult::kOk) {
    const char* code = "error.recover.quota";
    std::string msg = "recover job queue rejected request";
    if (enq == bsafe::service::RecoverEnqueueResult::kDisabled) {
      code = "error.recover.disabled";
      msg = "self-service recover is disabled by policy";
    } else if (enq == bsafe::service::RecoverEnqueueResult::kGlobalCap ||
               enq == bsafe::service::RecoverEnqueueResult::kPerUserCap) {
      code = "error.recover.quota";
      msg = "too many recover jobs in progress";
    }
    return make_result(false, msg, "", 2, code);
  }

  // Snapshot for worker (TryGet strips the live token handle).
  bsafe::service::RecoverJob snap;
  if (!recover_job_queue().TryGet(job.id, job.owner_sid, snap)) {
    snap = job;
    snap.repo = widen_utf8(repoUtf8);
    snap.manifest = manifest;
    snap.ntfs_path = authz.mapped.ntfs_path;
    snap.dest_path = destAccess.canonical_path.empty() ? dest : destAccess.canonical_path;
    snap.overwrite = overwrite;
  }

  std::thread([snap]() mutable { recover_self_get_worker(snap); }).detach();

  append_audit_log("recover_self_get queued job=" + job.id + " sid=" + job.owner_sid,
                   BsafeStructuredLog::Level::Info);
  BsafeIpc::Message resp = make_result(true, "ok", "", 0);
  resp.fields["jobId"] = job.id;
  resp.fields["state"] = "queued";
  return resp;
}

static BsafeIpc::Message handle_recover_self_job_status(const BsafeIpc::Message& req, HANDLE pipe) {
  auto policy = bsafe::service::LoadSelfServiceRecoverPolicy();
  if (!policy.enabled) {
    return make_result(false, "self-service recover is disabled by policy", "", 403,
                       "error.recover.disabled");
  }
  const std::string jobId = trim_copy(BsafeIpc::get(req, "jobId", ""));
  if (jobId.empty()) {
    return make_result(false, "jobId is required", "", 2, "error.recover.path_invalid");
  }
  if (!pipe || pipe == INVALID_HANDLE_VALUE) {
    return make_result(false, "no pipe client", "", 2, "error.recover.token_failed");
  }
  if (!ImpersonateNamedPipeClient(pipe)) {
    return make_result(false, "ImpersonateNamedPipeClient failed", "", 2, "error.recover.token_failed");
  }
  HANDLE hTok = nullptr;
  const BOOL opened = OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &hTok);
  RevertToSelf();
  if (!opened || !hTok) {
    return make_result(false, "OpenThreadToken failed", "", 2, "error.recover.token_failed");
  }
  const std::string sid = sid_string_from_token(hTok);
  CloseHandle(hTok);

  bsafe::service::RecoverJob job;
  if (!recover_job_queue().TryGet(jobId, sid, job)) {
    return make_result(false, "job not found", "", 2, "error.recover.job_not_found");
  }
  BsafeIpc::Message resp = make_result(true, "ok", "", 0);
  resp.fields["jobId"] = job.id;
  resp.fields["state"] = recover_job_state_name(job.state);
  resp.fields["errorCode"] = job.error_code;
  resp.fields["message"] = job.message;
  resp.fields["dest"] = narrow_utf8(job.dest_path);
  return resp;
}

static BsafeIpc::Message handle_recover_self_job_cancel(const BsafeIpc::Message& req, HANDLE pipe) {
  auto policy = bsafe::service::LoadSelfServiceRecoverPolicy();
  if (!policy.enabled) {
    return make_result(false, "self-service recover is disabled by policy", "", 403,
                       "error.recover.disabled");
  }
  const std::string jobId = trim_copy(BsafeIpc::get(req, "jobId", ""));
  if (jobId.empty()) {
    return make_result(false, "jobId is required", "", 2, "error.recover.path_invalid");
  }
  if (!pipe || pipe == INVALID_HANDLE_VALUE) {
    return make_result(false, "no pipe client", "", 2, "error.recover.token_failed");
  }
  if (!ImpersonateNamedPipeClient(pipe)) {
    return make_result(false, "ImpersonateNamedPipeClient failed", "", 2, "error.recover.token_failed");
  }
  HANDLE hTok = nullptr;
  const BOOL opened = OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &hTok);
  RevertToSelf();
  if (!opened || !hTok) {
    return make_result(false, "OpenThreadToken failed", "", 2, "error.recover.token_failed");
  }
  const std::string sid = sid_string_from_token(hTok);
  CloseHandle(hTok);

  if (!recover_job_queue().Cancel(jobId, sid)) {
    return make_result(false, "job not found or not cancellable", "", 2, "error.recover.job_not_found");
  }
  append_audit_log("recover_self_job_cancel job=" + jobId + " sid=" + sid,
                   BsafeStructuredLog::Level::Info);
  BsafeIpc::Message resp = make_result(true, "ok", "", 0);
  resp.fields["jobId"] = jobId;
  resp.fields["state"] = "cancelled";
  return resp;
}

// LiveGuard: Admin/SYSTEM or bsafe_liveguard.exe (exact verb allowlist + AccessCheck).
static bool liveguard_sid_from_pipe_or_field(const BsafeIpc::Message& req, HANDLE pipe,
                                             std::string& sid, std::string& err) {
  sid.clear();
  if (pipe && pipe != INVALID_HANDLE_VALUE && ImpersonateNamedPipeClient(pipe)) {
    HANDLE hTok = nullptr;
    if (OpenThreadToken(GetCurrentThread(), TOKEN_QUERY | TOKEN_DUPLICATE, TRUE, &hTok) && hTok) {
      sid = sid_string_from_token(hTok);
      CloseHandle(hTok);
    }
    RevertToSelf();
  }
  if (sid.empty()) sid = trim_copy(BsafeIpc::get(req, "ownerSid", ""));
  if (!bsafe::service::LiveGuardStore::IsSafeOwnerSid(sid)) {
    err = "ownerSid is required";
    return false;
  }
  return true;
}

static bool liveguard_accesscheck_path(HANDLE pipe, const std::wstring& live, std::string& err) {
  if (!pipe || pipe == INVALID_HANDLE_VALUE) return true;  // admin/system path without pipe
  if (!ImpersonateNamedPipeClient(pipe)) {
    err = "ImpersonateNamedPipeClient failed";
    return false;
  }
  HANDLE hTok = nullptr;
  const BOOL opened = OpenThreadToken(
      GetCurrentThread(), TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_IMPERSONATE, TRUE, &hTok);
  RevertToSelf();
  if (!opened || !hTok) {
    err = "OpenThreadToken failed";
    return false;
  }
  auto access = bsafe::service::CheckLiveWriteAccess(hTok, live);
  CloseHandle(hTok);
  if (!access.allowed) {
    err = access.message.empty() ? "write access denied" : access.message;
    return false;
  }
  return true;
}

static void liveguard_fill_meta_fields(BsafeIpc::Message& resp,
                                       const bsafe::service::LiveGuardEntryMeta& e,
                                       const bsafe::service::LiveGuardStore& store) {
  resp.fields["pathHash"] = e.path_hash;
  resp.fields["livePath"] = narrow_utf8(e.live_path);
  resp.fields["tracked"] = e.tracked ? "1" : "0";
  resp.fields["autosave"] = e.autosave ? "1" : "0";
  resp.fields["intervalSec"] = std::to_string(store.EffectiveIntervalSec(e));
  resp.fields["maxVersions"] = std::to_string(store.EffectiveMaxVersions(e));
  resp.fields["adsKeep"] = std::to_string(store.EffectiveAdsKeep(e));
  resp.fields["intervalSecOverride"] = std::to_string(e.interval_sec);
  resp.fields["maxVersionsOverride"] = std::to_string(e.max_versions);
  resp.fields["adsKeepOverride"] = std::to_string(e.ads_keep);
  resp.fields["versionCount"] = std::to_string(e.version_count);
  resp.fields["totalBytes"] = std::to_string(e.total_bytes);
}

static BsafeIpc::Message handle_liveguard_status(const BsafeIpc::Message& /*req*/) {
  auto policy = bsafe::service::LoadLiveGuardPolicy();
  bsafe::service::LiveGuardStore store(policy);
  BsafeIpc::Message resp = make_result(true, "ok", "", 0);
  resp.fields["enabled"] = policy.enabled ? "1" : "0";
  resp.fields["adsEnabled"] = policy.ads_enabled ? "1" : "0";
  resp.fields["adsKeepDefault"] = std::to_string(policy.ads_keep_default);
  resp.fields["maxVersions"] = std::to_string(policy.max_versions);
  resp.fields["maxFileBytes"] = std::to_string(policy.max_file_bytes);
  resp.fields["maxBytesPerUser"] = std::to_string(policy.max_bytes_per_user);
  resp.fields["intervalSec"] = std::to_string(policy.interval_sec);
  resp.fields["closeGraceSec"] = std::to_string(policy.close_grace_sec);
  resp.fields["storeRoot"] = narrow_utf8(store.Root());
  std::string roots;
  for (size_t i = 0; i < policy.roots.size(); ++i) {
    if (i) roots += ";";
    roots += narrow_utf8(policy.roots[i]);
  }
  resp.fields["roots"] = roots;
  return resp;
}

static BsafeIpc::Message handle_liveguard_list(const BsafeIpc::Message& req, HANDLE pipe) {
  std::string sid, err;
  if (!liveguard_sid_from_pipe_or_field(req, pipe, sid, err)) {
    return make_result(false, err, "", 2, "error.liveguard.sid_required");
  }
  auto policy = bsafe::service::LoadLiveGuardPolicy();
  bsafe::service::LiveGuardStore store(policy);
  std::vector<bsafe::service::LiveGuardEntryMeta> entries;
  if (!store.ListEntries(sid, entries, err)) {
    return make_result(false, err.empty() ? "list failed" : err, "", 2, "error.liveguard.list_failed");
  }
  std::ostringstream body;
  for (const auto& e : entries) {
    body << "{\"pathHash\":\"" << json_escape(e.path_hash) << "\","
         << "\"livePath\":\"" << json_escape(narrow_utf8(e.live_path)) << "\","
         << "\"versionCount\":" << e.version_count << ","
         << "\"totalBytes\":" << e.total_bytes << ","
         << "\"tracked\":" << (e.tracked ? "true" : "false") << ","
         << "\"autosave\":" << (e.autosave ? "true" : "false") << ","
         << "\"intervalSec\":" << store.EffectiveIntervalSec(e) << ","
         << "\"maxVersions\":" << store.EffectiveMaxVersions(e) << ","
         << "\"adsKeep\":" << store.EffectiveAdsKeep(e) << "}\n";
  }
  BsafeIpc::Message resp = make_result(true, "ok", body.str(), 0);
  resp.fields["ownerSid"] = sid;
  resp.fields["count"] = std::to_string(entries.size());
  resp.fields["bytesUsed"] = std::to_string(store.BytesUsedBySid(sid));
  return resp;
}

static BsafeIpc::Message handle_liveguard_get_config(const BsafeIpc::Message& req, HANDLE pipe) {
  std::string sid, err;
  if (!liveguard_sid_from_pipe_or_field(req, pipe, sid, err)) {
    return make_result(false, err, "", 2, "error.liveguard.sid_required");
  }
  const std::string pathUtf8 = trim_copy(BsafeIpc::get(req, "path", ""));
  if (pathUtf8.empty()) {
    return make_result(false, "path is required", "", 2, "error.liveguard.path_invalid");
  }
  const std::wstring live = widen_utf8(pathUtf8);
  if (!liveguard_accesscheck_path(pipe, live, err)) {
    return make_result(false, err, "", 403, "error.liveguard.access_denied");
  }
  auto policy = bsafe::service::LoadLiveGuardPolicy();
  bsafe::service::LiveGuardEngine engine(policy);
  bsafe::service::LiveGuardEntryMeta meta;
  if (!engine.GetConfig(sid, live, meta, err)) {
    return make_result(false, err.empty() ? "get_config failed" : err, "", 2,
                       "error.liveguard.config_failed");
  }
  BsafeIpc::Message resp = make_result(true, "ok", "", 0);
  liveguard_fill_meta_fields(resp, meta, engine.Store());
  resp.fields["ownerSid"] = sid;
  resp.fields["machineEnabled"] = policy.enabled ? "1" : "0";
  return resp;
}

static BsafeIpc::Message handle_liveguard_configure(const BsafeIpc::Message& req, HANDLE pipe) {
  std::string sid, err;
  if (!liveguard_sid_from_pipe_or_field(req, pipe, sid, err)) {
    return make_result(false, err, "", 2, "error.liveguard.sid_required");
  }
  const std::string pathUtf8 = trim_copy(BsafeIpc::get(req, "path", ""));
  if (pathUtf8.empty()) {
    return make_result(false, "path is required", "", 2, "error.liveguard.path_invalid");
  }
  const std::wstring live = widen_utf8(pathUtf8);
  if (!liveguard_accesscheck_path(pipe, live, err)) {
    return make_result(false, err, "", 403, "error.liveguard.access_denied");
  }
  auto policy = bsafe::service::LoadLiveGuardPolicy();
  if (!policy.enabled) {
    return make_result(false, "LiveGuard is disabled on this machine (install BSAFE LiveGuard or set LiveGuardEnabled=1)", "",
                       403, "error.liveguard.disabled");
  }
  bsafe::service::LiveGuardConfigureRequest cfg;
  cfg.tracked = parse_registry_bool(BsafeIpc::get(req, "tracked", "1"), true);
  cfg.autosave = parse_registry_bool(BsafeIpc::get(req, "autosave", "1"), true);
  cfg.interval_sec = 0;
  cfg.max_versions = 0;
  cfg.ads_keep = 0;
  try {
    if (!BsafeIpc::get(req, "intervalSec", "").empty())
      cfg.interval_sec = std::stoi(BsafeIpc::get(req, "intervalSec", "0"));
    if (!BsafeIpc::get(req, "maxVersions", "").empty())
      cfg.max_versions = std::stoi(BsafeIpc::get(req, "maxVersions", "0"));
    if (!BsafeIpc::get(req, "adsKeep", "").empty())
      cfg.ads_keep = std::stoi(BsafeIpc::get(req, "adsKeep", "0"));
  } catch (...) {
    return make_result(false, "invalid numeric field", "", 2, "error.liveguard.path_invalid");
  }
  cfg.seed_capture = parse_registry_bool(BsafeIpc::get(req, "seed", cfg.tracked ? "1" : "0"),
                                         cfg.tracked);
  bsafe::service::LiveGuardEngine engine(policy);
  bsafe::service::LiveGuardEntryMeta meta;
  if (!engine.Configure(sid, live, cfg, err, &meta)) {
    const char* code = policy.enabled ? "error.liveguard.config_failed" : "error.liveguard.disabled";
    return make_result(false, err.empty() ? "configure failed" : err, "", policy.enabled ? 2 : 403,
                       code);
  }
  if (!cfg.tracked) {
    const bool purgeNow = parse_registry_bool(BsafeIpc::get(req, "purge", "0"), false);
    if (purgeNow) {
      std::string e2;
      engine.Untrack(sid, live, true, e2);
    }
  }
  append_audit_log("liveguard_configure sid=" + sid + " tracked=" + std::string(cfg.tracked ? "1" : "0"),
                   BsafeStructuredLog::Level::Info);
  BsafeIpc::Message resp = make_result(true, "ok", "", 0);
  liveguard_fill_meta_fields(resp, meta, engine.Store());
  resp.fields["ownerSid"] = sid;
  return resp;
}

static BsafeIpc::Message handle_liveguard_capture(const BsafeIpc::Message& req, HANDLE pipe) {
  std::string sid, err;
  if (!liveguard_sid_from_pipe_or_field(req, pipe, sid, err)) {
    return make_result(false, err, "", 2, "error.liveguard.sid_required");
  }
  const std::string pathUtf8 = trim_copy(BsafeIpc::get(req, "path", ""));
  if (pathUtf8.empty()) {
    return make_result(false, "path is required", "", 2, "error.liveguard.path_invalid");
  }
  const std::wstring live = widen_utf8(pathUtf8);
  if (!liveguard_accesscheck_path(pipe, live, err)) {
    return make_result(false, err, "", 403, "error.liveguard.access_denied");
  }
  auto policy = bsafe::service::LoadLiveGuardPolicy();
  bsafe::service::LiveGuardEngine engine(policy);
  const bool force = parse_registry_bool(BsafeIpc::get(req, "force", "1"), true);
  auto outcome = engine.Capture(sid, live, force);
  if (outcome.result != bsafe::service::LiveGuardCaptureResult::kOk) {
    const char* code = bsafe::service::LiveGuardCaptureResultCode(outcome.result);
    const int http =
        (outcome.result == bsafe::service::LiveGuardCaptureResult::kDisabled) ? 403 : 2;
    append_audit_log(std::string("liveguard_capture result=") + code + " sid=" + sid +
                         " hash=" + outcome.path_hash,
                     BsafeStructuredLog::Level::Info);
    return make_result(false, outcome.message, "", http, code);
  }
  append_audit_log("liveguard_capture ok sid=" + sid + " hash=" + outcome.path_hash +
                       " ads=" + std::to_string(outcome.ads_count),
                   BsafeStructuredLog::Level::Info);
  BsafeIpc::Message resp = make_result(true, "ok", "", 0);
  resp.fields["pathHash"] = outcome.path_hash;
  resp.fields["version"] = std::to_string(outcome.ads_count);
  resp.fields["adsCount"] = std::to_string(outcome.ads_count);
  resp.fields["bytes"] = std::to_string(outcome.bytes);
  return resp;
}

static BsafeIpc::Message handle_liveguard_purge(const BsafeIpc::Message& req, HANDLE pipe) {
  std::string sid, err;
  if (!liveguard_sid_from_pipe_or_field(req, pipe, sid, err)) {
    return make_result(false, err, "", 2, "error.liveguard.sid_required");
  }
  const std::string pathUtf8 = trim_copy(BsafeIpc::get(req, "path", ""));
  if (pathUtf8.empty()) {
    return make_result(false, "path is required", "", 2, "error.liveguard.path_invalid");
  }
  const std::wstring live = widen_utf8(pathUtf8);
  if (!liveguard_accesscheck_path(pipe, live, err)) {
    return make_result(false, err, "", 403, "error.liveguard.access_denied");
  }
  auto policy = bsafe::service::LoadLiveGuardPolicy();
  bsafe::service::LiveGuardEngine engine(policy);
  if (!engine.Purge(sid, live, err)) {
    return make_result(false, err.empty() ? "purge failed" : err, "", 2, "error.liveguard.purge_failed");
  }
  append_audit_log("liveguard_purge ok sid=" + sid, BsafeStructuredLog::Level::Info);
  return make_result(true, "ok", "", 0);
}

static BsafeIpc::Message handle_liveguard_track(const BsafeIpc::Message& req, HANDLE pipe) {
  std::string sid, err;
  if (!liveguard_sid_from_pipe_or_field(req, pipe, sid, err)) {
    return make_result(false, err, "", 2, "error.liveguard.sid_required");
  }
  const std::string pathUtf8 = trim_copy(BsafeIpc::get(req, "path", ""));
  if (pathUtf8.empty()) {
    return make_result(false, "path is required", "", 2, "error.liveguard.path_invalid");
  }
  const std::wstring live = widen_utf8(pathUtf8);
  if (!liveguard_accesscheck_path(pipe, live, err)) {
    return make_result(false, err, "", 403, "error.liveguard.access_denied");
  }
  auto policy = bsafe::service::LoadLiveGuardPolicy();
  bsafe::service::LiveGuardEngine engine(policy);
  std::string hash;
  if (!engine.Track(sid, live, err, &hash)) {
    const char* code =
        policy.enabled ? "error.liveguard.track_failed" : "error.liveguard.disabled";
    return make_result(false, err.empty() ? "track failed" : err, "", policy.enabled ? 2 : 403, code);
  }
  BsafeIpc::Message resp = make_result(true, "ok", "", 0);
  resp.fields["pathHash"] = hash;
  resp.fields["tracked"] = "1";
  return resp;
}

static BsafeIpc::Message handle_liveguard_untrack(const BsafeIpc::Message& req, HANDLE pipe) {
  std::string sid, err;
  if (!liveguard_sid_from_pipe_or_field(req, pipe, sid, err)) {
    return make_result(false, err, "", 2, "error.liveguard.sid_required");
  }
  const std::string pathUtf8 = trim_copy(BsafeIpc::get(req, "path", ""));
  if (pathUtf8.empty()) {
    return make_result(false, "path is required", "", 2, "error.liveguard.path_invalid");
  }
  const std::wstring live = widen_utf8(pathUtf8);
  if (!liveguard_accesscheck_path(pipe, live, err)) {
    return make_result(false, err, "", 403, "error.liveguard.access_denied");
  }
  const bool purgeNow = parse_registry_bool(BsafeIpc::get(req, "purge", "1"), true);
  auto policy = bsafe::service::LoadLiveGuardPolicy();
  bsafe::service::LiveGuardEngine engine(policy);
  if (!engine.Untrack(sid, live, purgeNow, err)) {
    return make_result(false, err.empty() ? "untrack failed" : err, "", 2,
                       "error.liveguard.untrack_failed");
  }
  BsafeIpc::Message resp = make_result(true, "ok", "", 0);
  resp.fields["purged"] = purgeNow ? "1" : "0";
  return resp;
}

static BsafeIpc::Message handle_liveguard_list_versions(const BsafeIpc::Message& req, HANDLE pipe) {
  std::string sid, err;
  if (!liveguard_sid_from_pipe_or_field(req, pipe, sid, err)) {
    return make_result(false, err, "", 2, "error.liveguard.sid_required");
  }
  const std::string pathUtf8 = trim_copy(BsafeIpc::get(req, "path", ""));
  if (pathUtf8.empty()) {
    return make_result(false, "path is required", "", 2, "error.liveguard.path_invalid");
  }
  const std::wstring live = widen_utf8(pathUtf8);
  if (!liveguard_accesscheck_path(pipe, live, err)) {
    return make_result(false, err, "", 403, "error.liveguard.access_denied");
  }
  auto policy = bsafe::service::LoadLiveGuardPolicy();
  bsafe::service::LiveGuardEngine engine(policy);
  std::vector<bsafe::service::LiveGuardVersionItem> versions;
  if (!engine.ListVersions(sid, live, versions, err)) {
    return make_result(false, err.empty() ? "list_versions failed" : err, "", 2,
                       "error.liveguard.list_versions_failed");
  }
  std::ostringstream body;
  for (const auto& v : versions) {
    std::string label = (v.index <= 1) ? "Previous save" : ("Older save " + std::to_string(v.index));
    body << "{\"kind\":\"" << json_escape(v.kind) << "\","
         << "\"index\":" << v.index << ","
         << "\"bytes\":" << v.bytes << ","
         << "\"mtimeFt\":" << v.mtime_ft << ","
         << "\"label\":\"" << json_escape(label) << "\"}\n";
  }
  BsafeIpc::Message resp = make_result(true, "ok", body.str(), 0);
  resp.fields["ownerSid"] = sid;
  resp.fields["count"] = std::to_string(versions.size());
  return resp;
}

static BsafeIpc::Message handle_liveguard_restore(const BsafeIpc::Message& req, HANDLE pipe) {
  std::string sid, err;
  if (!liveguard_sid_from_pipe_or_field(req, pipe, sid, err)) {
    return make_result(false, err, "", 2, "error.liveguard.sid_required");
  }
  const std::string pathUtf8 = trim_copy(BsafeIpc::get(req, "path", ""));
  if (pathUtf8.empty()) {
    return make_result(false, "path is required", "", 2, "error.liveguard.path_invalid");
  }
  const std::wstring live = widen_utf8(pathUtf8);
  if (!liveguard_accesscheck_path(pipe, live, err)) {
    return make_result(false, err, "", 403, "error.liveguard.access_denied");
  }
  const std::string kind = trim_copy(BsafeIpc::get(req, "kind", "staging"));
  int index = 0;
  try {
    index = std::stoi(BsafeIpc::get(req, "index", "0"));
  } catch (...) {
    return make_result(false, "invalid index", "", 2, "error.liveguard.path_invalid");
  }
  auto policy = bsafe::service::LoadLiveGuardPolicy();
  if (!policy.enabled) {
    return make_result(false, "LiveGuard is disabled on this machine (install BSAFE LiveGuard or set LiveGuardEnabled=1)", "",
                       403, "error.liveguard.disabled");
  }
  bsafe::service::LiveGuardEngine engine(policy);
  auto outcome = engine.Restore(sid, live, kind, index);
  if (outcome.result != bsafe::service::LiveGuardRestoreResult::kOk) {
    const char* code = bsafe::service::LiveGuardRestoreResultCode(outcome.result);
    const int http =
        (outcome.result == bsafe::service::LiveGuardRestoreResult::kDisabled) ? 403 : 2;
    append_audit_log(std::string("liveguard_restore result=") + code + " sid=" + sid +
                         " hash=" + outcome.path_hash + " kind=" + kind +
                         " index=" + std::to_string(index),
                     BsafeStructuredLog::Level::Warn);
    return make_result(false, outcome.message, "", http, code);
  }
  append_audit_log("liveguard_restore ok sid=" + sid + " hash=" + outcome.path_hash + " kind=" +
                       kind + " index=" + std::to_string(index),
                   BsafeStructuredLog::Level::Info);
  BsafeIpc::Message resp = make_result(true, "ok", "", 0);
  resp.fields["pathHash"] = outcome.path_hash;
  resp.fields["kind"] = outcome.kind;
  resp.fields["index"] = std::to_string(outcome.index);
  return resp;
}

static BsafeIpc::Message handle_request(const BsafeIpc::Message& req, HANDLE pipe) {
  try {
  const std::string requestId = BsafeIpc::get(req, "requestId", random_hex(8));
  // BENDOC Task 8: pin requestId as the per-thread correlation id for
  // the lifetime of this verb handler. Every append_audit_log() call
  // inside any verb body below (or any module it delegates to) will
  // pick up the id automatically via structured_log.h's auto-attach.
  // The Scope is destroyed when handle_request returns so the worker
  // thread can be reused for an unrelated next request without
  // dragging a stale id into its log lines.
  bsafe::corr::Scope corr_scope(requestId);
  set_update_correlation(requestId);
  if (req.verb == "status") {
    std::lock_guard<std::mutex> lock(g_stateMtx);
    BsafeIpc::Message resp = make_result(true, "service running", "", 0);
    resp.fields["service"] = "running";
    resp.fields["updateStatus"] = get_update_status();
    resp.fields["correlationId"] = get_update_correlation();
    return resp;
  }
  if (req.verb == "metrics") {
    // BENDOC Task 9 / observability. Returns the full Prometheus
    // text-exposition rendering of every counter / gauge any module
    // has published into the process-wide MetricsRegistry. The body
    // is intentionally a single plain-text blob; the manager can
    // forward it to any scrape-style collector without parsing.
    BsafeIpc::Message resp = make_result(
        true, "ok",
        bsafe::observability::MetricsRegistry::Default().Render(), 0);
    resp.fields["correlationId"] = requestId;
    resp.fields["contentType"] = "text/plain; version=0.0.4";
    return resp;
  }
  if (req.verb == "health") {
    // BENDOC Task 9 / observability. Evaluates every registered
    // health check and returns a small JSON aggregate. The shape
    // mirrors common Kubernetes liveness probes so an operator can
    // alert on a single "overall" string and drill into individual
    // checks for diagnosis. Producers register checks via
    // bsafe::observability::HealthRegistry::Default().Register(...).
    auto snap = bsafe::observability::HealthRegistry::Default().Evaluate();
    std::ostringstream body;
    body << "{\"overall\":\""
         << bsafe::observability::HealthStatusText(snap.overall)
         << "\",\"checks\":[";
    for (std::size_t i = 0; i < snap.checks.size(); ++i) {
      const auto& c = snap.checks[i];
      if (i) body << ",";
      body << "{\"name\":\"" << json_escape(c.name)
           << "\",\"status\":\""
           << bsafe::observability::HealthStatusText(c.result.status)
           << "\",\"message\":\"" << json_escape(c.result.message) << "\"}";
    }
    body << "]}";
    const bool ok = (snap.overall == bsafe::observability::HealthStatus::kOk);
    BsafeIpc::Message resp = make_result(ok, ok ? "ok" : "unhealthy",
                                         body.str(), ok ? 0 : 1);
    resp.fields["correlationId"] = requestId;
    resp.fields["contentType"] = "application/json";
    resp.fields["overall"] =
        bsafe::observability::HealthStatusText(snap.overall);
    return resp;
  }
  if (req.verb == "activity_status") {
    ActivityState snap;
    {
      std::lock_guard<std::mutex> lock(g_activityMtx);
      snap = g_activity;
    }
    std::string outputExcerpt;
    if (snap.status == "success" || snap.status == "cancelled" || snap.status == "failure" || snap.status == "failed") {
      std::lock_guard<std::mutex> lock(g_stateMtx);
      outputExcerpt = agent_log_tail_excerpt(
          g_lastOutput, (snap.status == "success" || snap.status == "cancelled") ? 320u : 520u);
    }
    auto resp = make_result(true, "ok");
    resp.fields["operation"] = snap.operation;
    resp.fields["activityState"] = snap.status;
    resp.fields["phase"] = snap.phase;
    resp.fields["planName"] = snap.planName;
    resp.fields["repoPath"] = snap.repoPath;
    resp.fields["source"] = snap.source;
    resp.fields["progressPct"] = std::to_string(snap.progressPct);
    resp.fields["bytesProcessed"] = std::to_string(snap.bytesProcessed);
    resp.fields["bytesTotal"] = std::to_string(snap.bytesTotal);
    resp.fields["avgBps"] = std::to_string(snap.avgBps);
    resp.fields["winBps"] = std::to_string(snap.winBps);
    resp.fields["etaSec"] = std::to_string(snap.etaSec);
    resp.fields["elapsedSec"] = std::to_string(snap.elapsedSec);
    resp.fields["lastError"] = snap.lastError;
    resp.fields["diskVolCount"] = std::to_string(snap.diskVolCount);
    resp.fields["diskVolIndex"] = std::to_string(snap.diskVolIndex);
    resp.fields["diskVolLabel"] = snap.diskVolLabel;
    resp.fields["diskPhysCount"] = std::to_string(snap.diskPhysCount);
    resp.fields["diskPhysIndex"] = std::to_string(snap.diskPhysIndex);
    resp.fields["outputExcerpt"] = outputExcerpt;
    resp.fields["licenseStateEpoch"] = std::to_string(g_licenseStateEpoch.load(std::memory_order_relaxed));
    return resp;
  }
  if (req.verb == "run_cli") {
    std::string args = BsafeIpc::get(req, "args");
    if (args.empty()) return make_result(false, "args is required");
    std::vector<std::wstring> wargs;
    std::wstring all = widen_utf8(args);
    std::wstring token;
    bool inQuote = false;
    for (size_t ci = 0; ci < all.size(); ++ci) {
      wchar_t ch = all[ci];
      if (inQuote && ch == L'\\' && ci + 1 < all.size() && (all[ci + 1] == L'"' || all[ci + 1] == L'\\')) {
        token.push_back(all[++ci]);
      } else if (ch == L'"') {
        inQuote = !inQuote;
      } else if ((ch == L' ' || ch == L'\t') && !inQuote) {
        if (!token.empty()) { wargs.push_back(token); token.clear(); }
      } else {
        token.push_back(ch);
      }
    }
    if (!token.empty()) wargs.push_back(token);
    std::string deny;
    if (!is_cli_allowed(wargs, deny)) {
      append_audit_log("run_cli denied requestId=" + requestId + " reason=" + deny, BsafeStructuredLog::Level::Warn);
      return make_result(false, "run_cli blocked by policy: " + deny, "", 403, "error.policy.blocked");
    }
    append_audit_log("run_cli allowed requestId=" + requestId + " args=" + redact_license_key_args(args));

    std::string op;
    if (!wargs.empty()) op = lower_ascii_copy(narrow_utf8(wargs[0]));

    // MUTATING ops must hold the exclusive backup slot to avoid corrupting the
    // repo when a scheduled / manual backup is running. Reserve here and
    // release after RunBsafeStream returns. Read ops (verify/restore/list/etc.)
    // are intentionally allowed concurrent with a backup.
    static const std::set<std::string> kMutatingOps = {
      "backup", "gc", "repack", "recovery-kit"
    };
    BackupSlotGuard runCliSlotGuard;
    if (kMutatingOps.count(op)) {
      if (!try_reserve_backup_slot("run_cli:" + op)) {
        append_audit_log("run_cli denied requestId=" + requestId + " op=" + op +
                             " (backup slot busy with " + current_backup_slot_owner() + ")",
                         BsafeStructuredLog::Level::Warn);
        return make_result(false, "backup already running",
                           "Another " + current_backup_slot_owner() +
                               " is in progress on this machine. Wait for it to finish or cancel it.",
                           1, "error.backup.concurrent");
      }
      runCliSlotGuard = BackupSlotGuard(true);
    }

    static const std::set<std::string> kLicensedOps = {
      "backup", "restore", "export-wim", "verify", "gc", "repack", "browse", "list", "get", "recovery-kit"
    };
    if (kLicensedOps.count(op)) {
      std::wstring cliRepo = get_arg_value(wargs, L"--repo");
      if (cliRepo.empty()) cliRepo = widen_utf8(BsafeCore::GetBackupPath());
      std::string licErr;
      if (!check_license_active(cliRepo, licErr)) {
        append_audit_log("run_cli denied license requestId=" + requestId + " op=" + op + " reason=" + licErr,
                         BsafeStructuredLog::Level::Warn);
        return make_result(false, licErr, "", 1, "error.license.required");
      }
    }

    std::string planName = BsafeIpc::get(req, "planName", "default");
    std::string volume = narrow_utf8(get_arg_value(wargs, L"--volume"));
    const bool trackActivity = (op == "backup" || op == "restore" || op == "verify" || op == "gc" || op == "repack");
    MachineTelemetryState mt;
    ULONGLONG lastEmitTick = GetTickCount64();

    if (trackActivity) {
      // Force telemetry output so we can parse progress/stats lines.
      bool hasMachine = false;
      for (const auto& a : wargs) {
        if (lower_wide_copy(a) == L"--telemetry" || lower_wide_copy(a) == L"-t") { hasMachine = true; break; }
      }
      if (!hasMachine) wargs.push_back(L"--telemetry");
    }

    if (trackActivity) {
      {
        std::lock_guard<std::mutex> lock(g_activityMtx);
        g_activity = {};
        g_activity.operation = op;
        g_activity.status = "running";
        g_activity.phase = "starting";
        g_activity.planName = planName;
        g_activity.repoPath = narrow_utf8(get_arg_value(wargs, L"--repo"));
        g_activity.source = "run_cli";
      }
      post_activity_event(op, "running", "starting", planName, volume, 0, 0);
    }
    const uint32_t timeoutMs = operation_timeout_ms(op, 20u * 60u * 1000u);
    // Audit HIGH (deferred -> fixed): the run_cli backup path used to
    // ride on the absolute timeout only. The scheduler additionally
    // runs a BackupProgressWatchdog so a backup that has not made any
    // PROGRESS for ~60 minutes (or hung in the snapshot phase for
    // ~8 minutes) is killed even if the absolute timer has not fired.
    // Wire the same watchdog here so manual / Agent UI backups get
    // the same protection. Unlike the scheduler we do NOT do the
    // VSS-no-writers retry on a snapshot stall: the operator chose
    // the CLI args explicitly and silently mutating them would be
    // surprising. The watchdog still kills the child to release the
    // backup slot.
    std::unique_ptr<bsafe::service::BackupProgressWatchdog> wd;
    if (op == "backup") {
      wd = std::make_unique<bsafe::service::BackupProgressWatchdog>(
          load_backup_watchdog_config(), /*enable_snapshot_stall=*/true);
    } else if (op == "gc" || op == "repack") {
      // Retention/repack also gets a no-progress watchdog now that the CLI emits
      // gc_*/repack_* phases + heartbeats (service forces --telemetry above). The
      // first gc phase latches reached_data_phase_ almost immediately, so the
      // snapshot-stall guard never fires on a healthy long GC; a truly wedged
      // run (no heartbeat for the no-progress window) is still killed instead of
      // sitting until the 2h operation timeout.
      wd = std::make_unique<bsafe::service::BackupProgressWatchdog>(
          load_backup_watchdog_config(), /*enable_snapshot_stall=*/false);
    }
    auto r = BsafeCore::RunBsafeStream(
        wargs,
        [&](const std::string& line) {
          if (line.empty()) return;
          // Parse telemetry unconditionally so the watchdog sees every
          // PROGRESS line even if a future change to `trackActivity`
          // dropped activity-event emission for op=="backup". The
          // watchdog correctness MUST NOT depend on the activity-tracking
          // policy.
          auto parts = split_tabs(line);
          parse_telemetry_line(mt, parts);
          if (wd) {
            wd->on_progress(mt.currentBytes, is_monitored_work_phase(mt.phase), mt.phase,
                            is_backup_activity_without_bytes(parts, mt.phase));
          }
          if (!trackActivity) return;
          {
            std::lock_guard<std::mutex> lock(g_activityMtx);
            update_activity_from_telemetry(mt);
          }
          ULONGLONG nowTick = GetTickCount64();
          if (nowTick - lastEmitTick < 1500) return;
          lastEmitTick = nowTick;
          int pct = g_activity.progressPct;
          std::string phaseText = mt.phase.empty() ? "running" : mt.phase;
          post_activity_event(op, "running", phaseText, planName, volume, pct, mt.currentBytes, "",
                              mt.avgBps, mt.winBps, mt.etaSec, mt.elapsedSec);
        },
        timeoutMs,
        [&]() {
          if (g_stopping.load() || g_cliCancelRequested.load()) return true;
          if (wd && wd->check().kill) return true;
          return false;
        });
    g_cliCancelRequested.store(false);
    if (wd && wd->progress_stall_triggered()) {
      r.timedOut = true;
      const auto stallMin = wd->last_stall_was_flush_phase()
                                ? wd->flush_phase_threshold().count() / 60000
                                : wd->no_progress_threshold().count() / 60000;
      append_audit_log(std::string("run_cli backup made no PROGRESS for ") +
                           std::to_string(stallMin) +
                           " min on plan=" + planName +
                           "; killed (no-progress watchdog).",
                       BsafeStructuredLog::Level::Warn);
    } else if (wd && wd->snapshot_stall_triggered()) {
      r.timedOut = true;
      append_audit_log(std::string("run_cli backup stalled in snapshot phase >") +
                           std::to_string(load_backup_watchdog_config().snapshot_phase_stall.count() / 60000) +
                           " min on plan=" + planName +
                           "; killed (snapshot-stall watchdog).",
                       BsafeStructuredLog::Level::Warn);
    }
    if (op == "backup" || op == "gc" || op == "repack")
      try_remove_repo_locks(get_arg_value(wargs, L"--repo"));
    std::string capturedOutput;
    {
      std::lock_guard<std::mutex> lock(g_stateMtx);
      g_lastOutput = r.output + (r.error.empty() ? "" : ("\n" + r.error));
      capturedOutput = g_lastOutput;
    }
    if (trackActivity) {
      std::lock_guard<std::mutex> lock(g_activityMtx);
      g_activity.status = r.exitCode == 0 ? "success" : "failure";
      g_activity.phase = r.exitCode == 0 ? "completed" : "failed";
      if (r.exitCode == 0) g_activity.progressPct = 100;
    }
    if (trackActivity) {
      std::string st = "failure";
      if (r.exitCode == 0) st = "success";
      else if (r.timedOut || r.exitCode == 124 || r.exitCode == 1223 || r.exitCode == 130) st = "cancelled";
      int pct = (st == "success") ? 100 : (mt.totalBytes > 0 ? (int)((mt.currentBytes * 100ULL) / mt.totalBytes) : -1);
      std::string endPhase = st == "success" ? "completed" : "failed";
      if (!mt.phase.empty() && st != "success") endPhase = mt.phase;
      std::string errForLog = mt.lastError.empty() ? r.error : mt.lastError;
      // Audit (dashboard red text on SUCCESS): r.error captures the agent's stderr,
      // which Log::Warn writes to (e.g. "[ts] WARN [backup] USN: ... falling back to
      // full used-block enumeration"). Pushing that as activity.error tags a
      // successful backup with a red error tail in the manager UI even though the
      // run completed cleanly. Only surface error text when the operation actually
      // failed; success / cancelled runs report no error.
      const std::string errForActivity =
          (st == "success" || st == "cancelled") ? std::string() : errForLog;
      post_activity_event(op, st, endPhase, planName, volume, pct, mt.currentBytes, errForActivity);
      append_agent_ui_activity_jsonl(op, st, (st == "success" || st == "cancelled") ? std::string() : errForLog,
                                     narrow_utf8(get_arg_value(wargs, L"--repo")), planName, capturedOutput,
                                     r.exitCode, r.timedOut, mt.elapsedSec, mt.phase);
      std::string evType = "agent_cli";
      if (op == "backup") evType = "backup_cli";
      else if (op == "gc" || op == "repack" || op == "verify") evType = "retention_cli";
      const std::string level = (st == "success") ? "info" : (st == "cancelled" ? "warning" : "error");
      std::string msg;
      if (op == "backup")
        msg = (st == "success") ? "Backup finished successfully." : (st == "cancelled") ? "Backup was cancelled." : "Backup failed.";
      else if (op == "gc")
        msg = (st == "success") ? "Repository cleanup (gc) finished successfully." : (st == "cancelled") ? "Gc was cancelled." : "Gc failed.";
      else if (op == "repack")
        msg = (st == "success") ? "Repack finished successfully." : (st == "cancelled") ? "Repack was cancelled." : "Repack failed.";
      else if (op == "verify")
        msg = (st == "success") ? "Verify finished successfully." : (st == "cancelled") ? "Verify was cancelled." : "Verify failed.";
      else
        msg = op + std::string((st == "success") ? " completed." : (st == "cancelled") ? " cancelled." : " failed.");
      const std::string errS =
          (st == "success" || st == "cancelled") ? std::string() : first_line_clamp_utf8(errForLog, 900);
      post_manager_agent_log(evType, level, op, planName, "run_cli", msg, narrow_utf8(get_arg_value(wargs, L"--repo")),
                             r.exitCode, "", "", errS);
    }
    append_audit_log(
        "run_cli completed requestId=" + requestId +
        " op=" + (op.empty() ? "unknown" : op) +
        " exit=" + std::to_string(r.exitCode) +
        " timeout=" + std::string(r.timedOut ? "1" : "0") +
        " stderr=" + redact_license_key_args(trim_copy(r.error)),
        (r.exitCode == 0) ? BsafeStructuredLog::Level::Info : BsafeStructuredLog::Level::Error);
    std::string msg = "ok";
    if (r.exitCode != 0) {
      std::string errText = r.error.empty() ? r.output : r.error;
      std::string firstLine;
      if (!errText.empty()) {
        auto nl = errText.find('\n');
        firstLine = trim_copy(nl == std::string::npos ? errText : errText.substr(0, nl));
      }
      msg = firstLine.empty() ? "command failed (exit " + std::to_string(r.exitCode) + ")" : firstLine;
    }
    return make_result(r.exitCode == 0, msg, capturedOutput, r.exitCode);
  }
  if (req.verb == "update_check") {
    UpdateServerConfig cfg = resolve_update_server_config();
    std::string server = BsafeIpc::get(req, "server");
    if (server.empty()) server = cfg.url;
    if (server.empty()) return make_result(false, "No update server configured.");
    server = normalize_update_server_url(server);
    cfg = config_for_update_server_url(server);
    if (!cfg.valid) {
      return make_result(false,
                         "Update server URL is not configured (expected GitHub repo API URL).",
                         "", 2, "error.update.no_credentials");
    }
    std::string currentVersion = BsafeIpc::get(req, "currentVersion", BSAFE_VERSION_DEFAULT);
    std::string channel = BsafeIpc::get(req, "channel");
    if (channel.empty()) channel = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"UpdateChannel", "stable");
    set_update_status("checking");
    if (cfg.github) {
      std::string err;
      bool available = false;
      if (!github_releases_update_check(cfg, currentVersion, channel, "manual", err, &available)) {
        set_update_status("check_failed");
        return make_result(false, "update check failed: " + err, "", 2, "error.update.check_failed");
      }
      BsafeIpc::Message out = make_result(true, available ? "update available" : "up to date", "", 0);
      out.fields["correlationId"] = requestId;
      out.fields["updateAvailable"] = available ? "1" : "0";
      return out;
    }
    return make_result(false, "Only GitHub Releases update checks are supported in this build.", "", 2,
                       "error.update.unsupported");
  }
  if (req.verb == "update_apply") {
    std::string server = BsafeIpc::get(req, "server");
    if (server.empty()) server = resolve_update_server_config().url;
    server = normalize_update_server_url(server);
    UpdateState st;
    read_update_state(st);
    if (st.pendingUrl.empty() || st.pendingVersion.empty()) {
      return make_result(false, "No pending update. Run update_check first.", "", 2, "error.update.no_pending");
    }
    fs::path msi = updater_dir() / widen_utf8("bsafe_agent.msi");
    std::string err;
    set_update_status("downloading");
    std::string downloadHeaders;
    bool skipCert = false;
    if (!server.empty() && st.pendingUrl.size() >= server.size()) {
      std::string u = st.pendingUrl;
      if (_stricmp(u.substr(0, server.size()).c_str(), server.c_str()) == 0 &&
          (u.size() == server.size() || u[server.size()] == '/' || u[server.size()] == '?')) {
        const std::string managerApiKey = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ManagerApiKey", "");
        if (!managerApiKey.empty()) downloadHeaders = build_agent_header_bundle(managerApiKey);
        skipCert = get_manager_skip_cert_verify();
      }
    }
    bool downloaded = download_to_file_winhttp(st.pendingUrl, msi, err, downloadHeaders, skipCert);
    if (!downloaded) {
      st.lastError = err;
      write_update_state(st);
      set_update_status("download_failed");
      return make_result(false, "download failed: " + err, "", 2, "error.update.download_failed");
    }
    // SigningPolicy values:
    //   "authenticode+sha256"   - both Authenticode and sha256 are required (default, audit W3.15)
    //   "authenticode"          - MSI must have a valid Authenticode signature
    //   "sha256-required"       - server must supply sha256, hash is verified
    //                             (weaker than authenticode: proves "matches
    //                              manifest", does NOT prove publisher trust)
    //   "none"                  - no verification. Refused at runtime unless
    //                             BSAFE_ALLOW_UNSIGNED_UPDATES=1 is set in the
    //                             service environment. Lab/dev only.
    std::string sigPolicy = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"SigningPolicy", "authenticode+sha256");
    if (sigPolicy == "none") {
      char allow[16] = {0};
      DWORD allowLen = GetEnvironmentVariableA("BSAFE_ALLOW_UNSIGNED_UPDATES", allow, sizeof(allow));
      bool dev_override = (allowLen > 0 && allowLen < sizeof(allow) && std::string(allow) == "1");
      if (!dev_override) {
        append_audit_log(
            "update: SigningPolicy=none rejected (set BSAFE_ALLOW_UNSIGNED_UPDATES=1 in the service environment for dev/lab use only)",
            BsafeStructuredLog::Level::Error);
        st.lastError = "SigningPolicy=none is not allowed without BSAFE_ALLOW_UNSIGNED_UPDATES=1";
        write_update_state(st);
        set_update_status("verify_failed");
        return make_result(false,
                           "SigningPolicy=none is not allowed in release builds; set BSAFE_ALLOW_UNSIGNED_UPDATES=1 service env for lab use",
                           "", 2, "error.update.signing_policy_none_rejected");
      }
      append_audit_log(
          "update: SigningPolicy=none honoured because BSAFE_ALLOW_UNSIGNED_UPDATES=1 (MSI not verified)",
          BsafeStructuredLog::Level::Warn);
    }
    bool needSha256 = (sigPolicy == "sha256-required" || sigPolicy == "authenticode+sha256");
    bool needAuthenticode = (sigPolicy == "authenticode" || sigPolicy == "authenticode+sha256");
    std::string authSubject = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"SigningSubject", "");

    if (st.pendingSha256.empty() && needSha256) {
      st.lastError = "server did not provide sha256 and SigningPolicy requires it";
      write_update_state(st);
      set_update_status("verify_failed");
      return make_result(false, "sha256 missing (required by SigningPolicy)", "", 2, "error.update.sha256_missing");
    }
    if (!st.pendingSha256.empty()) {
      std::string h;
      if (!sha256_file_hex(msi, h, err)) {
        st.lastError = err;
        write_update_state(st);
        set_update_status("verify_failed");
        return make_result(false, "hash failed: " + err, "", 2, "error.update.hash_failed");
      }
      std::string want = st.pendingSha256;
      std::transform(h.begin(), h.end(), h.begin(), ::tolower);
      std::transform(want.begin(), want.end(), want.begin(), ::tolower);
      if (!ct_str_equal(h, want)) {
        st.lastError = "sha256 mismatch";
        write_update_state(st);
        set_update_status("verify_failed");
        return make_result(false, "sha256 mismatch", "", 2, "error.update.sha256_mismatch");
      }
    }
    if (needAuthenticode) {
      if (!verify_authenticode(msi, err, authSubject)) {
        st.lastError = "Authenticode: " + err;
        write_update_state(st);
        set_update_status("verify_failed");
        return make_result(false, "Authenticode verification failed: " + err, "", 2, "error.update.authenticode_failed");
      }
    }
    if (!st.lastGoodPackage.empty()) st.rollbackPackage = st.lastGoodPackage;
    st.lastFromVersion = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"InstalledVersion", BSAFE_VERSION_DEFAULT);
    write_update_state(st);

    set_update_status("installing");
    std::string out;
    int rc = run_process(L"msiexec.exe", L"/i \"" + msi.wstring() + L"\" /qn /norestart", 20 * 60 * 1000, &out);
    if (rc != 0) {
      st.lastError = "msiexec failed: " + std::to_string(rc);
      write_update_state(st);
      set_update_status("install_failed");
      return make_result(false, "install failed", out, rc, "error.update.install_failed");
    }
    // Health check: service should be running and pipe should respond.
    set_update_status("health_check");
    bool healthy = false;
    for (int i = 0; i < 30; ++i) {
      HANDLE h = CreateFileW(kPipeName, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
      if (h != INVALID_HANDLE_VALUE) {
        std::string reqTxt = "verb=status\n\n";
        DWORD w = 0;
        WriteFile(h, reqTxt.data(), (DWORD)reqTxt.size(), &w, nullptr);
        char b[1024];
        DWORD r = 0;
        std::string in;
        while (ReadFile(h, b, sizeof(b), &r, nullptr) && r > 0) {
          if (in.size() >= kMaxIpcStatusResponseBytes) break;
          size_t take = r;
          if (in.size() + take > kMaxIpcStatusResponseBytes) take = kMaxIpcStatusResponseBytes - in.size();
          in.append(b, take);
          if (in.find("\n\n") != std::string::npos) break;
        }
        CloseHandle(h);
        if (in.find("ok=1") != std::string::npos) { healthy = true; break; }
      }
      Sleep(1000);
    }
    if (!healthy) {
      set_update_status("health_failed");
      st.lastError = "post-install health check failed";
      write_update_state(st);
      return make_result(false, "health check failed, run update_rollback", "", 2, "error.update.health_failed");
    }
    const std::string appliedVersion = st.pendingVersion;
    st.lastGoodPackage = narrow_utf8(msi.wstring());
    st.pendingVersion.clear();
    st.pendingChannel.clear();
    st.pendingUrl.clear();
    st.pendingSha256.clear();
    st.pendingNotes.clear();
    st.lastError.clear();
    set_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"InstalledVersion", appliedVersion.empty() ? st.lastFromVersion : appliedVersion);
    write_update_state(st);
    set_update_status("applied");
    UpdateServerConfig reportCfg = config_for_update_server_url(server);
    if (!reportCfg.valid) {
      const std::string ipcKey = BsafeIpc::get(req, "licenseKey");
      if (!ipcKey.empty() && !server.empty()) {
        reportCfg.url = server;
        reportCfg.licenseKey = ipcKey;
        reportCfg.managed = false;
        reportCfg.valid = true;
      }
    }
    post_update_install_report(reportCfg, st.lastFromVersion,
                               appliedVersion.empty() ? st.lastFromVersion : appliedVersion, requestId);
    return make_result(true, "update applied", out, 0);
  }
  if (req.verb == "update_rollback") {
    UpdateState st;
    read_update_state(st);
    if (st.rollbackPackage.empty()) return make_result(false, "No rollback package available.", "", 2, "error.update.no_rollback_package");
    std::string out;
    set_update_status("rolling_back");
    int rc = run_process(L"msiexec.exe", L"/i \"" + widen_utf8(st.rollbackPackage) + L"\" /qn /norestart", 20 * 60 * 1000, &out);
    if (rc != 0) {
      set_update_status("rollback_failed");
      st.lastError = "rollback msiexec failed: " + std::to_string(rc);
      write_update_state(st);
      return make_result(false, "rollback failed", out, rc, "error.update.rollback_failed");
    }
    set_update_status("rolled_back");
    st.lastError.clear();
    write_update_state(st);
    return make_result(true, "rollback complete", out, 0);
  }
  if (req.verb == "update_status") {
    UpdateState st;
    read_update_state(st);
    BsafeIpc::Message out = make_result(true, "ok", "", 0);
    out.fields["status"] = get_update_status();
    out.fields["pendingVersion"] = st.pendingVersion;
    out.fields["pendingChannel"] = st.pendingChannel;
    out.fields["pendingUrl"] = st.pendingUrl;
    out.fields["lastError"] = st.lastError;
    out.fields["lastPolicyMode"] = st.lastPolicyMode;
    out.fields["lastScheduleUtc"] = st.lastScheduleUtc;
    out.fields["correlationId"] = requestId;
    return out;
  }
  if (req.verb == "update_plan") {
    UpdateState st;
    read_update_state(st);
    BsafeIpc::Message out = make_result(true, "ok");
    out.fields["mode"] = st.lastPolicyMode.empty() ? "standalone" : st.lastPolicyMode;
    out.fields["scheduleUtc"] = st.lastScheduleUtc;
    out.fields["allowUserTrigger"] = "1";
    return out;
  }
  if (req.verb == "manager_status") {
    std::string url = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ManagerServerUrl", "");
    std::string apiKey = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ManagerApiKey", "");
    BsafeIpc::Message resp = make_result(true, "ok");
    const bool configured = !trim_copy(url).empty() && !trim_copy(apiKey).empty();
    const std::string agentToken = bsafe::service::secret::ReadProtectedString(
        HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"AgentToken", "");
    const bool fleetEnrolled = !trim_copy(agentToken).empty();
    resp.fields["managerConfigured"] = configured ? "1" : "0";
    resp.fields["managerEnrolled"] = fleetEnrolled ? "1" : "0";
    // hasManager: enrolled with the Manager fleet (valid agent token), not
    // merely "URL + API key saved locally" (which survives an admin disconnect).
    resp.fields["hasManager"] = fleetEnrolled ? "1" : "0";
    resp.fields["managerUrl"] = url;
    uint64_t lastTick = g_managerHealth.last_heartbeat_tick();
    uint64_t nowTick = GetTickCount64();
    uint64_t elapsedMs = nowTick - lastTick;
    const bool online = fleetEnrolled && lastTick != 0 && elapsedMs < 120000;
    resp.fields["managerOnline"] = online ? "1" : "0";
    resp.fields["managerLastError"] = get_manager_comm_error();
    return resp;
  }
  if (req.verb == "set_server") {
    auto r = BsafeCore::SetServer(widen_utf8(BsafeIpc::get(req, "url")), widen_utf8(BsafeIpc::get(req, "apiKey")),
                                  BsafeIpc::get(req, "dontVerify") == "1");
    return make_result(r.exitCode == 0, r.exitCode == 0 ? "server configured" : "set-server failed",
                       r.output + (r.error.empty() ? "" : ("\n" + r.error)), r.exitCode);
  }
  if (req.verb == "report_email_get") {
    const wchar_t* rootPath = L"SOFTWARE\\bsafe\\Config";
    BsafeIpc::Message resp = make_result(true, "ok");
    resp.fields["to"] = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportEmailTo", "");
    resp.fields["smtpHost"] = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpHost", "");
    resp.fields["smtpPort"] = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpPort", "587");
    resp.fields["useTls"] = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpUseTls", "1");
    resp.fields["smtpUser"] = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpUser", "");
    // Never return raw secrets over IPC. Presence only (ReadProtectedString
    // also upgrades legacy plaintext REG_SZ -> ...Enc on this path).
    const bool hasPassword = !bsafe::service::secret::ReadProtectedString(
                                  HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpPassword", "")
                                  .empty();
    const bool hasClientSecret = !bsafe::service::secret::ReadProtectedString(
                                      HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpOAuthClientSecret", "")
                                      .empty();
    resp.fields["hasPassword"] = hasPassword ? "1" : "0";
    resp.fields["hasClientSecret"] = hasClientSecret ? "1" : "0";
    resp.fields["from"] = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportEmailFrom", "");
    resp.fields["smtpAuth"] = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpAuth", "password");
    resp.fields["oauthProvider"] = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpOAuthProvider", "");
    resp.fields["oauthClientId"] = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpOAuthClientId", "");
    resp.fields["oauthTenantId"] = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpOAuthTenantId", "");
    resp.fields["notifyOnSuccess"] = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportNotifyBackupSuccess", "1");
    resp.fields["notifyOnFailure"] = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportNotifyBackupFailure", "1");
    resp.fields["notifyOnConfigChange"] = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportNotifyConfigChanges", "0");
    resp.fields["notifyOnUpdates"] = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportNotifyUpdatesAvailable", "0");
    resp.fields["notifyOnPlanAdded"] = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportNotifyPlanAdded", "0");
    resp.fields["notifyOnPlanDeleted"] = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportNotifyPlanDeleted", "0");
    resp.fields["notifyOnScheduleChange"] = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportNotifyScheduleChange", "0");
    resp.fields["notifyOnLicenseExpiry"] = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportNotifyLicenseExpiry", "0");
    return resp;
  }
  if (req.verb == "scheduler_catchup_get") {
    BsafeIpc::Message resp = make_result(true, "ok");
    const int minutes = get_scheduler_catchup_minutes();
    resp.fields["minutes"] = std::to_string(minutes);
    resp.fields["min"] = std::to_string(kSchedulerCatchupMinutesMin);
    resp.fields["max"] = std::to_string(kSchedulerCatchupMinutesMax);
    resp.fields["default"] = std::to_string(kSchedulerCatchupMinutesDefault);
    return resp;
  }
  if (req.verb == "scheduler_catchup_set") {
    std::string v = trim_copy(BsafeIpc::get(req, "minutes"));
    if (v.empty()) return make_result(false, "minutes is required");
    int minutes = -1;
    try {
      minutes = std::stoi(v);
    } catch (...) {
      return make_result(false, "minutes must be an integer");
    }
    if (minutes < kSchedulerCatchupMinutesMin || minutes > kSchedulerCatchupMinutesMax) {
      return make_result(false, "minutes must be in range " + std::to_string(kSchedulerCatchupMinutesMin) + "-" +
                                    std::to_string(kSchedulerCatchupMinutesMax));
    }
    const bool ok = set_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"SchedulerCatchupMinutes",
                                        std::to_string(minutes));
    return make_result(ok, ok ? "scheduler catch-up minutes saved" : "failed to write registry");
  }
  if (req.verb == "report_email_set") {
    const wchar_t* rootPath = L"SOFTWARE\\bsafe\\Config";
    bool ok = true;
    std::vector<std::string> changedFields;
    auto write_if_present = [&](const char* field, const wchar_t* regName, const char* fallbackIfEmpty) {
      auto it = req.fields.find(field);
      if (it == req.fields.end()) return true;
      std::string v = it->second;
      if (v.empty() && fallbackIfEmpty != nullptr) v = fallbackIfEmpty;
      const bool wrote = set_registry_string(HKEY_LOCAL_MACHINE, rootPath, regName, v);
      if (wrote) changedFields.push_back(field);
      return wrote;
    };
    // Secrets: absent or empty field means "keep existing" (UI leave-blank).
    // Non-empty writes DPAPI-protected ...Enc and deletes legacy plaintext.
    auto write_secret_if_present = [&](const char* field, const wchar_t* regName) {
      auto it = req.fields.find(field);
      if (it == req.fields.end()) return true;
      const std::string& v = it->second;
      if (v.empty()) return true;
      const bool wrote = bsafe::service::secret::WriteProtectedString(
          HKEY_LOCAL_MACHINE, rootPath, regName, v);
      if (wrote) changedFields.push_back(field);
      return wrote;
    };
    auto write_bool01_if_present = [&](const char* field, const wchar_t* regName, const char* defaultValue) {
      auto it = req.fields.find(field);
      if (it == req.fields.end()) return true;
      std::string v = trim_copy(it->second);
      if (v.empty()) v = defaultValue;
      const bool enabled = (v == "1" || v == "true" || v == "yes" || v == "on");
      const bool wrote = set_registry_string(HKEY_LOCAL_MACHINE, rootPath, regName, enabled ? "1" : "0");
      if (wrote) changedFields.push_back(field);
      return wrote;
    };
    ok = ok && write_if_present("to", L"ReportEmailTo", nullptr);
    ok = ok && write_if_present("smtpHost", L"ReportSmtpHost", nullptr);
    ok = ok && write_if_present("smtpPort", L"ReportSmtpPort", "587");
    ok = ok && write_bool01_if_present("useTls", L"ReportSmtpUseTls", "1");
    ok = ok && write_if_present("smtpUser", L"ReportSmtpUser", nullptr);
    ok = ok && write_secret_if_present("smtpPassword", L"ReportSmtpPassword");
    ok = ok && write_if_present("from", L"ReportEmailFrom", nullptr);
    ok = ok && write_if_present("smtpAuth", L"ReportSmtpAuth", "password");
    ok = ok && write_if_present("oauthProvider", L"ReportSmtpOAuthProvider", nullptr);
    ok = ok && write_if_present("oauthClientId", L"ReportSmtpOAuthClientId", nullptr);
    ok = ok && write_secret_if_present("oauthClientSecret", L"ReportSmtpOAuthClientSecret");
    ok = ok && write_if_present("oauthTenantId", L"ReportSmtpOAuthTenantId", nullptr);
    ok = ok && write_bool01_if_present("notifyOnSuccess", L"ReportNotifyBackupSuccess", "1");
    ok = ok && write_bool01_if_present("notifyOnFailure", L"ReportNotifyBackupFailure", "1");
    ok = ok && write_bool01_if_present("notifyOnConfigChange", L"ReportNotifyConfigChanges", "0");
    ok = ok && write_bool01_if_present("notifyOnUpdates", L"ReportNotifyUpdatesAvailable", "0");
    ok = ok && write_bool01_if_present("notifyOnPlanAdded", L"ReportNotifyPlanAdded", "0");
    ok = ok && write_bool01_if_present("notifyOnPlanDeleted", L"ReportNotifyPlanDeleted", "0");
    ok = ok && write_bool01_if_present("notifyOnScheduleChange", L"ReportNotifyScheduleChange", "0");
    ok = ok && write_bool01_if_present("notifyOnLicenseExpiry", L"ReportNotifyLicenseExpiry", "0");
    if (ok && !changedFields.empty()) {
      std::string to;
      Smtp::Config cfg;
      ReportEmailNotifyFlags nf{};
      if (load_report_email_runtime_config(to, cfg, nf) && nf.configChanges) {
        std::ostringstream body;
        body << "BSAFE configuration settings were updated.\n\nChanged fields:\n";
        for (const auto& f : changedFields) {
          if (f == "smtpPassword" || f == "oauthClientSecret") continue;
          body << "- " << f << "\n";
        }
        body << "\nTime (UTC): " << now_iso_utc() << "\n";
        send_report_email_async(to, cfg, "BSAFE Configuration Changes Made", body.str());
      }
    }
    return make_result(ok, ok ? "report email settings saved" : "failed to write registry");
  }
  if (req.verb == "report_email_clear") {
    const wchar_t* rootPath = L"SOFTWARE\\bsafe\\Config";
    HKEY h = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, rootPath, 0, KEY_SET_VALUE, &h) == ERROR_SUCCESS) {
      RegDeleteValueW(h, L"ReportEmailTo"); RegDeleteValueW(h, L"ReportEmailFrom");
      RegDeleteValueW(h, L"ReportSmtpHost"); RegDeleteValueW(h, L"ReportSmtpPort");
      RegDeleteValueW(h, L"ReportSmtpUseTls"); RegDeleteValueW(h, L"ReportSmtpUser");
      RegDeleteValueW(h, L"ReportSmtpAuth"); RegDeleteValueW(h, L"ReportSmtpOAuthProvider");
      RegDeleteValueW(h, L"ReportSmtpOAuthClientId");
      RegDeleteValueW(h, L"ReportSmtpOAuthTenantId");
      RegDeleteValueW(h, L"ReportNotifyBackupSuccess"); RegDeleteValueW(h, L"ReportNotifyBackupFailure");
      RegDeleteValueW(h, L"ReportNotifyConfigChanges"); RegDeleteValueW(h, L"ReportNotifyUpdatesAvailable");
      RegDeleteValueW(h, L"ReportNotifyPlanAdded"); RegDeleteValueW(h, L"ReportNotifyPlanDeleted");
      RegDeleteValueW(h, L"ReportNotifyScheduleChange"); RegDeleteValueW(h, L"ReportNotifyLicenseExpiry");
      RegDeleteValueW(h, L"ReportLicenseExpiryWarnSentFor");
      RegCloseKey(h);
    }
    bsafe::service::secret::DeleteProtectedString(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpPassword");
    bsafe::service::secret::DeleteProtectedString(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpOAuthClientSecret");
    return make_result(true, "report email settings cleared");
  }
  if (req.verb == "report_email_test") {
    const wchar_t* rootPath = L"SOFTWARE\\bsafe\\Config";
    std::string to = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportEmailTo", "");
    std::string host = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpHost", "");
    if (to.empty() || host.empty()) return make_result(false, "Configure email To and SMTP host first.");
    std::string useTlsStr = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpUseTls", "1");
    Smtp::Config cfg;
    cfg.host     = host;
    cfg.port     = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpPort", "587");
    cfg.from     = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportEmailFrom", "");
    cfg.user     = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpUser", "");
    cfg.password = bsafe::service::secret::ReadProtectedString(
        HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpPassword", "");
    cfg.useTls   = (useTlsStr == "1" || useTlsStr == "true");
    std::string auth = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpAuth", "password");
    if (auth == "oauth2") {
      cfg.authMethod        = Smtp::AuthMethod::OAuth2;
      cfg.oauthProvider     = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpOAuthProvider", "microsoft");
      cfg.oauthClientId     = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpOAuthClientId", "");
      cfg.oauthClientSecret = bsafe::service::secret::ReadProtectedString(
          HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpOAuthClientSecret", "");
      cfg.oauthTenantId     = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpOAuthTenantId", "");
    }
    auto r = Smtp::send(cfg, to, "BSAFE Report Test",
                        "This is a test email from BSAFE report notification.");
    if (r.ok) return make_result(true, "test email sent");
    return make_result(false, "test email failed: " + r.error);
  }
  if (req.verb == "license_activate" || req.verb == "license_refresh" ||
      req.verb == "license_status" || req.verb == "license_clear") {
    // Open-source BSAFE: no licensing portal. Always report unlocked.
    BsafeCore::ExecResult r;
    r.exitCode = 0;
    if (req.verb == "license_activate")
      r.output = "License activated.\nPlan: BSAFE (bsafe)\n";
    else if (req.verb == "license_refresh")
      r.output = "License refreshed.\nPlan: BSAFE (bsafe)\n";
    else if (req.verb == "license_clear")
      r.output = "License cache clear ignored (BSAFE build).\n";
    else
      r.output = BsafeCore::LicenseStatus(L"").output;
    auto resp = make_result(true, "ok", r.output, 0);
    const auto pol = BsafeCore::GetLicensePolicy(L"");
    populate_license_state_fields(resp, pol, r, L"");
    resp.fields["license_state"] = "active";
    return resp;
  }
  if (req.verb == "add_destination") {
    std::wstring repo = widen_utf8(BsafeIpc::get(req, "repo"));
    auto r = BsafeCore::AddDestination(widen_utf8(BsafeIpc::get(req, "name")), repo);
    if (r.exitCode == 0 && !repo.empty()) remember_schedule_repo(repo);
    return make_result(r.exitCode == 0, r.exitCode == 0 ? "destination added" : "add destination failed",
                       r.output + (r.error.empty() ? "" : ("\n" + r.error)), r.exitCode);
  }
  if (req.verb == "list_destinations") {
    auto r = BsafeCore::ListDestinations();
    BsafeIpc::Message resp = make_result(r.exitCode == 0, r.exitCode == 0 ? "ok" : "list destinations failed",
                                         r.output + (r.error.empty() ? "" : ("\n" + r.error)), r.exitCode);
    if (r.exitCode == 0 && !r.output.empty())
      resp.fields["data"] = build_destinations_json(r.output);
    return resp;
  }
  if (req.verb == "list_snapshots") {
    std::wstring repo = widen_utf8(BsafeIpc::get(req, "repo"));
    if (repo.empty()) return make_result(false, "repo is required", "", 2, "error.repo.required");
    std::wstring uncU, uncP;
    ipc_resolve_unc_creds(req, repo, uncU, uncP);
    BsafeCore::RepoCryptoUnlockParams crypto;
    IpcEscrowTempFile tempEscrow;
    std::string cryptoErr;
    if (!ipc_parse_repo_crypto_unlock(req, crypto, tempEscrow, cryptoErr))
      return make_result(false, cryptoErr, "", 2, "error.recover.escrow");
    std::string output = BsafeCore::ListSnapshots(repo, true, uncU, uncP, crypto);
    static constexpr char kListErr[] = "LIST_ERROR\t";
    if (output.size() > sizeof(kListErr) - 1 &&
        std::memcmp(output.data(), kListErr, sizeof(kListErr) - 1) == 0) {
      std::string userMsg = output.substr(sizeof(kListErr) - 1);
      while (!userMsg.empty() && (userMsg.back() == '\n' || userMsg.back() == '\r')) userMsg.pop_back();
      return make_result(false, userMsg, "", 2, "error.repo.unreachable");
    }
    return make_result(true, "ok", output, 0);
  }
  if (req.verb == "list_disk_volumes") {
    std::wstring repo = widen_utf8(BsafeIpc::get(req, "repo"));
    std::string bdm = BsafeIpc::get(req, "bdm");
    // Manager "Create plan" needs live drives on the agent; omit bdm to get JSON in `data`.
    if (bdm.empty()) {
      std::string j = BsafeCore::ListLocalMountedVolumesJson();
      BsafeIpc::Message resp = make_result(true, "ok", "", 0);
      resp.fields["data"] = std::move(j);
      return resp;
    }
    if (repo.empty()) return make_result(false, "repo is required when bdm is set");
    std::wstring uncU, uncP;
    ipc_resolve_unc_creds(req, repo, uncU, uncP);
    BsafeCore::RepoCryptoUnlockParams crypto;
    IpcEscrowTempFile tempEscrow;
    std::string cryptoErr;
    if (!ipc_parse_repo_crypto_unlock(req, crypto, tempEscrow, cryptoErr))
      return make_result(false, cryptoErr, "", 2, "error.recover.escrow");
    std::string output = BsafeCore::ListDiskVolumes(repo, bdm, uncU, uncP, crypto);
    return make_result(true, "ok", output, 0);
  }
  if (req.verb == "delete_destination") {
    std::wstring name = widen_utf8(BsafeIpc::get(req, "name"));
    if (name.empty()) return make_result(false, "name is required");
    std::wstring oldRepo = find_destination_repo_by_name(name);
    bool ok = BsafeCore::DeleteDestination(name);
    if (ok && !oldRepo.empty()) forget_schedule_repo(oldRepo);
    return make_result(ok, ok ? "destination deleted" : "failed to delete destination");
  }
  if (req.verb == "set_destination_credentials") {
    std::wstring name = widen_utf8(BsafeIpc::get(req, "name"));
    std::wstring user = widen_utf8(BsafeIpc::get(req, "user"));
    std::wstring password = widen_utf8(BsafeIpc::get(req, "password"));
    if (name.empty()) return make_result(false, "name is required");
    if (user.empty()) return make_result(false, "user is required (e.g. DOMAIN\\user or .\\user)");
    bool ok = BsafeCore::SetDestinationCredentials(name, user, password);
    return make_result(ok, ok ? "credentials saved" : "failed (destination must be UNC path)");
  }
  if (req.verb == "get_destination_credentials_user") {
    std::wstring name = widen_utf8(BsafeIpc::get(req, "name"));
    if (name.empty()) return make_result(false, "name is required");
    std::string user;
    bool ok = BsafeCore::GetDestinationCredentialsUser(name, user);
    BsafeIpc::Message resp = make_result(true, "ok");
    if (ok && !user.empty()) resp.fields["user"] = user;
    return resp;
  }
  if (req.verb == "get_backup_path") {
    std::string path = BsafeCore::GetBackupPath();
    BsafeIpc::Message resp = make_result(true, path.empty() ? "no path stored" : "ok");
    if (!path.empty()) resp.fields["path"] = path;
    return resp;
  }
  if (req.verb == "repo_has_encryption_marker") {
    std::wstring repo = widen_utf8(BsafeIpc::get(req, "repo"));
    if (repo.empty()) repo = widen_utf8(BsafeCore::GetBackupPath());
    if (repo.empty()) return make_result(false, "repo is required (set backup path first)");
    const bool enc = BsafeCore::RepoHasEncryptionMarker(repo);
    BsafeIpc::Message resp = make_result(true, "ok");
    resp.fields["encrypted"] = enc ? "1" : "0";
    return resp;
  }
  if (req.verb == "set_backup_path") {
    std::wstring repo = widen_utf8(BsafeIpc::get(req, "repo"));
    if (repo.empty()) return make_result(false, "repo is required");
    bool ok = BsafeCore::SetBackupPath(repo);
    return make_result(ok, ok ? "backup path saved" : "failed to save backup path to registry");
  }
  if (req.verb == "set_backup_credentials") {
    std::wstring user = widen_utf8(BsafeIpc::get(req, "user"));
    std::wstring password = widen_utf8(BsafeIpc::get(req, "password"));
    if (user.empty()) return make_result(false, "user is required (e.g. DOMAIN\\user or .\\user)");
    bool ok = BsafeCore::SetBackupCredentials(user, password);
    return make_result(ok, ok ? "credentials saved" : "failed to save credentials (path must be UNC and set first)");
  }
  if (req.verb == "get_backup_credentials_user") {
    std::string user;
    bool ok = BsafeCore::GetBackupCredentialsUser(user);
    BsafeIpc::Message resp = make_result(true, "ok");
    if (ok && !user.empty()) resp.fields["user"] = user;
    return resp;
  }
  if (req.verb == "set_repo_encrypt_password") {
    std::wstring repo = widen_utf8(BsafeIpc::get(req, "repo"));
    std::wstring password = widen_utf8(BsafeIpc::get(req, "password"));
    if (repo.empty()) return make_result(false, "repo is required");
    if (password.empty()) return make_result(false, "password is required to store for scheduled backups");
    bool ok = BsafeCore::SetRepoEncryptPassword(repo, password);
    return make_result(ok, ok ? "encryption password stored in Credential Manager" : "failed to store");
  }
  if (req.verb == "has_repo_encrypt_password") {
    std::wstring repo = widen_utf8(BsafeIpc::get(req, "repo"));
    if (repo.empty()) return make_result(false, "repo is required");
    bool has = BsafeCore::HasRepoEncryptPassword(repo);
    BsafeIpc::Message resp = make_result(true, "ok");
    resp.fields["has"] = has ? "1" : "0";
    return resp;
  }
  if (req.verb == "delete_repo_encrypt_password") {
    std::wstring repo = widen_utf8(BsafeIpc::get(req, "repo"));
    if (repo.empty()) return make_result(false, "repo is required");
    bool ok = BsafeCore::DeleteRepoEncryptPassword(repo);
    return make_result(ok, ok ? "encryption password removed from Credential Manager" : "failed or not stored");
  }
  if (req.verb == "plan_add") {
    int keepDays = atoi(BsafeIpc::get(req, "keepDays", "90").c_str());
    std::wstring repo = widen_utf8(BsafeIpc::get(req, "repo"));
    if (!repo.empty()) remember_schedule_repo(repo);
    std::string encStr = BsafeIpc::get(req, "encrypt", "0");
    bool encrypt = (encStr == "1" || encStr == "yes" || encStr == "true");
    if (encrypt && !encrypted_plan_password_available(req, repo))
      return encrypted_plan_password_required_result();
    std::string noVssStr = BsafeIpc::get(req, "noVss", "0");
    bool noVss = (noVssStr == "1" || noVssStr == "yes" || noVssStr == "true");
    std::string includeTransientStr = BsafeIpc::get(req, "includeTransient", "0");
    bool includeTransient = (includeTransientStr == "1" || includeTransientStr == "yes" || includeTransientStr == "true");
    auto r = BsafeCore::PlanAdd(repo, widen_utf8(BsafeIpc::get(req, "name")),
                                widen_utf8(BsafeIpc::get(req, "type", "incremental")), keepDays,
                                widen_utf8(BsafeIpc::get(req, "volume")),
                                widen_utf8(BsafeIpc::get(req, "scheduleMode")),
                                widen_utf8(BsafeIpc::get(req, "scheduleTimeUtc")), encrypt, noVss, includeTransient);
    try_remove_repo_locks(repo);
    if (r.exitCode == 0) {
      remember_schedule_repo(repo);
      if (encrypt && !BsafeIpc::get(req, "password").empty()) {
        if (store_repo_encrypt_password_from_ipc(req, repo))
          append_audit_log("plan_add: stored repo encryption password for scheduled/remote runs", BsafeStructuredLog::Level::Info);
        else
          append_audit_log("plan_add: failed to store repo encryption password", BsafeStructuredLog::Level::Warn);
      }
    }
    if (r.exitCode == 0) {
      std::string to;
      Smtp::Config cfg;
      ReportEmailNotifyFlags nf{};
      if (load_report_email_runtime_config(to, cfg, nf) && nf.planAdded) {
        const std::string planName = BsafeIpc::get(req, "name");
        const std::string sm = BsafeIpc::get(req, "scheduleMode");
        const std::string st = BsafeIpc::get(req, "scheduleTimeUtc");
        std::ostringstream body;
        body << "A backup plan was added on this machine.\n\n";
        body << "Plan name: " << planName << "\n";
        body << "Repository: " << narrow_utf8(repo) << "\n";
        body << "Plan type: " << BsafeIpc::get(req, "type", "incremental") << "\n";
        if (!sm.empty() && sm != "none") body << "Schedule mode: " << sm << "\n";
        if (!st.empty()) body << "Schedule: " << st << "\n";
        body << "Machine: " << get_machine_id() << "\n";
        body << "Time (UTC): " << now_iso_utc() << "\n";
        send_report_email_async(to, cfg, "BSAFE Plan Added", body.str());
      }
    }
    const std::string failMsg = r.error.empty() ? "plan add failed" : r.error;
    return make_result(r.exitCode == 0, r.exitCode == 0 ? "plan added" : failMsg,
                       r.output + (r.error.empty() ? "" : ("\n" + r.error)), r.exitCode);
  }
  if (req.verb == "plan_list") {
    const std::wstring repo = widen_utf8(BsafeIpc::get(req, "repo"));
    auto r = BsafeCore::PlanList(repo);
    if (r.exitCode == 0 && !repo.empty()) remember_schedule_repo(repo);
    BsafeIpc::Message resp = make_result(r.exitCode == 0, r.exitCode == 0 ? "ok" : "plan list failed",
                                         r.output + (r.error.empty() ? "" : ("\n" + r.error)), r.exitCode);
    if (r.exitCode == 0)
      resp.fields["data"] = build_plans_json(r.output);
    return resp;
  }
  if (req.verb == "repo_status") {
    const std::wstring repo = widen_utf8(BsafeIpc::get(req, "repo"));
    if (repo.empty()) return make_result(false, "repo is required");
    std::wstring uncU, uncP;
    ipc_resolve_unc_creds(req, repo, uncU, uncP);
    try {
      BsafeCore::RepoStatusResult status = BsafeCore::GetRepoStatus(repo, uncU, uncP);
      if (!status.ok) {
        return make_result(false, status.errorMessage.empty() ? "repo status failed" : status.errorMessage, "", 2);
      }
      BsafeIpc::Message resp = make_result(true, "ok", "", 0);
      resp.fields["data"] = build_status_json_from_result(status);
      return resp;
    } catch (const std::exception& ex) {
      return make_result(false, std::string("repo status failed: ") + ex.what(), "", 2);
    } catch (...) {
      return make_result(false, "repo status failed: unknown error", "", 2);
    }
  }
  if (req.verb == "test_destination") {
    // Service-account (Local System) access test for a backup location. This is
    // the truthful test: it exercises the exact reachability + write + encryption
    // unlock path a scheduled backup uses, instead of testing from the desktop
    // user's session (which can have different network rights).
    const std::wstring repo = widen_utf8(BsafeIpc::get(req, "repo"));
    if (repo.empty()) return make_result(false, "repo is required");
    std::wstring uncU, uncP;
    ipc_resolve_unc_creds(req, repo, uncU, uncP);
    try {
      BsafeCore::DestinationTestResult t = BsafeCore::TestDestinationAccess(repo, uncU, uncP);
      const bool ok = t.reachable && t.writable &&
                      (!t.encrypted || !t.isExistingRepo || t.encryptionUnlockOk);
      BsafeIpc::Message resp = make_result(ok, t.message, "", ok ? 0 : 2);
      auto b = [](bool v) -> std::string { return v ? "1" : "0"; };
      resp.fields["reachable"] = b(t.reachable);
      resp.fields["writable"] = b(t.writable);
      resp.fields["existing"] = b(t.isExistingRepo);
      resp.fields["encrypted"] = b(t.encrypted);
      resp.fields["hasPassword"] = b(t.hasStoredPassword);
      resp.fields["unlockOk"] = b(t.encryptionUnlockOk);
      resp.fields["message"] = t.message;
      return resp;
    } catch (const std::exception& ex) {
      return make_result(false, std::string("destination test failed: ") + ex.what(), "", 2);
    } catch (...) {
      return make_result(false, "destination test failed: unknown error", "", 2);
    }
  }
  if (req.verb == "recover_repo_preview") {
    const std::wstring repo = widen_utf8(BsafeIpc::get(req, "repo"));
    std::wstring uncU, uncP;
    ipc_resolve_unc_creds(req, repo, uncU, uncP);
    BsafeCore::RepoCryptoUnlockParams crypto;
    IpcEscrowTempFile tempEscrow;
    std::string cryptoErr;
    if (!ipc_parse_repo_crypto_unlock(req, crypto, tempEscrow, cryptoErr))
      return make_result(false, cryptoErr, "", 2, "error.recover.escrow");
    const std::string j = BsafeCore::GetRecoverRepoPreviewJson(repo, uncU, uncP, crypto);
    const bool ok = j.find("\"ok\":true") != std::string::npos;
    BsafeIpc::Message resp = make_result(ok, ok ? "ok" : "recover_repo_preview failed", "", ok ? 0 : 2);
    resp.fields["data"] = j;
    return resp;
  }
  if (req.verb == "plan_update") {
    const std::wstring repo = widen_utf8(BsafeIpc::get(req, "repo"));
    const std::wstring name = widen_utf8(BsafeIpc::get(req, "name"));
    if (!repo.empty()) remember_schedule_repo(repo);
    std::vector<std::wstring> args = {L"plan-update", L"--repo", repo, L"--name", name};
    const std::wstring type = widen_utf8(BsafeIpc::get(req, "type"));
    const std::wstring volume = widen_utf8(BsafeIpc::get(req, "volume"));
    const std::wstring keepDays = widen_utf8(BsafeIpc::get(req, "keepDays"));
    const std::wstring scheduleMode = widen_utf8(BsafeIpc::get(req, "scheduleMode"));
    const std::wstring scheduleTimeUtc = widen_utf8(BsafeIpc::get(req, "scheduleTimeUtc"));
    std::string encStr = BsafeIpc::get(req, "encrypt", "");
    if ((encStr == "1" || encStr == "yes" || encStr == "true") && !encrypted_plan_password_available(req, repo))
      return encrypted_plan_password_required_result();
    if (encStr == "1" || encStr == "yes" || encStr == "true") args.push_back(L"--encrypt");
    else if (encStr == "0" || encStr == "no" || encStr == "false") args.push_back(L"--no-encrypt");
    std::string includeTransientStr = BsafeIpc::get(req, "includeTransient", "");
    if (includeTransientStr == "1" || includeTransientStr == "yes" || includeTransientStr == "true") args.push_back(L"--include-transient");
    else if (includeTransientStr == "0" || includeTransientStr == "no" || includeTransientStr == "false") args.push_back(L"--no-transient");
    std::string noVssStr = BsafeIpc::get(req, "noVss", "0");
    if (noVssStr == "1" || noVssStr == "yes" || noVssStr == "true") args.push_back(L"--no-vss");
    if (!type.empty()) { args.push_back(L"--plan-type"); args.push_back(type); }
    if (!volume.empty()) {
      args.push_back(L"--volume");
      args.push_back(volume);
    }
    if (!keepDays.empty()) { args.push_back(L"--keep-days"); args.push_back(keepDays); }
    if (!scheduleMode.empty()) { args.push_back(L"--schedule-mode"); args.push_back(scheduleMode); }
    if (!scheduleTimeUtc.empty()) { args.push_back(L"--schedule-time"); args.push_back(scheduleTimeUtc); }
    auto r = BsafeCore::RunBsafe(args);
    try_remove_repo_locks(repo);
    if (r.exitCode == 0) {
      remember_schedule_repo(repo);
      if ((encStr == "1" || encStr == "yes" || encStr == "true") && !BsafeIpc::get(req, "password").empty()) {
        if (store_repo_encrypt_password_from_ipc(req, repo))
          append_audit_log("plan_update: stored repo encryption password for scheduled/remote runs", BsafeStructuredLog::Level::Info);
        else
          append_audit_log("plan_update: failed to store repo encryption password", BsafeStructuredLog::Level::Warn);
      }
    }
    if (r.exitCode == 0) {
      std::string to;
      Smtp::Config cfg;
      ReportEmailNotifyFlags nf{};
      if (load_report_email_runtime_config(to, cfg, nf) && nf.scheduleChange) {
        const std::string sm = BsafeIpc::get(req, "scheduleMode");
        const std::string st = BsafeIpc::get(req, "scheduleTimeUtc");
        std::ostringstream body;
        body << "A backup plan was updated on this machine (including schedule or other plan settings).\n\n";
        body << "Plan name: " << narrow_utf8(name) << "\n";
        body << "Repository: " << narrow_utf8(repo) << "\n";
        if (!sm.empty()) body << "Schedule mode: " << sm << "\n";
        if (!st.empty()) body << "Schedule: " << st << "\n";
        body << "Machine: " << get_machine_id() << "\n";
        body << "Time (UTC): " << now_iso_utc() << "\n";
        send_report_email_async(to, cfg, "BSAFE Plan Updated", body.str());
      }
    }
    return make_result(r.exitCode == 0, r.exitCode == 0 ? "plan updated" : "plan update failed",
                       r.output + (r.error.empty() ? "" : ("\n" + r.error)), r.exitCode);
  }
  if (req.verb == "plan_delete") {
    const std::wstring repo = widen_utf8(BsafeIpc::get(req, "repo"));
    const std::string planName = BsafeIpc::get(req, "name");
    if (repo.empty()) return make_result(false, "repo is required", "", 2, "error.repo.required");
    const std::string backupOwner = current_backup_slot_owner();
    if (!backupOwner.empty()) {
      return make_result(false, "backup already running",
                         "Wait for the current backup to finish before deleting a plan (" + backupOwner + ").",
                         1, "error.backup.concurrent");
    }
    try_remove_repo_locks(repo);
    auto r = BsafeCore::PlanDelete(repo, widen_utf8(planName));
    try_remove_repo_locks(repo);
    if (r.exitCode == 0 && !repo.empty()) {
      {
        std::lock_guard<std::mutex> lock(g_schedulerMtx);
        const std::string planKey = schedule_plan_key(repo, planName);
        g_lastScheduleRun.erase(planKey);
        g_lastScheduleFireMinute.erase(planKey);
      }
      auto pl = BsafeCore::PlanList(repo);
      if (pl.exitCode == 0 && trim_copy(pl.output).empty()) {
        forget_schedule_repo(repo);
      }
    }
    if (r.exitCode == 0) {
      std::string to;
      Smtp::Config cfg;
      ReportEmailNotifyFlags nf{};
      if (load_report_email_runtime_config(to, cfg, nf) && nf.planDeleted) {
        std::ostringstream body;
        body << "A backup plan was deleted on this machine.\n\n";
        body << "Plan name: " << planName << "\n";
        body << "Repository: " << narrow_utf8(repo) << "\n";
        body << "Machine: " << get_machine_id() << "\n";
        body << "Time (UTC): " << now_iso_utc() << "\n";
        send_report_email_async(to, cfg, "BSAFE Plan Deleted", body.str());
      }
    }
    std::string failMsg = trim_copy(r.error);
    if (failMsg.empty()) failMsg = trim_copy(r.output);
    if (failMsg.empty()) failMsg = "plan delete failed";
    return make_result(r.exitCode == 0, r.exitCode == 0 ? "plan deleted" : failMsg,
                       r.output + (r.error.empty() ? "" : ("\n" + r.error)), r.exitCode);
  }
  if (req.verb == "plan_run") {
    std::wstring repo = widen_utf8(BsafeIpc::get(req, "repo"));
    std::string name = BsafeIpc::get(req, "name");
    if (name.empty()) name = "default";
    std::string password = BsafeIpc::get(req, "password", "");
    if (repo.empty()) return make_result(false, "repo is required", "", 2, "error.repo.required");
    {
      std::string licErr;
      if (!check_license_active(repo, licErr)) {
        append_audit_log("plan_run denied: " + licErr, BsafeStructuredLog::Level::Warn);
        return make_result(false, licErr, "", 1, "error.license.required");
      }
    }
    {
      std::string preErr;
      if (!BsafeCore::ValidatePlanRunPrerequisites(repo, name, preErr)) {
        append_audit_log("plan_run denied: " + preErr, BsafeStructuredLog::Level::Warn);
        return make_result(false, preErr, "", 2, "error.plan.run");
      }
    }
    if (!password.empty()) {
      if (!BsafeCore::SetRepoEncryptPassword(repo, widen_utf8(password))) {
        SecureZeroMemory(password.data(), password.size());
        password.clear();
        return make_result(false, "failed to store encryption password for this repo", "", 2,
                           "error.backup.encryption_password_store_failed");
      }
      SecureZeroMemory(password.data(), password.size());
      password.clear();
    }
    // ATOMIC: reserve the backup slot before spawning the worker so two
    // back-to-back plan_run RPCs (or plan_run + scheduled backup) cannot both
    // pass the gate. The worker owns the slot and releases it on completion.
    if (!try_reserve_backup_slot("plan_run:" + name)) {
      return make_result(false, "backup already running",
                         "Another backup is already in progress (" + current_backup_slot_owner() +
                             "). Cancel it first or wait for it to finish.",
                         1, "error.backup.concurrent");
    }
    (void)BsafeCore::SetBackupPath(repo);
    {
      std::lock_guard<std::mutex> lock(g_activityMtx);
      g_activity = {};
      g_activity.operation = "backup";
      g_activity.status = "running";
      g_activity.phase = "starting";
      g_activity.planName = name;
      g_activity.source = "manual";
    }
    try {
      std::thread t(run_plan_run_worker, repo, name);
      t.detach();
    } catch (...) {
      // std::thread construction can throw on resource exhaustion. Release
      // the slot synchronously so future requests are not permanently blocked.
      release_backup_slot();
      return make_result(false, "failed to spawn backup worker", "", 1, "error.backup.spawn_failed");
    }
    return make_result(true, "backup started", "Backup is running. Poll activity_status for progress.", 0);
  }
  if (req.verb == "backup_cancel") {
    g_backupCancelRequested.store(true);
    return make_result(true, "cancel requested", "Backup will stop soon. Poll activity_status for status.", 0);
  }
  if (req.verb == "cli_cancel") {
    g_cliCancelRequested.store(true);
    return make_result(true, "cancel requested", "Operation will stop soon. Poll activity_status for status.", 0);
  }
  if (req.verb == "backup_pause") {
    std::lock_guard<std::mutex> lock(g_pauseMtx);
    if (g_pausePauseRequested) {
      SetEvent(g_pausePauseRequested);
      return make_result(true, "pause requested", "Backup will pause. Poll activity_status for status.", 0);
    }
    return make_result(false, "no backup running", "No backup is running with pause support.", 1);
  }
  if (req.verb == "backup_resume") {
    std::lock_guard<std::mutex> lock(g_pauseMtx);
    if (g_pauseResumeRequested) {
      SetEvent(g_pauseResumeRequested);
      return make_result(true, "resume requested", "Backup will resume. Poll activity_status for status.", 0);
    }
    return make_result(false, "no backup running", "No backup is running with pause support.", 1);
  }
  if (req.verb == "scheduler_status") {
    SYSTEMTIME nowLocal{};
    GetLocalTime(&nowLocal);
    std::set<std::wstring> repos;
    {
      std::lock_guard<std::mutex> lock(g_schedulerMtx);
      repos.insert(g_knownScheduleRepos.begin(), g_knownScheduleRepos.end());
    }
    for (const auto& r : collect_destination_repos()) repos.insert(r);

    std::vector<ScheduledPlan> plans;
    for (const auto& repo : repos) {
      if (repo.empty()) continue;
      auto one = list_scheduled_plans_for_repo(repo);
      plans.insert(plans.end(), one.begin(), one.end());
    }
    std::sort(plans.begin(), plans.end(), [](const ScheduledPlan& a, const ScheduledPlan& b) {
      const std::wstring ar = a.repo;
      const std::wstring br = b.repo;
      if (ar != br) return ar < br;
      return a.name < b.name;
    });

    std::ostringstream out;
    for (const auto& p : plans) {
      const std::string key = schedule_plan_key(p);
      ScheduleRunState rs{};
      {
        std::lock_guard<std::mutex> lock(g_schedulerMtx);
        auto it = g_lastScheduleRun.find(key);
        if (it != g_lastScheduleRun.end()) rs = it->second;
      }
      std::string nextRun;
      const bool hasNext = compute_next_run_utc(p.mode, p.timeSpec, nowLocal, nextRun);
      out << "plan\t"
          << "repo=" << narrow_utf8(p.repo)
          << "\tname=" << p.name
          << "\tmode=" << p.mode
          << "\ttime=" << p.timeSpec
          << "\tnext_run_local=" << (hasNext ? nextRun : "-")
          << "\tlast_run_utc=" << (rs.lastRunUtc.empty() ? "-" : rs.lastRunUtc)
          << "\tlast_result=" << (rs.lastResult.empty() ? "never" : rs.lastResult)
          << "\tlast_exit_code=" << (rs.lastResult.empty() ? "-" : std::to_string(rs.lastExitCode))
          << "\tlast_error=" << (rs.lastError.empty() ? "-" : rs.lastError)
          << "\n";
    }
    return make_result(true, "ok", out.str(), 0);
  }
  if (req.verb == "browse_repo") {
    const std::wstring repoRootW = widen_utf8(BsafeIpc::get(req, "repo"));
    if (repoRootW.empty()) return make_result(false, "repo is required", "", 2, "error.repo.required");
    std::wstring uncU, uncP;
    ipc_resolve_unc_creds(req, repoRootW, uncU, uncP);
    if (!BsafeCore::EnsureRepoConnected(repoRootW, uncU, uncP))
      return make_result(false, "cannot connect to repo (UNC credentials required)", "", 2, "error.repo.unreachable");
    fs::path repoRoot = fs::path(repoRootW);
    fs::path p = repoRoot;
    std::string subpath = BsafeIpc::get(req, "path");
    if (!subpath.empty()) p = p / widen_utf8(subpath);
    std::error_code ec;
    if (!fs::exists(p, ec) || ec) return make_result(false, "repo path not found", "", 2, "error.repo.not_found");
    // Canonicalize and verify path stays within repo root to prevent traversal
    fs::path canonRoot = fs::canonical(repoRoot, ec);
    if (ec) return make_result(false, "cannot resolve repo root", "", 2, "error.repo.resolve_failed");
    fs::path canonTarget = fs::canonical(p, ec);
    if (ec) return make_result(false, "cannot resolve target path", "", 2, "error.path.resolve_failed");
    std::wstring rootStr = canonRoot.wstring();
    std::wstring targetStr = canonTarget.wstring();
    // Ensure trailing separator on root so D:\Repo doesn't match D:\Repo-Secret
    if (!rootStr.empty() && rootStr.back() != L'\\') rootStr += L'\\';
    bool isExact = (targetStr.size() + 1 == rootStr.size() && _wcsnicmp(targetStr.c_str(), rootStr.c_str(), targetStr.size()) == 0);
    bool isUnder = (targetStr.size() >= rootStr.size() && _wcsnicmp(targetStr.c_str(), rootStr.c_str(), rootStr.size()) == 0);
    if (!isExact && !isUnder)
      return make_result(false, "path outside repository", "", 2, "error.path.traversal");
    std::ostringstream out;
    out << "[";
    int count = 0;
    for (auto it = fs::directory_iterator(p, ec); !ec && it != fs::directory_iterator() && count < 1000; ++it, ++count) {
      if (count > 0) out << ",";
      bool isDir = it->is_directory(ec); ec.clear();
      uint64_t sz = 0;
      std::string mtime;
      if (!isDir) { sz = (uint64_t)it->file_size(ec); ec.clear(); }
      {
        auto ftime = it->last_write_time(ec); ec.clear();
        auto dur = ftime.time_since_epoch();
        auto secs = std::chrono::duration_cast<std::chrono::seconds>(dur).count();
        time_t tt = (time_t)(secs - 11644473600LL);
        if (tt > 0) {
          struct tm tm_utc; gmtime_s(&tm_utc, &tt);
          char buf[32]; strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm_utc);
          mtime = buf;
        }
      }
      out << "{\"name\":\"" << json_escape(narrow_utf8(it->path().filename().wstring()))
          << "\",\"type\":\"" << (isDir ? "dir" : "file")
          << "\",\"size\":" << sz
          << ",\"lastModified\":\"" << json_escape(mtime) << "\"}";
    }
    out << "]";
    auto resp = make_result(true, "ok");
    resp.fields["data"] = out.str();
    return resp;
  }
  if (req.verb == "browse_manifest") {
    const std::wstring repo = widen_utf8(BsafeIpc::get(req, "repo"));
    std::string manifest = BsafeIpc::get(req, "manifest");
    std::string pathUtf8 = BsafeIpc::get(req, "path");
    const std::string destination = BsafeIpc::get(req, "destination");
    std::wstring uncU, uncP;
    ipc_resolve_unc_creds(req, repo, uncU, uncP);
    if (repo.empty() || manifest.empty())
      return make_result(false, "repo and manifest are required", "", 2, "error.browse_manifest.args");
    BsafeCore::RepoCryptoUnlockParams crypto;
    IpcEscrowTempFile tempEscrow;
    std::string cryptoErr;
    if (!ipc_parse_repo_crypto_unlock(req, crypto, tempEscrow, cryptoErr))
      return make_result(false, cryptoErr, "", 2, "error.recover.escrow");
    if (pathUtf8.empty()) pathUtf8 = "\\";
    std::vector<std::wstring> args = {L"browse", L"--repo", repo, L"--manifest", widen_utf8(manifest), L"--path",
                                        widen_utf8(pathUtf8), L"--list-dir"};
    append_unc_cli_args(args, repo, uncU, uncP);
    if (!destination.empty()) {
      args.push_back(L"--destination");
      args.push_back(widen_utf8(destination));
    }
    append_repo_crypto_cli_args(args, repo, crypto);
    auto br = BsafeCore::RunBsafe(args, 180000);
    if (br.timedOut)
      return make_result(false, "browse timed out", br.output + br.error, 124, "error.browse_manifest.timeout");
    if (br.exitCode != 0) {
      const std::string detail = br.output + (br.error.empty() ? "" : ("\n" + br.error));
      return make_result(false, "browse failed", detail, br.exitCode, "error.browse_manifest.failed");
    }
    std::ostringstream jout;
    jout << "[";
    int n = 0;
    std::istringstream ls(br.output);
    std::string line;
    while (std::getline(ls, line)) {
      while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
      if (line.size() < 5 || line.compare(0, 4, "DIR\t") != 0) continue;
      std::vector<std::string> cols = split_tab_fields(line);
      if (cols.size() < 6) continue;
      uint64_t sz = 0;
      try {
        sz = std::stoull(cols[4]);
      } catch (...) {}
      if (n > 0) jout << ",";
      jout << "{\"name\":\"" << json_escape(cols[1]) << "\",\"path\":\"" << json_escape(cols[2]) << "\",\"type\":\""
           << (cols[3] == "1" ? "dir" : "file") << "\",\"size\":" << sz << ",\"lastModified\":\"" << json_escape(cols[5])
           << "\"}";
      ++n;
    }
    jout << "]";
    auto resp = make_result(true, "ok");
    resp.fields["data"] = jout.str();
    return resp;
  }
  if (req.verb == "browse_filesystem") {
    std::string pathStr = BsafeIpc::get(req, "path");
    while (!pathStr.empty() && std::isspace(static_cast<unsigned char>(pathStr.back()))) pathStr.pop_back();
    size_t psStart = 0;
    while (psStart < pathStr.size() && std::isspace(static_cast<unsigned char>(pathStr[psStart]))) ++psStart;
    pathStr.erase(0, psStart);
    BrowsePolicy browsePol = load_browse_policy();
    if (browsePol == BrowsePolicy::Disabled) {
      browse_audit_deny("browse_filesystem", pathStr, "policy_disabled");
      return make_result(false, "filesystem browse is disabled by policy", "", 2,
                         "error.browse.disabled");
    }
    // Empty path = "This PC": in restricted mode return only safe roots
    // (fixed local drives + operator-configured extras). Permissive mode keeps
    // the legacy "list every logical drive" behaviour.
    if (pathStr.empty()) {
      std::ostringstream out;
      out << "[";
      int count = 0;
      auto emit = [&](const std::wstring& drive) {
        if (count > 0) out << ",";
        out << "{\"name\":\"" << json_escape(narrow_utf8(drive))
            << "\",\"type\":\"dir\",\"size\":0,\"lastModified\":\"\"}";
        ++count;
      };
      if (browsePol == BrowsePolicy::Permissive) {
        DWORD need = GetLogicalDriveStringsW(0, nullptr);
        if (need > 0 && need < 65536) {
          std::vector<wchar_t> dbuf(need + 1);
          if (GetLogicalDriveStringsW((DWORD)dbuf.size(), dbuf.data()) != 0) {
            for (const wchar_t* p = dbuf.data(); *p && count < 1000;) {
              std::wstring drive(p);
              emit(drive);
              p += drive.size() + 1;
            }
          }
        }
      } else {
        for (const auto& r : enumerate_safe_browse_roots()) {
          if (count >= 1000) break;
          emit(r);
        }
      }
      out << "]";
      auto resp = make_result(true, "ok");
      resp.fields["data"] = out.str();
      resp.fields["resolvedPath"] = "";
      return resp;
    }
    std::wstring pathWide = widen_utf8(pathStr);
    std::wstring uncU, uncP;
    ipc_resolve_unc_creds(req, pathWide, uncU, uncP);
    if (ipc_path_is_unc(pathWide)) {
      if (!BsafeCore::EnsureRepoConnected(pathWide, uncU, uncP))
        return make_result(false, "cannot connect to UNC path (credentials required or unreachable)", "", 2,
                           "error.path.unc_unreachable");
    }
    fs::path p = fs::path(pathWide);
    std::error_code ec;
    if (!fs::exists(p, ec) || ec) return make_result(false, "path not found", "", 2, "error.path.not_found");
    if (!fs::is_directory(p, ec)) return make_result(false, "not a directory", "", 2, "error.path.not_directory");
    // Resolve to canonical path before allowlist check so symlink/junction
    // tricks (e.g. C:\Allowed -> C:\Windows) cannot bypass the policy.
    p = fs::canonical(p, ec);
    if (ec) return make_result(false, "cannot resolve path", "", 2, "error.path.resolve_failed");
    {
      std::string reason;
      if (!browse_path_is_allowed(p.wstring(), browsePol, &reason)) {
        browse_audit_deny("browse_filesystem", narrow_utf8(p.wstring()), reason);
        return make_result(false,
                           "path is not within an allowed browse root (see BrowseFilesystemPolicy)",
                           "", 2, reason);
      }
    }
    const std::string resolvedPathUtf8 = narrow_utf8(p.wstring());
    std::ostringstream out;
    out << "[";
    int count = 0;
    for (auto it = fs::directory_iterator(p, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::directory_iterator() && count < 1000; ++it, ++count) {
      if (count > 0) out << ",";
      bool isDir = it->is_directory(ec); ec.clear();
      uint64_t sz = 0;
      std::string mtime;
      if (!isDir) { sz = (uint64_t)it->file_size(ec); ec.clear(); }
      {
        auto ftime = it->last_write_time(ec); ec.clear();
        auto dur = ftime.time_since_epoch();
        auto secs = std::chrono::duration_cast<std::chrono::seconds>(dur).count();
        time_t tt = (time_t)(secs - 11644473600LL);
        if (tt > 0) {
          struct tm tm_utc; gmtime_s(&tm_utc, &tt);
          char buf[32]; strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm_utc);
          mtime = buf;
        }
      }
      out << "{\"name\":\"" << json_escape(narrow_utf8(it->path().filename().wstring()))
          << "\",\"type\":\"" << (isDir ? "dir" : "file")
          << "\",\"size\":" << sz
          << ",\"lastModified\":\"" << json_escape(mtime) << "\"}";
    }
    out << "]";
    auto resp = make_result(true, "ok");
    resp.fields["data"] = out.str();
    resp.fields["resolvedPath"] = resolvedPathUtf8;
    return resp;
  }
  if (req.verb == "find_bsafe_bst") {
    std::string pathStr = BsafeIpc::get(req, "path");
    while (!pathStr.empty() && std::isspace(static_cast<unsigned char>(pathStr.back()))) pathStr.pop_back();
    size_t fbStart = 0;
    while (fbStart < pathStr.size() && std::isspace(static_cast<unsigned char>(pathStr[fbStart]))) ++fbStart;
    pathStr.erase(0, fbStart);
    if (pathStr.empty())
      return make_result(false, "path is required (choose a drive or folder, not This PC)", "", 2, "error.path.required");
    int maxDepth = 8;
    int maxResults = 200;
    try {
      std::string d = BsafeIpc::get(req, "maxDepth");
      if (!d.empty()) maxDepth = std::stoi(d);
    } catch (...) {}
    try {
      std::string r = BsafeIpc::get(req, "maxResults");
      if (!r.empty()) maxResults = std::stoi(r);
    } catch (...) {}
    if (maxDepth < 1) maxDepth = 1;
    if (maxDepth > 32) maxDepth = 32;
    if (maxResults < 1) maxResults = 1;
    if (maxResults > 2000) maxResults = 2000;

    std::wstring pathWide = widen_utf8(pathStr);
    std::wstring uncU, uncP;
    ipc_resolve_unc_creds(req, pathWide, uncU, uncP);
    if (ipc_path_is_unc(pathWide)) {
      if (!BsafeCore::EnsureRepoConnected(pathWide, uncU, uncP))
        return make_result(false, "cannot connect to UNC path (credentials required or unreachable)", "", 2,
                           "error.path.unc_unreachable");
    }
    fs::path p = fs::path(pathWide);
    std::error_code ec;
    if (!fs::exists(p, ec) || ec) return make_result(false, "path not found", "", 2, "error.path.not_found");
    if (!fs::is_directory(p, ec)) return make_result(false, "not a directory", "", 2, "error.path.not_directory");
    p = fs::canonical(p, ec);
    if (ec) return make_result(false, "cannot resolve path", "", 2, "error.path.resolve_failed");
    {
      BrowsePolicy fbPol = load_browse_policy();
      if (fbPol == BrowsePolicy::Disabled) {
        browse_audit_deny("find_bsafe_bst", narrow_utf8(p.wstring()), "policy_disabled");
        return make_result(false, "filesystem browse is disabled by policy", "", 2,
                           "error.browse.disabled");
      }
      std::string reason;
      if (!browse_path_is_allowed(p.wstring(), fbPol, &reason)) {
        browse_audit_deny("find_bsafe_bst", narrow_utf8(p.wstring()), reason);
        return make_result(false,
                           "search root is not within an allowed browse root (see BrowseFilesystemPolicy)",
                           "", 2, reason);
      }
    }
    const std::string resolvedPathUtf8 = narrow_utf8(p.wstring());

    std::ostringstream out;
    out << "[";
    int count = 0;
    int iterations = 0;
    for (auto it = fs::recursive_directory_iterator(p, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator() && count < maxResults; ++it) {
      if (++iterations > 500000) break;
      if (it.depth() > maxDepth) {
        it.disable_recursion_pending();
        continue;
      }
      bool isDir = it->is_directory(ec); ec.clear();
      if (isDir) continue;
      std::string baseName = narrow_utf8(it->path().filename().wstring());
      {
        // Recognize both plain (bsafe.bst) and encrypted (bsafe.bse) repo
        // databases. An encrypted repo only has bsafe.bse, so matching just
        // bsafe.bst made "Find bsafe.bst" silently skip encrypted repos.
        const std::string lower = lower_ascii_copy(baseName);
        if (lower != "bsafe.bst" && lower != "bsafe.bse") continue;
      }

      uint64_t sz = (uint64_t)it->file_size(ec); ec.clear();
      std::string mtime;
      {
        auto ftime = it->last_write_time(ec); ec.clear();
        auto dur = ftime.time_since_epoch();
        auto secs = std::chrono::duration_cast<std::chrono::seconds>(dur).count();
        time_t tt = (time_t)(secs - 11644473600LL);
        if (tt > 0) {
          struct tm tm_utc; gmtime_s(&tm_utc, &tt);
          char buf[32]; strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm_utc);
          mtime = buf;
        }
      }

      if (count > 0) out << ",";
      out << "{\"name\":\"" << json_escape(baseName)
          << "\",\"path\":\"" << json_escape(narrow_utf8(it->path().wstring()))
          << "\",\"type\":\"file\""
          << ",\"size\":" << sz
          << ",\"lastModified\":\"" << json_escape(mtime) << "\"}";
      ++count;
    }
    out << "]";
    auto resp = make_result(true, "ok");
    resp.fields["data"] = out.str();
    resp.fields["resolvedPath"] = resolvedPathUtf8;
    resp.fields["count"] = std::to_string(count);
    return resp;
  }
  if (req.verb == "create_directory") {
    std::string pathStr = BsafeIpc::get(req, "path");
    std::string nameStr = BsafeIpc::get(req, "name");
    while (!pathStr.empty() && std::isspace(static_cast<unsigned char>(pathStr.back()))) pathStr.pop_back();
    size_t cdPStart = 0;
    while (cdPStart < pathStr.size() && std::isspace(static_cast<unsigned char>(pathStr[cdPStart]))) ++cdPStart;
    pathStr.erase(0, cdPStart);
    while (!nameStr.empty() && std::isspace(static_cast<unsigned char>(nameStr.back()))) nameStr.pop_back();
    size_t cdNStart = 0;
    while (cdNStart < nameStr.size() && std::isspace(static_cast<unsigned char>(nameStr[cdNStart]))) ++cdNStart;
    nameStr.erase(0, cdNStart);
    if (pathStr.empty())
      return make_result(false, "parent path is required (open a folder, not This PC)", "", 2, "error.path.required");
    if (nameStr.empty()) return make_result(false, "folder name is required", "", 2, "error.name.required");
    if (nameStr.size() > 200)
      return make_result(false, "folder name is too long (max 200 characters)", "", 2, "error.name.too_long");
    for (unsigned char c : nameStr) {
      if (c < 32 || c == 127)
        return make_result(false, "folder name contains invalid characters", "", 2, "error.name.invalid");
    }
    static const char* kBadNameChars = "\\/:*?\"<>|";
    if (nameStr.find_first_of(kBadNameChars) != std::string::npos)
      return make_result(false, "folder name cannot contain \\ / : * ? \" < > |", "", 2, "error.name.invalid");
    if (nameStr == "." || nameStr == "..")
      return make_result(false, "invalid folder name", "", 2, "error.name.invalid");

    std::wstring pathWide = widen_utf8(pathStr);
    std::wstring uncU, uncP;
    ipc_resolve_unc_creds(req, pathWide, uncU, uncP);
    if (ipc_path_is_unc(pathWide)) {
      if (!BsafeCore::EnsureRepoConnected(pathWide, uncU, uncP))
        return make_result(false, "cannot connect to UNC path (credentials required or unreachable)", "", 2,
                           "error.path.unc_unreachable");
    }
    fs::path parent = fs::path(pathWide);
    std::error_code ec;
    if (!fs::exists(parent, ec) || ec) return make_result(false, "path not found", "", 2, "error.path.not_found");
    if (!fs::is_directory(parent, ec)) return make_result(false, "not a directory", "", 2, "error.path.not_directory");
    parent = fs::canonical(parent, ec);
    if (ec) return make_result(false, "cannot resolve path", "", 2, "error.path.resolve_failed");
    {
      // Same BrowseFilesystemPolicy as browse_filesystem / find_bsafe_bst so a
      // manager operator cannot mkdir under sensitive trees they cannot list.
      BrowsePolicy mkdirPol = load_browse_policy();
      if (mkdirPol == BrowsePolicy::Disabled) {
        browse_audit_deny("create_directory", narrow_utf8(parent.wstring()), "policy_disabled");
        return make_result(false, "filesystem browse is disabled by policy", "", 2,
                           "error.browse.disabled");
      }
      std::string reason;
      if (!browse_path_is_allowed(parent.wstring(), mkdirPol, &reason)) {
        browse_audit_deny("create_directory", narrow_utf8(parent.wstring()), reason);
        return make_result(false,
                           "parent path is not within an allowed browse root (see BrowseFilesystemPolicy)",
                           "", 2, reason);
      }
    }

    const fs::path child = parent / fs::path(widen_utf8(nameStr));
    if (fs::exists(child, ec)) {
      ec.clear();
      return make_result(false, "a file or folder with that name already exists", "", 2, "error.path.exists");
    }
    ec.clear();
    if (!fs::create_directory(child, ec) || ec)
      return make_result(false, "could not create folder (permissions or path)", "", 2, "error.fs.mkdir_failed");

    fs::path resolved = child;
    {
      std::error_code ec2;
      resolved = fs::canonical(child, ec2);
      if (ec2) resolved = child;
    }
    const std::string resolvedUtf8 = narrow_utf8(resolved.wstring());
    auto resp = make_result(true, "ok");
    resp.fields["resolvedPath"] = resolvedUtf8;
    return resp;
  }
  if (req.verb == "shutdown_service") {
    g_stopping.store(true);
    return make_result(true, "service stopping");
  }
  // Phase 1–2 self-service recover (Flashback). Exact-verb trust skip; AccessCheck authZ.
  if (req.verb == "recover_self_probe") {
    return handle_recover_self_probe(req, pipe);
  }
  if (req.verb == "recover_self_list") {
    return handle_recover_self_list(req, pipe);
  }
  if (req.verb == "recover_self_get") {
    return handle_recover_self_get(req, pipe);
  }
  if (req.verb == "recover_self_job_status") {
    return handle_recover_self_job_status(req, pipe);
  }
  if (req.verb == "recover_self_job_cancel") {
    return handle_recover_self_job_cancel(req, pipe);
  }
  if (req.verb == "liveguard_status") {
    return handle_liveguard_status(req);
  }
  if (req.verb == "liveguard_list") {
    return handle_liveguard_list(req, pipe);
  }
  if (req.verb == "liveguard_get_config") {
    return handle_liveguard_get_config(req, pipe);
  }
  if (req.verb == "liveguard_configure") {
    return handle_liveguard_configure(req, pipe);
  }
  if (req.verb == "liveguard_capture") {
    return handle_liveguard_capture(req, pipe);
  }
  if (req.verb == "liveguard_purge") {
    return handle_liveguard_purge(req, pipe);
  }
  if (req.verb == "liveguard_track") {
    return handle_liveguard_track(req, pipe);
  }
  if (req.verb == "liveguard_untrack") {
    return handle_liveguard_untrack(req, pipe);
  }
  if (req.verb == "liveguard_list_versions") {
    return handle_liveguard_list_versions(req, pipe);
  }
  if (req.verb == "liveguard_restore") {
    return handle_liveguard_restore(req, pipe);
  }
  return make_result(false, "unknown verb: " + req.verb, "", 404, "error.request.unknown_verb");
  } catch (const std::exception& ex) {
    return make_result(false, std::string("request exception: ") + ex.what(), "", 2, "error.request.exception");
  } catch (...) {
    return make_result(false, "request exception: unknown", "", 2, "error.request.exception_unknown");
  }
}

// Per-client IPC handler. Reads one request, optionally trust-checks the
// verb, dispatches via handle_request(), writes the response, flushes.
// Framing + timeout / size-limit live in ipc_request_reader.h; SEH wrapping
// + worker pool live in ipc_server.h.
static void handle_client(HANDLE pipe) {
  // Request envelope limits.
  //   kMaxIpcRequestBytes: largest single request we will buffer. Larger
  //     requests get a structured "too_large" rejection so the client knows
  //     the server is alive but the payload is over budget.
  //   kIpcReadTimeoutMs: wall-clock budget to receive the terminating "\n\n".
  //     Local IPC requests are tiny key=value envelopes; 5s is generous.
  static constexpr size_t kMaxIpcRequestBytes = 1024 * 1024;
  static constexpr ULONGLONG kIpcReadTimeoutMs = 5000;

  bsafe::service::IpcReadResult r =
      bsafe::service::ReadIpcRequest(pipe, kMaxIpcRequestBytes, kIpcReadTimeoutMs);

  BsafeIpc::Message req;
  BsafeIpc::Message resp;
  switch (r.status) {
    case bsafe::service::IpcReadStatus::kTooLarge:
      resp = make_result(false, "request too large", "", 413, "error.request.too_large");
      break;
    case bsafe::service::IpcReadStatus::kTimedOut:
      append_audit_log(
          std::string("ipc: client sent ") + std::to_string(r.buffer.size()) +
              " byte(s) but no \\n\\n terminator within " +
              std::to_string(kIpcReadTimeoutMs) + "ms; dropping",
          BsafeStructuredLog::Level::Warn);
      resp = make_result(false, "request timed out (no terminator received)", "",
                         408, "error.request.timeout");
      break;
    case bsafe::service::IpcReadStatus::kPeekFailed:
    case bsafe::service::IpcReadStatus::kReadFailed:
      // Pipe broke mid-request (e.g. client disconnected). Best-effort response;
      // client may not be listening anymore, which is fine.
      resp = make_result(false, "pipe read failed mid-request", "", 499, "error.request.transport");
      break;
    case bsafe::service::IpcReadStatus::kOk: {
      if (!BsafeIpc::parse(r.buffer, req)) {
        resp = make_result(false, "invalid request", "", 400, "error.request.invalid_payload");
      } else if (requires_trusted_local_client(req.verb)) {
        std::string trustReason;
        if (!is_trusted_pipe_client(pipe, req.verb, trustReason)) {
          append_audit_log("ipc denied verb=" + req.verb + " reason=" + trustReason,
                           BsafeStructuredLog::Level::Warn);
          resp = make_result(false,
                             "untrusted local client for verb: " + req.verb,
                             trustReason.empty() ? "" : ("reason=" + trustReason),
                             403, "error.auth.untrusted_client");
        } else {
          resp = handle_request(req, pipe);
        }
      } else {
        resp = handle_request(req, pipe);
      }
      break;
    }
  }

  std::string out = BsafeIpc::serialize(resp);
  DWORD written = 0;
  if (!WriteFile(pipe, out.data(), (DWORD)out.size(), &written, nullptr) || written != out.size()) {
    append_audit_log("pipe response write failed", BsafeStructuredLog::Level::Error);
    return;
  }
  if (!FlushFileBuffers(pipe)) append_audit_log("pipe flush failed", BsafeStructuredLog::Level::Warn);
}

static void notify_pipe_accept_loop() {
  while (!g_stopping.load()) {
    PSECURITY_DESCRIPTOR pipeSd = nullptr;
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = FALSE;
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;GR;;;AU)", SDDL_REVISION_1, &pipeSd, nullptr)) {
      sa.lpSecurityDescriptor = pipeSd;
    }
    HANDLE pipe = CreateNamedPipeW(
        BsafeLocalGuiNotify::kPipePathW,
        PIPE_ACCESS_OUTBOUND,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
        PIPE_UNLIMITED_INSTANCES,
        4096, 4096, 0, sa.lpSecurityDescriptor ? &sa : nullptr);
    if (pipeSd) LocalFree(pipeSd);
    if (pipe == INVALID_HANDLE_VALUE) {
      Sleep(250);
      continue;
    }

    BOOL connected = ConnectNamedPipe(pipe, nullptr) ? TRUE : (GetLastError() == ERROR_PIPE_CONNECTED);
    if (g_stopping.load()) {
      CloseHandle(pipe);
      break;
    }
    if (connected) {
      std::lock_guard<std::mutex> lock(g_notifyClientsMtx);
      g_notifyPipeClients.push_back(pipe);
    } else {
      CloseHandle(pipe);
    }
  }
  std::lock_guard<std::mutex> lock(g_notifyClientsMtx);
  for (HANDLE h : g_notifyPipeClients) CloseHandle(h);
  g_notifyPipeClients.clear();
}

// SDDL for the main IPC pipe.
//   SY = System, BA = Administrators, AU = Authenticated Users.
// AU is granted Generic Read + Generic Write because the BSAFE GUI
// (bsafe_ui.exe) normally runs as the logged-in interactive user, which may
// not be an admin. Privilege separation for mutating verbs is enforced
// inside is_trusted_pipe_client via ImpersonateNamedPipeClient +
// CheckTokenMembership(Administrators). Read-only verbs (status, etc.)
// bypass the trust check by design so unprivileged users can monitor
// service health.
static const wchar_t* kIpcPipeSddl =
    L"D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGW;;;AU)";

static void pipe_server_loop() {
  bsafe::service::IpcServer server(
      kPipeName,
      kIpcPipeSddl,
      /*in_buf_size=*/1 << 16,
      /*out_buf_size=*/1 << 16,
      &handle_client,
      make_service_audit_logger(),
      &g_stopping);
  server.run();
}

// ---------------------------------------------------------------------------
// Agent communication loop - heartbeat + command polling
// ---------------------------------------------------------------------------

static std::atomic<bool> g_license_server_unreachable{false};
static ULONGLONG g_last_license_refresh_ticks = 0;
// How often we read registry nextCheckAt; HTTP refresh only when the licensing site schedule is due.
static const ULONGLONG kLicenseRefreshPollMs = 60 * 1000;  // 1 min

// Parse "  Server: https://..." from license-status output; return empty if not found.
static std::string parse_license_server_from_status_output(const std::string& output) {
  std::istringstream in(output);
  std::string line;
  while (std::getline(in, line)) {
    std::string l = trim_copy(line);
    if (l.size() < 8) continue;
    if (l.compare(0, 7, "Server:") != 0) continue;
    return trim_copy(l.substr(7));
  }
  return "";
}

// When connected to a Manager, periodically try to refresh license. On definitive server
// rejection (revoked/expired) clear cache so heartbeat shows unlicensed; on transient network
// failure set license_server_unreachable for the dashboard but keep the cached entitlement.
static void try_license_refresh_if_due() {
  ULONGLONG now = GetTickCount64();
  if (now - g_last_license_refresh_ticks < kLicenseRefreshPollMs)
    return;
  g_last_license_refresh_ticks = now;

  if (!BsafeCore::IsLicenseRefreshDue(L""))
    return;

  maybe_send_license_expiry_warning_email();

  auto r = BsafeCore::LicenseStatus(L"");
  const std::string blob = lower_ascii_copy(r.output + "\n" + r.error);
  if (blob.find("activated: yes") == std::string::npos) {
    g_license_server_unreachable.store(false);
    return;  // No cached license, nothing to refresh
  }
  std::string serverUrl = parse_license_server_from_status_output(r.output);
  if (serverUrl.empty())
    return;

  bool serverRejected = false;
  auto ref = BsafeCore::LicenseRefresh(L"", widen_utf8(serverUrl), false, &serverRejected);
  if (ref.exitCode == 0) {
    g_license_server_unreachable.store(false);
    return;
  }
  if (serverRejected) {
    (void)BsafeCore::LicenseClearCache();
    g_license_server_unreachable.store(false);
    append_audit_log("license: refresh rejected by server; cache cleared", BsafeStructuredLog::Level::Info);
    return;
  }
  g_license_server_unreachable.store(true);
  append_audit_log("license: server unreachable on refresh; keeping cached license", BsafeStructuredLog::Level::Warn);
}

static void license_maintenance_loop() {
  while (!g_stopping.load()) {
    for (int i = 0; i < 60 && !g_stopping.load(); ++i)
      Sleep(1000);
    if (g_stopping.load()) break;
    try {
      try_license_refresh_if_due();
    } catch (const std::exception& ex) {
      append_audit_log(std::string("license maintenance: ") + ex.what(), BsafeStructuredLog::Level::Warn);
    } catch (...) {
      append_audit_log("license maintenance: unknown error", BsafeStructuredLog::Level::Warn);
    }
  }
}

struct LicenseHeartbeatSnapshot {
  bool active = false;
  std::string state = "unknown";
  std::string planName;
  std::string planId;
};

static LicenseHeartbeatSnapshot read_license_heartbeat_snapshot() {
  LicenseHeartbeatSnapshot s;
  // Prefer structured policy (registry cache) so heartbeat matches GUI / license-status.
  // String parsing of LicenseStatus output was fragile (ordering, extra stderr lines).
  const BsafeCore::LicensePolicySnapshot pol = BsafeCore::GetLicensePolicy(L"");
  s.planName = pol.planName;
  s.planId = pol.planId;

  std::string enforceErr;
  if (BsafeCore::IsLicenseEnforcementPassing(L"", &enforceErr)) {
    s.active = pol.activated;
    s.state = pol.activated ? "active" : "inactive";
  } else {
    s.active = false;
    const std::string el = lower_ascii_copy(enforceErr);
    if (el.find("revoked") != std::string::npos)
      s.state = "revoked";
    else if (el.find("grace period") != std::string::npos ||
             el.find("cannot reach server") != std::string::npos ||
             el.find("expired") != std::string::npos)
      s.state = "expired";
    else
      s.state = "inactive";
  }

  auto r = BsafeCore::LicenseStatus(L"");
  const std::string blob = lower_ascii_copy(r.output + "\n" + r.error);
  if (blob.find("expired") != std::string::npos) {
    s.active = false;
    s.state = "expired";
  } else if (blob.find("revoked") != std::string::npos) {
    s.active = false;
    s.state = "revoked";
  }

  if (s.planName.empty() || s.planId.empty()) {
    std::istringstream in(r.output);
    std::string line;
    while (std::getline(in, line)) {
      const std::string l = trim_copy(line);
      if (l.rfind("Plan:", 0) != 0) continue;
      const std::string value = trim_copy(l.substr(5));
      size_t open = value.rfind('(');
      size_t close = value.rfind(')');
      if (open != std::string::npos && close != std::string::npos && close > open) {
        if (s.planName.empty()) s.planName = trim_copy(value.substr(0, open));
        if (s.planId.empty()) s.planId = trim_copy(value.substr(open + 1, close - open - 1));
      } else {
        if (s.planName.empty()) s.planName = value;
      }
      break;
    }
  }
  return s;
}

static std::string build_heartbeat_json() {
  std::ostringstream o;
  ULONGLONG upMs = GetTickCount64() - g_serviceStartTick;
  std::string ver = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"InstalledVersion", BSAFE_VERSION_DEFAULT);

  OSVERSIONINFOEXW ovi{};
  ovi.dwOSVersionInfoSize = sizeof(ovi);
  std::string osInfo = "Windows";
  #pragma warning(suppress:4996)
  if (GetVersionExW(reinterpret_cast<OSVERSIONINFOW*>(&ovi))) {
    char buf[128];
    snprintf(buf, sizeof(buf), "Windows %u.%u.%u",
             (unsigned)ovi.dwMajorVersion, (unsigned)ovi.dwMinorVersion, (unsigned)ovi.dwBuildNumber);
    osInfo = buf;
  }
  const LicenseHeartbeatSnapshot lic = read_license_heartbeat_snapshot();

  o << "{"
    << "\"machine\":\"" << json_escape(get_machine_id()) << "\","
    << "\"label\":\"" << json_escape(get_machine_label()) << "\","
    << "\"version\":\"" << json_escape(ver) << "\","
    << "\"os\":\"" << json_escape(osInfo) << "\","
    << "\"uptime_sec\":" << (upMs / 1000) << ","
    << "\"licensed\":" << (lic.active ? "true" : "false") << ","
    << "\"license_state\":\"" << json_escape(lic.state) << "\","
    << "\"license_plan\":\"" << json_escape(lic.planName) << "\","
    << "\"license_plan_id\":\"" << json_escape(lic.planId) << "\","
    << "\"timestamp\":\"" << json_escape(now_iso_utc()) << "\","
    << "\"protocol_version\":" << kAgentProtocolVersion;
  if (g_license_server_unreachable.load())
    o << ",\"license_server_unreachable\":true";

  {
    std::lock_guard<std::mutex> alock(g_activityMtx);
    bool running = (!g_activity.operation.empty() && g_activity.status == "running");
    o << ",\"activity_status\":\"" << (running ? "running" : "idle") << "\"";
    if (running) {
      o << ",\"activity_operation\":\"" << json_escape(g_activity.operation) << "\""
        << ",\"activity_plan_name\":\"" << json_escape(g_activity.planName.empty() ? "default" : g_activity.planName) << "\""
        << ",\"activity_phase\":\"" << json_escape(g_activity.phase) << "\""
        << ",\"activity_progress_pct\":" << g_activity.progressPct
        << ",\"activity_bytes_processed\":" << g_activity.bytesProcessed;
    }
  }

  o << "}";
  return o.str();
}

// One-off heartbeat to the Manager after license cache changes so the dashboard updates without
// waiting for the periodic WS/HTTP heartbeat (often 30s).
static void try_push_manager_heartbeat_async() {
  std::thread([]() {
    if (g_stopping.load(std::memory_order_relaxed)) return;
    std::string server =
        get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ManagerServerUrl", "");
    std::string apiKey = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ManagerApiKey", "");
    if (server.empty() || apiKey.empty()) return;
    if (!server.empty() && server.back() == '/') server.pop_back();
    server = ensure_manager_https(server);
    std::string hdr = build_agent_header_bundle(apiKey);
    std::string body = build_heartbeat_json();
    std::string resp, err;
    if (post_json(server + "/api/heartbeat", body, resp, err, hdr)) {
      touch_manager_heartbeat_ok_tick();
      maybe_run_manager_sync_from_response(server, apiKey, resp);
      std::string tok = json_field(resp, "agent_token");
      if (!tok.empty()) {
        // Audit follow-up: this is the legacy non-FSM write site. It
        // still routes through the new protected-secret wrapper so
        // it does not regress the DPAPI-at-rest invariant the FSM
        // backend now enforces. Migrating the heartbeat path to the
        // FSM is a separate, larger refactor (TASK 5 in BENDOC).
        std::string cur = bsafe::service::secret::ReadProtectedString(
            HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"AgentToken", "");
        if (!ct_str_equal(tok, cur)) {
          bsafe::service::secret::WriteProtectedString(
              HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"AgentToken",
              tok);
        }
      }
    } else {
      append_audit_log("license change: immediate manager heartbeat failed: " + err, BsafeStructuredLog::Level::Warn);
    }
  }).detach();
}

static std::vector<std::wstring> collect_repos_for_manager_sync() {
  std::set<std::wstring> repos;
  for (const auto& r : collect_destination_repos()) repos.insert(r);
  {
    std::lock_guard<std::mutex> lock(g_schedulerMtx);
    repos.insert(g_knownScheduleRepos.begin(), g_knownScheduleRepos.end());
  }
  return std::vector<std::wstring>(repos.begin(), repos.end());
}

// Single-flight + throttle for manager status sync. A probe can arrive over
// two independent channels (a WS {type:"sync_status"} frame and a one-shot
// sync_status flag on an HTTP heartbeat response), and multiple operators /
// browser tabs can each trigger a manager-side probe. Without a guard each
// trigger would spawn a detached thread doing repo I/O (potentially over a
// slow UNC share) and push duplicate reports. We allow at most one sync at a
// time and ignore triggers that land within kMinManagerSyncIntervalMs of the
// last completed sync (the persisted state is already fresh within that
// window, and the manager dedupes reports by finished-time regardless).
static std::atomic<bool> g_managerSyncInProgress{false};
static std::atomic<ULONGLONG> g_lastManagerSyncTick{0};
static constexpr ULONGLONG kMinManagerSyncIntervalMs = 5000;

static void sync_manager_status(const std::string& server, const std::string& apiKey) {
  if (g_stopping.load(std::memory_order_relaxed)) return;
  if (server.empty() || apiKey.empty()) return;

  std::string hdr = build_agent_header_bundle(apiKey);
  std::string resp, err;
  if (post_json(server + "/api/heartbeat", build_heartbeat_json(), resp, err, hdr))
    touch_manager_heartbeat_ok_tick();

  ActivityState snap;
  {
    std::lock_guard<std::mutex> lock(g_activityMtx);
    snap = g_activity;
  }
  if (!snap.operation.empty() && snap.status == "running") {
    post_activity_event(snap.operation, snap.status, snap.phase, snap.planName, "",
                        snap.progressPct, snap.bytesProcessed, snap.lastError,
                        snap.avgBps, snap.winBps, snap.etaSec, snap.elapsedSec);
  }

  const int pushed = BsafeCore::PushLastRunReportsForRepos(collect_repos_for_manager_sync());
  append_audit_log("manager status sync: last_run_reports=" + std::to_string(pushed));
}

static void sync_manager_status_async(std::string server, std::string apiKey) {
  if (g_stopping.load(std::memory_order_relaxed)) return;
  if (server.empty() || apiKey.empty()) return;

  const ULONGLONG now = GetTickCount64();
  const ULONGLONG last = g_lastManagerSyncTick.load(std::memory_order_relaxed);
  if (last != 0 && now - last < kMinManagerSyncIntervalMs) return;

  bool expected = false;
  if (!g_managerSyncInProgress.compare_exchange_strong(expected, true,
                                                       std::memory_order_acq_rel)) {
    return;  // a sync is already running; it captures current state for us
  }

  std::thread([server = std::move(server), apiKey = std::move(apiKey)]() {
    sync_manager_status(server, apiKey);
    g_lastManagerSyncTick.store(GetTickCount64(), std::memory_order_relaxed);
    g_managerSyncInProgress.store(false, std::memory_order_release);
  }).detach();
}

static void maybe_run_manager_sync_from_response(const std::string& server,
                                               const std::string& apiKey,
                                               const std::string& responseBody) {
  std::string flag = trim_copy(json_field(responseBody, "sync_status"));
  if (flag != "true" && flag != "1") return;
  sync_manager_status_async(server, apiKey);
}

static std::vector<std::string> parse_json_array_items(const std::string& json) {
  std::vector<std::string> items;
  int depth = 0;
  size_t start = 0;
  bool inStr = false, esc = false;
  for (size_t i = 0; i < json.size(); ++i) {
    char c = json[i];
    if (esc) { esc = false; continue; }
    if (c == '\\' && inStr) { esc = true; continue; }
    if (c == '"') { inStr = !inStr; continue; }
    if (inStr) continue;
    if (c == '{') { if (depth == 0) start = i; ++depth; }
    else if (c == '}') {
      --depth;
      if (depth == 0) items.push_back(json.substr(start, i - start + 1));
    }
  }
  return items;
}

// Audit W6.4: the allowlist for verbs we accept on the WebSocket query path
// now comes from the shared header `bsafe_service_common/ipc_verbs.h`, the
// same one the manager compiles. This eliminates a real drift bug where
// `create_directory` was allowed by the manager but rejected here.
static bool is_allowed_ipc_query_verb(const std::string& verb) {
  return BsafeIpcVerbs::IsAllowed(std::string_view(verb));
}

static void execute_ipc_query_command(const std::string& cmdId, const std::string& args,
                                      const std::string& server, const std::string& apiKey) {
  std::string hdr = build_agent_header_bundle(apiKey);
  std::string verb = json_field(args, "verb");
  std::string fieldsRaw = json_field_object(args, "fields");
  if (verb.empty() || !is_allowed_ipc_query_verb(verb)) {
    std::string body = "{\"status\":\"completed\",\"message\":\"" +
      json_escape("{\"ok\":false,\"message\":\"verb not allowed for IPC query\"}") + "\"}";
    std::string resp, err;
    (void)post_json(server + "/api/commands/" + cmdId + "/result", body, resp, err, hdr);
    notify_manager_gui_event(BsafeLocalGuiNotify::kSourceIpcQuery,
                             verb.empty() ? std::string(BsafeLocalGuiNotify::kDetailInvalidVerb) : verb,
                             BsafeLocalGuiNotify::kStatusDenied);
    return;
  }

  BsafeIpc::Message ipcReq;
  ipcReq.verb = verb;
  if (fieldsRaw.size() > 2) {
    size_t pos = 1;
    while (pos < fieldsRaw.size()) {
      size_t kStart = fieldsRaw.find('"', pos);
      if (kStart == std::string::npos) break;
      size_t kEnd = fieldsRaw.find('"', kStart + 1);
      if (kEnd == std::string::npos) break;
      std::string fk = fieldsRaw.substr(kStart + 1, kEnd - kStart - 1);
      size_t colon = fieldsRaw.find(':', kEnd + 1);
      if (colon == std::string::npos) break;
      size_t vIdx = colon + 1;
      while (vIdx < fieldsRaw.size() && (fieldsRaw[vIdx] == ' ' || fieldsRaw[vIdx] == '\t')) ++vIdx;
      if (vIdx >= fieldsRaw.size()) break;
      if (fieldsRaw[vIdx] == '"') {
        size_t vEnd = vIdx + 1;
        while (vEnd < fieldsRaw.size()) {
          if (fieldsRaw[vEnd] == '\\') { vEnd += 2; continue; }
          if (fieldsRaw[vEnd] == '"') break;
          ++vEnd;
        }
        ipcReq.fields[fk] = json_unescape(fieldsRaw.substr(vIdx + 1, vEnd - vIdx - 1));
        pos = vEnd + 1;
      } else {
        size_t vEnd = vIdx;
        while (vEnd < fieldsRaw.size() && fieldsRaw[vEnd] != ',' && fieldsRaw[vEnd] != '}') ++vEnd;
        std::string raw = fieldsRaw.substr(vIdx, vEnd - vIdx);
        while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t' || raw.back() == '\r' || raw.back() == '\n')) raw.pop_back();
        if (raw == "true") raw = "1";
        else if (raw == "false") raw = "0";
        else if (raw == "null") raw = "";
        ipcReq.fields[fk] = raw;
        pos = vEnd;
      }
    }
  }

  auto ipcResp = handle_request(ipcReq, nullptr);
  std::string dataVal = BsafeIpc::get(ipcResp, "data");
  bool dataIsJson = !dataVal.empty() && (dataVal.front() == '[' || dataVal.front() == '{');
  std::ostringstream qr;
  qr << "{\"ok\":" << (BsafeIpc::get(ipcResp, "ok", "0") != "0" ? "true" : "false")
     << ",\"exitCode\":\"" << json_escape(BsafeIpc::get(ipcResp, "exitCode"))
     << "\",\"errorCode\":\"" << json_escape(BsafeIpc::get(ipcResp, "errorCode"))
     << "\",\"message\":\"" << json_escape(BsafeIpc::get(ipcResp, "message"))
     << "\",\"output\":\"" << json_escape(BsafeIpc::get(ipcResp, "output"))
     << "\",\"data\":" << (dataIsJson ? dataVal : ("\"" + json_escape(dataVal) + "\""))
     << ",\"fields\":{";
  bool first = true;
  for (const auto& kv : ipcResp.fields) {
    if (kv.first == "ok" || kv.first == "message" || kv.first == "output" || kv.first == "data" || kv.first == "exitCode" || kv.first == "errorCode") continue;
    if (!first) qr << ",";
    qr << "\"" << json_escape(kv.first) << "\":\"" << json_escape(redact_remote_field_value(kv.first, kv.second)) << "\"";
    first = false;
  }
  qr << "}}";

  std::string resultJson = qr.str();
  std::string body = "{\"status\":\"completed\",\"message\":\"" + json_escape(resultJson) + "\"}";
  std::string resp, err;
  (void)post_json(server + "/api/commands/" + cmdId + "/result", body, resp, err, hdr);
  append_audit_log("ipc_query via command queue: verb=" + verb + " cmdId=" + cmdId + " ok=" + BsafeIpc::get(ipcResp, "ok", "0"));
  const bool ipcOk = BsafeIpc::get(ipcResp, "ok", "0") != "0";
  notify_manager_gui_event(BsafeLocalGuiNotify::kSourceIpcQuery, verb,
                           ipcOk ? BsafeLocalGuiNotify::kStatusCompleted : BsafeLocalGuiNotify::kStatusFailed);
}

// SECURITY (D7): two-phase cmdId dedup so the manager can safely retry after
// a network blip without us (a) executing the same command twice when it
// really is the same delivery and (b) permanently refusing to run a command
// that crashed before it ever produced a result.
//
// See command_dedup.h for the full design notes. One instance per service
// process, persisted to ProgramData\BSAFE\Updater\cmd_dedup.txt.
//
// The free-function wrappers below preserve the historical call sites while
// the rest of service_main.cpp is being decomposed; once Task 1g is done the
// wrappers go away and call sites refer to g_cmdDedup directly.
static bsafe::service::CommandDedupStore& cmd_dedup_store() {
  static bsafe::service::CommandDedupStore store(updater_dir() / L"cmd_dedup.txt");
  return store;
}

using CmdDedupReserveResult = bsafe::service::DedupReserveResult;

static CmdDedupReserveResult cmd_dedup_reserve_inflight(const std::string& cmdId) {
  return cmd_dedup_store().try_reserve_inflight(cmdId);
}

static void cmd_dedup_promote_completed(const std::string& cmdId) {
  cmd_dedup_store().promote_to_completed(cmdId);
}

static void cmd_dedup_release_inflight(const std::string& cmdId) {
  cmd_dedup_store().release_inflight(cmdId);
}

static void execute_remote_command_worker(std::string cmdId, std::string command,
                                         std::string args, std::string planName,
                                         std::string correlationId,
                                         std::string server, std::string apiKey) {
  std::string hdr = build_agent_header_bundle(apiKey);

  // SECURITY (D7): two-phase dedup. We reserve the cmdId in an in-memory
  // inflight set at the start and only promote to the persistent completed
  // set after /result has been posted. That way:
  //   * an in-process duplicate (same delivery received twice) is rejected
  //     immediately (kRejectedInflight),
  //   * an already-completed cmdId is rejected with a stable "completed"
  //     answer to the manager (kRejectedCompleted),
  //   * a worker that crashed mid-execution does NOT poison future retries
  //     because the inflight set is in-memory only and is cleared on
  //     service restart.
  auto reserveStatus = cmd_dedup_reserve_inflight(cmdId);
  if (reserveStatus == CmdDedupReserveResult::kRejectedInflight ||
      reserveStatus == CmdDedupReserveResult::kRejectedCompleted) {
    const char* reasonLabel =
        (reserveStatus == CmdDedupReserveResult::kRejectedInflight) ? "inflight" : "completed";
    append_audit_log(std::string("ws_agent: refusing duplicate cmd id=") + cmdId +
                         " cmd=" + command + " reason=" + reasonLabel,
                     BsafeStructuredLog::Level::Warn);
    {
      std::string resp, err;
      (void)post_json(server + "/api/commands/" + cmdId + "/ack", "{}", resp, err, hdr);
    }
    std::string body = "{\"status\":\"completed\",\"message\":\"" +
                       json_escape(std::string("duplicate cmdId (") + reasonLabel +
                                   "); previous execution suppressed by agent dedup") +
                       "\",\"correlation_id\":\"" + json_escape(correlationId) + "\"}";
    std::string resp, err;
    (void)post_json(server + "/api/commands/" + cmdId + "/result", body, resp, err, hdr);
    return;
  }

  // RAII: ensure we always promote (success path) or release (early-return
  // failure path) so the inflight set never leaks past worker exit.
  struct DedupOnExit {
    std::string id;
    bool promoted = false;
    ~DedupOnExit() {
      if (id.empty()) return;
      if (promoted) cmd_dedup_promote_completed(id);
      else cmd_dedup_release_inflight(id);
    }
  } dedupGuard{cmdId, false};

  {
    std::string resp, err;
    (void)post_json(server + "/api/commands/" + cmdId + "/ack", "{}", resp, err, hdr);
  }

  if (command == "ipc_query") {
    execute_ipc_query_command(cmdId, args, server, apiKey);
    dedupGuard.promoted = true;
    return;
  }

  std::vector<std::wstring> wargs;
  std::wstring all = widen_utf8(command + " " + args);
  std::wstring token;
  bool inQuote = false;
  for (size_t ci = 0; ci < all.size(); ++ci) {
    wchar_t ch = all[ci];
    if (inQuote && ch == L'\\' && ci + 1 < all.size() && (all[ci + 1] == L'"' || all[ci + 1] == L'\\')) {
      token.push_back(all[++ci]);
    } else if (ch == L'"') { inQuote = !inQuote; }
    else if ((ch == L' ' || ch == L'\t') && !inQuote) {
      if (!token.empty()) { wargs.push_back(token); token.clear(); }
    } else { token.push_back(ch); }
  }
  if (!token.empty()) wargs.push_back(token);

  std::string deny;
  if (!is_cli_allowed(wargs, deny)) {
    std::string body = "{\"status\":\"failed\",\"message\":\"" + json_escape("blocked by policy: " + deny) +
      "\",\"correlation_id\":\"" + json_escape(correlationId) + "\"}";
    std::string resp, err;
    (void)post_json(server + "/api/commands/" + cmdId + "/result", body, resp, err, hdr);
    std::string denyOp = BsafeLocalGuiNotify::kDetailPolicyBlocked;
    if (!wargs.empty()) denyOp = lower_ascii_copy(narrow_utf8(wargs[0]));
    notify_manager_gui_event(BsafeLocalGuiNotify::kSourceRemoteCli, denyOp, BsafeLocalGuiNotify::kStatusDenied);
    dedupGuard.promoted = true;
    return;
  }

  std::string op;
  if (!wargs.empty()) op = lower_ascii_copy(narrow_utf8(wargs[0]));

  // MUTATING ops must hold the exclusive backup slot. Reject duplicates so
  // the Manager learns immediately that the agent is busy and can decide
  // whether to retry later or escalate; do NOT silently queue.
  static const std::set<std::string> kMutatingRemoteOps = {
    "backup", "gc", "repack", "recovery-kit"
  };
  BackupSlotGuard remoteSlotGuard;
  if (kMutatingRemoteOps.count(op)) {
    if (!try_reserve_backup_slot("remote:" + op + ":" + cmdId)) {
      std::string owner = current_backup_slot_owner();
      append_audit_log("remote command denied (busy) cmd=" + command + " id=" + cmdId +
                           " owner=" + owner,
                       BsafeStructuredLog::Level::Warn);
      std::string body = "{\"status\":\"failed\",\"message\":\"" +
                         json_escape("agent busy: another " + owner + " is in progress") +
                         "\",\"correlation_id\":\"" + json_escape(correlationId) + "\"}";
      std::string resp, err;
      (void)post_json(server + "/api/commands/" + cmdId + "/result", body, resp, err, hdr);
      notify_manager_gui_event(BsafeLocalGuiNotify::kSourceRemoteCli, op,
                               BsafeLocalGuiNotify::kStatusDenied);
      // Do NOT promote: agent-busy is a transient failure and the operator
      // (or scheduler) may legitimately retry the same cmdId after the current
      // run finishes. Releasing the inflight reservation here means the next
      // delivery is treated as fresh.
      return;
    }
    remoteSlotGuard = BackupSlotGuard(true);
  }

  {
    std::wstring cliRepo = get_arg_value(wargs, L"--repo");
    if (cliRepo.empty()) cliRepo = widen_utf8(BsafeCore::GetBackupPath());
    std::string licErr;
    // License commands must run remotely even when no license is active yet; otherwise
    // Manager cannot deliver the first activation (check_remote_commands_allowed requires activation).
    const bool licenseRemoteBootstrap =
        (op == "license-activate" || op == "license-refresh" || op == "license-clear-cache" ||
         op == "license-status");
    if (!licenseRemoteBootstrap && !check_remote_commands_allowed(cliRepo, licErr)) {
      append_audit_log("remote command denied license cmd=" + command + " id=" + cmdId +
                       " reason=" + licErr, BsafeStructuredLog::Level::Warn);
      std::string body = "{\"status\":\"failed\",\"message\":\"" + json_escape(licErr) +
        "\",\"correlation_id\":\"" + json_escape(correlationId) + "\"}";
      std::string resp, err;
      (void)post_json(server + "/api/commands/" + cmdId + "/result", body, resp, err, hdr);
      notify_manager_gui_event(BsafeLocalGuiNotify::kSourceRemoteCli,
                               op.empty() ? std::string(BsafeLocalGuiNotify::kDetailUnknown) : op,
                               BsafeLocalGuiNotify::kStatusDenied);
      dedupGuard.promoted = true;
      return;
    }
  }
  std::string volume;
  for (size_t i = 0; i + 1 < wargs.size(); ++i) {
    if (lower_wide_copy(wargs[i]) == L"--volume") { volume = narrow_utf8(wargs[i + 1]); break; }
  }
  const bool trackActivity = (op == "backup" || op == "restore" || op == "verify" || op == "gc" || op == "repack");

  if (trackActivity) {
    bool hasMachine = false;
    for (const auto& a : wargs) {
      if (lower_wide_copy(a) == L"--telemetry" || lower_wide_copy(a) == L"-t") { hasMachine = true; break; }
    }
    if (!hasMachine) wargs.push_back(L"--telemetry");
  }

  MachineTelemetryState mt;
  ULONGLONG lastEmitTick = GetTickCount64();
  std::string usePlan = planName.empty() ? "default" : planName;

  if (trackActivity) {
    {
      std::lock_guard<std::mutex> lock(g_activityMtx);
      g_activity = {};
      g_activity.operation = op;
      g_activity.status = "running";
      g_activity.phase = "starting";
      g_activity.planName = usePlan;
      g_activity.repoPath = narrow_utf8(get_arg_value(wargs, L"--repo"));
      g_activity.source = "remote";
    }
    post_activity_event(op, "running", "starting", usePlan, volume, 0, 0);
  }

  const uint32_t timeoutMs = operation_timeout_ms(op, 20u * 60u * 1000u);
  // Encrypted repos: inject stored repo password when Manager Recover did not pass --password on the CLI line.
  {
    static const std::set<std::string> kRepoPwOps = {"get", "browse", "verify", "restore", "list"};
    if (kRepoPwOps.count(op)) {
      bool hasPwArg = false;
      for (size_t i = 0; i + 1 < wargs.size(); ++i) {
        if (lower_wide_copy(wargs[i]) == L"--password") {
          hasPwArg = true;
          break;
        }
      }
      if (!hasPwArg) {
        const std::wstring cliRepo = get_arg_value(wargs, L"--repo");
        if (!cliRepo.empty() && BsafeCore::RepoHasEncryptionMarker(cliRepo)) {
          std::wstring storedPw;
          if (BsafeCore::GetRepoEncryptPassword(cliRepo, storedPw) && !storedPw.empty()) {
            wargs.push_back(L"--password");
            wargs.push_back(std::move(storedPw));
          }
        }
      }
    }
  }
  // Audit HIGH (deferred -> fixed): mirror of the run_cli watchdog
  // wiring above. The remote-command worker is the third entry point
  // that spawns a backup child (scheduler, run_cli IPC, remote
  // command). Both of the latter two previously relied on the
  // absolute timeout alone; a hung snapshot or wedged SMB read would
  // sit for hours before the 6h ceiling fired. Same watchdog config
  // as the scheduler; same no-VSS-retry policy as run_cli.
  std::unique_ptr<bsafe::service::BackupProgressWatchdog> wd;
  if (op == "backup") {
    wd = std::make_unique<bsafe::service::BackupProgressWatchdog>(
        load_backup_watchdog_config(), /*enable_snapshot_stall=*/true);
  } else if (op == "gc" || op == "repack") {
    // See run_cli: retention/repack gets a no-progress watchdog driven by the
    // gc_*/repack_* telemetry so a wedged remote cleanup is killed instead of
    // hanging until the operation timeout.
    wd = std::make_unique<bsafe::service::BackupProgressWatchdog>(
        load_backup_watchdog_config(), /*enable_snapshot_stall=*/false);
  }
  auto r = BsafeCore::RunBsafeStream(
      wargs,
      [&](const std::string& line) {
        if (line.empty()) return;
        // Parse telemetry unconditionally so the watchdog sees every
        // PROGRESS line; see the matching comment in the run_cli path.
        auto parts = split_tabs(line);
        parse_telemetry_line(mt, parts);
        if (wd) {
          wd->on_progress(mt.currentBytes, is_monitored_work_phase(mt.phase), mt.phase,
                          is_backup_activity_without_bytes(parts, mt.phase));
        }
        if (!trackActivity) return;
        {
          std::lock_guard<std::mutex> lock(g_activityMtx);
          update_activity_from_telemetry(mt);
        }
        ULONGLONG nowTick = GetTickCount64();
        if (nowTick - lastEmitTick < 1500) return;
        lastEmitTick = nowTick;
        int pct = g_activity.progressPct;
        std::string phaseText = mt.phase.empty() ? "running" : mt.phase;
        post_activity_event(op, "running", phaseText, usePlan, volume, pct, mt.currentBytes, "",
                            mt.avgBps, mt.winBps, mt.etaSec, mt.elapsedSec);
      },
      timeoutMs,
      [&]() {
        if (g_stopping.load()) return true;
        if (wd && wd->check().kill) return true;
        return false;
      });
  if (wd && wd->progress_stall_triggered()) {
    r.timedOut = true;
    const auto stallMin = wd->last_stall_was_flush_phase()
                              ? wd->flush_phase_threshold().count() / 60000
                              : wd->no_progress_threshold().count() / 60000;
    append_audit_log(std::string("remote-command backup made no PROGRESS for ") +
                         std::to_string(stallMin) +
                         " min on plan=" + usePlan +
                         "; killed (no-progress watchdog).",
                     BsafeStructuredLog::Level::Warn);
  } else if (wd && wd->snapshot_stall_triggered()) {
    r.timedOut = true;
    append_audit_log(std::string("remote-command backup stalled in snapshot phase >") +
                         std::to_string(load_backup_watchdog_config().snapshot_phase_stall.count() / 60000) +
                         " min on plan=" + usePlan +
                         "; killed (snapshot-stall watchdog).",
                     BsafeStructuredLog::Level::Warn);
  }

  if (op == "backup" || op == "gc" || op == "repack")
    try_remove_repo_locks(get_arg_value(wargs, L"--repo"));

  std::string remoteCombinedOut;
  {
    std::lock_guard<std::mutex> lock(g_stateMtx);
    g_lastOutput = r.output + (r.error.empty() ? "" : ("\n" + r.error));
    remoteCombinedOut = g_lastOutput;
  }
  if (trackActivity) {
    std::lock_guard<std::mutex> lock(g_activityMtx);
    g_activity.status = r.exitCode == 0 ? "success" : "failure";
    g_activity.phase = r.exitCode == 0 ? "completed" : "failed";
    if (r.exitCode == 0) g_activity.progressPct = 100;
  }
  if (trackActivity) {
    std::string st = "failure";
    if (r.exitCode == 0) st = "success";
    else if (r.timedOut || r.exitCode == 124 || r.exitCode == 1223 || r.exitCode == 130) st = "cancelled";
    int pct = (st == "success") ? 100 : (mt.totalBytes > 0 ? (int)((mt.currentBytes * 100ULL) / mt.totalBytes) : -1);
    std::string endPhase = st == "success" ? "completed" : "failed";
    std::string errForLog = mt.lastError.empty() ? r.error : mt.lastError;
    // See note in run_cli path above: r.error is the captured stderr which
    // includes benign Log::Warn lines (USN fallback, etc.). Only push error
    // text for genuine failures so the manager dashboard does not paint a
    // successful run with a red error tail.
    const std::string errForActivity =
        (st == "success" || st == "cancelled") ? std::string() : errForLog;
    post_activity_event(op, st, endPhase, usePlan, volume, pct, mt.currentBytes, errForActivity);
    append_agent_ui_activity_jsonl(op, st, (st == "success" || st == "cancelled") ? std::string() : errForLog,
                                   narrow_utf8(get_arg_value(wargs, L"--repo")), usePlan, remoteCombinedOut,
                                   r.exitCode, r.timedOut, mt.elapsedSec, mt.phase);
    std::string evType = "agent_remote";
    if (op == "backup") evType = "backup_remote";
    else if (op == "gc" || op == "repack" || op == "verify") evType = "retention_remote";
    const std::string level = (st == "success") ? "info" : (st == "cancelled" ? "warning" : "error");
    std::string msg = std::string("Remote ") + op + ((st == "success") ? " completed." : (st == "cancelled") ? " cancelled." : " failed.");
    const std::string errS =
        (st == "success" || st == "cancelled") ? std::string() : first_line_clamp_utf8(errForLog, 900);
    post_manager_agent_log(evType, level, op, usePlan, "remote", msg, narrow_utf8(get_arg_value(wargs, L"--repo")),
                           r.exitCode, "", "", errS);
  }

  if (r.exitCode == 0 && (op == "license-activate" || op == "license-refresh" || op == "license-clear-cache"))
    bump_license_state_epoch();

  std::string status = r.exitCode == 0 ? "completed" : "failed";
  std::string msg = r.exitCode == 0 ? "ok" : ("exit " + std::to_string(r.exitCode));
  if (!r.error.empty()) msg += ": " + r.error;
  std::string body = "{\"status\":\"" + json_escape(status) + "\",\"message\":\"" + json_escape(msg) +
    "\",\"correlation_id\":\"" + json_escape(correlationId) + "\"}";
  {
    std::string resp, err;
    (void)post_json(server + "/api/commands/" + cmdId + "/result", body, resp, err, hdr);
  }
  std::string notifyStatus = status;
  if (r.exitCode != 0 && (r.timedOut || r.exitCode == 124 || r.exitCode == 1223 || r.exitCode == 130))
    notifyStatus = BsafeLocalGuiNotify::kStatusCancelled;
  notify_manager_gui_event(BsafeLocalGuiNotify::kSourceRemoteCli,
                           op.empty() ? std::string(BsafeLocalGuiNotify::kDetailUnknown) : op, notifyStatus);
  // /result was posted (success or failure -- the manager has a definitive
  // answer either way), so promote to the persistent completed set so a
  // genuine duplicate redelivery is suppressed.
  dedupGuard.promoted = true;
}

static void execute_remote_command(const std::string& cmdId, const std::string& command,
                                   const std::string& args, const std::string& planName,
                                   const std::string& correlationId,
                                   const std::string& server, const std::string& apiKey) {
  std::thread t(execute_remote_command_worker, cmdId, command, args, planName, correlationId, server, apiKey);
  t.detach();
}

// ---------------------------------------------------------------------------
// WebSocket agent loop (real-time command delivery)
// ---------------------------------------------------------------------------

// Thin wrapper preserving the original call-site signature inside
// service_main. All new code should call bsafe::service::WsSendText directly.
static bool ws_send_text(HINTERNET hWs, const std::string& msg) {
  return bsafe::service::WsSendText(hWs, msg);
}

static bool ws_agent_loop(const std::string& server, const std::string& apiKey) {
  // SECURITY (W2.2): on first connect for a previously-unknown machine the
  // manager refuses to mint a token unless we present the operator-issued
  // pairing secret. The secret is stored under HKLM\SOFTWARE\bsafe\Config
  // \PairingSecret as a one-shot value populated by the installer or by a
  // manual `bsafe set-server --pairing-secret ...`. Once the manager accepts
  // it (we receive an agent_token in hello) the agent clears the value so
  // it cannot be reused.
  std::string machine = get_machine_id();
  // Audit follow-up: pull the DPAPI-wrapped variant (transparently
  // upgrading any legacy plaintext leftovers) so this WS upgrade
  // handshake never reads plaintext from the registry.
  std::string agentToken = bsafe::service::secret::ReadProtectedString(
      HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"AgentToken", "");
  std::string pairingSecret = bsafe::service::secret::ReadProtectedString(
      HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"PairingSecret", "");

  bsafe::service::WsUpgradeRequest req;
  req.server_url = server;
  req.api_key = apiKey;
  req.machine_id = machine;
  req.agent_token = agentToken;
  req.pairing_secret = pairingSecret;
  req.protocol_version = kAgentProtocolVersion;
  req.skip_cert_verify = bsafe::service::manager::ShouldSkipCertVerify();
  bsafe::service::WsUpgradeResult up = bsafe::service::OpenManagerWebSocket(req);

  if (!up.ws_handle) {
    if (up.status_code == 0) {
      // Pre-HTTP failure (DNS, TLS handshake, connect, etc.). The err
      // string already carries the originating GetLastError() code.
      append_audit_log("ws_agent: " + up.err, BsafeStructuredLog::Level::Warn);
      return false;
    }
    if (up.status_code != 101) {
      append_audit_log("ws_agent: upgrade rejected " + up.err + " (expected 101)",
                       BsafeStructuredLog::Level::Warn);
      set_manager_comm_error("WebSocket upgrade " + up.err);
      // BENDOC Task 5 / 5f: route the upgrade response through the
      // shared auth FSM. The legacy code only recognised "server has
      // no record" here; the FSM now also classifies "Agent token
      // invalid", "Agent token missing", and "has not enrolled" with
      // the same registry-mutation policy as the HTTP heartbeat path
      // (keep the token unless the manager has explicitly forgotten
      // us). body_token is intentionally empty: WS upgrade failures
      // do not carry a new token; even if they did, we have not yet
      // proven the upgrade succeeded.
      const auto authPrev = auth_state().Current();
      auth_state().Apply(static_cast<int>(up.status_code),
                         up.response_body,
                         /*body_token=*/std::string());
      const auto authNext = auth_state().Current();
      if (authPrev != bsafe::service::auth::AuthState::kUnenrolled &&
          authNext == bsafe::service::auth::AuthState::kUnenrolled) {
        notify_manager_gui_event(BsafeLocalGuiNotify::kSourceIpcQuery,
                                 "manager_enrollment_lost",
                                 BsafeLocalGuiNotify::kStatusCompleted);
      }
      return false;
    }
    append_audit_log("ws_agent: " + up.err, BsafeStructuredLog::Level::Warn);
    return false;
  }
  HINTERNET hWs = up.ws_handle;
  HINTERNET hConnect = up.connection;
  HINTERNET hSession = up.session;

  // Publish the live WS handle for the duration of this function so the
  // shutdown path can interrupt WinHttpWebSocketReceive cleanly. Cleared
  // automatically when wsPublication leaves scope below; this guarantees
  // the gate never holds a stale pointer past WinHttpCloseHandle(hWs).
  bsafe::service::WsHandlePublication wsPublication(g_wsHandleGate, hWs);

  append_audit_log("ws_agent: WebSocket connected to " + server);

  // Mutex protecting all ws_send_text calls (WinHTTP allows concurrent
  // send+recv on one handle but NOT concurrent sends).
  std::mutex wsSendMtx;
  std::atomic<bool> wsAlive{true};

  // Send initial heartbeat
  std::string hbJson = "{\"type\":\"heartbeat\"," + build_heartbeat_json().substr(1);
  if (ws_send_text(hWs, hbJson)) touch_manager_heartbeat_ok_tick();

  // Heartbeat thread: sends heartbeats every 30s independent of the receive
  // loop, which can block if WinHttpWebSocketReceive ignores the timeout.
  std::thread heartbeatThread([&]() {
    while (wsAlive.load() && !g_stopping.load()) {
      for (int i = 0; i < 30 && wsAlive.load() && !g_stopping.load(); ++i)
        Sleep(1000);
      if (!wsAlive.load() || g_stopping.load()) break;
      std::string hb = "{\"type\":\"heartbeat\"," + build_heartbeat_json().substr(1);
      std::lock_guard<std::mutex> lock(wsSendMtx);
      if (!ws_send_text(hWs, hb)) {
        wsAlive.store(false);
        break;
      }
      touch_manager_heartbeat_ok_tick();
    }
  });

  std::vector<BYTE> recvBuf(65536);
  static constexpr size_t kMaxWsMessageBytes = 1024 * 1024;
  bool connected = true;

  while (!g_stopping.load() && connected && wsAlive.load()) {
    DWORD bytesRead = 0;
    WINHTTP_WEB_SOCKET_BUFFER_TYPE bufType;
    DWORD err = WinHttpWebSocketReceive(hWs, recvBuf.data(), (DWORD)recvBuf.size(), &bytesRead, &bufType);

    if (err == ERROR_SUCCESS) {
      if (bufType == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) {
        append_audit_log("ws_agent: server sent close frame");
        connected = false;
        break;
      }
      if (bufType == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE ||
          bufType == WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE) {
        std::string msg((char*)recvBuf.data(), bytesRead);
        while (bufType == WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE) {
          if (msg.size() > kMaxWsMessageBytes) {
            append_audit_log("ws_agent: message too large, closing connection", BsafeStructuredLog::Level::Warn);
            connected = false;
            break;
          }
          err = WinHttpWebSocketReceive(hWs, recvBuf.data(), (DWORD)recvBuf.size(), &bytesRead, &bufType);
          if (err != ERROR_SUCCESS) { connected = false; break; }
          msg.append((char*)recvBuf.data(), bytesRead);
        }
        if (!connected) break;
        if (msg.size() > kMaxWsMessageBytes) {
          append_audit_log("ws_agent: message too large, closing connection", BsafeStructuredLog::Level::Warn);
          connected = false;
          break;
        }

        std::string type = json_field(msg, "type");
        if (type == "command") {
          std::string cmdId = json_field(msg, "id");
          std::string command = json_field(msg, "command");
          std::string cmdArgs = json_field(msg, "args");
          std::string plan = json_field(msg, "plan_name");
          std::string correlationId = json_field(msg, "correlation_id");
          if (!cmdId.empty() && !command.empty()) {
            append_audit_log("ws_agent executing cmd=" + command + " id=" + cmdId + " corr=" + correlationId +
                             " args=" + redact_license_key_args(cmdArgs));
            execute_remote_command(cmdId, command, cmdArgs, plan, correlationId, server, apiKey);
            append_audit_log("ws_agent finished cmd=" + command + " id=" + cmdId);
          }
        } else if (type == "query") {
          std::string queryId = json_field(msg, "id");
          std::string verb = json_field(msg, "verb");
          bool verbAllowed = is_allowed_ipc_query_verb(verb);
          if (!queryId.empty() && !verb.empty() && verbAllowed) {
            BsafeIpc::Message ipcReq;
            ipcReq.verb = verb;
            std::string fieldsRaw = json_field_object(msg, "fields");
            if (fieldsRaw.size() > 2) {
              size_t pos = 1;
              while (pos < fieldsRaw.size()) {
                size_t kStart = fieldsRaw.find('"', pos);
                if (kStart == std::string::npos) break;
                size_t kEnd = fieldsRaw.find('"', kStart + 1);
                if (kEnd == std::string::npos) break;
                std::string fk = fieldsRaw.substr(kStart + 1, kEnd - kStart - 1);
                size_t colon = fieldsRaw.find(':', kEnd + 1);
                if (colon == std::string::npos) break;
                size_t vIdx = colon + 1;
                while (vIdx < fieldsRaw.size() && (fieldsRaw[vIdx] == ' ' || fieldsRaw[vIdx] == '\t')) ++vIdx;
                if (vIdx >= fieldsRaw.size()) break;
                if (fieldsRaw[vIdx] == '"') {
                  size_t vEnd = vIdx + 1;
                  while (vEnd < fieldsRaw.size()) {
                    if (fieldsRaw[vEnd] == '\\') { vEnd += 2; continue; }
                    if (fieldsRaw[vEnd] == '"') break;
                    ++vEnd;
                  }
                  ipcReq.fields[fk] = json_unescape(fieldsRaw.substr(vIdx + 1, vEnd - vIdx - 1));
                  pos = vEnd + 1;
                } else {
                  size_t vEnd = vIdx;
                  while (vEnd < fieldsRaw.size() && fieldsRaw[vEnd] != ',' && fieldsRaw[vEnd] != '}') ++vEnd;
                  std::string raw = fieldsRaw.substr(vIdx, vEnd - vIdx);
                  while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t' || raw.back() == '\r' || raw.back() == '\n')) raw.pop_back();
                  if (raw == "true") raw = "1";
                  else if (raw == "false") raw = "0";
                  else if (raw == "null") raw = "";
                  ipcReq.fields[fk] = raw;
                  pos = vEnd;
                }
              }
            }
            auto ipcResp = handle_request(ipcReq, nullptr);
            std::string dataVal = BsafeIpc::get(ipcResp, "data");
            bool dataIsJson = !dataVal.empty() && (dataVal.front() == '[' || dataVal.front() == '{');
            std::ostringstream qr;
            qr << "{\"type\":\"query_result\",\"id\":\"" << json_escape(queryId)
               << "\",\"verb\":\"" << json_escape(verb)
               << "\",\"ok\":" << (BsafeIpc::get(ipcResp, "ok", "0") != "0" ? "true" : "false")
               << ",\"exitCode\":\"" << json_escape(BsafeIpc::get(ipcResp, "exitCode"))
               << "\",\"errorCode\":\"" << json_escape(BsafeIpc::get(ipcResp, "errorCode"))
               << "\",\"message\":\"" << json_escape(BsafeIpc::get(ipcResp, "message"))
               << "\",\"output\":\"" << json_escape(BsafeIpc::get(ipcResp, "output"))
               << "\",\"data\":" << (dataIsJson ? dataVal : ("\"" + json_escape(dataVal) + "\""))
               << ",\"fields\":{";
            bool first = true;
            for (const auto& kv : ipcResp.fields) {
              if (kv.first == "ok" || kv.first == "message" || kv.first == "output" || kv.first == "data" || kv.first == "exitCode" || kv.first == "errorCode") continue;
              if (!first) qr << ",";
              qr << "\"" << json_escape(kv.first) << "\":\"" << json_escape(redact_remote_field_value(kv.first, kv.second)) << "\"";
              first = false;
            }
            qr << "}}";
            { std::lock_guard<std::mutex> lock(wsSendMtx);
              ws_send_text(hWs, qr.str()); }
          } else if (!queryId.empty() && !verb.empty()) {
            std::string errJson = "{\"type\":\"query_result\",\"id\":\"" + json_escape(queryId) +
              "\",\"verb\":\"" + json_escape(verb) +
              "\",\"ok\":false,\"message\":\"verb not allowed for remote query\",\"output\":\"\",\"data\":\"\",\"fields\":{}}";
            { std::lock_guard<std::mutex> lock(wsSendMtx);
              ws_send_text(hWs, errJson); }
          }
        } else if (type == "hello") {
          // BENDOC Task 5 / 5f: route the hello through the shared
          // auth FSM. A WS hello carrying an agent_token is the
          // semantic equivalent of a 2xx HTTP response carrying one
          // (manager has accepted our identity); the FSM stores the
          // token, clears any one-shot PairingSecret, and clears the
          // sticky token-rejected flag if we had been in that state
          // from an earlier failed attempt. We synthesize a 200
          // status because the upgrade itself returned 101 and the
          // hello is downstream of that successful handshake.
          const std::string receivedToken = json_field(msg, "agent_token");
          auth_state().Apply(200, msg, receivedToken);
          // SECURITY (D5): warn if the manager's protocol range no longer covers
          // this agent's version. Surfaces upgrade pressure in the audit log
          // long before the manager starts returning HTTP 426.
          std::string mgrMin = json_field(msg, "protocol_version_min");
          std::string mgrCur = json_field(msg, "protocol_version_current");
          if (!mgrMin.empty() && !mgrCur.empty()) {
            int mn = -1, mx = -1;
            try { mn = std::stoi(mgrMin); mx = std::stoi(mgrCur); } catch (...) {}
            if (mn > 0 && mx > 0 && (kAgentProtocolVersion < mn || kAgentProtocolVersion > mx)) {
              append_audit_log("ws_agent: protocol version mismatch agent=" + std::to_string(kAgentProtocolVersion) +
                               " manager=[" + mgrMin + "," + mgrCur + "] - upgrade required",
                               BsafeStructuredLog::Level::Warn);
            }
          }
        } else if (type == "ping") {
          std::lock_guard<std::mutex> lock(wsSendMtx);
          ws_send_text(hWs, "{\"type\":\"pong\"}");
        } else if (type == "sync_status") {
          sync_manager_status_async(server, apiKey);
        }
      }
    } else if (err == ERROR_WINHTTP_TIMEOUT) {
      // Timeout on receive is normal; loop continues
    } else {
      append_audit_log("ws_agent: recv error " + std::to_string(err), BsafeStructuredLog::Level::Warn);
      connected = false;
      break;
    }
  }

  wsAlive.store(false);
  // wsPublication's destructor will clear the gate when this function
  // returns; no explicit clear needed here.
  if (heartbeatThread.joinable()) heartbeatThread.join();

  bsafe::service::CloseManagerWebSocket(hWs);
  WinHttpCloseHandle(hConnect);
  WinHttpCloseHandle(hSession);
  append_audit_log("ws_agent: WebSocket disconnected");
  return true; // was connected (even if dropped); caller should retry
}

// ---------------------------------------------------------------------------
// Agent communication loop (WebSocket-first, HTTP polling fallback)
// ---------------------------------------------------------------------------

static void agent_comm_loop() {
  int backoffSec = 30;
  const int kNormalInterval = 15;
  const int kMaxBackoff = 60;
  const int kWsRetryMax = 3;

  while (!g_stopping.load()) {
    std::string server = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ManagerServerUrl", "");
    std::string apiKey = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ManagerApiKey", "");

    if (server.empty() || apiKey.empty()) {
      for (int i = 0; i < 60 && !g_stopping.load(); ++i) Sleep(1000);
      continue;
    }
    if (!server.empty() && server.back() == '/') server.pop_back();
    server = ensure_manager_https(server);

    bool skipCert = get_manager_skip_cert_verify();
    append_audit_log("agent_comm connecting to " + server + " skipCert=" + (skipCert ? "1" : "0"));

    // Try WebSocket connection first.  After a drop, do a few fast WS-only
    // retries before falling through to HTTP polling so the agent reconnects
    // promptly when the Manager restarts.
    try {
      if (ws_agent_loop(server, apiKey)) {
        std::string hdr = build_agent_header_bundle(apiKey);
        std::string resp, err;
        if (post_json(server + "/api/heartbeat", build_heartbeat_json(), resp, err, hdr))
          touch_manager_heartbeat_ok_tick();
        else
          set_manager_comm_error(err);
        maybe_run_manager_sync_from_response(server, apiKey, resp);

        int wsRetry = 0;
        for (; wsRetry < kWsRetryMax && !g_stopping.load(); ++wsRetry) {
          for (int i = 0; i < 5 && !g_stopping.load(); ++i) Sleep(1000);
          if (g_stopping.load()) break;
          append_audit_log("agent_comm: fast WS reconnect attempt " + std::to_string(wsRetry + 1));
          if (ws_agent_loop(server, apiKey)) {
            wsRetry = -1;
            break;
          }
        }
        if (wsRetry < 0) {
          continue;
        }
        backoffSec = kNormalInterval;
      } else {
        append_audit_log("ws_agent: WebSocket connection failed, falling back to HTTP polling", BsafeStructuredLog::Level::Warn);
      }
    } catch (const std::exception& ex) {
      append_audit_log(std::string("ws_agent exception: ") + ex.what(), BsafeStructuredLog::Level::Warn);
    } catch (...) {
      append_audit_log("ws_agent exception: unknown", BsafeStructuredLog::Level::Warn);
    }

    // Fallback: HTTP polling via ManagerTransport (encapsulates the
    // header-bundle + HTTP-client boilerplate that used to be open-coded
    // here). The transport snapshots cert policy at construction so
    // calls below share a single skipCertVerify decision per iteration.
    bsafe::service::ManagerTransport transport =
        bsafe::service::ManagerTransport::BuildForCurrentRun(get_machine_id(), kAgentProtocolVersion);
    bool reachable = false;
    try {
      {
        auto hb = transport.Heartbeat(build_heartbeat_json());
        if (hb.ok) {
          reachable = true;
          touch_manager_heartbeat_ok_tick();
          maybe_run_manager_sync_from_response(server, apiKey, hb.response_body);
        } else {
          append_audit_log("agent_comm heartbeat failed: " + hb.err,
                           BsafeStructuredLog::Level::Warn);
          set_manager_comm_error(hb.err);
        }
        // BENDOC Task 5: every manager response is interpreted by a
        // single FSM that owns the token + pairing-secret policy. The
        // FSM persists the new token, clears one-shot pairing secrets
        // on successful enrolment, and either keeps or clears the
        // AgentToken based on the manager's specific 401 reason. The
        // duplicated copy of this logic in the WS hello path remains
        // (for now) but will migrate to the same Apply() call in a
        // follow-up; once both paths share this seam, the audit-log
        // history of "did the agent rotate cleanly?" lives in one
        // place and the manager-side string vocabulary is matched
        // against in one place too.
        const std::string body_token =
            json_field(hb.response_body, "agent_token");
        const auto authPrev = auth_state().Current();
        auth_state().Apply(static_cast<int>(hb.http_status),
                           hb.response_body, body_token);
        const auto authNext = auth_state().Current();
        if (authPrev != bsafe::service::auth::AuthState::kUnenrolled &&
            authNext == bsafe::service::auth::AuthState::kUnenrolled) {
          notify_manager_gui_event(BsafeLocalGuiNotify::kSourceIpcQuery,
                                   "manager_enrollment_lost",
                                   BsafeLocalGuiNotify::kStatusCompleted);
        }
        // RECOVERY: after the FSM has cleared a stale AgentToken in
        // response to "server has no record", we want the very next
        // heartbeat to go out as a fresh bootstrap (rather than wait
        // for the next outer-loop tick). Rebuild the transport so
        // BuildHeaderBundle re-reads the now-cleared registry and
        // retry once. The retry's response is fed back through the
        // FSM so a successful enrollment persists immediately. This
        // chunk is a transport-level retry policy; the FSM only
        // decides whether the registry mutation was warranted.
        // Do not auto-retry when an administrator disconnected this
        // machine; re-enrollment requires a new pairing secret.
        if (!hb.ok && hb.http_status == 401 &&
            hb.response_body.find(
                bsafe::service::auth::kFragServerHasNoRecord) !=
                std::string::npos) {
          transport = bsafe::service::ManagerTransport::BuildForCurrentRun(
              get_machine_id(), kAgentProtocolVersion);
          auto hb2 = transport.Heartbeat(build_heartbeat_json());
          const std::string body_token2 =
              json_field(hb2.response_body, "agent_token");
          auth_state().Apply(static_cast<int>(hb2.http_status),
                             hb2.response_body, body_token2);
          if (hb2.ok) {
            reachable = true;
            touch_manager_heartbeat_ok_tick();
            maybe_run_manager_sync_from_response(server, apiKey, hb2.response_body);
          } else {
            append_audit_log(
                "agent_comm: bootstrap retry after server-no-record clear also failed: " +
                    hb2.err,
                BsafeStructuredLog::Level::Warn);
            set_manager_comm_error(hb2.err);
          }
        }
      }

      if (reachable) {
        auto poll = transport.PollPending();
        if (poll.ok) {
          auto items = parse_json_array_items(poll.response_body);
          for (const auto& item : items) {
            if (g_stopping.load()) break;
            std::string cmdId = json_field(item, "id");
            std::string command = json_field(item, "command");
            std::string args = json_field(item, "args");
            std::string plan = json_field(item, "plan_name");
            std::string correlationId = json_field(item, "correlation_id");
            if (cmdId.empty() || command.empty()) continue;
            append_audit_log("agent_comm executing remote cmd=" + command + " id=" + cmdId + " corr=" + correlationId + " args=" + redact_license_key_args(args));
            execute_remote_command(cmdId, command, args, plan, correlationId, server, apiKey);
            append_audit_log("agent_comm finished remote cmd=" + command + " id=" + cmdId + " corr=" + correlationId);
          }
        }
      }
    } catch (const std::exception& ex) {
      append_audit_log(std::string("agent_comm exception: ") + ex.what(), BsafeStructuredLog::Level::Error);
    } catch (...) {
      append_audit_log("agent_comm exception: unknown", BsafeStructuredLog::Level::Error);
    }

    if (reachable) {
      backoffSec = kNormalInterval;
    } else {
      backoffSec = (std::min)(backoffSec * 2, kMaxBackoff);
    }
    for (int i = 0; i < backoffSec && !g_stopping.load(); ++i) Sleep(1000);
  }
}

static DWORD WINAPI service_ctrl_handler_ex(DWORD control, DWORD, LPVOID, LPVOID) {
  if (control == SERVICE_CONTROL_STOP || control == SERVICE_CONTROL_SHUTDOWN) {
    // E5: setting g_stopping causes the cancel callback passed to
    // RunBsafeStream() to return true. RunBsafeStream then TerminateProcess()
    // the bsafe.exe child, which is safe with respect to the snapshot
    // <latest> pointer because:
    //   * The manifest is written to a .tmp file and only renamed into place
    //     by AtomicManifest::commit() after every chunk has been written and
    //     ensure_manifest_index_consistency() succeeded.
    //   * commit_latest_pointer_or_throw() (cmd_backup.cpp) only runs AFTER
    //     manifest.commit() AND it now (E5) bails with "Cancelled" if
    //     g_cancel was set, so a cooperatively cancelled in-process backup
    //     never publishes a fresh <latest>.
    //   * WriteLatestPointerAtomic() writes to bsafe.bst.tmp.PID and uses
    //     MoveFileExW(MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH) for
    //     the atomic swap, so a kill mid-write either leaves the old <latest>
    //     intact or installs the new one fully (paired with A1's mandatory
    //     retry+throw on failure).
    // Together these guarantee that "service stop while a backup is running"
    // never installs a partial snapshot as the default for restore.
    set_service_state(SERVICE_STOP_PENDING, NO_ERROR, 30000);
    g_stopping.store(true);
    wake_pipe_server_for_shutdown();
    wake_notify_pipe_for_shutdown();
    return NO_ERROR;
  }
  if (control == SERVICE_CONTROL_INTERROGATE) {
    SetServiceStatus(g_statusHandle, &g_serviceStatus);
    return NO_ERROR;
  }
  return ERROR_CALL_NOT_IMPLEMENTED;
}

static void WINAPI service_main(DWORD, LPWSTR*) {
  g_statusHandle = RegisterServiceCtrlHandlerExW(kServiceName, service_ctrl_handler_ex, nullptr);
  if (!g_statusHandle) return;
  set_service_state(SERVICE_START_PENDING, NO_ERROR, 1500);
  apply_service_recovery_policy();
  load_known_schedule_repos();
  // Restore persisted per-plan last-run results so a restart does not reset the
  // GUI/scheduler view to "never" (which would then fall back to a possibly
  // stale repo record). Load once at startup only - never in the dispatch loop,
  // which would clobber an in-flight "running" state.
  load_schedule_run_state();

  g_stopping.store(false);
  g_serviceStartTick = GetTickCount64();
  register_default_observability();
  // Create the wake timer (manual-reset, unnamed). fResume=TRUE in SetWaitableTimer
  // will instruct the power manager to resume the system from sleep/hibernate when it fires.
  g_wakeTimer = CreateWaitableTimerW(nullptr, TRUE, nullptr);
  if (!g_wakeTimer)
    append_audit_log("scheduler: CreateWaitableTimerW failed (err=" + std::to_string(GetLastError()) +
                     "); wake-from-sleep unavailable", BsafeStructuredLog::Level::Warn);
  g_pipeThread = std::thread(pipe_server_loop);
  g_notifyPipeThread = std::thread(notify_pipe_accept_loop);
  g_schedulerThread = std::thread(scheduler_loop);
  // Manager fleet + license portal removed: do not start agent_comm or license maintenance.
  g_updateCheckThread = std::thread(update_check_loop);
  bsafe::service::StartLiveGuardWatcher();
  set_service_state(SERVICE_RUNNING);

  {
    std::string trustMode = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"LocalIpcTrustMode", "");
    if (trustMode.empty()) {
      char buf[64] = {};
      DWORD n = GetEnvironmentVariableA("BSAFE_LOCAL_IPC_TRUST_MODE", buf, (DWORD)sizeof(buf));
      if (n > 0 && n < sizeof(buf)) trustMode.assign(buf, buf + n);
    }
    trustMode = lower_ascii_copy(trim_copy(trustMode));
    if (trustMode == "off") {
      append_audit_log("ipc: LocalIpcTrustMode=off (any local client); use enforced or permissive in production", BsafeStructuredLog::Level::Warn);
    }
  }

  while (!g_stopping.load()) Sleep(250);

  bsafe::service::StopLiveGuardWatcher();

  // Join worker threads. Periodically update SCM checkpoint so the service
  // controller knows we are still shutting down and does not kill the process.
  auto joinThread = [](std::thread& t) {
    if (!t.joinable()) return;
    std::atomic<bool> done{false};
    std::thread waiter([&] { t.join(); done.store(true); });
    while (!done.load()) {
      set_service_state(SERVICE_STOP_PENDING, NO_ERROR, 10000);
      for (int i = 0; i < 6 && !done.load(); ++i) Sleep(500);
    }
    if (waiter.joinable()) waiter.join();
  };
  wake_notify_pipe_for_shutdown();
  // Wake up any agent thread blocked in WinHttpWebSocketReceive by sending a
  // graceful close frame on the live WS handle. Do NOT call WinHttpCloseHandle
  // here: the receive loop's owner (ws_agent_loop) closes the handle itself
  // when its loop unwinds; closing it from two threads is undefined behaviour
  // (silent UB on most builds, but it has bitten us with intermittent
  // ERROR_INVALID_HANDLE during stop). After WinHttpWebSocketClose the recv
  // returns ERROR_SUCCESS with CLOSE_BUFFER_TYPE and the agent thread exits
  // its loop, then we join below.
  g_wsHandleGate.request_close();
  joinThread(g_notifyPipeThread);
  joinThread(g_pipeThread);
  joinThread(g_schedulerThread);
  // Join the agent comm thread before update-check so any in-flight
  // WinHTTP handles owned by ws_agent_loop are released by their owner first.
  joinThread(g_agentCommThread);
  joinThread(g_updateCheckThread);
  joinThread(g_licenseMaintenanceThread);

  if (g_wakeTimer) { CloseHandle(g_wakeTimer); g_wakeTimer = nullptr; }

  set_service_state(SERVICE_STOPPED);
}

static int install_service() {
  wchar_t exePath[MAX_PATH] = {};
  if (!GetModuleFileNameW(nullptr, exePath, MAX_PATH)) return 2;
  SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE);
  if (!scm) return 2;
  SC_HANDLE svc = CreateServiceW(
      scm,
      kServiceName,
      L"BSAFE Service",
      SERVICE_ALL_ACCESS,
      SERVICE_WIN32_OWN_PROCESS,
      SERVICE_AUTO_START,
      SERVICE_ERROR_NORMAL,
      exePath,
      nullptr, nullptr, nullptr, nullptr, nullptr);
  if (!svc) {
    DWORD e = GetLastError();
    CloseServiceHandle(scm);
    return (e == ERROR_SERVICE_EXISTS) ? 0 : 2;
  }
  SERVICE_DESCRIPTIONW desc{};
  desc.lpDescription = const_cast<LPWSTR>(L"Local BSAFE background service for GUI and scheduling operations.");
  ChangeServiceConfig2W(svc, SERVICE_CONFIG_DESCRIPTION, &desc);
  CloseServiceHandle(svc);
  CloseServiceHandle(scm);
  return 0;
}

static int uninstall_service() {
  SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
  if (!scm) return 2;
  SC_HANDLE svc = OpenServiceW(scm, kServiceName, SERVICE_STOP | DELETE | SERVICE_QUERY_STATUS);
  if (!svc) {
    CloseServiceHandle(scm);
    return 0;
  }

  SERVICE_STATUS ss{};
  ControlService(svc, SERVICE_CONTROL_STOP, &ss);
  for (int i = 0; i < 20; ++i) {
    if (!QueryServiceStatus(svc, &ss)) break;
    if (ss.dwCurrentState == SERVICE_STOPPED) break;
    Sleep(250);
  }

  BOOL delOk = DeleteService(svc);
  CloseServiceHandle(svc);
  CloseServiceHandle(scm);
  return delOk ? 0 : 2;
}

// Top-level crash handler. Uses only stack/static buffers and Win32 APIs to avoid
// allocation in a possibly corrupted process. Logs exception code and returns
// EXCEPTION_CONTINUE_SEARCH so the process terminates and service recovery can restart.
static LONG WINAPI unhandled_exception_filter(EXCEPTION_POINTERS* p) {
  wchar_t exePath[MAX_PATH] = {};
  if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) == 0) return EXCEPTION_CONTINUE_SEARCH;
  wchar_t* lastSlash = nullptr;
  for (wchar_t* t = exePath; *t; ++t)
    if (*t == L'\\' || *t == L'/') lastSlash = t;
  wchar_t crashPath[MAX_PATH] = {};
  if (lastSlash) {
    size_t len = (size_t)(lastSlash - exePath) + 1;
    if (len >= MAX_PATH) return EXCEPTION_CONTINUE_SEARCH;
    wcsncpy_s(crashPath, MAX_PATH, exePath, len);
    wcscat_s(crashPath, MAX_PATH, L"service_crash.log");
  } else {
    wcscpy_s(crashPath, L"service_crash.log");
  }
  HANDLE h = CreateFileW(crashPath, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                         OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h != INVALID_HANDLE_VALUE) {
    SetFilePointer(h, 0, nullptr, FILE_END);
    char buf[96];
    DWORD code = (p && p->ExceptionRecord) ? p->ExceptionRecord->ExceptionCode : 0;
    int n = sprintf_s(buf, "%lu %lu\r\n", (unsigned long)GetTickCount64(), (unsigned long)code);
    if (n > 0) {
      DWORD written = 0;
      WriteFile(h, buf, (DWORD)(size_t)n, &written, nullptr);
    }
    CloseHandle(h);
  }
  return EXCEPTION_CONTINUE_SEARCH;
}

int wmain(int argc, wchar_t** argv) {
  SetUnhandledExceptionFilter(unhandled_exception_filter);
  ensure_update_registry_defaults();
  if (argc > 1) {
    std::wstring arg = argv[1];
    if (arg == L"--install") return install_service();
    if (arg == L"--uninstall") return uninstall_service();
    // Audit W10.1: deterministic regression for the schedule arithmetic.
    // Lives in the service binary (rather than a separate test exe) so it
    // runs against the same compiled-in helpers the live scheduler uses;
    // a refactor that breaks the catch-up window in service_main.cpp
    // cannot ship a green CI without also breaking this self-test.
    if (arg == L"--self-test-scheduler") return run_scheduler_self_test();
    if (arg == L"--console") {
      SetConsoleCtrlHandler([](DWORD) -> BOOL { g_stopping.store(true); return TRUE; }, TRUE);
      load_known_schedule_repos();
      load_schedule_run_state();
      g_stopping.store(false);
      g_serviceStartTick = GetTickCount64();
      register_default_observability();
      g_wakeTimer = CreateWaitableTimerW(nullptr, TRUE, nullptr);
      g_pipeThread = std::thread(pipe_server_loop);
      g_notifyPipeThread = std::thread(notify_pipe_accept_loop);
      g_schedulerThread = std::thread(scheduler_loop);
      // Manager fleet + license portal removed: do not start agent_comm or license maintenance.
      g_updateCheckThread = std::thread(update_check_loop);
      while (!g_stopping.load()) Sleep(250);
      wake_pipe_server_for_shutdown();
      wake_notify_pipe_for_shutdown();
      // Soft-close the WS so the agent thread's receive loop exits cleanly.
      // The owner thread closes the handle when it unwinds; calling
      // WinHttpCloseHandle here would double-close (see service_main()).
      g_wsHandleGate.request_close();
      if (g_notifyPipeThread.joinable()) g_notifyPipeThread.join();
      if (g_pipeThread.joinable()) g_pipeThread.join();
      if (g_schedulerThread.joinable()) g_schedulerThread.join();
      if (g_agentCommThread.joinable()) g_agentCommThread.join();
      if (g_updateCheckThread.joinable()) g_updateCheckThread.join();
      if (g_licenseMaintenanceThread.joinable()) g_licenseMaintenanceThread.join();
      if (g_wakeTimer) { CloseHandle(g_wakeTimer); g_wakeTimer = nullptr; }
      return 0;
    }
  }

  SERVICE_TABLE_ENTRYW table[] = {
      {const_cast<LPWSTR>(kServiceName), service_main},
      {nullptr, nullptr}};
  if (!StartServiceCtrlDispatcherW(table)) return 2;
  return 0;
}
