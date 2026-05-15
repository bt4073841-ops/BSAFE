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
#include "../../bsafe_service_common/ipc_verbs.h"
#include "bsafe_smtp.h"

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

static SERVICE_STATUS_HANDLE g_statusHandle = nullptr;
static SERVICE_STATUS g_serviceStatus{};
static std::atomic<bool> g_stopping{false};
static std::atomic<bool> g_backupRunning{false};
static std::atomic<bool> g_backupCancelRequested{false};
static std::atomic<bool> g_cliCancelRequested{false};
static std::mutex g_pauseMtx;
static std::string g_pauseToken;
static HANDLE g_pausePauseRequested = nullptr;
static HANDLE g_pauseResumeRequested = nullptr;
static HANDLE g_pauseWeArePaused = nullptr;
static std::atomic<uint64_t> g_pauseTokenCounter{0};
static std::atomic<uint64_t> g_lastManagerHeartbeatOkTick{0};
static std::mutex g_managerCommErrMtx;
static std::string g_lastManagerCommError;

static void set_manager_comm_error(std::string s) {
  if (s.size() > 480) s.resize(480);
  std::lock_guard<std::mutex> lock(g_managerCommErrMtx);
  g_lastManagerCommError = std::move(s);
}

static std::string get_manager_comm_error() {
  std::lock_guard<std::mutex> lock(g_managerCommErrMtx);
  return g_lastManagerCommError;
}

static void touch_manager_heartbeat_ok_tick() {
  {
    std::lock_guard<std::mutex> lock(g_managerCommErrMtx);
    g_lastManagerCommError.clear();
  }
  g_lastManagerHeartbeatOkTick.store(GetTickCount64(), std::memory_order_relaxed);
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
static std::mutex g_wsHandleMtx;
static HINTERNET g_wsHandle = nullptr;
struct PipeClientWorker {
  std::thread thread;
  std::shared_ptr<std::atomic<bool>> done;
};
static std::mutex g_pipeClientsMtx;
static std::vector<PipeClientWorker> g_pipeClientWorkers;
static thread_local DWORD tls_pipeSehCode = 0;
static ULONGLONG g_serviceStartTick = 0;
static std::mutex g_stateMtx;
static std::string g_lastOutput;
static std::string g_updateStatus = "idle";
static std::string g_updateCorrelationId;
static std::mutex g_updateMtx;

static void set_update_status(const std::string& s) {
  std::lock_guard<std::mutex> lock(g_updateMtx);
  g_updateStatus = s;
}
static std::string get_update_status() {
  std::lock_guard<std::mutex> lock(g_updateMtx);
  return g_updateStatus;
}
static void set_update_correlation(const std::string& s) {
  std::lock_guard<std::mutex> lock(g_updateMtx);
  if (g_updateCorrelationId.empty()) g_updateCorrelationId = s;
}
static std::string get_update_correlation() {
  std::lock_guard<std::mutex> lock(g_updateMtx);
  return g_updateCorrelationId;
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

static void reap_pipe_client_workers(bool joinAll) {
  std::vector<std::thread> toJoin;
  {
    std::lock_guard<std::mutex> lock(g_pipeClientsMtx);
    auto it = g_pipeClientWorkers.begin();
    while (it != g_pipeClientWorkers.end()) {
      const bool finished = it->done && it->done->load();
      if (joinAll || finished) {
        if (it->thread.joinable()) toJoin.push_back(std::move(it->thread));
        it = g_pipeClientWorkers.erase(it);
      } else {
        ++it;
      }
    }
  }
  for (auto& t : toJoin) {
    if (t.joinable()) t.join();
  }
}

struct UpdateState {
  std::string pendingVersion;
  std::string pendingChannel;
  std::string pendingUrl;
  std::string pendingSha256;
  std::string pendingNotes;
  std::string rollbackPackage;
  std::string lastGoodPackage;
  std::string lastFromVersion;
  std::string lastError;
  std::string lastPolicyMode;
  std::string lastScheduleUtc;
};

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
// and (when known) X-Agent-Token headers so the manager can authenticate the
// caller as a previously enrolled agent. Centralised here so we never drift.
// SECURITY (D5): also stamp the protocol version into every outbound request
// so the manager can reject mismatched dialects up-front.
static std::string build_agent_header_bundle(const std::string& apiKey) {
  std::string h = "x-api-key: " + apiKey + "\r\n";
  std::string mach = get_machine_id();
  if (!mach.empty()) h += "x-machine: " + mach + "\r\n";
  std::string tok = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"AgentToken", "");
  if (!tok.empty()) h += "x-agent-token: " + tok + "\r\n";
  else {
    std::string pairingSecret = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"PairingSecret", "");
    if (!pairingSecret.empty()) h += "x-pairing-secret: " + pairingSecret + "\r\n";
  }
  h += "x-protocol-version: " + std::to_string(kAgentProtocolVersion) + "\r\n";
  return h;
}

static bool read_update_state(UpdateState& s) {
  s = UpdateState{};
  std::ifstream f(updater_state_file(), std::ios::binary);
  if (!f.good()) return false;
  std::string line;
  while (std::getline(f, line)) {
    auto eq = line.find('=');
    if (eq == std::string::npos) continue;
    std::string k = trim_copy(line.substr(0, eq));
    std::string v = trim_copy(line.substr(eq + 1));
    if (k == "pendingVersion") s.pendingVersion = v;
    else if (k == "pendingChannel") s.pendingChannel = v;
    else if (k == "pendingUrl") s.pendingUrl = v;
    else if (k == "pendingSha256") s.pendingSha256 = v;
    else if (k == "pendingNotes") s.pendingNotes = v;
    else if (k == "rollbackPackage") s.rollbackPackage = v;
    else if (k == "lastGoodPackage") s.lastGoodPackage = v;
    else if (k == "lastFromVersion") s.lastFromVersion = v;
    else if (k == "lastError") s.lastError = v;
    else if (k == "lastPolicyMode") s.lastPolicyMode = v;
    else if (k == "lastScheduleUtc") s.lastScheduleUtc = v;
  }
  return true;
}

static void write_update_state(const UpdateState& s) {
  std::ofstream f(updater_state_file(), std::ios::binary | std::ios::trunc);
  f << "pendingVersion=" << s.pendingVersion << "\n";
  f << "pendingChannel=" << s.pendingChannel << "\n";
  f << "pendingUrl=" << s.pendingUrl << "\n";
  f << "pendingSha256=" << s.pendingSha256 << "\n";
  f << "pendingNotes=" << s.pendingNotes << "\n";
  f << "rollbackPackage=" << s.rollbackPackage << "\n";
  f << "lastGoodPackage=" << s.lastGoodPackage << "\n";
  f << "lastFromVersion=" << s.lastFromVersion << "\n";
  f << "lastError=" << s.lastError << "\n";
  f << "lastPolicyMode=" << s.lastPolicyMode << "\n";
  f << "lastScheduleUtc=" << s.lastScheduleUtc << "\n";
}

static std::string get_registry_string(HKEY root, const wchar_t* path, const wchar_t* name, const std::string& fallback = "") {
  HKEY h = nullptr;
  if (RegOpenKeyExW(root, path, 0, KEY_READ, &h) != ERROR_SUCCESS) return fallback;
  wchar_t buf[1024] = {};
  DWORD type = 0, cb = sizeof(buf);
  std::string out = fallback;
  if (RegQueryValueExW(h, name, nullptr, &type, (BYTE*)buf, &cb) == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ)) {
    out = narrow_utf8(std::wstring(buf));
  }
  RegCloseKey(h);
  return out;
}

static int get_registry_int(HKEY root, const wchar_t* path, const wchar_t* name, int fallback) {
  std::string s = get_registry_string(root, path, name, "");
  if (s.empty()) return fallback;
  try {
    return std::stoi(s);
  } catch (...) {
    return fallback;
  }
}

static int get_registry_dword(HKEY root, const wchar_t* path, const wchar_t* name, int fallback) {
  HKEY h = nullptr;
  if (RegOpenKeyExW(root, path, 0, KEY_READ, &h) != ERROR_SUCCESS) return fallback;
  DWORD val = 0, type = 0, cb = sizeof(val);
  int out = fallback;
  if (RegQueryValueExW(h, name, nullptr, &type, (BYTE*)&val, &cb) == ERROR_SUCCESS && type == REG_DWORD) {
    out = (int)val;
  }
  RegCloseKey(h);
  return out;
}

static bool set_registry_string(HKEY root, const wchar_t* path, const wchar_t* name, const std::string& value) {
  HKEY h = nullptr;
  if (RegCreateKeyExW(root, path, 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr, &h, nullptr) != ERROR_SUCCESS) return false;
  std::wstring w = widen_utf8(value);
  bool ok = RegSetValueExW(h, name, 0, REG_SZ, (BYTE*)w.c_str(), (DWORD)((w.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
  RegCloseKey(h);
  return ok;
}

static bool delete_registry_value(HKEY root, const wchar_t* path, const wchar_t* name) {
  HKEY h = nullptr;
  if (RegOpenKeyExW(root, path, 0, KEY_SET_VALUE, &h) != ERROR_SUCCESS) return false;
  RegDeleteValueW(h, name);
  RegCloseKey(h);
  return true;
}

static bool parse_registry_bool(const std::string& v, bool fallback) {
  if (v.empty()) return fallback;
  std::string x = v;
  std::transform(x.begin(), x.end(), x.begin(), [](unsigned char c) { return (char)std::tolower(c); });
  return !(x == "0" || x == "false" || x == "no" || x == "off");
}

// -----------------------------------------------------------------------------
// Filesystem browse policy
//
// browse_filesystem and find_bsafe_bst are reachable from the manager (over
// HTTPS) via the IPC relay and therefore from any operator who can authenticate
// to the manager. Without restriction the service (running as LocalSystem)
// will happily list any path it can read, which is an enterprise-grade data
// exposure surface. We default to "fixed local drives only", with explicit
// denylist for system-protected directories. Operators can opt back into the
// previous "anywhere" behaviour with a registry flag.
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
  cfgOut.password = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpPassword", "");
  cfgOut.useTls = parse_registry_bool(get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpUseTls", "1"), true);
  std::string auth = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpAuth", "password");
  if (auth == "oauth2") {
    cfgOut.authMethod        = Smtp::AuthMethod::OAuth2;
    cfgOut.oauthProvider     = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpOAuthProvider", "microsoft");
    cfgOut.oauthClientId     = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpOAuthClientId", "");
    cfgOut.oauthClientSecret = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpOAuthClientSecret", "");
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

static void run_scheduled_plan(const ScheduledPlan& p);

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
            g_lastScheduleFireMinute[planKey] = dueSlotKey;
          }
          append_audit_log("scheduler: start plan=" + p.name + " repo=" + narrow_utf8(p.repo) +
                           (exactMinute ? " on-time" : " catch-up"),
                           BsafeStructuredLog::Level::Info);
          run_scheduled_plan(p);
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

static std::string json_field(const std::string& json, const std::string& key) {
  std::string needle = "\"" + key + "\"";
  int depth = 0;
  size_t i = 0;
  while (i < json.size()) {
    char c = json[i];
    if (c == '{' || c == '[') { ++depth; ++i; continue; }
    if (c == '}' || c == ']') { --depth; ++i; continue; }
    if (c == '"') {
      if (depth == 1 && json.compare(i, needle.size(), needle) == 0) {
        size_t p = i + needle.size();
        while (p < json.size() && (json[p] == ' ' || json[p] == '\t')) ++p;
        if (p < json.size() && json[p] == ':') {
          ++p;
          while (p < json.size() && (json[p] == ' ' || json[p] == '\n' || json[p] == '\r' || json[p] == '\t')) ++p;
          if (p < json.size() && json[p] == '"') {
            ++p;
            std::string out;
            bool esc = false;
            for (; p < json.size(); ++p) {
              if (esc) { out.push_back(json[p]); esc = false; continue; }
              if (json[p] == '\\') { esc = true; continue; }
              if (json[p] == '"') break;
              out.push_back(json[p]);
            }
            return out;
          }
          size_t e = p;
          while (e < json.size() && json[e] != ',' && json[e] != '}' && json[e] != '\n' && json[e] != '\r') ++e;
          return trim_copy(json.substr(p, e - p));
        }
      }
      ++i;
      while (i < json.size()) {
        if (json[i] == '\\') { i += 2; continue; }
        if (json[i] == '"') { ++i; break; }
        ++i;
      }
    } else {
      ++i;
    }
  }
  return {};
}

// Extract a nested JSON object as a raw string, brace-matched.
static std::string json_field_object(const std::string& json, const std::string& key) {
  std::string needle = "\"" + key + "\"";
  size_t pos = json.find(needle);
  while (pos != std::string::npos) {
    size_t p = pos + needle.size();
    while (p < json.size() && (json[p] == ' ' || json[p] == '\t')) ++p;
    if (p < json.size() && json[p] == ':') {
      ++p;
      while (p < json.size() && (json[p] == ' ' || json[p] == '\t' || json[p] == '\n' || json[p] == '\r')) ++p;
      if (p < json.size() && json[p] == '{') {
        int depth = 0;
        bool inStr = false;
        size_t start = p;
        for (size_t i = p; i < json.size(); ++i) {
          if (inStr) {
            if (json[i] == '\\') { ++i; continue; }
            if (json[i] == '"') inStr = false;
          } else {
            if (json[i] == '"') inStr = true;
            else if (json[i] == '{') ++depth;
            else if (json[i] == '}') { --depth; if (depth == 0) return json.substr(start, i - start + 1); }
          }
        }
      }
    }
    pos = json.find(needle, pos + 1);
  }
  return "{}";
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

static std::string json_escape(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 16);
  for (unsigned char c : s) {
    switch (c) {
      case '\"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char b[7];
          snprintf(b, sizeof(b), "\\u%04x", (unsigned)c);
          out += b;
        } else {
          out.push_back((char)c);
        }
        break;
    }
  }
  return out;
}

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

static void append_agent_ui_activity_jsonl(const std::string& op, const std::string& status, const std::string& lastError,
                                           const std::string& repoPathUtf8, const std::string& planNameUtf8,
                                           const std::string& combinedOutput) {
  std::string level = "Info";
  if (status == "success")
    level = "Success";
  else if (status == "cancelled")
    level = "Warning";
  else if (status == "failure" || status == "failed")
    level = "Error";
  const std::string kind = agent_activity_kind_for_op(op);
  const std::string title = agent_activity_title(op, status);
  std::string detail;
  if ((status == "failure" || status == "failed") && !lastError.empty()) {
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

static void winhttp_apply_cert_bypass(HINTERNET hReq) {
  DWORD flags = SECURITY_FLAG_IGNORE_UNKNOWN_CA |
                SECURITY_FLAG_IGNORE_CERT_DATE_INVALID |
                SECURITY_FLAG_IGNORE_CERT_CN_INVALID |
                SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE;
  WinHttpSetOption(hReq, WINHTTP_OPTION_SECURITY_FLAGS, &flags, sizeof(flags));
}

// ManagerSkipCertVerify registry flag: allows agents to connect to managers
// using self-signed or private-CA certificates (common on internal networks).
// The flag is set via the Agent UI "Do not verify TLS" checkbox + Save, which
// writes to HKLM\SOFTWARE\bsafe\Config\ManagerSkipCertVerify. An operator
// must actively enable it per-machine.
static bool get_manager_skip_cert_verify() {
  return get_registry_dword(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ManagerSkipCertVerify", 0) != 0;
}

// Manager communication is HTTPS-only; rewrite http:// to https:// (option to skip cert verification remains).
static std::string ensure_manager_https(std::string url) {
  if (url.size() >= 7 && (url[0] == 'h' || url[0] == 'H') && (url[1] == 't' || url[1] == 'T') &&
      (url[2] == 't' || url[2] == 'T') && (url[3] == 'p' || url[3] == 'P') && url[4] == ':' && url[5] == '/' && url[6] == '/') {
    if (url.size() == 7 || (url[7] != 's' && url[7] != 'S'))
      return "https://" + url.substr(7);
  }
  return url;
}

static bool post_json(const std::string& url, const std::string& body, std::string& response, std::string& err,
                      const std::string& extraHeaders = "") {
  response.clear();
  URL_COMPONENTSW uc{};
  wchar_t host[256] = {};
  wchar_t path[1024] = {};
  uc.dwStructSize = sizeof(uc);
  uc.lpszHostName = host;
  uc.dwHostNameLength = (DWORD)std::size(host);
  uc.lpszUrlPath = path;
  uc.dwUrlPathLength = (DWORD)std::size(path);
  std::wstring wurl = widen_utf8(url);
  if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) {
    err = "WinHttpCrackUrl failed";
    return false;
  }
  bool https = (uc.nScheme == INTERNET_SCHEME_HTTPS);
  HINTERNET ses = WinHttpOpen(L"BSAFEUpdater/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!ses) { err = "WinHttpOpen failed"; return false; }
  if (https) {
    DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
    WinHttpSetOption(ses, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols));
  }
  HINTERNET con = WinHttpConnect(ses, host, uc.nPort, 0);
  if (!con) { WinHttpCloseHandle(ses); err = "WinHttpConnect failed"; return false; }
  HINTERNET req = WinHttpOpenRequest(con, L"POST", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, https ? WINHTTP_FLAG_SECURE : 0);
  if (!req) {
    WinHttpCloseHandle(con); WinHttpCloseHandle(ses); err = "WinHttpOpenRequest failed"; return false;
  }
  if (https && get_manager_skip_cert_verify()) winhttp_apply_cert_bypass(req);
  std::wstring hdr = L"Content-Type: application/json\r\n";
  if (!extraHeaders.empty()) {
    hdr += widen_utf8(extraHeaders);
    if (hdr.size() < 2 || hdr.substr(hdr.size() - 2) != L"\r\n") hdr += L"\r\n";
  }
  BOOL ok = WinHttpSendRequest(req, hdr.c_str(), (DWORD)-1L, (LPVOID)body.data(), (DWORD)body.size(), (DWORD)body.size(), 0);
  ok = ok && WinHttpReceiveResponse(req, nullptr);
  if (!ok) {
    WinHttpCloseHandle(req); WinHttpCloseHandle(con); WinHttpCloseHandle(ses); err = "HTTP request failed"; return false;
  }
  DWORD status = 0, slen = sizeof(status);
  WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &slen, WINHTTP_NO_HEADER_INDEX);
  for (;;) {
    DWORD avail = 0;
    if (!WinHttpQueryDataAvailable(req, &avail) || avail == 0) break;
    std::string chunk(avail, '\0');
    DWORD rd = 0;
    if (!WinHttpReadData(req, &chunk[0], avail, &rd)) break;
    response.append(chunk.data(), chunk.data() + rd);
  }
  WinHttpCloseHandle(req);
  WinHttpCloseHandle(con);
  WinHttpCloseHandle(ses);
  if (status < 200 || status >= 300) {
    err = "HTTP status " + std::to_string(status);
    return false;
  }
  return true;
}

static bool get_json(const std::string& url, std::string& response, std::string& err,
                     const std::string& extraHeaders = "") {
  response.clear();
  URL_COMPONENTSW uc{};
  wchar_t host[256] = {};
  wchar_t path[1024] = {};
  uc.dwStructSize = sizeof(uc);
  uc.lpszHostName = host;  uc.dwHostNameLength = (DWORD)std::size(host);
  uc.lpszUrlPath = path;   uc.dwUrlPathLength = (DWORD)std::size(path);
  std::wstring wurl = widen_utf8(url);
  if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) { err = "WinHttpCrackUrl failed"; return false; }
  bool https = (uc.nScheme == INTERNET_SCHEME_HTTPS);
  HINTERNET ses = WinHttpOpen(L"BSAFEAgent/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!ses) { err = "WinHttpOpen failed"; return false; }
  if (https) {
    DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
    WinHttpSetOption(ses, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols));
  }
  HINTERNET con = WinHttpConnect(ses, host, uc.nPort, 0);
  if (!con) { WinHttpCloseHandle(ses); err = "WinHttpConnect failed"; return false; }
  HINTERNET req = WinHttpOpenRequest(con, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, https ? WINHTTP_FLAG_SECURE : 0);
  if (!req) { WinHttpCloseHandle(con); WinHttpCloseHandle(ses); err = "WinHttpOpenRequest failed"; return false; }
  if (https && get_manager_skip_cert_verify()) winhttp_apply_cert_bypass(req);
  std::wstring hdr;
  if (!extraHeaders.empty()) {
    hdr = widen_utf8(extraHeaders);
    if (hdr.size() < 2 || hdr.substr(hdr.size() - 2) != L"\r\n") hdr += L"\r\n";
  }
  BOOL ok = WinHttpSendRequest(req, hdr.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : hdr.c_str(),
                               hdr.empty() ? 0 : (DWORD)-1L, WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
  ok = ok && WinHttpReceiveResponse(req, nullptr);
  if (!ok) { WinHttpCloseHandle(req); WinHttpCloseHandle(con); WinHttpCloseHandle(ses); err = "HTTP request failed"; return false; }
  DWORD status = 0, slen = sizeof(status);
  WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &slen, WINHTTP_NO_HEADER_INDEX);
  for (;;) {
    DWORD avail = 0;
    if (!WinHttpQueryDataAvailable(req, &avail) || avail == 0) break;
    std::string chunk(avail, '\0');
    DWORD rd = 0;
    if (!WinHttpReadData(req, &chunk[0], avail, &rd)) break;
    response.append(chunk.data(), chunk.data() + rd);
  }
  WinHttpCloseHandle(req); WinHttpCloseHandle(con); WinHttpCloseHandle(ses);
  if (status < 200 || status >= 300) { err = "HTTP status " + std::to_string(status); return false; }
  return true;
}

// Download URL to file using WinHTTP (TLS 1.2, optional cert bypass for self-signed Manager).
static bool download_to_file_winhttp(const std::string& url, const fs::path& outFile, std::string& err,
                                     const std::string& extraHeaders = "", bool skipCertVerify = false) {
  std::error_code ec;
  fs::create_directories(outFile.parent_path(), ec);
  URL_COMPONENTSW uc{};
  wchar_t host[256] = {};
  wchar_t path[1024] = {};
  uc.dwStructSize = sizeof(uc);
  uc.lpszHostName = host;
  uc.dwHostNameLength = (DWORD)std::size(host);
  uc.lpszUrlPath = path;
  uc.dwUrlPathLength = (DWORD)std::size(path);
  std::wstring wurl = widen_utf8(url);
  if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) {
    err = "WinHttpCrackUrl failed";
    return false;
  }
  bool https = (uc.nScheme == INTERNET_SCHEME_HTTPS);
  HINTERNET ses = WinHttpOpen(L"BSAFEAgent/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!ses) { err = "WinHttpOpen failed"; return false; }
  if (https) {
    DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
    WinHttpSetOption(ses, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols));
  }
  HINTERNET con = WinHttpConnect(ses, host, uc.nPort, 0);
  if (!con) { WinHttpCloseHandle(ses); err = "WinHttpConnect failed"; return false; }
  HINTERNET req = WinHttpOpenRequest(con, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, https ? WINHTTP_FLAG_SECURE : 0);
  if (!req) { WinHttpCloseHandle(con); WinHttpCloseHandle(ses); err = "WinHttpOpenRequest failed"; return false; }
  if (https && skipCertVerify) winhttp_apply_cert_bypass(req);
  std::wstring hdr = extraHeaders.empty() ? std::wstring() : widen_utf8(extraHeaders);
  BOOL ok = WinHttpSendRequest(req, hdr.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : hdr.c_str(),
                               hdr.empty() ? 0 : (DWORD)-1L, WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
  ok = ok && WinHttpReceiveResponse(req, nullptr);
  if (!ok) {
    WinHttpCloseHandle(req); WinHttpCloseHandle(con); WinHttpCloseHandle(ses);
    err = "HTTP request failed";
    return false;
  }
  DWORD status = 0, slen = sizeof(status);
  WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &slen, WINHTTP_NO_HEADER_INDEX);
  if (status < 200 || status >= 300) {
    WinHttpCloseHandle(req); WinHttpCloseHandle(con); WinHttpCloseHandle(ses);
    err = "HTTP status " + std::to_string(status);
    return false;
  }
  std::ofstream ofs(outFile, std::ios::binary);
  if (!ofs) {
    WinHttpCloseHandle(req); WinHttpCloseHandle(con); WinHttpCloseHandle(ses);
    err = "Failed to open output file";
    return false;
  }
  for (;;) {
    DWORD avail = 0;
    if (!WinHttpQueryDataAvailable(req, &avail) || avail == 0) break;
    std::vector<char> chunk(avail);
    DWORD rd = 0;
    if (!WinHttpReadData(req, chunk.data(), avail, &rd)) break;
    ofs.write(chunk.data(), rd);
  }
  WinHttpCloseHandle(req);
  WinHttpCloseHandle(con);
  WinHttpCloseHandle(ses);
  ofs.close();
  if (!ofs.good()) {
    err = "Failed to write output file";
    return false;
  }
  return true;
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

static void perform_manager_update_check(const std::string& source) {
  std::string server = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ManagerServerUrl", "");
  std::string apiKey = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ManagerApiKey", "");
  if (trim_copy(server).empty() || trim_copy(apiKey).empty()) return;
  if (!server.empty() && server.back() == '/') server.pop_back();
  server = ensure_manager_https(server);

  const std::string currentVersion =
      get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"InstalledVersion", BSAFE_VERSION_DEFAULT);
  const std::string channel =
      get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"UpdateChannel", "stable");

  std::ostringstream b;
  b << "{\"licenseKey\":\"\",\"machineId\":\"" << json_escape(get_machine_id())
    << "\",\"currentVersion\":\"" << json_escape(currentVersion)
    << "\",\"channel\":\"" << json_escape(channel)
    << "\",\"managed\":true"
    << ",\"apiVersion\":\"" << json_escape(kUpdateApiVersion) << "\"}";

  std::string resp, err;
  if (!post_json(server + "/api/updates/check", b.str(), resp, err, build_agent_header_bundle(apiKey))) {
    append_audit_log("auto update check failed: " + err, BsafeStructuredLog::Level::Warn);
    return;
  }
  if (json_field(resp, "apiVersion") != kUpdateApiVersion || json_field(resp, "contract") != kUpdateCheckContract) {
    append_audit_log("auto update check protocol mismatch", BsafeStructuredLog::Level::Warn);
    return;
  }

  UpdateState st;
  read_update_state(st);
  st.pendingVersion = json_field(resp, "version");
  st.pendingChannel = channel;
  st.pendingUrl = json_field(resp, "downloadUrl");
  st.pendingSha256 = json_field(resp, "sha256");
  st.pendingNotes = json_field(resp, "notes");
  st.lastPolicyMode = json_field(resp, "mode");
  st.lastScheduleUtc = json_field(resp, "scheduleUtc");
  write_update_state(st);

  const bool updateAvailable =
      (json_field(resp, "updateAvailable") == "true" || json_field(resp, "updateAvailable") == "1");
  const std::string previousStatus = get_update_status();
  set_update_status(updateAvailable ? "update_available" : "up_to_date");
  if (updateAvailable && previousStatus != "update_available") {
    notify_update_available(currentVersion, st, channel, source);
  }
}

static int auto_update_interval_hours() {
  int h = get_registry_int(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"AutoUpdateCheckIntervalHours", 24);
  if (h < 1) h = 1;
  if (h > 168) h = 168;
  return h;
}

static void update_check_loop() {
  // Let service startup, Manager enrollment, and first heartbeat settle.
  for (int i = 0; i < 180 && !g_stopping.load(); ++i) Sleep(1000);
  while (!g_stopping.load()) {
    try {
      const bool enabled = parse_registry_bool(
          get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"AutoUpdateChecksEnabled", "1"), true);
      if (enabled) perform_manager_update_check("auto");
    } catch (...) {
      append_audit_log("auto update check threw unexpected exception", BsafeStructuredLog::Level::Warn);
    }
    const int sleepSeconds = auto_update_interval_hours() * 60 * 60;
    for (int i = 0; i < sleepSeconds && !g_stopping.load(); ++i) Sleep(1000);
  }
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
          phase == "seal" || phase == "commit" || phase == "restore");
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
  g_activity.bytesProcessed = mt.currentBytes;
  g_activity.bytesTotal = mt.totalBytes;
  g_activity.avgBps = mt.avgBps;
  g_activity.winBps = mt.winBps;
  g_activity.etaSec = mt.etaSec;
  g_activity.elapsedSec = mt.elapsedSec;
  g_activity.phase = mt.phase.empty() ? "running" : mt.phase;
  g_activity.lastError = mt.lastError;
  g_activity.diskVolCount = mt.diskVolCount;
  g_activity.diskVolIndex = mt.diskVolIndex;
  g_activity.diskVolLabel = mt.diskVolLabel;
  if (mt.phase == "paused") g_activity.status = "paused";
  else if (mt.phase == "resumed") g_activity.status = "running";
  bool isDataPhase = is_backup_data_phase(mt.phase);
  if (isDataPhase && mt.totalBytes > 0) {
    if (mt.diskVolCount > 1) {
      int completedVols = mt.diskVolIndex > 0 ? mt.diskVolIndex - 1 : 0;
      int pctPerVol = 100 / mt.diskVolCount;
      int volPct = (int)((mt.currentBytes * 100ULL) / mt.totalBytes);
      g_activity.progressPct = (completedVols * pctPerVol) + (volPct * pctPerVol / 100);
    } else {
      g_activity.progressPct = (int)((mt.currentBytes * 100ULL) / mt.totalBytes);
    }
  } else {
    g_activity.progressPct = -1;
  }
}

// USN acceleration often logs recoverable fallbacks to stderr (human WARN lines). Those must not
// mask the real failure line when summarizing for the Manager (first line of error_snippet).
static bool stderr_line_is_recoverable_usn_noise(const std::string& lineIn) {
  const std::string line = trim_copy(lineIn);
  if (line.empty()) return true;
  if (line.find("WARN [backup] USN:") == std::string::npos) return false;
  return line.find("Falling back") != std::string::npos;
}

static bool stderr_line_is_nonfatal_backup_noise(const std::string& lineIn) {
  const std::string line = trim_copy(lineIn);
  if (line.empty()) return true;
  if (stderr_line_is_recoverable_usn_noise(line)) return true;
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
  for (int i = (int)lines.size() - 1; i >= 0; --i) {
    const std::string u = ascii_upper(lines[i]);
    if (u.find("ERROR") != std::string::npos) return lines[i];
    if (u.find("BACKUP FAILED") != std::string::npos) return lines[i];
    if (u.find("RUNTIME_ERROR") != std::string::npos || u.find("STD::EXCEPTION") != std::string::npos) return lines[i];
  }
  for (int i = (int)lines.size() - 1; i >= 0; --i) {
    if (!stderr_line_is_nonfatal_backup_noise(lines[i])) return lines[i];
  }
  bool all_nonfatal_noise = true;
  for (const auto& ln : lines) {
    if (!stderr_line_is_nonfatal_backup_noise(ln)) {
      all_nonfatal_noise = false;
      break;
    }
  }
  if (all_nonfatal_noise) return {};
  return lines.back();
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
  bool expected = false;
  if (!g_backupRunning.compare_exchange_strong(expected, true)) {
    append_audit_log("scheduler: skip plan=" + p.name + " (backup already running)", BsafeStructuredLog::Level::Warn);
    return;
  }
  struct BackupGuard { ~BackupGuard() { g_backupRunning.store(false); } } backupGuard;
  SleepGuard sleepGuard; // prevent system sleep/hibernate for the duration of this backup
  static constexpr DWORD kSnapshotPhaseStallMs = 8u * 60u * 1000u;
  const std::string planKey = schedule_plan_key(p);
  const std::string planName = p.name;
  const std::string volume;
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
      L"backup", L"--repo", p.repo, L"--plan", widen_utf8(p.name), L"--telemetry"};
  args.push_back(L"--vss-provider");
  args.push_back(L"microsoft");
  args.push_back(L"--vss-timeout-sec");
  args.push_back(L"180");
  if (!pauseToken.empty()) {
    args.push_back(L"--pause-token");
    args.push_back(widen_utf8(pauseToken));
  }
  auto run_with_watchdog = [&](const std::vector<std::wstring>& runArgs, bool enableSnapshotStallWatchdog, bool& snapshotStallTriggered) {
    snapshotStallTriggered = false;
    const ULONGLONG startTick = GetTickCount64();
    ULONGLONG lastEmitTick = startTick;
    bool reachedDataPhase = false;
    return BsafeCore::RunBsafeStream(
        runArgs,
        [&](const std::string& line) {
          if (line.empty()) return;
          auto parts = split_tabs(line);
          parse_telemetry_line(mt, parts);
          if (is_backup_data_phase(mt.phase)) reachedDataPhase = true;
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
        6 * 60 * 60 * 1000,
        [&]() {
          if (g_stopping.load() || g_backupCancelRequested.load()) return true;
          if (!enableSnapshotStallWatchdog || reachedDataPhase) return false;
          ULONGLONG now = GetTickCount64();
          if (now - startTick >= kSnapshotPhaseStallMs) {
            snapshotStallTriggered = true;
            return true;
          }
          return false;
        });
  };
  bool snapshotStallTriggered = false;
  auto r = run_with_watchdog(args, true, snapshotStallTriggered);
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
    bool retrySnapshotStall = false;
    r = run_with_watchdog(retryArgs, false, retrySnapshotStall);
  }
  clear_pause_events();
  try_remove_repo_locks(p.repo);
  {
    std::lock_guard<std::mutex> lock(g_stateMtx);
    g_lastOutput = r.output + (r.error.empty() ? "" : ("\n" + r.error));
  }
  g_backupCancelRequested.store(false);
  const bool cancelled = (r.exitCode == 130);
  const std::string finalErr = backup_final_error_message(r, r.error, mt.lastError);
  {
    std::lock_guard<std::mutex> lock(g_schedulerMtx);
    auto& rs = g_lastScheduleRun[planKey];
    rs.lastRunUtc = now_iso_utc();
    rs.lastResult = (r.exitCode == 0) ? "success" : (cancelled ? "cancelled" : "failure");
    rs.lastExitCode = r.exitCode;
    rs.lastError = (r.exitCode == 0) ? std::string() : finalErr;
  }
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
                                   narrow_utf8(p.repo), planName, combined);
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

static void run_scheduled_plan(const ScheduledPlan& p) {
  std::thread t(run_scheduled_plan_worker, p);
  t.detach();
}

static void run_plan_run_worker(std::wstring repo, std::string planName) {
  bool expected = false;
  if (!g_backupRunning.compare_exchange_strong(expected, true)) {
    append_audit_log("plan_run: skip plan=" + planName + " (backup already running)", BsafeStructuredLog::Level::Warn);
    std::lock_guard<std::mutex> lock(g_activityMtx);
    g_activity.status = "failure";
    g_activity.phase = "rejected";
    g_activity.lastError = "Another backup is already running.";
    return;
  }
  struct BackupGuard { ~BackupGuard() { g_backupRunning.store(false); } } backupGuard;
  SleepGuard sleepGuard; // prevent system sleep/hibernate for the duration of this backup
  static constexpr DWORD kSnapshotPhaseStallMs = 8u * 60u * 1000u;
  const std::string planNameCopy = planName;
  const std::string volume;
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
      L"backup", L"--repo", repo, L"--plan", widen_utf8(planNameCopy), L"--telemetry"};
  args.push_back(L"--vss-provider");
  args.push_back(L"microsoft");
  args.push_back(L"--vss-timeout-sec");
  args.push_back(L"180");
  if (!pauseToken.empty()) {
    args.push_back(L"--pause-token");
    args.push_back(widen_utf8(pauseToken));
  }
  auto run_with_watchdog = [&](const std::vector<std::wstring>& runArgs, bool enableSnapshotStallWatchdog, bool& snapshotStallTriggered) {
    snapshotStallTriggered = false;
    const ULONGLONG startTick = GetTickCount64();
    ULONGLONG lastEmitTick = startTick;
    bool reachedDataPhase = false;
    return BsafeCore::RunBsafeStream(
        runArgs,
        [&](const std::string& line) {
          if (line.empty()) return;
          auto parts = split_tabs(line);
          parse_telemetry_line(mt, parts);
          if (is_backup_data_phase(mt.phase)) reachedDataPhase = true;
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
        6 * 60 * 60 * 1000,
        [&]() {
          if (g_stopping.load() || g_backupCancelRequested.load()) return true;
          if (!enableSnapshotStallWatchdog || reachedDataPhase) return false;
          ULONGLONG now = GetTickCount64();
          if (now - startTick >= kSnapshotPhaseStallMs) {
            snapshotStallTriggered = true;
            return true;
          }
          return false;
        });
  };
  bool snapshotStallTriggered = false;
  auto r = run_with_watchdog(args, true, snapshotStallTriggered);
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
    bool retrySnapshotStall = false;
    r = run_with_watchdog(retryArgs, false, retrySnapshotStall);
  }
  clear_pause_events();
  try_remove_repo_locks(repo);
  {
    std::lock_guard<std::mutex> lock(g_stateMtx);
    g_lastOutput = r.output + (r.error.empty() ? "" : ("\n" + r.error));
  }
  g_backupCancelRequested.store(false);
  const bool cancelled = (r.exitCode == 130);
  const std::string finalErr = backup_final_error_message(r, r.error, mt.lastError);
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
                                   narrow_utf8(repo), planNameCopy, combined);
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

static bool is_under_program_files(const std::wstring& imagePath) {
  const std::wstring imageLower = lower_wide_copy(imagePath);
  wchar_t pf[MAX_PATH] = {};
  wchar_t pfx86[MAX_PATH] = {};
  DWORD nPf = GetEnvironmentVariableW(L"ProgramFiles", pf, MAX_PATH);
  DWORD nPf86 = GetEnvironmentVariableW(L"ProgramFiles(x86)", pfx86, MAX_PATH);
  std::vector<std::wstring> roots;
  if (nPf > 0) roots.push_back(pf);
  if (nPf86 > 0) roots.push_back(pfx86);
  for (auto root : roots) {
    root = lower_wide_copy(root);
    if (!root.empty() && root.back() != L'\\' && root.back() != L'/') root.push_back(L'\\');
    if (!root.empty() && imageLower.rfind(root, 0) == 0) return true;
  }
  return false;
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
  (void)verb;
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
  const bool exeAllowlisted = (base == L"bsafe_ui.exe" || base == L"bsafe.exe" || base == L"bsafe_service.exe");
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

  // Defense in depth: the path check is bypassable by code injection into an
  // allowlisted exe. In enforced mode we additionally require the caller to
  // hold a SYSTEM or elevated-Administrator token. permissive and path-only
  // modes log a one-time warning so operators can see they are running with
  // a weaker policy than default.
  if (trustMode == "enforced") {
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
  auto pol = BsafeCore::GetLicensePolicy(repo);
  if (pol.activated) return true;
  if (!repo.empty()) {
    auto status = BsafeCore::LicenseStatus(repo);
    if (status.exitCode == 0) {
      auto polRetry = BsafeCore::GetLicensePolicy(repo);
      if (polRetry.activated) return true;
    }
  }
  errOut = "No active license. Activate a license before performing this operation.";
  return false;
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
                                          const BsafeCore::ExecResult& cliResult) {
  resp.fields["license_plan"] = pol.planName;
  resp.fields["license_plan_id"] = pol.planId;
  resp.fields["license_activated"] = pol.activated ? "1" : "0";
  resp.fields["can_remote_command"] = pol.canRemoteCommand ? "1" : "0";
  resp.fields["can_bare_metal"] = pol.canBareMetal ? "1" : "0";
  resp.fields["can_delta"] = pol.canDelta ? "1" : "0";
  resp.fields["can_encryption"] = pol.canEncryption ? "1" : "0";
  if (!pol.renewalDate.empty()) resp.fields["renewal_date"] = pol.renewalDate;
  if (!pol.licenseExpiresAt.empty()) resp.fields["license_expires_at"] = pol.licenseExpiresAt;

  std::string state;
  const std::string blob = lower_ascii_copy(cliResult.output + "\n" + cliResult.error);
  if (blob.find("revoked") != std::string::npos) {
    state = "revoked";
  } else if (blob.find("expired") != std::string::npos) {
    state = "expired";
  } else if (pol.activated) {
    state = "active";
  } else {
    state = "inactive";
  }
  resp.fields["license_state"] = state;
}

static BsafeIpc::Message handle_request(const BsafeIpc::Message& req) {
  try {
  const std::string requestId = BsafeIpc::get(req, "requestId", random_hex(8));
  set_update_correlation(requestId);
  if (req.verb == "status") {
    std::lock_guard<std::mutex> lock(g_stateMtx);
    BsafeIpc::Message resp = make_result(true, "service running", "", 0);
    resp.fields["service"] = "running";
    resp.fields["updateStatus"] = get_update_status();
    resp.fields["correlationId"] = get_update_correlation();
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
    auto r = BsafeCore::RunBsafeStream(
        wargs,
        [&](const std::string& line) {
          if (!trackActivity || line.empty()) return;
          auto parts = split_tabs(line);
          parse_telemetry_line(mt, parts);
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
        []() { return g_stopping.load() || g_cliCancelRequested.load(); });
    g_cliCancelRequested.store(false);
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
      post_activity_event(op, st, endPhase, planName, volume, pct, mt.currentBytes, mt.lastError.empty() ? r.error : mt.lastError);
      std::string errForLog = mt.lastError.empty() ? r.error : mt.lastError;
      append_agent_ui_activity_jsonl(op, st, (st == "success" || st == "cancelled") ? std::string() : errForLog,
                                     narrow_utf8(get_arg_value(wargs, L"--repo")), planName, capturedOutput);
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
    std::string server = BsafeIpc::get(req, "server");
    if (server.empty()) server = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ManagerServerUrl", "");
    if (server.empty()) return make_result(false, "No update server configured.");
    if (!server.empty() && server.back() == '/') server.pop_back();
    server = ensure_manager_https(server);
    std::string licenseKey = BsafeIpc::get(req, "licenseKey");
    std::string machineId = BsafeIpc::get(req, "machineId", get_machine_id());
    std::string currentVersion = BsafeIpc::get(req, "currentVersion", BSAFE_VERSION_DEFAULT);
    std::string channel = BsafeIpc::get(req, "channel");
    if (channel.empty()) channel = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"UpdateChannel", "stable");
    std::string managed = BsafeIpc::get(req, "managed", "0");
    std::ostringstream b;
    b << "{\"licenseKey\":\"" << json_escape(licenseKey) << "\",\"machineId\":\"" << json_escape(machineId)
      << "\",\"currentVersion\":\"" << json_escape(currentVersion) << "\",\"channel\":\"" << json_escape(channel)
      << "\",\"managed\":" << (managed == "1" ? "true" : "false")
      << ",\"apiVersion\":\"" << json_escape(kUpdateApiVersion) << "\"}";
    std::string resp, err;
    set_update_status("checking");
    std::string apiKey = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ManagerApiKey", "");
    std::string updateCheckHeaders;
    if (!apiKey.empty()) updateCheckHeaders = build_agent_header_bundle(apiKey);
    if (!post_json(server + "/api/updates/check", b.str(), resp, err, updateCheckHeaders)) {
      set_update_status("check_failed");
      return make_result(false, "update check failed: " + err, resp, 2, "error.update.check_failed");
    }
    const std::string status = json_field(resp, "status");
    if (!status.empty() && status != "ok") {
      const std::string bodyErrorCode = json_field(resp, "errorCode");
      const std::string bodyMessage = json_field(resp, "message");
      set_update_status("check_failed");
      return make_result(false,
                         bodyMessage.empty() ? "update check rejected by server" : bodyMessage,
                         resp,
                         2,
                         bodyErrorCode.empty() ? "error.update.check_rejected" : bodyErrorCode);
    }
    const std::string apiVersion = json_field(resp, "apiVersion");
    const std::string contract = json_field(resp, "contract");
    if (apiVersion != kUpdateApiVersion || contract != kUpdateCheckContract) {
      set_update_status("check_failed");
      return make_result(false, "update check protocol mismatch", resp, 2, "error.update.protocol_mismatch");
    }
    UpdateState st;
    read_update_state(st);
    st.pendingVersion = json_field(resp, "version");
    st.pendingChannel = channel;
    st.pendingUrl = json_field(resp, "downloadUrl");
    st.pendingSha256 = json_field(resp, "sha256");
    st.pendingNotes = json_field(resp, "notes");
    st.lastPolicyMode = json_field(resp, "mode");
    st.lastScheduleUtc = json_field(resp, "scheduleUtc");
    write_update_state(st);
    const bool updateAvailable = (json_field(resp, "updateAvailable") == "true" || json_field(resp, "updateAvailable") == "1");
    const std::string previousStatus = get_update_status();
    set_update_status(updateAvailable ? "update_available" : "up_to_date");
    if (updateAvailable && previousStatus != "update_available") {
      notify_update_available(currentVersion, st, channel, "manual");
    }
    BsafeIpc::Message out = make_result(true, "update check complete", resp, 0);
    out.fields["correlationId"] = requestId;
    return out;
  }
  if (req.verb == "update_apply") {
    std::string server = BsafeIpc::get(req, "server");
    if (server.empty()) server = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ManagerServerUrl", "");
    if (!server.empty() && server.back() == '/') server.pop_back();
    server = ensure_manager_https(server);
    UpdateState st;
    read_update_state(st);
    if (st.pendingUrl.empty() || st.pendingVersion.empty()) {
      return make_result(false, "No pending update. Run update_check first.", "", 2, "error.update.no_pending");
    }
    fs::path msi = updater_dir() / widen_utf8("bsafe_agent.msi");
    std::string err;
    set_update_status("downloading");
    std::string downloadHeaders;
    if (!server.empty() && server.back() == '/') server.pop_back();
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
      if (h != want) {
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
    if (!server.empty() && !BsafeIpc::get(req, "licenseKey").empty()) {
      std::ostringstream b;
      b << "{\"licenseKey\":\"" << json_escape(BsafeIpc::get(req, "licenseKey")) << "\",\"machineId\":\"" << json_escape(BsafeIpc::get(req, "machineId", get_machine_id()))
        << "\",\"eventType\":\"install_ok\",\"status\":\"ok\",\"fromVersion\":\"" << json_escape(st.lastFromVersion)
        << "\",\"toVersion\":\"" << json_escape(appliedVersion.empty() ? st.lastFromVersion : appliedVersion)
        << "\",\"correlationId\":\"" << json_escape(requestId)
        << "\",\"apiVersion\":\"" << json_escape(kUpdateApiVersion) << "\"}";
      std::string rep, e2;
      std::string reportHeaders;
      const std::string apiKey = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ManagerApiKey", "");
      if (!apiKey.empty()) reportHeaders = build_agent_header_bundle(apiKey);
      (void)post_json(server + "/api/updates/report", b.str(), rep, e2, reportHeaders);
    }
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
    const bool enrolled = !trim_copy(url).empty() && !trim_copy(apiKey).empty();
    resp.fields["hasManager"] = enrolled ? "1" : "0";
    resp.fields["managerUrl"] = url;
    uint64_t lastTick = g_lastManagerHeartbeatOkTick.load(std::memory_order_relaxed);
    uint64_t nowTick = GetTickCount64();
    uint64_t elapsedMs = nowTick - lastTick;
    const bool online = enrolled && lastTick != 0 && elapsedMs < 120000;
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
    resp.fields["smtpPassword"] = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpPassword", "");
    resp.fields["from"] = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportEmailFrom", "");
    resp.fields["smtpAuth"] = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpAuth", "password");
    resp.fields["oauthProvider"] = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpOAuthProvider", "");
    resp.fields["oauthClientId"] = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpOAuthClientId", "");
    resp.fields["oauthClientSecret"] = get_registry_string(HKEY_LOCAL_MACHINE, rootPath, L"ReportSmtpOAuthClientSecret", "");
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
    ok = ok && write_if_present("smtpPassword", L"ReportSmtpPassword", nullptr);
    ok = ok && write_if_present("from", L"ReportEmailFrom", nullptr);
    ok = ok && write_if_present("smtpAuth", L"ReportSmtpAuth", "password");
    ok = ok && write_if_present("oauthProvider", L"ReportSmtpOAuthProvider", nullptr);
    ok = ok && write_if_present("oauthClientId", L"ReportSmtpOAuthClientId", nullptr);
    ok = ok && write_if_present("oauthClientSecret", L"ReportSmtpOAuthClientSecret", nullptr);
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
      RegDeleteValueW(h, L"ReportSmtpUseTls"); RegDeleteValueW(h, L"ReportSmtpUser"); RegDeleteValueW(h, L"ReportSmtpPassword");
      RegDeleteValueW(h, L"ReportSmtpAuth"); RegDeleteValueW(h, L"ReportSmtpOAuthProvider");
      RegDeleteValueW(h, L"ReportSmtpOAuthClientId"); RegDeleteValueW(h, L"ReportSmtpOAuthClientSecret");
      RegDeleteValueW(h, L"ReportSmtpOAuthTenantId");
      RegDeleteValueW(h, L"ReportNotifyBackupSuccess"); RegDeleteValueW(h, L"ReportNotifyBackupFailure");
      RegDeleteValueW(h, L"ReportNotifyConfigChanges"); RegDeleteValueW(h, L"ReportNotifyUpdatesAvailable");
      RegDeleteValueW(h, L"ReportNotifyPlanAdded"); RegDeleteValueW(h, L"ReportNotifyPlanDeleted");
      RegDeleteValueW(h, L"ReportNotifyScheduleChange"); RegDeleteValueW(h, L"ReportNotifyLicenseExpiry");
      RegDeleteValueW(h, L"ReportLicenseExpiryWarnSentFor");
      RegCloseKey(h);
    }
    return make_result(true, "report email settings cleared");
  }
  if (req.verb == "report_email_test") {
    std::string to = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ReportEmailTo", "");
    std::string host = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ReportSmtpHost", "");
    if (to.empty() || host.empty()) return make_result(false, "Configure email To and SMTP host first.");
    std::string useTlsStr = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ReportSmtpUseTls", "1");
    Smtp::Config cfg;
    cfg.host     = host;
    cfg.port     = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ReportSmtpPort", "587");
    cfg.from     = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ReportEmailFrom", "");
    cfg.user     = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ReportSmtpUser", "");
    cfg.password = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ReportSmtpPassword", "");
    cfg.useTls   = (useTlsStr == "1" || useTlsStr == "true");
    std::string auth = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ReportSmtpAuth", "password");
    if (auth == "oauth2") {
      cfg.authMethod        = Smtp::AuthMethod::OAuth2;
      cfg.oauthProvider     = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ReportSmtpOAuthProvider", "microsoft");
      cfg.oauthClientId     = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ReportSmtpOAuthClientId", "");
      cfg.oauthClientSecret = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ReportSmtpOAuthClientSecret", "");
      cfg.oauthTenantId     = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"ReportSmtpOAuthTenantId", "");
    }
    auto r = Smtp::send(cfg, to, "BSAFE Report Test",
                        "This is a test email from BSAFE report notification.");
    if (r.ok) return make_result(true, "test email sent");
    return make_result(false, "test email failed: " + r.error);
  }
  if (req.verb == "license_activate") {
    const std::wstring repo = widen_utf8(BsafeIpc::get(req, "repo"));
    const std::string dv = BsafeIpc::get(req, "dontVerify");
    const bool skipCert = (dv == "1" || dv == "true");
    auto r = BsafeCore::LicenseActivate(
        repo, widen_utf8(BsafeIpc::get(req, "server")),
        widen_utf8(BsafeIpc::get(req, "licenseKey")), skipCert);
    std::string out = r.output + (r.error.empty() ? "" : ("\n" + r.error));
    std::string msg = (r.exitCode == 0) ? "license activated" : "license activation failed";
    if (r.exitCode != 0 && !r.error.empty()) {
      std::string first = trim_copy(r.error);
      size_t nl = first.find('\n');
      if (nl != std::string::npos) first = first.substr(0, nl);
      if (first.size() <= 200) msg = first;
    }
    auto resp = make_result(r.exitCode == 0, msg, out, r.exitCode);
    if (r.exitCode == 0) {
      bump_license_state_epoch();
      const auto pol = BsafeCore::GetLicensePolicy(repo);
      populate_license_state_fields(resp, pol, r);
    } else {
      // Activation failed: still publish a structured state so the UI can
      // distinguish "expired key" from "invalid key" without scraping free text.
      const auto pol = BsafeCore::GetLicensePolicy(repo);
      populate_license_state_fields(resp, pol, r);
    }
    return resp;
  }
  if (req.verb == "license_refresh") {
    const std::wstring repo = widen_utf8(BsafeIpc::get(req, "repo"));
    const std::string dv = BsafeIpc::get(req, "dontVerify");
    const bool skipCert = (dv == "1" || dv == "true");
    auto r = BsafeCore::LicenseRefresh(
        repo, widen_utf8(BsafeIpc::get(req, "server")),
        skipCert);
    std::string out = r.output + (r.error.empty() ? "" : ("\n" + r.error));
    std::string msg = (r.exitCode == 0) ? "license refreshed" : "license refresh failed";
    if (r.exitCode != 0 && !r.error.empty()) {
      std::string first = trim_copy(r.error);
      size_t nl = first.find('\n');
      if (nl != std::string::npos) first = first.substr(0, nl);
      if (first.size() <= 200) msg = first;
    }
    auto resp = make_result(r.exitCode == 0, msg, out, r.exitCode);
    if (r.exitCode == 0) {
      bump_license_state_epoch();
    }
    const auto pol = BsafeCore::GetLicensePolicy(repo);
    populate_license_state_fields(resp, pol, r);
    return resp;
  }
  if (req.verb == "license_status") {
    const std::wstring repo = widen_utf8(BsafeIpc::get(req, "repo"));
    auto r = BsafeCore::LicenseStatus(repo);
    auto resp = make_result(r.exitCode == 0, r.exitCode == 0 ? "ok" : "license status failed",
                            r.output + (r.error.empty() ? "" : ("\n" + r.error)), r.exitCode);
    const auto pol = BsafeCore::GetLicensePolicy(repo);
    populate_license_state_fields(resp, pol, r);
    return resp;
  }
  if (req.verb == "license_clear") {
    auto r = BsafeCore::LicenseClearCache();
    if (r.exitCode == 0) bump_license_state_epoch();
    auto resp = make_result(r.exitCode == 0, r.exitCode == 0 ? "cache cleared" : "clear cache failed",
                            r.output + (r.error.empty() ? "" : ("\n" + r.error)), r.exitCode);
    // Audit W9.3: even after a clear, emit license_state="inactive" so the
    // UI's license panel updates immediately without a follow-up status round-trip.
    BsafeCore::LicensePolicySnapshot pol{};
    populate_license_state_fields(resp, pol, r);
    resp.fields["license_state"] = (r.exitCode == 0) ? "inactive" : resp.fields["license_state"];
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
    ipc_read_unc_creds(req, uncU, uncP);
    std::string output = BsafeCore::ListSnapshots(repo, true, uncU, uncP);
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
    ipc_read_unc_creds(req, uncU, uncP);
    std::string output = BsafeCore::ListDiskVolumes(repo, bdm, uncU, uncP);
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
    ipc_read_unc_creds(req, uncU, uncP);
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
  if (req.verb == "recover_repo_preview") {
    const std::wstring repo = widen_utf8(BsafeIpc::get(req, "repo"));
    std::wstring uncU, uncP;
    ipc_read_unc_creds(req, uncU, uncP);
    const std::string j = BsafeCore::GetRecoverRepoPreviewJson(repo, uncU, uncP);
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
      if (volume.size() > 5 && volume.compare(0, 5, L"disk:") == 0) {
        std::wstring diskNum = volume.substr(5);
        if (!diskNum.empty()) { args.push_back(L"--disk"); args.push_back(diskNum); }
      } else {
        args.push_back(L"--volume"); args.push_back(volume);
      }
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
    auto r = BsafeCore::RunBsafe({L"plan-delete", L"--repo", repo, L"--name", widen_utf8(BsafeIpc::get(req, "name"))});
    try_remove_repo_locks(repo);
    if (r.exitCode == 0 && !repo.empty()) {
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
        const std::string planName = BsafeIpc::get(req, "name");
        std::ostringstream body;
        body << "A backup plan was deleted on this machine.\n\n";
        body << "Plan name: " << planName << "\n";
        body << "Repository: " << narrow_utf8(repo) << "\n";
        body << "Machine: " << get_machine_id() << "\n";
        body << "Time (UTC): " << now_iso_utc() << "\n";
        send_report_email_async(to, cfg, "BSAFE Plan Deleted", body.str());
      }
    }
    return make_result(r.exitCode == 0, r.exitCode == 0 ? "plan deleted" : "plan delete failed",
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
    if (g_backupRunning.load()) {
      return make_result(false, "backup already running", "Another backup is already in progress. Cancel it first or wait for it to finish.", 1, "error.backup.concurrent");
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
    std::thread t(run_plan_run_worker, repo, name);
    t.detach();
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
    ipc_read_unc_creds(req, uncU, uncP);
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
    const std::string password = BsafeIpc::get(req, "password");
    std::wstring uncU, uncP;
    ipc_read_unc_creds(req, uncU, uncP);
    if (repo.empty() || manifest.empty())
      return make_result(false, "repo and manifest are required", "", 2, "error.browse_manifest.args");
    if (pathUtf8.empty()) pathUtf8 = "\\";
    std::vector<std::wstring> args = {L"browse", L"--repo", repo, L"--manifest", widen_utf8(manifest), L"--path",
                                        widen_utf8(pathUtf8), L"--list-dir"};
    append_unc_cli_args(args, repo, uncU, uncP);
    if (!destination.empty()) {
      args.push_back(L"--destination");
      args.push_back(widen_utf8(destination));
    }
    if (!password.empty()) {
      args.push_back(L"--password");
      args.push_back(widen_utf8(password));
    } else if (BsafeCore::RepoHasEncryptionMarker(repo)) {
      std::wstring storedPw;
      if (BsafeCore::GetRepoEncryptPassword(repo, storedPw) && !storedPw.empty()) {
        args.push_back(L"--password");
        args.push_back(storedPw);
        SecureZeroMemory(storedPw.data(), storedPw.size() * sizeof(wchar_t));
        storedPw.clear();
      }
    }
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
    ipc_read_unc_creds(req, uncU, uncP);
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
    ipc_read_unc_creds(req, uncU, uncP);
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
      if (lower_ascii_copy(baseName) != "bsafe.bst") continue;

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
    ipc_read_unc_creds(req, uncU, uncP);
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
  return make_result(false, "unknown verb: " + req.verb, "", 404, "error.request.unknown_verb");
  } catch (const std::exception& ex) {
    return make_result(false, std::string("request exception: ") + ex.what(), "", 2, "error.request.exception");
  } catch (...) {
    return make_result(false, "request exception: unknown", "", 2, "error.request.exception_unknown");
  }
}

static void handle_client(HANDLE pipe);

// Wrapper that runs handle_client under SEH. Must not use C++ objects with destructors
// so that __try/__except is allowed (no object unwinding).
static DWORD handle_client_with_seh(HANDLE pipe) {
  DWORD sehCode = 0;
  __try {
    handle_client(pipe);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    sehCode = GetExceptionCode();
  }
  return sehCode;
}

static void handle_client(HANDLE pipe) {
  static constexpr size_t kMaxIpcRequestBytes = 1024 * 1024;
  std::string in;
  char buf[4096] = {};
  DWORD readN = 0, avail = 0;
  bool requestTooLarge = false;
  const ULONGLONG startTick = GetTickCount64();
  while (GetTickCount64() - startTick < 5000) {
    if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &avail, nullptr)) break;
    if (avail == 0) {
      Sleep(10);
      continue;
    }
    const DWORD chunk = (DWORD)(avail > sizeof(buf) ? sizeof(buf) : avail);
    if (in.size() + chunk > kMaxIpcRequestBytes) {
      requestTooLarge = true;
      break;
    }
    if (!ReadFile(pipe, buf, chunk, &readN, nullptr) || readN == 0) break;
    in.append(buf, buf + readN);
    if (in.size() > kMaxIpcRequestBytes) {
      requestTooLarge = true;
      break;
    }
    if (in.find("\n\n") != std::string::npos) break;
  }

  BsafeIpc::Message req;
  BsafeIpc::Message resp;
  if (requestTooLarge) {
    resp = make_result(false, "request too large", "", 413, "error.request.too_large");
  } else if (!BsafeIpc::parse(in, req)) resp = make_result(false, "invalid request", "", 400, "error.request.invalid_payload");
  else if (requires_trusted_local_client(req.verb)) {
    std::string trustReason;
    if (!is_trusted_pipe_client(pipe, req.verb, trustReason)) {
      append_audit_log("ipc denied verb=" + req.verb + " reason=" + trustReason, BsafeStructuredLog::Level::Warn);
      resp = make_result(false,
                         "untrusted local client for verb: " + req.verb,
                         "",
                         403,
                         "error.auth.untrusted_client");
    } else {
      resp = handle_request(req);
    }
  } else {
    resp = handle_request(req);
  }

  std::string out = BsafeIpc::serialize(resp);
  DWORD written = 0;
  if (!WriteFile(pipe, out.data(), (DWORD)out.size(), &written, nullptr) || written != out.size()) {
    append_audit_log("pipe response write failed", BsafeStructuredLog::Level::Error);
    return;
  }
  if (!FlushFileBuffers(pipe)) append_audit_log("pipe flush failed", BsafeStructuredLog::Level::Warn);
}

// SEH wrapper so __try lives in a function without C++ object unwinding (avoids C2712).
static void handle_client_seh(HANDLE pipe) {
  __try {
    handle_client(pipe);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    tls_pipeSehCode = GetExceptionCode();
  }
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

static void pipe_server_loop() {
  while (!g_stopping.load()) {
    reap_pipe_client_workers(false);
    PSECURITY_DESCRIPTOR pipeSd = nullptr;
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = FALSE;
    // SDDL: SY=System, BA=Administrators, AU=Authenticated Users.
    // AU is allowed to connect because the BSAFE GUI (bsafe_ui.exe) normally
    // runs as the logged-in interactive user, which may not be an admin. The
    // GRGW grant lets it complete the request/response handshake. Privilege
    // separation for mutating verbs is enforced inside is_trusted_pipe_client
    // via ImpersonateNamedPipeClient + CheckTokenMembership(Administrators).
    // Read-only verbs (status/manager_status/etc.) bypass the trust check by
    // design so unprivileged users can monitor service health.
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGW;;;AU)", SDDL_REVISION_1, &pipeSd, nullptr)) {
      sa.lpSecurityDescriptor = pipeSd;
    }
    HANDLE pipe = CreateNamedPipeW(
        kPipeName,
        PIPE_ACCESS_DUPLEX,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
        PIPE_UNLIMITED_INSTANCES,
        1 << 16, 1 << 16, 0, sa.lpSecurityDescriptor ? &sa : nullptr);
    if (pipeSd) LocalFree(pipeSd);
    if (pipe == INVALID_HANDLE_VALUE) {
      Sleep(250);
      continue;
    }

    BOOL connected = ConnectNamedPipe(pipe, nullptr) ? TRUE : (GetLastError() == ERROR_PIPE_CONNECTED);
    if (connected) {
      auto done = std::make_shared<std::atomic<bool>>(false);
      std::thread clientThread([pipe, done]() {
        DWORD sehCode = handle_client_with_seh(pipe);
        if (sehCode != 0) {
          append_audit_log("pipe client SEH exception: 0x" + std::to_string(sehCode), BsafeStructuredLog::Level::Error);
        }
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
        done->store(true);
      });
      std::lock_guard<std::mutex> lock(g_pipeClientsMtx);
      g_pipeClientWorkers.push_back(PipeClientWorker{std::move(clientThread), done});
    } else {
      DisconnectNamedPipe(pipe);
      CloseHandle(pipe);
    }
  }
  reap_pipe_client_workers(true);
}

// ---------------------------------------------------------------------------
// Agent communication loop - heartbeat + command polling
// ---------------------------------------------------------------------------

static std::atomic<bool> g_license_server_unreachable{false};
static ULONGLONG g_last_license_refresh_ticks = 0;
static const ULONGLONG kLicenseRefreshIntervalMs = 15 * 60 * 1000;  // 15 min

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

// When connected to a Manager, periodically try to refresh license. On revoked/expired clear cache
// so heartbeat shows unlicensed; on network failure set flag so Manager can send license-clear-cache.
static void try_license_refresh_if_due() {
  ULONGLONG now = GetTickCount64();
  if (now - g_last_license_refresh_ticks < kLicenseRefreshIntervalMs)
    return;
  g_last_license_refresh_ticks = now;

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

  auto ref = BsafeCore::LicenseRefresh(L"", widen_utf8(serverUrl), false);
  std::string errBlob = lower_ascii_copy(ref.output + "\n" + ref.error);
  if (ref.exitCode == 0) {
    g_license_server_unreachable.store(false);
    return;
  }
  if (errBlob.find("revoked") != std::string::npos ||
      errBlob.find("expired") != std::string::npos ||
      errBlob.find("401") != std::string::npos ||
      errBlob.find("403") != std::string::npos ||
      errBlob.find("404") != std::string::npos) {
    (void)BsafeCore::LicenseClearCache();
    g_license_server_unreachable.store(false);
    append_audit_log("license: refresh failed (revoked/expired); cache cleared", BsafeStructuredLog::Level::Info);
    return;
  }
  g_license_server_unreachable.store(true);
  append_audit_log("license: server unreachable; notifying Manager", BsafeStructuredLog::Level::Warn);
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
  s.active = pol.activated;
  s.planName = pol.planName;
  s.planId = pol.planId;
  s.state = pol.activated ? "active" : "inactive";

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
      std::string tok = json_field(resp, "agent_token");
      if (!tok.empty()) {
        std::string cur = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"AgentToken", "");
        if (tok != cur)
          set_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"AgentToken", tok);
      }
    } else {
      append_audit_log("license change: immediate manager heartbeat failed: " + err, BsafeStructuredLog::Level::Warn);
    }
  }).detach();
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

  auto ipcResp = handle_request(ipcReq);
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

// SECURITY (D7): persistent in-flight / completed cmdId set so that if the
// manager re-delivers a command after a network blip or service restart we do
// not execute it twice (dangerous for backup, restore, gc, repack, license-*,
// shutdown, etc.). Stored in ProgramData\BSAFE\Updater\cmd_dedup.txt as one
// line per cmdId. We bound the file by retaining only the most recent
// kCmdDedupKeep entries on every flush.
static std::mutex g_cmdDedupMtx;
static std::unordered_set<std::string> g_cmdDedupCache;
static std::deque<std::string> g_cmdDedupOrder;
static bool g_cmdDedupLoaded = false;
static constexpr size_t kCmdDedupKeep = 1024;

static fs::path cmd_dedup_path() { return updater_dir() / L"cmd_dedup.txt"; }

static void cmd_dedup_load_locked() {
  if (g_cmdDedupLoaded) return;
  g_cmdDedupLoaded = true;
  std::ifstream f(cmd_dedup_path(), std::ios::binary);
  if (!f.good()) return;
  std::string line;
  while (std::getline(f, line)) {
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
    if (line.empty()) continue;
    if (g_cmdDedupCache.insert(line).second) g_cmdDedupOrder.push_back(line);
    while (g_cmdDedupOrder.size() > kCmdDedupKeep) {
      g_cmdDedupCache.erase(g_cmdDedupOrder.front());
      g_cmdDedupOrder.pop_front();
    }
  }
}

static void cmd_dedup_flush_locked() {
  std::ofstream f(cmd_dedup_path(), std::ios::binary | std::ios::trunc);
  if (!f.good()) return;
  for (const auto& id : g_cmdDedupOrder) f << id << '\n';
}

// Returns true if the cmdId is new (and reserves it). Returns false if we have
// already seen this cmdId, in which case the caller must skip execution.
static bool cmd_dedup_reserve(const std::string& cmdId) {
  if (cmdId.empty()) return true;  // missing id: cannot dedup, let it run
  std::lock_guard<std::mutex> lock(g_cmdDedupMtx);
  cmd_dedup_load_locked();
  if (g_cmdDedupCache.count(cmdId)) return false;
  g_cmdDedupCache.insert(cmdId);
  g_cmdDedupOrder.push_back(cmdId);
  while (g_cmdDedupOrder.size() > kCmdDedupKeep) {
    g_cmdDedupCache.erase(g_cmdDedupOrder.front());
    g_cmdDedupOrder.pop_front();
  }
  cmd_dedup_flush_locked();
  return true;
}

static void execute_remote_command_worker(std::string cmdId, std::string command,
                                         std::string args, std::string planName,
                                         std::string correlationId,
                                         std::string server, std::string apiKey) {
  std::string hdr = build_agent_header_bundle(apiKey);

  // SECURITY (D7): refuse duplicate execution. The manager will still see an
  // "ack" + "completed" pair so the command moves out of the pending state
  // and operators get a clear note in the result message.
  if (!cmd_dedup_reserve(cmdId)) {
    append_audit_log("ws_agent: refusing duplicate cmd id=" + cmdId + " cmd=" + command, BsafeStructuredLog::Level::Warn);
    {
      std::string resp, err;
      (void)post_json(server + "/api/commands/" + cmdId + "/ack", "{}", resp, err, hdr);
    }
    std::string body = "{\"status\":\"completed\",\"message\":\"" +
                       json_escape("duplicate cmdId; previous execution suppressed by agent dedup cache") +
                       "\",\"correlation_id\":\"" + json_escape(correlationId) + "\"}";
    std::string resp, err;
    (void)post_json(server + "/api/commands/" + cmdId + "/result", body, resp, err, hdr);
    return;
  }

  {
    std::string resp, err;
    (void)post_json(server + "/api/commands/" + cmdId + "/ack", "{}", resp, err, hdr);
  }

  if (command == "ipc_query") {
    execute_ipc_query_command(cmdId, args, server, apiKey);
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
    return;
  }

  std::string op;
  if (!wargs.empty()) op = lower_ascii_copy(narrow_utf8(wargs[0]));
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
  auto r = BsafeCore::RunBsafeStream(
      wargs,
      [&](const std::string& line) {
        if (!trackActivity || line.empty()) return;
        auto parts = split_tabs(line);
        parse_telemetry_line(mt, parts);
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
      []() { return g_stopping.load(); });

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
    post_activity_event(op, st, endPhase, usePlan, volume, pct, mt.currentBytes, mt.lastError.empty() ? r.error : mt.lastError);
    std::string errForLog = mt.lastError.empty() ? r.error : mt.lastError;
    append_agent_ui_activity_jsonl(op, st, (st == "success" || st == "cancelled") ? std::string() : errForLog,
                                   narrow_utf8(get_arg_value(wargs, L"--repo")), usePlan, remoteCombinedOut);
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

static bool ws_send_text(HINTERNET hWs, const std::string& msg) {
  DWORD err = WinHttpWebSocketSend(hWs, WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
                                   (PVOID)msg.data(), (DWORD)msg.size());
  return err == ERROR_SUCCESS;
}

static bool ws_agent_loop(const std::string& server, const std::string& apiKey) {
  URL_COMPONENTSW uc{};
  wchar_t host[256] = {};
  wchar_t path[1024] = {};
  uc.dwStructSize = sizeof(uc);
  uc.lpszHostName = host; uc.dwHostNameLength = (DWORD)std::size(host);
  uc.lpszUrlPath = path; uc.dwUrlPathLength = (DWORD)std::size(path);
  std::wstring wurl = widen_utf8(server + "/ws/agent");
  if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) {
    append_audit_log("ws_agent: WinHttpCrackUrl failed for " + server + "/ws/agent err=" + std::to_string(GetLastError()), BsafeStructuredLog::Level::Warn);
    return false;
  }
  bool https = (uc.nScheme == INTERNET_SCHEME_HTTPS);

  HINTERNET hSession = WinHttpOpen(L"BSAFEAgent/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                   WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!hSession) {
    append_audit_log("ws_agent: WinHttpOpen failed err=" + std::to_string(GetLastError()), BsafeStructuredLog::Level::Warn);
    return false;
  }

  if (https) {
    DWORD secProtos = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
    WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &secProtos, sizeof(secProtos));
  }

  HINTERNET hConnect = WinHttpConnect(hSession, host, uc.nPort, 0);
  if (!hConnect) {
    append_audit_log("ws_agent: WinHttpConnect failed host=" + narrow_utf8(std::wstring(host)) + " port=" + std::to_string(uc.nPort) + " err=" + std::to_string(GetLastError()), BsafeStructuredLog::Level::Warn);
    WinHttpCloseHandle(hSession); return false;
  }

  HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                                          WINHTTP_DEFAULT_ACCEPT_TYPES, https ? WINHTTP_FLAG_SECURE : 0);
  if (!hRequest) {
    append_audit_log("ws_agent: WinHttpOpenRequest failed err=" + std::to_string(GetLastError()), BsafeStructuredLog::Level::Warn);
    WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession); return false;
  }

  if (https && get_manager_skip_cert_verify()) winhttp_apply_cert_bypass(hRequest);

  if (!WinHttpSetOption(hRequest, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0)) {
    append_audit_log("ws_agent: WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET failed err=" + std::to_string(GetLastError()), BsafeStructuredLog::Level::Warn);
    WinHttpCloseHandle(hRequest); WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession);
    return false;
  }

  std::string machine = get_machine_id();
  std::string agentToken = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"AgentToken", "");
  // SECURITY (W2.2): on first connect for a previously-unknown machine the
  // manager refuses to mint a token unless we present the operator-issued
  // pairing secret. The secret is stored under HKLM\SOFTWARE\bsafe\Config
  // \PairingSecret as a one-shot value populated by the installer or by a
  // manual `bsafe set-server --pairing-secret ...`. Once the manager accepts
  // it (we receive an agent_token in hello) the agent clears the value so
  // it cannot be reused.
  std::string pairingSecret = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"PairingSecret", "");
  std::wstring hdr = L"X-Api-Key: " + widen_utf8(apiKey) + L"\r\nX-Machine: " + widen_utf8(machine);
  if (!agentToken.empty()) hdr += L"\r\nX-Agent-Token: " + widen_utf8(agentToken);
  if (agentToken.empty() && !pairingSecret.empty()) {
    hdr += L"\r\nX-Pairing-Secret: " + widen_utf8(pairingSecret);
  }
  // SECURITY (D5): include protocol_version on the WS upgrade so the manager
  // can refuse stale agents before any frames are exchanged.
  hdr += L"\r\nX-Protocol-Version: " + widen_utf8(std::to_string(kAgentProtocolVersion));
  hdr += L"\r\n";
  BOOL ok = WinHttpSendRequest(hRequest, hdr.c_str(), (DWORD)-1L, WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
  if (!ok) {
    append_audit_log("ws_agent: WinHttpSendRequest failed err=" + std::to_string(GetLastError()), BsafeStructuredLog::Level::Warn);
    WinHttpCloseHandle(hRequest); WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession);
    return false;
  }
  ok = WinHttpReceiveResponse(hRequest, nullptr);
  if (!ok) {
    append_audit_log("ws_agent: WinHttpReceiveResponse failed err=" + std::to_string(GetLastError()), BsafeStructuredLog::Level::Warn);
    WinHttpCloseHandle(hRequest); WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession);
    return false;
  }

  DWORD statusCode = 0, sz = sizeof(statusCode);
  WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                      WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &sz, WINHTTP_NO_HEADER_INDEX);
  if (statusCode != 101) {
    append_audit_log("ws_agent: upgrade rejected status=" + std::to_string(statusCode) + " (expected 101)", BsafeStructuredLog::Level::Warn);
    set_manager_comm_error("WebSocket upgrade HTTP " + std::to_string(statusCode));
    if ((statusCode == 401 || statusCode == 403) && !agentToken.empty()) {
      append_audit_log("ws_agent: clearing stale AgentToken after " + std::to_string(statusCode) + " rejection", BsafeStructuredLog::Level::Warn);
      delete_registry_value(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"AgentToken");
    }
    WinHttpCloseHandle(hRequest); WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession);
    return false;
  }

  HINTERNET hWs = WinHttpWebSocketCompleteUpgrade(hRequest, 0);
  WinHttpCloseHandle(hRequest);
  if (!hWs) {
    append_audit_log("ws_agent: WinHttpWebSocketCompleteUpgrade failed err=" + std::to_string(GetLastError()), BsafeStructuredLog::Level::Warn);
    WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession);
    return false;
  }

  // WINHTTP_OPTION_RECEIVE_TIMEOUT is unreliable for WebSocket operations;
  // heartbeats are sent from a dedicated thread instead.
  DWORD recvTimeout = 10000;
  WinHttpSetOption(hWs, WINHTTP_OPTION_RECEIVE_TIMEOUT, &recvTimeout, sizeof(recvTimeout));

  { std::lock_guard<std::mutex> lock(g_wsHandleMtx); g_wsHandle = hWs; }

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
      try_license_refresh_if_due();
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
            auto ipcResp = handle_request(ipcReq);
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
          std::string receivedToken = json_field(msg, "agent_token");
          if (!receivedToken.empty()) {
            set_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"AgentToken", receivedToken);
            // SECURITY (W2.2): pairing secret is single-use. Once the manager
            // has accepted it (proof: we just received an agent_token in the
            // hello), wipe the secret from the registry so a stolen image
            // cannot be replayed to claim the same machine identity.
            set_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"PairingSecret", "");
            append_audit_log("ws_agent: stored agent token from manager hello");
          }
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
  { std::lock_guard<std::mutex> lock(g_wsHandleMtx); g_wsHandle = nullptr; }
  if (heartbeatThread.joinable()) heartbeatThread.join();

  WinHttpWebSocketClose(hWs, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0);
  WinHttpCloseHandle(hWs);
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

    // Fallback: HTTP polling
    std::string hdr = build_agent_header_bundle(apiKey);
    bool reachable = false;
    try {
      try_license_refresh_if_due();
      {
        std::string resp, err;
        if (post_json(server + "/api/heartbeat", build_heartbeat_json(), resp, err, hdr)) {
          reachable = true;
          touch_manager_heartbeat_ok_tick();
          std::string tok = json_field(resp, "agent_token");
          if (!tok.empty()) {
            std::string cur = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"AgentToken", "");
            if (tok != cur) {
              set_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"AgentToken", tok);
              append_audit_log("agent_comm: updated agent token from heartbeat response");
            }
          }
        } else {
          append_audit_log("agent_comm heartbeat failed: " + err, BsafeStructuredLog::Level::Warn);
          set_manager_comm_error(err);
          // If the manager rejected the heartbeat with 401, the most likely
          // cause is a stale AgentToken left over from a previous manager
          // enrollment (reinstall, manager rebuild, etc.). Clear it and retry
          // once so the agent can re-enroll cleanly.
          if (err.find("401") != std::string::npos) {
            std::string stale = get_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"AgentToken", "");
            if (!stale.empty()) {
              append_audit_log("agent_comm: clearing stale AgentToken after 401 and retrying", BsafeStructuredLog::Level::Warn);
              delete_registry_value(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"AgentToken");
              hdr = build_agent_header_bundle(apiKey);
              std::string resp2, err2;
              if (post_json(server + "/api/heartbeat", build_heartbeat_json(), resp2, err2, hdr)) {
                reachable = true;
                touch_manager_heartbeat_ok_tick();
                std::string tok = json_field(resp2, "agent_token");
                if (!tok.empty()) {
                  set_registry_string(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"AgentToken", tok);
                  append_audit_log("agent_comm: re-enrolled with fresh agent token after stale-token recovery");
                }
              } else {
                append_audit_log("agent_comm: retry after stale-token clear also failed: " + err2, BsafeStructuredLog::Level::Warn);
                set_manager_comm_error(err2);
              }
            }
          }
        }
      }

      if (reachable) {
        std::string machine = get_machine_id();
        std::string resp, err;
        std::string pollUrl = server + "/api/commands/pending?machine=" + machine;
        if (get_json(pollUrl, resp, err, hdr)) {
          auto items = parse_json_array_items(resp);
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

  g_stopping.store(false);
  g_serviceStartTick = GetTickCount64();
  // Create the wake timer (manual-reset, unnamed). fResume=TRUE in SetWaitableTimer
  // will instruct the power manager to resume the system from sleep/hibernate when it fires.
  g_wakeTimer = CreateWaitableTimerW(nullptr, TRUE, nullptr);
  if (!g_wakeTimer)
    append_audit_log("scheduler: CreateWaitableTimerW failed (err=" + std::to_string(GetLastError()) +
                     "); wake-from-sleep unavailable", BsafeStructuredLog::Level::Warn);
  g_pipeThread = std::thread(pipe_server_loop);
  g_notifyPipeThread = std::thread(notify_pipe_accept_loop);
  g_schedulerThread = std::thread(scheduler_loop);
  g_agentCommThread = std::thread(agent_comm_loop);
  g_updateCheckThread = std::thread(update_check_loop);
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
  {
    std::lock_guard<std::mutex> lock(g_wsHandleMtx);
    if (g_wsHandle) {
      WinHttpWebSocketClose(g_wsHandle, WINHTTP_WEB_SOCKET_ABORTED_CLOSE_STATUS, nullptr, 0);
      WinHttpCloseHandle(g_wsHandle);
      g_wsHandle = nullptr;
    }
  }
  joinThread(g_notifyPipeThread);
  joinThread(g_pipeThread);
  joinThread(g_schedulerThread);
  joinThread(g_agentCommThread);
  joinThread(g_updateCheckThread);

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
      g_stopping.store(false);
      g_serviceStartTick = GetTickCount64();
      g_wakeTimer = CreateWaitableTimerW(nullptr, TRUE, nullptr);
      g_pipeThread = std::thread(pipe_server_loop);
      g_notifyPipeThread = std::thread(notify_pipe_accept_loop);
      g_schedulerThread = std::thread(scheduler_loop);
      g_agentCommThread = std::thread(agent_comm_loop);
      g_updateCheckThread = std::thread(update_check_loop);
      while (!g_stopping.load()) Sleep(250);
      wake_pipe_server_for_shutdown();
      wake_notify_pipe_for_shutdown();
      {
        std::lock_guard<std::mutex> lock(g_wsHandleMtx);
        if (g_wsHandle) {
          WinHttpWebSocketClose(g_wsHandle, WINHTTP_WEB_SOCKET_ABORTED_CLOSE_STATUS, nullptr, 0);
          WinHttpCloseHandle(g_wsHandle);
          g_wsHandle = nullptr;
        }
      }
      if (g_notifyPipeThread.joinable()) g_notifyPipeThread.join();
      if (g_pipeThread.joinable()) g_pipeThread.join();
      if (g_schedulerThread.joinable()) g_schedulerThread.join();
      if (g_agentCommThread.joinable()) g_agentCommThread.join();
      if (g_updateCheckThread.joinable()) g_updateCheckThread.join();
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
