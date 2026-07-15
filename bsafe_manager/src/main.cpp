// bsafe_manager - Standalone management dashboard server (HTTPS)
// Receives reports from BSAFE agents and serves a web-based monitoring dashboard.
//
// Usage:
//   bsafe_manager.exe [--port N] [--bind ADDR] [--api-key KEY] [--data-dir PATH]
//                         [--cert FILE] [--cert-key FILE] [--cert-password PASS]
//                         [--no-tls]

#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "Ws2_32.lib")

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef SECURITY_WIN32
#define SECURITY_WIN32
#endif

#include <windows.h>
#include <wincrypt.h>
#include <security.h>
#include <schannel.h>
#include <sddl.h>
#include <aclapi.h>
#include <objbase.h>
#pragma comment(lib, "Ole32.lib")
#pragma comment(lib, "Secur32.lib")
#pragma comment(lib, "Crypt32.lib")
#pragma comment(lib, "Ncrypt.lib")

#include <bcrypt.h>
#pragma comment(lib, "Bcrypt.lib")

#include <winhttp.h>
#pragma comment(lib, "Winhttp.lib")
#pragma comment(lib, "Advapi32.lib")

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <queue>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "structured_log.h"
#include "ipc_verbs.h"
#include "bsafe_ct.h"
#include "embedded_static.h"
#include "embedded_binaries.h"

namespace fs = std::filesystem;

#ifndef BSAFE_VERSION_STR
#define BSAFE_VERSION_STR "0.1.0.0"
#endif

static void restrict_credentials_file_acl(const fs::path& path);
static constexpr const char* kVersion = BSAFE_VERSION_STR;
static constexpr const char* kDefaultLicensingPortalBase = "https://www.bsafesoft.com";

// ---------------------------------------------------------------------------
// Utility helpers
// ---------------------------------------------------------------------------

static std::string narrow(const std::wstring& w) {
  if (w.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  std::string s(n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
  return s;
}

static std::wstring widen(const std::string& s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
  std::wstring w(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
  return w;
}

/** HKLM\SOFTWARE\bsafe\Manager ShowLicenseDontVerifyCert REG_DWORD != 0: show License tab "Don't verify cert" (dev / lab TLS only). */
static bool manager_registry_show_license_dont_verify_ui() {
  DWORD data = 0;
  DWORD dataSize = sizeof(data);
  DWORD type = 0;
  LSTATUS st = RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Manager", L"ShowLicenseDontVerifyCert",
                            RRF_RT_REG_DWORD, &type, &data, &dataSize);
  return st == ERROR_SUCCESS && type == REG_DWORD && data != 0;
}

static std::string url_decode_component(const std::string& s) {
  auto hex = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
  };
  std::string out;
  out.reserve(std::min(s.size(), size_t(8192)));
  for (size_t i = 0; i < s.size() && out.size() < 8192; ++i) {
    if (s[i] == '%' && i + 2 < s.size()) {
      int hi = hex(s[i + 1]);
      int lo = hex(s[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out.push_back((char)((hi << 4) | lo));
        i += 2;
        continue;
      }
    }
    if (s[i] == '+') out.push_back(' ');
    else out.push_back(s[i]);
  }
  return out;
}

static std::string iso_utc_now() {
  SYSTEMTIME st;
  GetSystemTime(&st);
  char buf[64];
  sprintf_s(buf, "%04d-%02d-%02dT%02d:%02d:%02dZ",
            st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
  return buf;
}

static std::string iso_utc_now_safe() {
  // Filename-safe variant (dashes instead of colons)
  SYSTEMTIME st;
  GetSystemTime(&st);
  char buf[64];
  sprintf_s(buf, "%04d-%02d-%02dT%02d-%02d-%02dZ",
            st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
  return buf;
}

static bool normalize_iso_utc_seconds(const std::string& in, std::string& out) {
  std::string s = in;
  size_t b = 0;
  while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
  size_t e = s.size();
  while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
  s = s.substr(b, e - b);
  if (s.size() < 20) return false;
  if (s[4] != '-' || s[7] != '-' || s[10] != 'T' || s[13] != ':' || s[16] != ':') return false;
  size_t z = s.find('Z');
  if (z == std::string::npos || z < 19) return false;
  const int idx[] = {0,1,2,3,5,6,8,9,11,12,14,15,17,18};
  for (int i : idx) if (s[i] < '0' || s[i] > '9') return false;
  out = s.substr(0, 19) + "Z";
  return true;
}

static std::chrono::system_clock::time_point parse_iso_utc(const std::string& isoUtc) {
  std::string n;
  if (!normalize_iso_utc_seconds(isoUtc, n))
    return std::chrono::system_clock::time_point{};
  struct tm t{};
  t.tm_year = atoi(n.substr(0, 4).c_str()) - 1900;
  t.tm_mon  = atoi(n.substr(5, 2).c_str()) - 1;
  t.tm_mday = atoi(n.substr(8, 2).c_str());
  t.tm_hour = atoi(n.substr(11, 2).c_str());
  t.tm_min  = atoi(n.substr(14, 2).c_str());
  t.tm_sec  = atoi(n.substr(17, 2).c_str());
  time_t tt = _mkgmtime(&t);
  if (tt == (time_t)-1) return std::chrono::system_clock::time_point{};
  return std::chrono::system_clock::from_time_t(tt);
}

static bool add_hours_to_iso_utc(const std::string& isoUtc, int hours, std::string& outIsoUtc) {
  std::string n;
  if (!normalize_iso_utc_seconds(isoUtc, n)) return false;
  SYSTEMTIME st{};
  st.wYear   = (WORD)atoi(n.substr(0, 4).c_str());
  st.wMonth  = (WORD)atoi(n.substr(5, 2).c_str());
  st.wDay    = (WORD)atoi(n.substr(8, 2).c_str());
  st.wHour   = (WORD)atoi(n.substr(11, 2).c_str());
  st.wMinute = (WORD)atoi(n.substr(14, 2).c_str());
  st.wSecond = (WORD)atoi(n.substr(17, 2).c_str());
  FILETIME ft{};
  if (!SystemTimeToFileTime(&st, &ft)) return false;
  ULARGE_INTEGER ui{};
  ui.LowPart = ft.dwLowDateTime;
  ui.HighPart = ft.dwHighDateTime;
  const LONGLONG ticksPerHour = 60LL * 60LL * 10000000LL;
  ui.QuadPart += (LONGLONG)hours * ticksPerHour;
  ft.dwLowDateTime = ui.LowPart;
  ft.dwHighDateTime = ui.HighPart;
  SYSTEMTIME o{};
  if (!FileTimeToSystemTime(&ft, &o)) return false;
  char buf[64];
  sprintf_s(buf, "%04d-%02d-%02dT%02d:%02d:%02dZ", o.wYear, o.wMonth, o.wDay, o.wHour, o.wMinute, o.wSecond);
  outIsoUtc = buf;
  return true;
}

static std::string trim_copy(const std::string& s) {
  size_t b = 0;
  while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
  size_t e = s.size();
  while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
  return s.substr(b, e - b);
}

static bool has_control_chars(const std::string& s) {
  for (unsigned char c : s) {
    if ((c < 0x20 && c != '\t' && c != '\n' && c != '\r') || c == 0x7f) return true;
  }
  return false;
}

static bool valid_text_field(const std::string& v, size_t maxLen, bool allowEmpty = false) {
  if (!allowEmpty && v.empty()) return false;
  if (v.size() > maxLen) return false;
  if (has_control_chars(v)) return false;
  return true;
}

static bool has_markup_chars(const std::string& s) {
  for (unsigned char c : s) {
    if (c == '<' || c == '>' || c == '"' || c == '\'' || c == '`') return true;
  }
  return false;
}

static bool valid_name_field(const std::string& v, size_t maxLen, bool allowEmpty = false) {
  if (!valid_text_field(v, maxLen, allowEmpty)) return false;
  if (has_markup_chars(v)) return false;
  return true;
}

static std::string ascii_lower_copy(const std::string& s) {
  std::string o = s;
  for (char& c : o) c = (char)tolower((unsigned char)c);
  return o;
}

static bool iequals_ascii(const std::string& a, const std::string& b) {
  return ascii_lower_copy(a) == ascii_lower_copy(b);
}

static std::vector<std::string> split_csv_tokens(const std::string& s) {
  std::vector<std::string> out;
  std::string cur;
  for (char ch : s) {
    if (ch == ',') {
      std::string t = trim_copy(cur);
      if (!t.empty()) out.push_back(t);
      cur.clear();
    } else {
      cur.push_back(ch);
    }
  }
  std::string t = trim_copy(cur);
  if (!t.empty()) out.push_back(t);
  return out;
}

static std::string normalize_role(const std::string& role) {
  std::string r = ascii_lower_copy(trim_copy(role));
  if (r == "superadmin" || r == "admin" || r == "operator" || r == "auditor" || r == "readonly" || r == "user") return r;
  return "user";
}

static bool role_can_manage_users(const std::string& role) {
  std::string r = normalize_role(role);
  return (r == "superadmin" || r == "admin");
}

static bool role_can_manage_groups(const std::string& role) {
  std::string r = normalize_role(role);
  return (r == "superadmin" || r == "admin");
}

static bool role_can_operate_agents(const std::string& role) {
  std::string r = normalize_role(role);
  return (r == "superadmin" || r == "admin" || r == "operator");
}

static bool role_can_audit(const std::string& role) {
  std::string r = normalize_role(role);
  return (r == "superadmin" || r == "admin" || r == "auditor");
}

static std::string json_escape(const std::string& s) {
  std::string o;
  o.reserve(s.size() + 8);
  for (unsigned char c : s) {
    switch (c) {
      case '"':  o += "\\\""; break;
      case '\\': o += "\\\\"; break;
      case '\b': o += "\\b"; break;
      case '\f': o += "\\f"; break;
      case '\n': o += "\\n"; break;
      case '\r': o += "\\r"; break;
      case '\t': o += "\\t"; break;
      default:
        if (c < 0x20) {
          char buf[7];
          sprintf_s(buf, "\\u%04x", (unsigned int)c);
          o += buf;
        } else {
          o.push_back((char)c);
        }
    }
  }
  return o;
}

static void runtime_log(const fs::path& dataDir, const std::string& msg) {
  const std::string line = "[" + iso_utc_now() + "] " + msg;
  std::cout << line << "\n" << std::flush;
  BsafeStructuredLog::write_line(
      dataDir / "manager.log",
      BsafeStructuredLog::Level::Info,
      "manager",
      "runtime",
      msg);
}

static std::string gen_request_id() {
  BYTE rnd[8]{};
  // Audit H7: BCryptGenRandom returns NTSTATUS. Discarding it meant a
  // failing RNG (driver fault, low entropy, denial of service against
  // bcryptprimitives) silently produced an all-zero request id, so
  // every correlation log line emitted in that window collided. We
  // surface the failure on stderr and fall back to a high-resolution
  // counter id with a "fallback-" prefix so audit tooling can detect
  // the degraded mode rather than silently trust the all-zero id.
  NTSTATUS st = BCryptGenRandom(nullptr, rnd, sizeof(rnd),
                                BCRYPT_USE_SYSTEM_PREFERRED_RNG);
  std::string idTail;
  if (st >= 0) {
    char hex[32];
    sprintf_s(hex, "%02x%02x%02x%02x%02x%02x%02x%02x", rnd[0], rnd[1], rnd[2],
              rnd[3], rnd[4], rnd[5], rnd[6], rnd[7]);
    idTail.assign(hex);
  } else {
    LARGE_INTEGER ctr{};
    QueryPerformanceCounter(&ctr);
    char hex[40];
    sprintf_s(hex, "fallback-%016llx", (unsigned long long)ctr.QuadPart);
    idTail.assign(hex);
    std::fprintf(stderr,
                 "[manager] gen_request_id: BCryptGenRandom failed status=0x%08lx using fallback id\n",
                 (unsigned long)st);
  }
  return std::string("req-") + iso_utc_now_safe() + "-" + idTail;
}

static void audit_event(const fs::path& dataDir,
                        const std::string& action,
                        const std::string& actor,
                        const std::string& target,
                        const std::string& outcome,
                        const std::string& requestId,
                        const std::string& detail) {
  const std::vector<std::pair<std::string, std::string>> fields = {
      {"action", action},
      {"actor", actor},
      {"target", target},
      {"outcome", outcome},
      {"request_id", requestId},
      {"detail", detail},
  };
  BsafeStructuredLog::write_line(
      dataDir / "audit.log",
      BsafeStructuredLog::Level::Info,
      "manager",
      "audit",
      "audit_event",
      fields);
}

static std::vector<BYTE> read_file_binary(const fs::path& p) {
  std::ifstream f(p, std::ios::binary | std::ios::ate);
  if (!f) return {};
  auto sz = f.tellg();
  f.seekg(0);
  std::vector<BYTE> buf((size_t)sz);
  f.read(reinterpret_cast<char*>(buf.data()), sz);
  return buf;
}

// ---------------------------------------------------------------------------
// Ctrl+C handler
// ---------------------------------------------------------------------------

static std::atomic<bool> g_cancel{false};
static std::atomic<int> g_activeClientHandlers{0};
// Audit HIGH (deferred -> fixed): hard cap on concurrent connection
// handler threads. The accept loop used to spawn an unbounded
// std::thread per accept; a handful of slow-consume peers (or a
// trivial fork-bomb client) could pin our process address space at
// ~1MB stack per detached thread and starve the rest of the box.
// 256 simultaneous handlers is a generous ceiling for a management
// service (and an order of magnitude more than the historical peak
// observed in production); excess accepts get an immediate
// connection close with a runtime_log note rather than being
// silently dropped. Bumping this is a one-line change if telemetry
// ever shows healthy traffic bumping the lid.
static constexpr int kMaxConcurrentClientHandlers = 256;
// Throttle the "rejected accept" log line to once a second so a
// flood does not pin runtime_log on its own mutex.
static std::atomic<long long> g_lastAcceptRejectLogSecond{0};
static std::mutex g_userDbMtx;

static BOOL WINAPI console_handler(DWORD evt) {
  if (evt == CTRL_C_EVENT || evt == CTRL_BREAK_EVENT || evt == CTRL_CLOSE_EVENT) {
    g_cancel.store(true);
    return TRUE;
  }
  return FALSE;
}

// ---------------------------------------------------------------------------
// Windows service (SCM): same binary; StartServiceCtrlDispatcher when launched by SCM
// ---------------------------------------------------------------------------

static const wchar_t kManagerServiceName[] = L"BSAFEManagerService";

struct ManagerRunOptions {
  uint16_t port = 8443;
  std::string bindAddr = "0.0.0.0";
  std::string apiKey;
  fs::path dataDir;
  std::string certFile;
  std::string certKeyFile;
  std::string certPassword;
  bool noTls = false;
  bool service_mode = false;
};

static SERVICE_STATUS_HANDLE g_mgr_svc_status_handle = nullptr;
static SERVICE_STATUS g_mgr_svc_status{};

static void mgr_report_service_status(DWORD state) {
  if (!g_mgr_svc_status_handle) return;
  g_mgr_svc_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
  g_mgr_svc_status.dwCurrentState = state;
  if (state == SERVICE_START_PENDING) {
    g_mgr_svc_status.dwControlsAccepted = 0;
    g_mgr_svc_status.dwWaitHint = 3000;
  } else if (state == SERVICE_RUNNING) {
    g_mgr_svc_status.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
    g_mgr_svc_status.dwWaitHint = 0;
  } else if (state == SERVICE_STOP_PENDING) {
    g_mgr_svc_status.dwControlsAccepted = 0;
    g_mgr_svc_status.dwWaitHint = 10000;
  } else {
    g_mgr_svc_status.dwWaitHint = 0;
  }
  SetServiceStatus(g_mgr_svc_status_handle, &g_mgr_svc_status);
}

static DWORD WINAPI mgr_svc_ctrl_handler_ex(DWORD ctrl, DWORD evtType, LPVOID evData, LPVOID ctx) {
  (void)evtType;
  (void)evData;
  (void)ctx;
  switch (ctrl) {
    case SERVICE_CONTROL_STOP:
    case SERVICE_CONTROL_SHUTDOWN:
      if (g_mgr_svc_status.dwCurrentState != SERVICE_STOP_PENDING &&
          g_mgr_svc_status.dwCurrentState != SERVICE_STOPPED) {
        mgr_report_service_status(SERVICE_STOP_PENDING);
        g_cancel.store(true);
      }
      return NO_ERROR;
    case SERVICE_CONTROL_INTERROGATE:
      SetServiceStatus(g_mgr_svc_status_handle, &g_mgr_svc_status);
      return NO_ERROR;
    default:
      return ERROR_CALL_NOT_IMPLEMENTED;
  }
}

static fs::path manager_default_service_data_dir() {
  wchar_t buf[MAX_PATH];
  DWORD n = GetEnvironmentVariableW(L"PROGRAMDATA", buf, MAX_PATH);
  if (n == 0 || n >= MAX_PATH) return fs::path("C:\\ProgramData") / "BSAFE" / "Manager";
  return fs::path(buf) / "BSAFE" / "Manager";
}

static int run_manager_server(const ManagerRunOptions& opt);

static VOID WINAPI manager_service_main(DWORD /*dwArgc*/, LPWSTR* /*lpszArgv*/) {
  ZeroMemory(&g_mgr_svc_status, sizeof(g_mgr_svc_status));
  g_mgr_svc_status_handle = RegisterServiceCtrlHandlerExW(kManagerServiceName, mgr_svc_ctrl_handler_ex, nullptr);
  if (!g_mgr_svc_status_handle) {
    return;
  }
  mgr_report_service_status(SERVICE_START_PENDING);

  ManagerRunOptions svcOpt;
  svcOpt.port = 8443;
  svcOpt.bindAddr = "0.0.0.0";
  svcOpt.apiKey.clear();
  svcOpt.dataDir = manager_default_service_data_dir();
  svcOpt.certFile.clear();
  svcOpt.certKeyFile.clear();
  svcOpt.certPassword.clear();
  svcOpt.noTls = false;
  svcOpt.service_mode = true;

  const int code = run_manager_server(svcOpt);
  g_mgr_svc_status.dwWin32ExitCode = (code == 0 ? NO_ERROR : ERROR_SERVICE_SPECIFIC_ERROR);
  g_mgr_svc_status.dwServiceSpecificExitCode = (DWORD)(code & 0xFFFFFFFFu);
  mgr_report_service_status(SERVICE_STOPPED);
}

// ---------------------------------------------------------------------------
// Console output (Windows VT sequences when available)
// ---------------------------------------------------------------------------

#ifndef ENABLE_VIRTUAL_TERMINAL_PROCESSING
#define ENABLE_VIRTUAL_TERMINAL_PROCESSING 0x0004
#endif

static bool g_console_vt = false;

static void console_init_styles() {
  HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
  if (h == INVALID_HANDLE_VALUE || h == nullptr) return;
  DWORD mode = 0;
  if (!GetConsoleMode(h, &mode)) return;
  if (SetConsoleMode(h, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING)) g_console_vt = true;
}

static const char* con_reset() { return g_console_vt ? "\033[0m" : ""; }
static const char* con_bold() { return g_console_vt ? "\033[1m" : ""; }
static const char* con_dim() { return g_console_vt ? "\033[2m" : ""; }
static const char* con_cyan() { return g_console_vt ? "\033[96m" : ""; }
static const char* con_green() { return g_console_vt ? "\033[92m" : ""; }
static const char* con_yellow() { return g_console_vt ? "\033[93m" : ""; }

static void print_manager_ready_banner(const std::string& proto, uint16_t port, const std::string& bindAddr,
                                       const fs::path& dataDir, const std::string& apiKey, bool useTls,
                                       const char* version) {
  const std::string bar(72, '=');
  const std::string rule(72, '-');
  std::cout << "\n"
            << con_dim() << bar << con_reset() << "\n\n";
  std::cout << con_bold() << con_cyan() << "  OPEN DASHBOARD (browser)\n"
            << con_reset();
  std::cout << con_bold() << con_green() << "    " << proto << "://localhost:" << port << "/\n"
            << con_reset();
  std::cout << "\n"
            << con_dim() << "  Default login:" << con_reset() << "  admin  " << con_dim() << "/" << con_reset()
            << "  bsafe\n";

  std::cout << "\n"
            << con_bold() << con_yellow() << "  AGENT CONNECTION KEY\n"
            << con_reset();
  std::cout << con_bold() << con_yellow() << "    " << apiKey << "\n"
            << con_reset();
  std::cout << con_dim() << "    (also api_key.txt in data directory)\n"
            << con_reset();

  std::cout << "\n"
            << con_dim() << rule << con_reset() << "\n";
  std::cout << con_dim() << "  BSAFE Management Server v" << version << "  |  listening " << proto << "://"
            << bindAddr << ":" << port << "  |  TLS " << (useTls ? "on" : "off") << "\n"
            << "  Data directory: " << narrow(dataDir.wstring()) << con_reset() << "\n";

  std::cout << "\n"
            << con_bold() << "  Enroll agents" << con_reset() << con_dim() << "  (replace <this-host> with hostname or IP)\n"
            << con_reset();
  std::cout << "    bsafe set-server --server-url " << proto << "://<this-host>:" << port
            << " --api-key <use key above or paste from api_key.txt>\n";
  std::cout << con_dim() << "    Optional: add --repo <path> for a single-repo override (same URL and key).\n"
            << con_reset();

  std::cout << "\n"
            << con_dim() << "  Admin password reset: create empty file  "
            << narrow((dataDir / "RESET_ADMIN_PASSWORD").wstring()) << "\n"
            << bar << "\n"
            << "  Press Ctrl+C to stop.\n"
            << con_reset() << "\n"
            << std::flush;
}

// ---------------------------------------------------------------------------
// RunReport struct + JSON helpers
// ---------------------------------------------------------------------------

struct RunReport {
  std::string operation;
  std::string result;
  std::string machine;
  std::string volume;
  std::string planName;
  std::string planType;
  std::string manifest;
  std::string mode;
  std::string startedUtc;
  std::string finishedUtc;
  uint64_t durationSeconds = 0;
  uint64_t bytesProcessed = 0;
  uint64_t chunksNew = 0;
  uint64_t chunksReused = 0;
  uint64_t chunksOk = 0;
  uint64_t chunksBad = 0;
  uint64_t itemsDeleted = 0;
  uint64_t itemsKept = 0;
  std::string errorMessage;
  std::vector<std::string> warnings;
};

static std::string jget_str(const std::string& j, const char* key) {
  std::string needle = std::string("\"") + key + "\"";
  size_t pos = 0;
  while (pos < j.size()) {
    if (j[pos] == '"') {
      if (j.compare(pos, needle.size(), needle) == 0) {
        size_t colPos = pos + needle.size();
        while (colPos < j.size() && (j[colPos] == ' ' || j[colPos] == '\t')) ++colPos;
        if (colPos < j.size() && j[colPos] == ':') {
          ++colPos;
          while (colPos < j.size() && (j[colPos] == ' ' || j[colPos] == '\t')) ++colPos;
          if (colPos < j.size() && j[colPos] == '"') {
            ++colPos;
            std::string out;
            for (; colPos < j.size(); ++colPos) {
              if (j[colPos] == '\\' && colPos + 1 < j.size()) {
                ++colPos;
                switch (j[colPos]) {
                  case '"': out += '"'; break;
                  case '\\': out += '\\'; break;
                  case 'n': out += '\n'; break;
                  case 'r': out += '\r'; break;
                  case 't': out += '\t'; break;
                  default: out += '\\'; out += j[colPos]; break;
                }
              } else if (j[colPos] == '"') break;
              else out += j[colPos];
            }
            return out;
          }
          return "";
        }
      }
      ++pos;
      while (pos < j.size()) {
        if (j[pos] == '\\') { pos += 2; continue; }
        if (j[pos] == '"') { ++pos; break; }
        ++pos;
      }
    } else {
      ++pos;
    }
  }
  return "";
}

// Replace or insert a JSON string field (refresh agent label/os/version from heartbeat).
static std::string jset_str(const std::string& j, const char* key, const std::string& value) {
  const std::string needle = std::string("\"") + key + "\"";
  const std::string escaped = json_escape(value);
  size_t pos = j.find(needle);
  if (pos != std::string::npos) {
    size_t col = j.find(':', pos + needle.size());
    if (col == std::string::npos) return j;
    size_t vstart = j.find('"', col + 1);
    if (vstart == std::string::npos) return j;
    size_t vend = vstart + 1;
    while (vend < j.size()) {
      if (j[vend] == '\\') { vend += 2; continue; }
      if (j[vend] == '"') break;
      ++vend;
    }
    if (vend >= j.size()) return j;
    return j.substr(0, vstart + 1) + escaped + j.substr(vend);
  }
  size_t end = j.rfind('}');
  if (end == std::string::npos) return j;
  return j.substr(0, end) + ",\"" + key + "\":\"" + escaped + "\"" + j.substr(end);
}

static uint64_t jget_u64(const std::string& j, const char* key) {
  std::string needle = std::string("\"") + key + "\"";
  size_t pos = 0;
  while (pos < j.size()) {
    if (j[pos] == '"') {
      if (j.compare(pos, needle.size(), needle) == 0) {
        size_t colPos = pos + needle.size();
        while (colPos < j.size() && (j[colPos] == ' ' || j[colPos] == '\t')) ++colPos;
        if (colPos < j.size() && j[colPos] == ':') {
          ++colPos;
          while (colPos < j.size() && j[colPos] == ' ') ++colPos;
          uint64_t v = 0;
          while (colPos < j.size() && j[colPos] >= '0' && j[colPos] <= '9') {
            v = v * 10 + (uint64_t)(j[colPos] - '0');
            ++colPos;
          }
          return v;
        }
      }
      ++pos;
      while (pos < j.size()) {
        if (j[pos] == '\\') { pos += 2; continue; }
        if (j[pos] == '"') { ++pos; break; }
        ++pos;
      }
    } else {
      ++pos;
    }
  }
  return 0;
}

static bool jget_bool(const std::string& j, const char* key, bool defaultValue = false) {
  std::string needle = std::string("\"") + key + "\"";
  size_t pos = 0;
  while (pos < j.size()) {
    if (j[pos] == '"') {
      if (j.compare(pos, needle.size(), needle) == 0) {
        size_t colPos = pos + needle.size();
        while (colPos < j.size() && (j[colPos] == ' ' || j[colPos] == '\t')) ++colPos;
        if (colPos < j.size() && j[colPos] == ':') {
          ++colPos;
          while (colPos < j.size() && (j[colPos] == ' ' || j[colPos] == '\t')) ++colPos;
          if (j.compare(colPos, 4, "true") == 0) return true;
          if (j.compare(colPos, 5, "false") == 0) return false;
          if (colPos < j.size() && j[colPos] == '"') {
            ++colPos;
            std::string out;
            while (colPos < j.size() && j[colPos] != '"') out.push_back(j[colPos++]);
            out = ascii_lower_copy(trim_copy(out));
            if (out == "true" || out == "1" || out == "yes") return true;
            if (out == "false" || out == "0" || out == "no") return false;
          }
          if (colPos < j.size() && j[colPos] >= '0' && j[colPos] <= '9') return j[colPos] != '0';
          return defaultValue;
        }
      }
      ++pos;
      while (pos < j.size()) {
        if (j[pos] == '\\') { pos += 2; continue; }
        if (j[pos] == '"') { ++pos; break; }
        ++pos;
      }
    } else {
      ++pos;
    }
  }
  return defaultValue;
}

// Audit W6.3: previously this used a literal substring search for `"key"`,
// which could match inside another JSON string value (e.g. an activity log
// row whose `"description"` mentioned the word "fields"). The new version
// walks the document with a real string-state machine so:
//   * it only matches `"key"` occurrences that appear at structural-token
//     positions (i.e. NOT inside another string value);
//   * it correctly skips JSON escape sequences (\", \\, \uXXXX) inside
//     strings;
//   * the inner brace scan honours strings and escapes too, so `}` inside
//     a string value never closes the object early.
// Returns "{}" when no matching object-valued field exists at the top level.
static std::string jget_object(const std::string& j, const char* key) {
  const std::string keyStr(key);
  size_t i = 0;
  const size_t n = j.size();
  while (i < n) {
    char c = j[i];
    if (c == '"') {
      // Parse this string in place; it may be either a key (followed by ':')
      // or a value. We extract its raw bytes so we can compare to `key` even
      // if the key contains escape sequences.
      size_t strStart = i + 1;
      size_t k = strStart;
      bool keyMatches = (n - k >= keyStr.size()) &&
                        (memcmp(j.data() + k, keyStr.data(), keyStr.size()) == 0) &&
                        (k + keyStr.size() < n) &&
                        (j[k + keyStr.size()] == '"');
      // Skip past the entire string regardless of match (so we don't re-scan
      // its contents and risk matching a substring inside a value).
      while (k < n) {
        char x = j[k];
        if (x == '\\' && k + 1 < n) { k += 2; continue; }
        if (x == '"') { ++k; break; }
        ++k;
      }
      i = k;
      if (!keyMatches) continue;

      // Skip whitespace; expect ':'.
      while (i < n && (j[i] == ' ' || j[i] == '\t' || j[i] == '\r' || j[i] == '\n')) ++i;
      if (i >= n || j[i] != ':') continue;  // not a key:value pair
      ++i;
      while (i < n && (j[i] == ' ' || j[i] == '\t' || j[i] == '\r' || j[i] == '\n')) ++i;
      if (i >= n || j[i] != '{') continue;  // value isn't an object

      // String-aware brace scan to find the matching '}'.
      size_t start = i;
      int depth = 0;
      bool inStr = false;
      while (i < n) {
        char x = j[i];
        if (inStr) {
          if (x == '\\' && i + 1 < n) { i += 2; continue; }
          if (x == '"') inStr = false;
          ++i;
          continue;
        }
        if (x == '"') { inStr = true; ++i; continue; }
        if (x == '{') { ++depth; ++i; continue; }
        if (x == '}') {
          --depth;
          ++i;
          if (depth == 0) return j.substr(start, i - start);
          continue;
        }
        ++i;
      }
      return "{}";  // unterminated object
    }

    // Skip strings inside arrays/objects we don't care about, plus escape any
    // string we encounter at the top level (other than the candidate key
    // handled above).
    ++i;
  }
  return "{}";
}

// Split top-level JSON objects inside a slice (used for "events":[...] payloads).
static std::vector<std::string> split_json_objects_brace_scan(const std::string& json) {
  std::vector<std::string> items;
  int depth = 0;
  size_t start = 0;
  bool inStr = false, esc = false;
  for (size_t i = 0; i < json.size(); ++i) {
    char c = json[i];
    if (esc) {
      esc = false;
      continue;
    }
    if (c == '\\' && inStr) {
      esc = true;
      continue;
    }
    if (c == '"') {
      inStr = !inStr;
      continue;
    }
    if (inStr) continue;
    if (c == '{') {
      if (depth == 0) start = i;
      ++depth;
    } else if (c == '}') {
      --depth;
      if (depth == 0 && start < json.size()) items.push_back(json.substr(start, i - start + 1));
    }
  }
  return items;
}

// Body is either one object or {"events":[ {...}, ... ]}. Returns object JSON strings (max maxEvents).
static std::vector<std::string> agent_log_parse_post_payload(const std::string& body, size_t maxEvents) {
  std::vector<std::string> out;
  std::string b = trim_copy(body);
  if (b.empty() || maxEvents == 0) return out;
  if (b.find("\"events\"") != std::string::npos) {
    size_t ev = b.find("\"events\"");
    size_t lb = b.find('[', ev);
    if (lb == std::string::npos) return out;
    size_t rb = b.rfind(']');
    if (rb == std::string::npos || rb <= lb) return out;
    auto objs = split_json_objects_brace_scan(b.substr(lb + 1, rb - lb - 1));
    for (size_t i = 0; i < objs.size() && out.size() < maxEvents; ++i) out.push_back(std::move(objs[i]));
    return out;
  }
  if (b.size() >= 2 && b.front() == '{') out.push_back(b);
  return out;
}

/** Find internal manager token id for a given app public id in GET /api/account/manager-tokens JSON body. */
static bool portal_json_tokens_find_id_by_app_public_id(const std::string& body, const std::string& appPublicId,
                                                        std::string& idOut) {
  idOut.clear();
  std::string want = trim_copy(appPublicId);
  if (want.empty()) return false;
  const std::string needle = "\"tokens\"";
  size_t p = body.find(needle);
  if (p == std::string::npos) return false;
  p += needle.size();
  while (p < body.size() && (body[p] == ' ' || body[p] == '\t' || body[p] == '\n' || body[p] == '\r')) ++p;
  if (p >= body.size() || body[p] != ':') return false;
  ++p;
  while (p < body.size() && (body[p] == ' ' || body[p] == '\t' || body[p] == '\n' || body[p] == '\r')) ++p;
  if (p >= body.size() || body[p] != '[') return false;
  ++p;
  for (;;) {
    while (p < body.size() && (body[p] == ' ' || body[p] == '\t' || body[p] == '\n' || body[p] == '\r' ||
                                body[p] == ','))
      ++p;
    if (p < body.size() && body[p] == ']') return false;
    if (p >= body.size()) return false;
    if (body[p] != '{') return false;
    size_t objStart = p;
    int depth = 0;
    bool inStr = false;
    size_t i = p;
    bool closed = false;
    for (; i < body.size(); ++i) {
      char c = body[i];
      if (inStr) {
        if (c == '\\') {
          ++i;
          continue;
        }
        if (c == '"') inStr = false;
      } else {
        if (c == '"')
          inStr = true;
        else if (c == '{')
          ++depth;
        else if (c == '}') {
          --depth;
          if (depth == 0) {
            std::string obj = body.substr(objStart, i - objStart + 1);
            if (jget_str(obj, "appPublicId") == want) {
              idOut = jget_str(obj, "id");
              return !idOut.empty();
            }
            p = i + 1;
            closed = true;
            break;
          }
        }
      }
    }
    if (!closed) return false;
  }
}

static RunReport report_from_json(const std::string& j) {
  RunReport r;
  r.operation       = jget_str(j, "operation");
  r.result          = jget_str(j, "result");
  r.machine         = jget_str(j, "machine");
  r.volume          = jget_str(j, "volume");
  r.planName        = jget_str(j, "plan_name");
  r.planType        = jget_str(j, "plan_type");
  r.manifest        = jget_str(j, "manifest");
  r.mode            = jget_str(j, "mode");
  r.startedUtc      = jget_str(j, "started");
  r.finishedUtc     = jget_str(j, "finished");
  r.durationSeconds = jget_u64(j, "duration_seconds");
  r.bytesProcessed  = jget_u64(j, "bytes_processed");
  r.chunksNew       = jget_u64(j, "chunks_new");
  r.chunksReused    = jget_u64(j, "chunks_reused");
  r.chunksOk        = jget_u64(j, "chunks_ok");
  r.chunksBad       = jget_u64(j, "chunks_bad");
  r.itemsDeleted    = jget_u64(j, "items_deleted");
  r.itemsKept       = jget_u64(j, "items_kept");
  r.errorMessage    = jget_str(j, "error");
  return r;
}

// ---------------------------------------------------------------------------
// TLS certificate management
// ---------------------------------------------------------------------------

// Generate a self-signed cert, optionally save as PFX for reuse.
static PCCERT_CONTEXT generate_self_signed_cert(const fs::path& pfxSavePath, const std::wstring& pfxPassword = L"bsafe_internal") {
  // Encode subject name "CN=BSAFE Dashboard"
  std::wstring subject = L"CN=BSAFE Dashboard";
  DWORD encodedSize = 0;
  CertStrToNameW(X509_ASN_ENCODING, subject.c_str(), CERT_X500_NAME_STR, nullptr, nullptr, &encodedSize, nullptr);
  std::vector<BYTE> encodedName(encodedSize);
  CertStrToNameW(X509_ASN_ENCODING, subject.c_str(), CERT_X500_NAME_STR, nullptr, encodedName.data(), &encodedSize, nullptr);

  CERT_NAME_BLOB nameBlob{};
  nameBlob.cbData = encodedSize;
  nameBlob.pbData = encodedName.data();

  // Create an RSA 2048-bit key explicitly via NCrypt.
  // Using NCRYPT_OVERWRITE_KEY_FLAG so re-runs don't fail on existing container.
  NCRYPT_PROV_HANDLE hProv = 0;
  SECURITY_STATUS ss = NCryptOpenStorageProvider(&hProv, MS_KEY_STORAGE_PROVIDER, 0);
  if (ss != 0) {
    std::cerr << "ERROR: NCryptOpenStorageProvider failed: 0x" << std::hex << ss << std::dec << "\n";
    return nullptr;
  }

  NCRYPT_KEY_HANDLE hKey = 0;
  ss = NCryptCreatePersistedKey(hProv, &hKey, BCRYPT_RSA_ALGORITHM,
                                 L"BSAFE_Dashboard_SelfSigned", 0, NCRYPT_OVERWRITE_KEY_FLAG);
  if (ss != 0) {
    std::cerr << "ERROR: NCryptCreatePersistedKey failed: 0x" << std::hex << ss << std::dec << "\n";
    NCryptFreeObject(hProv);
    return nullptr;
  }

  DWORD keyLen = 2048;
  NCryptSetProperty(hKey, NCRYPT_LENGTH_PROPERTY, (PBYTE)&keyLen, sizeof(keyLen), 0);

  // Mark the key as exportable so we can save it to PFX
  DWORD exportPolicy = NCRYPT_ALLOW_EXPORT_FLAG | NCRYPT_ALLOW_PLAINTEXT_EXPORT_FLAG;
  NCryptSetProperty(hKey, NCRYPT_EXPORT_POLICY_PROPERTY, (PBYTE)&exportPolicy, sizeof(exportPolicy), 0);

  ss = NCryptFinalizeKey(hKey, 0);
  if (ss != 0) {
    std::cerr << "ERROR: NCryptFinalizeKey failed: 0x" << std::hex << ss << std::dec << "\n";
    NCryptFreeObject(hKey);
    NCryptFreeObject(hProv);
    return nullptr;
  }

  // Expiry: 10 years from now
  SYSTEMTIME stNow, stExpiry;
  GetSystemTime(&stNow);
  stExpiry = stNow;
  stExpiry.wYear += 10;

  // Algorithm: RSA SHA-256
  CRYPT_ALGORITHM_IDENTIFIER sigAlg{};
  sigAlg.pszObjId = const_cast<LPSTR>(szOID_RSA_SHA256RSA);

  // Generate the self-signed cert using the NCrypt key handle directly
  PCCERT_CONTEXT cert = CertCreateSelfSignCertificate(
      hKey, &nameBlob, 0, nullptr, &sigAlg, &stNow, &stExpiry, nullptr);

  if (!cert) {
    std::cerr << "ERROR: CertCreateSelfSignCertificate failed: " << GetLastError() << "\n";
    NCryptFreeObject(hKey);
    NCryptFreeObject(hProv);
    return nullptr;
  }

  // Associate the NCrypt key with the cert context so SChannel can find the private key
  CRYPT_KEY_PROV_INFO keyProvInfo{};
  keyProvInfo.pwszContainerName = const_cast<LPWSTR>(L"BSAFE_Dashboard_SelfSigned");
  keyProvInfo.pwszProvName = const_cast<LPWSTR>(MS_KEY_STORAGE_PROVIDER);
  keyProvInfo.dwProvType = 0;
  keyProvInfo.dwFlags = 0;
  keyProvInfo.dwKeySpec = 0;
  CertSetCertificateContextProperty(cert, CERT_KEY_PROV_INFO_PROP_ID, 0, &keyProvInfo);

  // Free NCrypt handles (the key is persisted in the provider, cert references it by name)
  NCryptFreeObject(hKey);
  NCryptFreeObject(hProv);

  // Save as PFX for reuse
  if (!pfxSavePath.empty()) {
    HCERTSTORE hStore = CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, 0, nullptr);
    if (hStore) {
      CertAddCertificateContextToStore(hStore, cert, CERT_STORE_ADD_ALWAYS, nullptr);
      CRYPT_DATA_BLOB pfxBlob{};
      if (PFXExportCertStoreEx(hStore, &pfxBlob, pfxPassword.c_str(), nullptr, EXPORT_PRIVATE_KEYS)) {
        pfxBlob.pbData = (BYTE*)LocalAlloc(LPTR, pfxBlob.cbData);
        if (pfxBlob.pbData && PFXExportCertStoreEx(hStore, &pfxBlob, pfxPassword.c_str(), nullptr, EXPORT_PRIVATE_KEYS)) {
          std::error_code ec;
          fs::create_directories(pfxSavePath.parent_path(), ec);
          std::ofstream f(pfxSavePath, std::ios::binary | std::ios::trunc);
          if (f) f.write(reinterpret_cast<char*>(pfxBlob.pbData), pfxBlob.cbData);
        }
        if (pfxBlob.pbData) LocalFree(pfxBlob.pbData);
      }
      CertCloseStore(hStore, 0);
    }
  }

  return cert;
}

static std::wstring load_or_generate_pfx_password(const fs::path& dataDir) {
  fs::path passPath = dataDir / "server.pfxkey";
  {
    std::ifstream f(passPath);
    if (f) {
      std::string s((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
      s.erase(s.find_last_not_of(" \t\r\n") + 1);
      if (s.size() >= 16) return std::wstring(s.begin(), s.end());
    }
  }
  BYTE rnd[24]{};
  // Audit H7: BCryptGenRandom can fail in low-entropy / driver-error
  // states. The original implementation discarded the NTSTATUS, so a
  // failing RNG would have written an all-zero PFX password to disk
  // and used it forever. Fail closed: throw and let the caller (which
  // is on the startup path) abort the manager rather than persist a
  // predictable password.
  NTSTATUS st = BCryptGenRandom(nullptr, rnd, sizeof(rnd),
                                BCRYPT_USE_SYSTEM_PREFERRED_RNG);
  if (st < 0) {
    char msg[160];
    sprintf_s(msg,
              "load_or_generate_pfx_password: BCryptGenRandom failed status=0x%08lx",
              (unsigned long)st);
    throw std::runtime_error(msg);
  }
  char hex[64]{};
  for (int i = 0; i < 24; ++i) sprintf_s(hex + i * 2, 3, "%02x", rnd[i]);
  std::string pw(hex, 48);
  std::error_code ec;
  fs::create_directories(dataDir, ec);
  std::ofstream f(passPath, std::ios::binary | std::ios::trunc);
  if (f) {
    f << pw;
    f.close();
    restrict_credentials_file_acl(passPath);
  }
  return std::wstring(pw.begin(), pw.end());
}

// Load a cached self-signed PFX, or generate a new one.
static PCCERT_CONTEXT load_or_generate_self_signed(const fs::path& dataDir) {
  fs::path pfxPath = dataDir / "server.pfx";
  std::wstring pass = load_or_generate_pfx_password(dataDir);

  // Try loading existing PFX
  auto pfxData = read_file_binary(pfxPath);
  if (!pfxData.empty()) {
    CRYPT_DATA_BLOB blob{};
    blob.cbData = (DWORD)pfxData.size();
    blob.pbData = pfxData.data();
    HCERTSTORE hStore = PFXImportCertStore(&blob, pass.c_str(), CRYPT_EXPORTABLE | PKCS12_ALLOW_OVERWRITE_KEY);
    if (!hStore) hStore = PFXImportCertStore(&blob, L"bsafe_internal", CRYPT_EXPORTABLE | PKCS12_ALLOW_OVERWRITE_KEY);
    if (hStore) {
      PCCERT_CONTEXT cert = CertFindCertificateInStore(hStore, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING,
                                                        0, CERT_FIND_ANY, nullptr, nullptr);
      CertCloseStore(hStore, 0);
      if (cert) {
        std::cout << con_dim() << "  Loaded cached self-signed certificate from server.pfx\n" << con_reset();
        return cert;
      }
    }
  }

  // Generate new with random password
  std::cout << con_dim() << "  Generating self-signed certificate...\n" << con_reset();
  PCCERT_CONTEXT cert = generate_self_signed_cert(pfxPath, pass);
  if (cert) std::cout << con_dim() << "  Self-signed certificate saved to server.pfx\n" << con_reset();
  return cert;
}

// Load a PFX/P12 file.
static PCCERT_CONTEXT load_pfx_cert(const fs::path& pfxPath, const std::wstring& password) {
  auto pfxData = read_file_binary(pfxPath);
  if (pfxData.empty()) {
    std::cerr << "ERROR: Cannot read certificate file: " << narrow(pfxPath.wstring()) << "\n";
    return nullptr;
  }
  CRYPT_DATA_BLOB blob{};
  blob.cbData = (DWORD)pfxData.size();
  blob.pbData = pfxData.data();
  HCERTSTORE hStore = PFXImportCertStore(&blob, password.c_str(), CRYPT_EXPORTABLE);
  if (!hStore) {
    std::cerr << "ERROR: PFXImportCertStore failed (wrong password?): " << GetLastError() << "\n";
    return nullptr;
  }
  PCCERT_CONTEXT cert = CertFindCertificateInStore(hStore, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING,
                                                    0, CERT_FIND_ANY, nullptr, nullptr);
  CertCloseStore(hStore, 0); // safe: cert context is ref-counted independently
  if (!cert) {
    std::cerr << "ERROR: No certificate found in PFX file.\n";
    return nullptr;
  }
  return cert;
}

// Decode a PEM block (strip headers, base64 decode).
static std::vector<BYTE> decode_pem(const std::vector<BYTE>& pem) {
  DWORD derLen = 0;
  if (!CryptStringToBinaryA(reinterpret_cast<const char*>(pem.data()), (DWORD)pem.size(),
                            CRYPT_STRING_BASE64HEADER, nullptr, &derLen, nullptr, nullptr)) {
    return {};
  }
  std::vector<BYTE> der(derLen);
  CryptStringToBinaryA(reinterpret_cast<const char*>(pem.data()), (DWORD)pem.size(),
                        CRYPT_STRING_BASE64HEADER, der.data(), &derLen, nullptr, nullptr);
  der.resize(derLen);
  return der;
}

// Load PEM cert + PEM key, associate and return a cert context.
static PCCERT_CONTEXT load_pem_cert(const fs::path& certPath, const fs::path& keyPath) {
  auto certPem = read_file_binary(certPath);
  auto keyPem = read_file_binary(keyPath);
  if (certPem.empty()) { std::cerr << "ERROR: Cannot read PEM cert: " << narrow(certPath.wstring()) << "\n"; return nullptr; }
  if (keyPem.empty())  { std::cerr << "ERROR: Cannot read PEM key: " << narrow(keyPath.wstring()) << "\n"; return nullptr; }

  // Decode cert PEM to DER
  auto certDer = decode_pem(certPem);
  if (certDer.empty()) { std::cerr << "ERROR: Failed to decode PEM certificate.\n"; return nullptr; }

  // Decode key PEM to DER
  auto keyDer = decode_pem(keyPem);
  if (keyDer.empty()) { std::cerr << "ERROR: Failed to decode PEM key.\n"; return nullptr; }

  // Add cert to a memory store
  HCERTSTORE hStore = CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, 0, nullptr);
  if (!hStore) return nullptr;

  PCCERT_CONTEXT cert = nullptr;
  if (!CertAddEncodedCertificateToStore(hStore, X509_ASN_ENCODING, certDer.data(), (DWORD)certDer.size(),
                                         CERT_STORE_ADD_ALWAYS, &cert)) {
    std::cerr << "ERROR: CertAddEncodedCertificateToStore failed: " << GetLastError() << "\n";
    CertCloseStore(hStore, 0);
    return nullptr;
  }

  // Try decoding the key as PKCS#8 first, then PKCS#1 RSA
  BYTE* keyBlob = nullptr;
  DWORD keyBlobLen = 0;
  bool keyDecoded = false;

  // Try PKCS#8 (-----BEGIN PRIVATE KEY-----)
  CRYPT_PRIVATE_KEY_INFO* pkcs8 = nullptr;
  DWORD pkcs8Len = 0;
  if (CryptDecodeObjectEx(X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, PKCS_PRIVATE_KEY_INFO,
                           keyDer.data(), (DWORD)keyDer.size(),
                           CRYPT_DECODE_ALLOC_FLAG, nullptr, &pkcs8, &pkcs8Len) && pkcs8) {
    // Decode the inner RSA key blob
    if (CryptDecodeObjectEx(X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, CNG_RSA_PRIVATE_KEY_BLOB,
                             pkcs8->PrivateKey.pbData, pkcs8->PrivateKey.cbData,
                             CRYPT_DECODE_ALLOC_FLAG, nullptr, &keyBlob, &keyBlobLen)) {
      keyDecoded = true;
    }
    LocalFree(pkcs8);
  }

  // Try PKCS#1 RSA (-----BEGIN RSA PRIVATE KEY-----)
  if (!keyDecoded) {
    if (CryptDecodeObjectEx(X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, CNG_RSA_PRIVATE_KEY_BLOB,
                             keyDer.data(), (DWORD)keyDer.size(),
                             CRYPT_DECODE_ALLOC_FLAG, nullptr, &keyBlob, &keyBlobLen)) {
      keyDecoded = true;
    }
  }

  if (!keyDecoded) {
    std::cerr << "ERROR: Could not decode PEM private key (expected PKCS#8 or PKCS#1 RSA).\n";
    CertFreeCertificateContext(cert);
    CertCloseStore(hStore, 0);
    return nullptr;
  }

  // Import into CNG
  NCRYPT_PROV_HANDLE hProv = 0;
  NCRYPT_KEY_HANDLE hKey = 0;
  SECURITY_STATUS ss = NCryptOpenStorageProvider(&hProv, MS_KEY_STORAGE_PROVIDER, 0);
  if (ss != 0) {
    std::cerr << "ERROR: NCryptOpenStorageProvider failed: 0x" << std::hex << ss << std::dec << "\n";
    LocalFree(keyBlob);
    CertFreeCertificateContext(cert);
    CertCloseStore(hStore, 0);
    return nullptr;
  }

  ss = NCryptImportKey(hProv, 0, BCRYPT_RSAPRIVATE_BLOB, nullptr, &hKey, keyBlob, keyBlobLen, NCRYPT_OVERWRITE_KEY_FLAG);
  LocalFree(keyBlob);
  if (ss != 0) {
    std::cerr << "ERROR: NCryptImportKey failed: 0x" << std::hex << ss << std::dec << "\n";
    NCryptFreeObject(hProv);
    CertFreeCertificateContext(cert);
    CertCloseStore(hStore, 0);
    return nullptr;
  }

  // Associate the CNG key with the cert context (cert takes ownership of hKey)
  if (!CertSetCertificateContextProperty(cert, CERT_NCRYPT_KEY_HANDLE_PROP_ID, 0, &hKey)) {
    std::cerr << "ERROR: CertSetCertificateContextProperty failed: " << GetLastError() << "\n";
    NCryptFreeObject(hKey);
    NCryptFreeObject(hProv);
    CertFreeCertificateContext(cert);
    CertCloseStore(hStore, 0);
    return nullptr;
  }

  // hKey ownership transferred to cert context via CERT_NCRYPT_KEY_HANDLE_PROP_ID
  NCryptFreeObject(hProv);
  CertCloseStore(hStore, 0);
  return cert;
}

// ---------------------------------------------------------------------------
// SChannel TLS server
// ---------------------------------------------------------------------------
// Implementation follows Microsoft documentation:
//   - Creating an Schannel Security Context
//   - Extra Buffers Returned by Schannel
//   - DecryptMessage (Schannel)
//   - EncryptMessage (Schannel)
// ---------------------------------------------------------------------------

static bool send_all(SOCKET s, const char* buf, int len) {
  int sent = 0;
  while (sent < len) {
    int r = send(s, buf + sent, len - sent, 0);
    if (r <= 0) return false;
    sent += r;
  }
  return true;
}

static void free_out_buffers(SecBufferDesc& desc) {
  for (DWORD i = 0; i < desc.cBuffers; ++i) {
    if (desc.pBuffers[i].pvBuffer) {
      FreeContextBuffer(desc.pBuffers[i].pvBuffer);
      desc.pBuffers[i].pvBuffer = nullptr;
    }
  }
}

struct TlsServer {
  CredHandle cred{};
  bool valid = false;

  bool Init(PCCERT_CONTEXT cert) {
    SCHANNEL_CRED sc{};
    sc.dwVersion = SCHANNEL_CRED_VERSION;
    sc.cCreds = 1;
    sc.paCred = &cert;
    sc.grbitEnabledProtocols = SP_PROT_TLS1_2_SERVER | SP_PROT_TLS1_3_SERVER;
    sc.dwFlags = 0;

    TimeStamp ts;
    SECURITY_STATUS ss = AcquireCredentialsHandleW(
        nullptr, const_cast<SEC_WCHAR*>(UNISP_NAME_W),
        SECPKG_CRED_INBOUND, nullptr, &sc, nullptr, nullptr, &cred, &ts);
    if (ss != SEC_E_OK) {
      std::cerr << "ERROR: AcquireCredentialsHandle failed: 0x"
                << std::hex << ss << std::dec << "\n";
      return false;
    }
    valid = true;
    return true;
  }

  void Cleanup() {
    if (valid) FreeCredentialsHandle(&cred);
    valid = false;
  }
};

struct TlsConn {
  SOCKET sock = INVALID_SOCKET;
  CtxtHandle ctx{};
  SecPkgContext_StreamSizes sizes{};
  bool ctxValid = false;

  // Encrypted data buffer: data lives in [0, encLen). Capacity is enc.size().
  std::vector<BYTE> enc;
  int encLen = 0;

  // Decrypted plaintext buffer waiting to be served to callers.
  std::vector<BYTE> plain;
  int plainOff = 0;

  // Read encrypted data from the socket, appending to enc at encLen.
  // Returns bytes received, or <= 0 on error/close.
  int recvMore() {
    if (enc.size() - encLen < 4096)
      enc.resize(enc.size() + 16384);
    int n = recv(sock, reinterpret_cast<char*>(enc.data()) + encLen,
                 (int)(enc.size() - encLen), 0);
    if (n > 0) encLen += n;
    return n;
  }

  bool Handshake(TlsServer& server) {
    const DWORD ctxReq = ASC_REQ_STREAM | ASC_REQ_ALLOCATE_MEMORY | ASC_REQ_CONFIDENTIALITY;
    DWORD ctxAttr = 0;
    bool firstCall = true;

    enc.resize(16384);
    encLen = 0;

    for (;;) {
      if (g_cancel.load()) return false;

      if (encLen == 0 || firstCall) {
        if (recvMore() <= 0) return false;
      }

      if (firstCall && encLen >= 1 && enc[0] != 0x16) {
        return false;
      }

      SecBuffer inBuf[2];
      inBuf[0].BufferType = SECBUFFER_TOKEN;
      inBuf[0].cbBuffer = (DWORD)encLen;
      inBuf[0].pvBuffer = enc.data();
      inBuf[1].BufferType = SECBUFFER_EMPTY;
      inBuf[1].cbBuffer = 0;
      inBuf[1].pvBuffer = nullptr;
      SecBufferDesc inDesc = {SECBUFFER_VERSION, 2, inBuf};

      SecBuffer outBuf[3];
      outBuf[0].BufferType = SECBUFFER_TOKEN;
      outBuf[0].cbBuffer = 0;
      outBuf[0].pvBuffer = nullptr;
      outBuf[1].BufferType = SECBUFFER_ALERT;
      outBuf[1].cbBuffer = 0;
      outBuf[1].pvBuffer = nullptr;
      outBuf[2].BufferType = SECBUFFER_EMPTY;
      outBuf[2].cbBuffer = 0;
      outBuf[2].pvBuffer = nullptr;
      SecBufferDesc outDesc = {SECBUFFER_VERSION, 3, outBuf};

      SECURITY_STATUS ss = AcceptSecurityContext(
          &server.cred,
          firstCall ? nullptr : &ctx,
          &inDesc, ctxReq, 0,
          firstCall ? &ctx : nullptr,
          &outDesc, &ctxAttr, nullptr);

      if (outBuf[0].cbBuffer > 0 && outBuf[0].pvBuffer) {
        if (!send_all(sock, (const char*)outBuf[0].pvBuffer, (int)outBuf[0].cbBuffer)) {
          free_out_buffers(outDesc);
          return false;
        }
      }
      free_out_buffers(outDesc);

      if (ss == SEC_E_INCOMPLETE_MESSAGE) {
        if (recvMore() <= 0) return false;
        continue;
      }

      if (ss == SEC_E_OK || ss == SEC_I_CONTINUE_NEEDED) {
        firstCall = false;

        if (inBuf[1].BufferType == SECBUFFER_EXTRA && inBuf[1].cbBuffer > 0) {
          int extra = (int)inBuf[1].cbBuffer;
          memmove(enc.data(), enc.data() + encLen - extra, extra);
          encLen = extra;
        } else {
          encLen = 0;
        }

        if (ss == SEC_E_OK) {
          QueryContextAttributes(&ctx, SECPKG_ATTR_STREAM_SIZES, &sizes);
          ctxValid = true;
          return true;
        }
        if (encLen == 0) {
          if (recvMore() <= 0) return false;
        }
        continue;
      }

      if (ss == SEC_I_COMPLETE_AND_CONTINUE || ss == SEC_I_COMPLETE_NEEDED) {
        firstCall = false;
        CompleteAuthToken(&ctx, &outDesc);
        if (ss == SEC_I_COMPLETE_NEEDED) {
          QueryContextAttributes(&ctx, SECPKG_ATTR_STREAM_SIZES, &sizes);
          encLen = 0;
          ctxValid = true;
          return true;
        }
        encLen = 0;
        if (recvMore() <= 0) return false;
        continue;
      }

      {
        // 0x80090327: common benign client probes / browser noise; no log (would spam operators).
        if (ss != (SECURITY_STATUS)0x80090327) {
          std::cerr << "[TLS] Handshake failed: 0x" << std::hex << (unsigned long)ss << std::dec << "\n";
        }
      }
      return false;
    }
  }

  int Recv(char* buf, int len) {
    if (plainOff < (int)plain.size()) {
      int avail = (int)plain.size() - plainOff;
      int n = (std::min)(avail, len);
      memcpy(buf, plain.data() + plainOff, n);
      plainOff += n;
      if (plainOff == (int)plain.size()) {
        plain.clear();
        plainOff = 0;
      }
      return n;
    }

    for (;;) {
      if (encLen > 0) {
        SecBuffer decBuf[4];
        decBuf[0].BufferType = SECBUFFER_DATA;
        decBuf[0].cbBuffer = (DWORD)encLen;
        decBuf[0].pvBuffer = enc.data();
        decBuf[1].BufferType = SECBUFFER_EMPTY;
        decBuf[1].cbBuffer = 0;
        decBuf[1].pvBuffer = nullptr;
        decBuf[2].BufferType = SECBUFFER_EMPTY;
        decBuf[2].cbBuffer = 0;
        decBuf[2].pvBuffer = nullptr;
        decBuf[3].BufferType = SECBUFFER_EMPTY;
        decBuf[3].cbBuffer = 0;
        decBuf[3].pvBuffer = nullptr;
        SecBufferDesc desc = {SECBUFFER_VERSION, 4, decBuf};

        SECURITY_STATUS ss = DecryptMessage(&ctx, &desc, 0, nullptr);

        if (ss == SEC_E_OK) {
          BYTE* data = nullptr;
          DWORD dataLen = 0;
          BYTE* extra = nullptr;
          DWORD extraLen = 0;
          for (int i = 0; i < 4; ++i) {
            if (decBuf[i].BufferType == SECBUFFER_DATA && decBuf[i].cbBuffer > 0) {
              data = (BYTE*)decBuf[i].pvBuffer;
              dataLen = decBuf[i].cbBuffer;
            }
            if (decBuf[i].BufferType == SECBUFFER_EXTRA && decBuf[i].cbBuffer > 0) {
              extra = (BYTE*)decBuf[i].pvBuffer;
              extraLen = decBuf[i].cbBuffer;
            }
          }

          int copyNow = (std::min)((int)dataLen, len);
          if (data && copyNow > 0) memcpy(buf, data, copyNow);
          if (data && (int)dataLen > copyNow) {
            plain.assign(data + copyNow, data + dataLen);
            plainOff = 0;
          }

          if (extra && extraLen > 0) {
            memmove(enc.data(), extra, extraLen);
            encLen = (int)extraLen;
          } else {
            encLen = 0;
          }

          return (copyNow > 0) ? copyNow : 0;
        }

        if (ss == SEC_E_INCOMPLETE_MESSAGE) {
          // Need more encrypted bytes from socket.
        } else if (ss == SEC_I_CONTEXT_EXPIRED) {
          return 0;
        } else {
          return -1;
        }
      }

      if (recvMore() <= 0)
        return (encLen > 0) ? -1 : 0;
    }
  }

  int Send(const char* buf, int len) {
    int totalSent = 0;
    while (totalSent < len) {
      DWORD chunk = (DWORD)(len - totalSent);
      if (sizes.cbMaximumMessage > 0 && chunk > sizes.cbMaximumMessage)
        chunk = sizes.cbMaximumMessage;

      DWORD totalLen = sizes.cbHeader + chunk + sizes.cbTrailer;
      std::vector<BYTE> ioBuf(totalLen);
      memcpy(ioBuf.data() + sizes.cbHeader, buf + totalSent, chunk);

      SecBuffer sBuf[4];
      sBuf[0].BufferType = SECBUFFER_STREAM_HEADER;
      sBuf[0].cbBuffer = sizes.cbHeader;
      sBuf[0].pvBuffer = ioBuf.data();
      sBuf[1].BufferType = SECBUFFER_DATA;
      sBuf[1].cbBuffer = chunk;
      sBuf[1].pvBuffer = ioBuf.data() + sizes.cbHeader;
      sBuf[2].BufferType = SECBUFFER_STREAM_TRAILER;
      sBuf[2].cbBuffer = sizes.cbTrailer;
      sBuf[2].pvBuffer = ioBuf.data() + sizes.cbHeader + chunk;
      sBuf[3].BufferType = SECBUFFER_EMPTY;
      sBuf[3].cbBuffer = 0;
      sBuf[3].pvBuffer = nullptr;
      SecBufferDesc desc = {SECBUFFER_VERSION, 4, sBuf};

      SECURITY_STATUS ss = EncryptMessage(&ctx, 0, &desc, 0);
      if (ss != SEC_E_OK) return -1;

      DWORD wireLen = sBuf[0].cbBuffer + sBuf[1].cbBuffer + sBuf[2].cbBuffer;
      if (!send_all(sock, (const char*)ioBuf.data(), (int)wireLen)) return -1;
      totalSent += (int)chunk;
    }
    return len;
  }

  void Close() {
    if (ctxValid) {
      DeleteSecurityContext(&ctx);
      ctxValid = false;
    }
  }
};

struct Connection {
  SOCKET sock = INVALID_SOCKET;
  TlsConn* tls = nullptr;

  int Recv(char* buf, int len) {
    if (tls) return tls->Recv(buf, len);
    return recv(sock, buf, len, 0);
  }
  int Send(const char* buf, int len) {
    if (tls) return tls->Send(buf, len);
    return send(sock, buf, len, 0);
  }
};

// Locate the exe's own directory (cached)
static const fs::path& get_exe_dir() {
  static fs::path dir = []() -> fs::path {
    wchar_t buf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return fs::path(buf).parent_path();
  }();
  return dir;
}

// Try to read a file from disk, returning contents or empty string
static std::string try_read_file(const fs::path& p) {
  std::error_code ec;
  fs::path resolved = fs::weakly_canonical(p, ec);
  if (ec) resolved = p;
  if (!fs::exists(resolved, ec)) return {};
  std::ifstream f(resolved, std::ios::binary);
  if (!f) return {};
  return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// Build list of candidate paths for a static file
static std::vector<fs::path> static_file_candidates(const fs::path& dataDir, const std::string& name) {
  const auto& exeDir = get_exe_dir();
  return {
    dataDir / name,
    dataDir / "static" / name,
    exeDir / "static" / name,
    exeDir / ".." / ".." / "static" / name,
    fs::current_path() / "bsafe_manager" / "static" / name,
  };
}

static std::string load_static_file_prefer_datadir(const fs::path& dataDir, const std::string& name, const std::string& fallback) {
  auto candidates = static_file_candidates(dataDir, name);
  for (const auto& p : candidates) {
    std::string content = try_read_file(p);
    if (!content.empty()) return content;
  }
  // Fall back to the text copy compiled into the binary via
  // embedded_static.h (raw string literals).
  const std::string& embedded = get_embedded_static(name);
  if (!embedded.empty()) return embedded;
  // Last resort: binary RT_RCDATA copy (banner, hero, etc).
  // load_embedded_binary returns an empty string for keys it does
  // not own, so the chain naturally falls through to the
  // `fallback` argument.
  std::string bin = bsafe::manager::load_embedded_binary(name);
  if (!bin.empty()) return bin;
  return fallback;
}

static const std::string kDashboardHtmlFallback =
  "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>BSAFE Dashboard</title></head><body>Dashboard HTML file missing.</body></html>\n";
static const std::string kLoginHtmlFallback =
  "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>BSAFE - Login</title></head><body>Login HTML file missing.</body></html>\n";

// ---------------------------------------------------------------------------
// Dashboard and login UI: prefer files under <data-dir>/static/ or next to the exe (see static_file_candidates).
// Fallback: compiled-in copy from embedded_static.h (regenerate with bsafe_manager/generate_embedded.ps1 before build).
// Text assets: login.html, js/login.js, dashboard.html, css/manager.css, js/manager.js; images: banner, hero tile.
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// HTTP parsing (uses Connection abstraction)
// ---------------------------------------------------------------------------

struct HttpRequest {
  std::string method;
  std::string path;
  std::string rawTarget;
  std::string peerIp;
  std::unordered_map<std::string, std::string> headers;
  std::string body;
};

struct HttpResponse {
  int status = 200;
  std::string statusText = "OK";
  std::string contentType = "text/html; charset=utf-8";
  std::string body;
  std::vector<std::string> extraHeaders;
};

static const size_t kMaxLineLen = 8192;

static bool conn_recv_line(Connection& c, std::string& line, int timeout_ms = 10000) {
  line.clear();
  char ch;
  DWORD t = (DWORD)timeout_ms;
  setsockopt(c.sock, SOL_SOCKET, SO_RCVTIMEO, (const char*)&t, sizeof(t));
  while (true) {
    int n = c.Recv(&ch, 1);
    if (n <= 0) return !line.empty();
    if (ch == '\n') return true;
    if (ch != '\r') {
      if (line.size() >= kMaxLineLen) return false;
      line += ch;
    }
  }
}

static bool conn_recv_exact(Connection& c, std::string& buf, size_t count) {
  buf.resize(count);
  size_t got = 0;
  while (got < count) {
    int n = c.Recv(&buf[got], (int)(count - got));
    if (n <= 0) return false;
    got += n;
  }
  return true;
}

static HttpRequest parse_request(Connection& c) {
  HttpRequest req;
  std::string requestLine;
  if (!conn_recv_line(c, requestLine)) return req;

  size_t sp1 = requestLine.find(' ');
  size_t sp2 = requestLine.find(' ', sp1 + 1);
  if (sp1 == std::string::npos) return req;
  req.method = requestLine.substr(0, sp1);
  if (sp2 != std::string::npos) req.path = requestLine.substr(sp1 + 1, sp2 - sp1 - 1);
  else req.path = requestLine.substr(sp1 + 1);
  req.rawTarget = req.path;

  // Normalize path for routing: strip query string, ensure leading slash, lowercase
  size_t q = req.path.find('?');
  if (q != std::string::npos) req.path.resize(q);
  while (!req.path.empty() && req.path[0] == ' ') req.path.erase(0, 1);
  if (req.path.empty() || req.path[0] != '/') req.path = "/" + req.path;
  for (char& ch : req.path) ch = (char)tolower((unsigned char)ch);

  std::string hdr;
  int hdrCount = 0;
  while (conn_recv_line(c, hdr) && !hdr.empty()) {
    if (++hdrCount > 100) return req;
    size_t colon = hdr.find(':');
    if (colon == std::string::npos) continue;
    std::string key = hdr.substr(0, colon);
    std::string val = hdr.substr(colon + 1);
    while (!val.empty() && val[0] == ' ') val.erase(val.begin());
    for (char& ch : key) ch = (char)tolower((unsigned char)ch);
    req.headers[key] = val;
  }

  auto it = req.headers.find("content-length");
  if (it != req.headers.end()) {
    size_t len = 0;
    try { len = std::stoull(it->second); } catch (...) {}
    if (len > 0 && len < 10 * 1024 * 1024) {
      conn_recv_exact(c, req.body, len);
    }
  }
  return req;
}

static void send_response(Connection& c, const HttpResponse& resp) {
  bool hasCustomCache = false;
  for (const auto& h : resp.extraHeaders) {
    if (h.size() > 13 && (h[0] == 'C' || h[0] == 'c') && h.compare(0, 14, "Cache-Control:") == 0) {
      hasCustomCache = true;
      break;
    }
  }
  std::ostringstream o;
  o << "HTTP/1.1 " << resp.status << " " << resp.statusText << "\r\n";
  o << "Content-Type: " << resp.contentType << "\r\n";
  o << "Content-Length: " << resp.body.size() << "\r\n";
  o << "Access-Control-Allow-Headers: X-Api-Key, Content-Type\r\n";
  o << "Access-Control-Allow-Methods: GET, POST, DELETE, OPTIONS\r\n";
  o << "X-Content-Type-Options: nosniff\r\n";
  o << "X-Frame-Options: DENY\r\n";
  o << "Referrer-Policy: strict-origin-when-cross-origin\r\n";
  o << "Content-Security-Policy: default-src 'self'; script-src 'self'; script-src-attr 'unsafe-inline'; style-src 'self' 'unsafe-inline'; img-src 'self' data:; font-src 'self'; connect-src 'self'; frame-ancestors 'none'\r\n";
  if (!hasCustomCache) o << "Cache-Control: no-store\r\n";
  o << "Connection: close\r\n";
  for (const auto& h : resp.extraHeaders) o << h << "\r\n";
  o << "\r\n";
  std::string header = o.str();
  c.Send(header.data(), (int)header.size());
  if (!resp.body.empty()) {
    c.Send(resp.body.data(), (int)resp.body.size());
  }
}

// ---------------------------------------------------------------------------
// WebSocket protocol (RFC 6455)
// ---------------------------------------------------------------------------

enum WsOpcode : uint8_t { WS_CONTINUATION=0, WS_TEXT=1, WS_BINARY=2, WS_CLOSE=8, WS_PING=9, WS_PONG=10 };

struct WsFrame {
  WsOpcode opcode = WS_TEXT;
  std::string payload;
  bool fin = true;
};

static bool ws_recv_exact(Connection& c, uint8_t* buf, size_t count) {
  size_t got = 0;
  while (got < count) {
    int n = c.Recv((char*)buf + got, (int)(count - got));
    if (n <= 0) return false;
    got += n;
  }
  return true;
}

static bool ws_read_frame(Connection& c, WsFrame& f) {
  uint8_t hdr[2];
  if (!ws_recv_exact(c, hdr, 2)) return false;
  f.fin = (hdr[0] & 0x80) != 0;
  f.opcode = (WsOpcode)(hdr[0] & 0x0F);
  bool masked = (hdr[1] & 0x80) != 0;
  uint64_t len = hdr[1] & 0x7F;
  if (len == 126) {
    uint8_t ext[2];
    if (!ws_recv_exact(c, ext, 2)) return false;
    len = ((uint64_t)ext[0] << 8) | ext[1];
  } else if (len == 127) {
    uint8_t ext[8];
    if (!ws_recv_exact(c, ext, 8)) return false;
    len = 0;
    for (int i = 0; i < 8; ++i) len = (len << 8) | ext[i];
  }
  if (len > 1024 * 1024) return false; // 1 MB limit
  uint8_t mask[4] = {};
  if (masked) {
    if (!ws_recv_exact(c, mask, 4)) return false;
  }
  f.payload.resize((size_t)len);
  if (len > 0) {
    if (!ws_recv_exact(c, (uint8_t*)f.payload.data(), (size_t)len)) return false;
    if (masked) {
      for (size_t i = 0; i < (size_t)len; ++i)
        f.payload[i] ^= mask[i & 3];
    }
  }
  return true;
}

static bool ws_send_frame(Connection& c, WsOpcode op, const std::string& payload) {
  size_t len = payload.size();
  uint8_t hdr[10];
  int hdrLen = 0;
  hdr[0] = 0x80 | (uint8_t)op; // FIN + opcode
  if (len < 126) {
    hdr[1] = (uint8_t)len;
    hdrLen = 2;
  } else if (len < 65536) {
    hdr[1] = 126;
    hdr[2] = (uint8_t)(len >> 8);
    hdr[3] = (uint8_t)(len & 0xFF);
    hdrLen = 4;
  } else {
    hdr[1] = 127;
    for (int i = 0; i < 8; ++i) hdr[2 + i] = (uint8_t)(len >> (56 - 8 * i));
    hdrLen = 10;
  }
  if (c.Send((const char*)hdr, hdrLen) <= 0) return false;
  if (len > 0 && c.Send(payload.data(), (int)len) <= 0) return false;
  return true;
}

static std::string ws_compute_accept_key(const std::string& clientKey) {
  const std::string magic = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
  std::string combined = clientKey + magic;
  BCRYPT_ALG_HANDLE hAlg = nullptr;
  BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA1_ALGORITHM, nullptr, 0);
  BCRYPT_HASH_HANDLE hHash = nullptr;
  BCryptCreateHash(hAlg, &hHash, nullptr, 0, nullptr, 0, 0);
  BCryptHashData(hHash, (PUCHAR)combined.data(), (ULONG)combined.size(), 0);
  uint8_t digest[20];
  BCryptFinishHash(hHash, digest, 20, 0);
  BCryptDestroyHash(hHash);
  BCryptCloseAlgorithmProvider(hAlg, 0);
  DWORD b64Len = 0;
  CryptBinaryToStringA(digest, 20, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, nullptr, &b64Len);
  std::string b64(b64Len, '\0');
  CryptBinaryToStringA(digest, 20, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, &b64[0], &b64Len);
  b64.resize(b64Len);
  return b64;
}

// ---------------------------------------------------------------------------
// WebSocket connected-client registry
// ---------------------------------------------------------------------------

struct WsClient {
  std::string machine;
  Connection* conn = nullptr;
  std::mutex sendMtx;
  std::mutex cvMtx;
  std::condition_variable cv;
  std::queue<std::string> outbox;
  std::atomic<bool> alive{true};
};

static std::mutex g_wsClientsMtx;
static std::unordered_map<std::string, std::shared_ptr<WsClient>> g_wsClients;

static void ws_register_client(const std::string& machine, std::shared_ptr<WsClient> client) {
  std::lock_guard<std::mutex> lock(g_wsClientsMtx);
  auto it = g_wsClients.find(machine);
  if (it != g_wsClients.end()) it->second->alive.store(false);
  g_wsClients[machine] = client;
}

static void ws_unregister_client(const std::string& machine, const std::shared_ptr<WsClient>& client) {
  std::lock_guard<std::mutex> lock(g_wsClientsMtx);
  auto it = g_wsClients.find(machine);
  if (it != g_wsClients.end() && it->second == client) g_wsClients.erase(it);
}

// True if an agent has an active /ws/agent connection (case-insensitive machine id).
static bool machine_has_agent_websocket(const std::string& machine) {
  if (machine.empty()) return false;
  std::lock_guard<std::mutex> lock(g_wsClientsMtx);
  for (const auto& kv : g_wsClients) {
    if (iequals_ascii(kv.first, machine)) return true;
  }
  return false;
}

// Mask sensitive JSON string fields in-place.  Replaces the value of any
// key matching the list with "********".  Only handles simple "key":"value"
// patterns (not nested objects or arrays).
// Audit H6: keep this list in sync with anything a bsafe service can put on
// the wire. The agent enrollment/pairing flow round-trips `pairingSecret`,
// the OAuth helper sends `clientSecret` / `oauthClientSecret`, and the
// portal-style sign-in path forwards `refreshToken` / `idToken`. Missing
// names here meant those values were broadcast to dashboard subscribers
// and persisted in audit forwarding paths in clear text.
//
// Match is case-insensitive (see secret_field_match) so we only need to
// list one canonical spelling per casing family, but we explicitly list
// the snake_case + camelCase variants we have actually observed because
// the comparator requires exact length match (any future fuzzy matcher
// must preserve that contract or risk masking unrelated keys).
static const char* kSecretFieldNames[] = {
  "smtpPassword", "password", "unc_password", "secret", "apiKey", "api_key",
  "token", "licenseKey", "license_key", "credential", "portalJwt", "managerKey",
  "accessKey", "access_key", "authToken", "auth_token",
  "agent_token",
  "pairingSecret", "pairing_secret",
  "oauthClientSecret", "oauth_client_secret", "clientSecret", "client_secret",
  "refreshToken", "refresh_token", "idToken", "id_token",
  "sessionCookie", "session_cookie",
  "privateKey", "private_key",
  nullptr
};

// SECURITY (D8): JSON-aware secret redaction.
//
// The previous implementation walked the raw payload looking for a literal
// `"key":"` substring. That had several escape hatches an attacker could
// abuse to leak credentials past the dashboard or audit log:
//   * any non-string value (number/null/object/array) was never masked, so
//     `"password": 1234` survived intact;
//   * a benign value containing the magic substring (e.g.
//     `"summary":"saw \"password\":\"shh\" in input"`) was double-masked or
//     mangled;
//   * keys that legitimately ended with the secret name as a suffix
//     (e.g. `not_a_password`) were not actually matched, but tooling that
//     adds whitespace between key and `:` defeated the matcher entirely;
//   * a payload that wrapped its body inside an extra string layer (the
//     manager forwards agent payloads verbatim into a `"payload":...`
//     broadcast) hid the inner secrets from the substring scan.
//
// This rewrite walks the JSON token stream, so it understands nesting,
// escaped quotes, and any value type. Keys that match kSecretFieldNames
// (case-insensitively) have their entire value replaced with the literal
// string "********", regardless of whether that value is a string, number,
// boolean, null, object or array.
namespace {
bool secret_field_match(const std::string& key) {
  for (int i = 0; kSecretFieldNames[i]; ++i) {
    const char* a = kSecretFieldNames[i];
    if (key.size() != strlen(a)) continue;
    bool eq = true;
    for (size_t j = 0; j < key.size(); ++j) {
      char c1 = (char)tolower((unsigned char)key[j]);
      char c2 = (char)tolower((unsigned char)a[j]);
      if (c1 != c2) { eq = false; break; }
    }
    if (eq) return true;
  }
  return false;
}

void skip_ws(const std::string& s, size_t& i) {
  while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) ++i;
}

// Reads a JSON string starting at s[i] (s[i] must be '"'). Advances i to one
// past the closing quote. Returns the unescaped string (only used for keys).
bool read_json_string(const std::string& s, size_t& i, std::string& out) {
  if (i >= s.size() || s[i] != '"') return false;
  ++i;
  out.clear();
  while (i < s.size()) {
    char c = s[i];
    if (c == '"') { ++i; return true; }
    if (c == '\\' && i + 1 < s.size()) {
      char n = s[i + 1];
      switch (n) {
        case '"':  out.push_back('"');  i += 2; continue;
        case '\\': out.push_back('\\'); i += 2; continue;
        case '/':  out.push_back('/');  i += 2; continue;
        case 'b':  out.push_back('\b'); i += 2; continue;
        case 'f':  out.push_back('\f'); i += 2; continue;
        case 'n':  out.push_back('\n'); i += 2; continue;
        case 'r':  out.push_back('\r'); i += 2; continue;
        case 't':  out.push_back('\t'); i += 2; continue;
        case 'u':
          // pass through verbatim, key matching only looks at ASCII-ish names
          out.push_back(c); out.push_back(n);
          if (i + 5 < s.size()) { out.append(s, i + 2, 4); i += 6; }
          else i = s.size();
          continue;
        default: out.push_back(n); i += 2; continue;
      }
    }
    out.push_back(c);
    ++i;
  }
  return false;  // unterminated
}

// Skip a JSON value (any type) starting at s[i]; advance i past it. Returns
// false on malformed input (caller falls back to raw output).
bool skip_json_value(const std::string& s, size_t& i) {
  skip_ws(s, i);
  if (i >= s.size()) return false;
  char c = s[i];
  if (c == '"') {
    std::string tmp;
    return read_json_string(s, i, tmp);
  }
  if (c == '{' || c == '[') {
    char open = c, close = (c == '{') ? '}' : ']';
    int depth = 0;
    while (i < s.size()) {
      char ch = s[i];
      if (ch == '"') {
        std::string tmp;
        if (!read_json_string(s, i, tmp)) return false;
        continue;
      }
      if (ch == open) ++depth;
      else if (ch == close) { --depth; ++i; if (depth == 0) return true; continue; }
      ++i;
    }
    return false;
  }
  // number / true / false / null
  while (i < s.size()) {
    char ch = s[i];
    if (ch == ',' || ch == '}' || ch == ']' || ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') return true;
    ++i;
  }
  return true;
}

bool mask_walk(const std::string& s, size_t& i, std::string& out);

bool mask_value(const std::string& s, size_t& i, std::string& out, bool redact) {
  skip_ws(s, i);
  if (i >= s.size()) return false;
  char c = s[i];
  if (redact) {
    size_t before = i;
    if (!skip_json_value(s, i)) return false;
    (void)before;
    out.append("\"********\"");
    return true;
  }
  if (c == '{' || c == '[') return mask_walk(s, i, out);
  if (c == '"') {
    size_t start = i;
    std::string tmp;
    if (!read_json_string(s, i, tmp)) return false;
    out.append(s, start, i - start);
    return true;
  }
  size_t start = i;
  if (!skip_json_value(s, i)) return false;
  out.append(s, start, i - start);
  return true;
}

bool mask_walk(const std::string& s, size_t& i, std::string& out) {
  skip_ws(s, i);
  if (i >= s.size()) return false;
  char c = s[i];
  if (c == '{') {
    out.push_back('{');
    ++i;
    skip_ws(s, i);
    if (i < s.size() && s[i] == '}') { out.push_back('}'); ++i; return true; }
    bool first = true;
    while (i < s.size()) {
      skip_ws(s, i);
      if (i >= s.size() || s[i] != '"') return false;
      size_t keyStart = i;
      std::string key;
      if (!read_json_string(s, i, key)) return false;
      out.append(s, keyStart, i - keyStart);  // verbatim quoted key
      skip_ws(s, i);
      if (i >= s.size() || s[i] != ':') return false;
      out.push_back(':');
      ++i;
      bool redact = secret_field_match(key);
      if (!mask_value(s, i, out, redact)) return false;
      skip_ws(s, i);
      if (i < s.size() && s[i] == ',') { out.push_back(','); ++i; first = false; continue; }
      break;
    }
    skip_ws(s, i);
    if (i < s.size() && s[i] == '}') { out.push_back('}'); ++i; return true; }
    (void)first;
    return false;
  }
  if (c == '[') {
    out.push_back('[');
    ++i;
    skip_ws(s, i);
    if (i < s.size() && s[i] == ']') { out.push_back(']'); ++i; return true; }
    while (i < s.size()) {
      if (!mask_value(s, i, out, /*redact=*/false)) return false;
      skip_ws(s, i);
      if (i < s.size() && s[i] == ',') { out.push_back(','); ++i; continue; }
      break;
    }
    skip_ws(s, i);
    if (i < s.size() && s[i] == ']') { out.push_back(']'); ++i; return true; }
    return false;
  }
  return mask_value(s, i, out, /*redact=*/false);
}
}  // namespace

static std::string mask_secret_fields(const std::string& json) {
  if (json.empty()) return json;
  std::string out;
  out.reserve(json.size() + 16);
  size_t i = 0;
  if (mask_walk(json, i, out)) return out;
  // Malformed JSON: fall back to a paranoid blanket redaction of any
  // recognised secret field name so we never leak in the failure path.
  std::string fallback = json;
  for (int si = 0; kSecretFieldNames[si]; ++si) {
    std::string needle = std::string("\"") + kSecretFieldNames[si] + "\"";
    size_t pos = 0;
    while ((pos = fallback.find(needle, pos)) != std::string::npos) {
      size_t after = pos + needle.size();
      // Consume optional whitespace and a colon.
      while (after < fallback.size() && (fallback[after] == ' ' || fallback[after] == '\t')) ++after;
      if (after >= fallback.size() || fallback[after] != ':') { pos = after; continue; }
      ++after;
      while (after < fallback.size() && (fallback[after] == ' ' || fallback[after] == '\t')) ++after;
      // Bound the redaction to the next comma / closing brace at the same depth.
      size_t end = after;
      int depth = 0;
      bool inStr = false;
      bool esc = false;
      while (end < fallback.size()) {
        char c = fallback[end];
        if (inStr) {
          if (esc) { esc = false; }
          else if (c == '\\') esc = true;
          else if (c == '"') inStr = false;
          ++end; continue;
        }
        if (c == '"') { inStr = true; ++end; continue; }
        if (c == '{' || c == '[') { ++depth; ++end; continue; }
        if (c == '}' || c == ']') {
          if (depth == 0) break;
          --depth; ++end; continue;
        }
        if (c == ',' && depth == 0) break;
        ++end;
      }
      fallback.replace(after, end - after, "\"********\"");
      pos = after + 10;
    }
  }
  return fallback;
}

static constexpr size_t kWsOutboxLimit = 256;

// UX (E3): dashboard reconnect resync ring buffer.
// The manager assigns a monotonically increasing sequence number to every
// broadcast it sends out via dash_broadcast_for_machine and keeps the most
// recent kDashRingCapacity events in memory. When a dashboard WebSocket
// reconnects after a hiccup, the JS client sends {type:"resume",last_seq:N}
// and we replay every event with seq > N (filtered by the user's machine
// scope, exactly like the live broadcast). If N is older than the oldest
// event we still have, we tell the client to do a full /api/* refresh
// instead. This eliminates the "missed event between disconnect and
// reconnect" gap that previously left dashboards rendering stale state.
static constexpr size_t kDashRingCapacity = 2048;
struct DashRingEntry {
  uint64_t seq = 0;
  std::string machine;   // machine the event pertains to (for scope filter)
  std::string body;      // ready-to-send JSON (already wrapped with "seq":N)
};
static std::mutex g_dashRingMtx;
static std::deque<DashRingEntry> g_dashRing;
static std::atomic<uint64_t> g_dashSeq{0};

static uint64_t dash_next_seq() { return g_dashSeq.fetch_add(1) + 1; }

// Returns body with a "seq":N field injected immediately after the leading '{'.
static std::string dash_wrap_seq(uint64_t seq, const std::string& body) {
  if (body.empty() || body.front() != '{') return body;  // not an object; pass through
  std::string out;
  out.reserve(body.size() + 32);
  out.push_back('{');
  out.append("\"seq\":").append(std::to_string((unsigned long long)seq));
  if (body.size() > 1 && body[1] != '}') out.push_back(',');
  out.append(body, 1, body.size() - 1);
  return out;
}

static void dash_ring_record(uint64_t seq, const std::string& machine, const std::string& bodyWithSeq) {
  std::lock_guard<std::mutex> lock(g_dashRingMtx);
  if (g_dashRing.size() >= kDashRingCapacity) g_dashRing.pop_front();
  g_dashRing.push_back({ seq, machine, bodyWithSeq });
}

// Audit W6.4: the allowlist now lives in `bsafe_service_common/ipc_verbs.h`
// so the manager and the agent literally compile from the same array. Add or
// remove a verb in one place and both sides pick it up the next build.
static bool is_allowed_ipc_verb(const std::string& verb) {
  return BsafeIpcVerbs::IsAllowed(std::string_view(verb));
}

// Per-IP REST rate limiter: sliding window, max requests per second
struct IpRateLimiter {
  struct Entry { std::chrono::steady_clock::time_point windowStart; int count = 0; };
  std::mutex mtx;
  std::unordered_map<std::string, Entry> counters;
  int maxPerSec = 50;

  bool allow(const std::string& ip) {
    std::lock_guard<std::mutex> lock(mtx);
    auto now = std::chrono::steady_clock::now();
    auto& e = counters[ip];
    if (std::chrono::duration_cast<std::chrono::seconds>(now - e.windowStart).count() >= 1) {
      e.windowStart = now;
      e.count = 1;
      return true;
    }
    e.count++;
    return e.count <= maxPerSec;
  }

  void prune() {
    std::lock_guard<std::mutex> lock(mtx);
    auto now = std::chrono::steady_clock::now();
    for (auto it = counters.begin(); it != counters.end(); ) {
      if (std::chrono::duration_cast<std::chrono::seconds>(now - it->second.windowStart).count() > 60)
        it = counters.erase(it);
      else ++it;
    }
  }
};
static IpRateLimiter g_restRateLimiter;

// ---------------------------------------------------------------------------
// Browser/dashboard WebSocket client registry
// ---------------------------------------------------------------------------
struct ServerState;  // full definition later; needed for scoped dashboard broadcast

struct DashClient {
  std::string id;
  std::string username;
  std::string role;
  Connection* conn = nullptr;
  std::mutex sendMtx;
  std::mutex outboxMtx;
  std::queue<std::string> outbox;
  std::atomic<bool> alive{true};
  std::mutex subMtx;
  std::unordered_set<std::string> subscribedMachines;
};

static std::mutex g_dashClientsMtx;
static std::unordered_map<std::string, std::shared_ptr<DashClient>> g_dashClients;

static void dash_register_client(const std::string& id, std::shared_ptr<DashClient> client) {
  std::lock_guard<std::mutex> lock(g_dashClientsMtx);
  g_dashClients[id] = client;
}

static void dash_unregister_client(const std::string& id, const std::shared_ptr<DashClient>& client) {
  std::lock_guard<std::mutex> lock(g_dashClientsMtx);
  auto it = g_dashClients.find(id);
  if (it != g_dashClients.end() && it->second == client) g_dashClients.erase(it);
}

static void dash_push(const std::shared_ptr<DashClient>& client, const std::string& json) {
  std::lock_guard<std::mutex> lock(client->outboxMtx);
  if (client->outbox.size() >= kWsOutboxLimit) {
    // UX (E2): instead of silently dropping the connection (which left the
    // dashboard rendering stale data until the next page refresh), drop the
    // backlog and inject a single "resync" frame. The dashboard JS treats
    // this as a hint to call its full /api/* refresh endpoints, so the user
    // sees a brief "Reconnecting..." flash but ends up consistent with the
    // server. We keep the connection alive so subsequent live events are
    // delivered immediately after the resync.
    std::queue<std::string> empty;
    std::swap(client->outbox, empty);
    // E3: carry the current sequence number so the client can re-anchor its
    // resume cursor to "now" instead of replaying the (already-discarded)
    // backlog from its old cursor on the next reconnect.
    client->outbox.push(
      "{\"type\":\"resync\",\"reason\":\"outbox_overflow\",\"limit\":" +
      std::to_string((unsigned long long)kWsOutboxLimit) +
      ",\"current_seq\":" + std::to_string((unsigned long long)g_dashSeq.load()) + "}");
    return;
  }
  client->outbox.push(json);
}

static void dash_broadcast_for_machine(ServerState& st, const std::string& machine, const std::string& json);

// Pending IPC query infrastructure: Manager sends a query to an agent over WS
// and blocks until the query_result arrives (or timeout). Also supports async
// forwarding to a DashClient.
struct PendingQuery {
  std::mutex mtx;
  std::condition_variable cv;
  bool ready = false;
  std::string result;
  std::string dashClientId;
  std::string browserReqId;
};
static std::mutex g_pendingQueryMtx;
static std::unordered_map<std::string, std::shared_ptr<PendingQuery>> g_pendingQueries;

// Pending IPC-over-command-queue queries: used when an agent has no WebSocket
// but the dashboard still wants synchronous IPC results.  The command result
// handler signals the condition variable when the agent posts back.
struct PendingIpcCmd {
  std::mutex mtx;
  std::condition_variable cv;
  bool ready = false;
  std::string result;
};
static std::mutex g_pendingIpcCmdMtx;
static std::unordered_map<std::string, std::shared_ptr<PendingIpcCmd>> g_pendingIpcCmds;

// Returns true if the message was enqueued for an alive WS client; false if
// no live agent is connected for `machine` or the outbox was already full
// (which caused us to mark the connection dead instead of growing
// unboundedly). Callers that record dispatch state should only mark on true.
static bool ws_push_to_machine(const std::string& machine, const std::string& json) {
  std::shared_ptr<WsClient> client;
  {
    std::lock_guard<std::mutex> lock(g_wsClientsMtx);
    auto it = g_wsClients.find(machine);
    if (it == g_wsClients.end()) {
      for (auto& kv : g_wsClients) {
        if (iequals_ascii(kv.first, machine)) { it = g_wsClients.find(kv.first); break; }
      }
      if (it == g_wsClients.end()) return false;
    }
    client = it->second;
  }
  {
    std::lock_guard<std::mutex> lock(client->cvMtx);
    if (client->outbox.size() >= kWsOutboxLimit) {
      client->alive.store(false);
      return false;
    }
    client->outbox.push(json);
  }
  client->cv.notify_one();
  return true;
}

static std::string ws_close_payload(uint16_t code, const std::string& reason = "") {
  std::string p;
  p.push_back((char)(code >> 8));
  p.push_back((char)(code & 0xFF));
  p += reason.substr(0, 123);
  return p;
}

// ws_command_json is defined after RemoteCommand struct (below)
struct RemoteCommand;
static std::string ws_command_json(const RemoteCommand& c);

// ---------------------------------------------------------------------------
// Password hashing (PBKDF2-SHA256 via BCrypt)
// ---------------------------------------------------------------------------

static std::string random_hex(int bytes) {
  std::vector<BYTE> buf(bytes);
  NTSTATUS st = BCryptGenRandom(nullptr, buf.data(), (ULONG)bytes, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
  if (st < 0) {
    throw std::runtime_error("BCryptGenRandom failed");
  }
  std::string out;
  out.reserve(bytes * 2);
  for (BYTE b : buf) {
    char h[3]; sprintf_s(h, "%02x", b);
    out += h;
  }
  return out;
}

static std::vector<uint8_t> hex_decode(const std::string& hex) {
  std::vector<uint8_t> out;
  out.reserve(hex.size() / 2);
  for (size_t i = 0; i + 1 < hex.size(); i += 2) {
    unsigned val = 0;
    sscanf_s(hex.c_str() + i, "%2x", &val);
    out.push_back((uint8_t)val);
  }
  return out;
}

static std::string hex_encode(const uint8_t* data, size_t len) {
  std::string out;
  out.reserve(len * 2);
  for (size_t i = 0; i < len; ++i) {
    char h[3]; sprintf_s(h, "%02x", data[i]);
    out += h;
  }
  return out;
}

static std::string pbkdf2_hash(const std::string& password, const std::string& saltHex, int iterations = 100000) {
  // Audit H5: every BCrypt call here returns NTSTATUS and the legacy
  // implementation ignored all of them. On failure the `derived`
  // buffer stayed zeroed, and the function returned the SHA-256 hex
  // of "all zeros", which matched any stored hash that was likewise
  // computed from a failed call. That collapsed the entire password
  // namespace to a single value. Each step now bails (throwing a
  // runtime_error so the verify path returns "no match"), and on
  // any non-zero exit we wipe the derived buffer first.
  auto salt = hex_decode(saltHex);
  BCRYPT_ALG_HANDLE hAlg = nullptr;
  NTSTATUS st = BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM,
                                            nullptr,
                                            BCRYPT_ALG_HANDLE_HMAC_FLAG);
  if (st < 0 || !hAlg) {
    char msg[160];
    sprintf_s(msg,
              "pbkdf2_hash: BCryptOpenAlgorithmProvider failed status=0x%08lx",
              (unsigned long)st);
    throw std::runtime_error(msg);
  }
  uint8_t derived[32]{};
  st = BCryptDeriveKeyPBKDF2(hAlg, (PUCHAR)password.data(),
                             (ULONG)password.size(),
                             salt.data(), (ULONG)salt.size(),
                             (ULONGLONG)iterations, derived, 32, 0);
  BCryptCloseAlgorithmProvider(hAlg, 0);
  if (st < 0) {
    SecureZeroMemory(derived, sizeof(derived));
    char msg[160];
    sprintf_s(msg,
              "pbkdf2_hash: BCryptDeriveKeyPBKDF2 failed status=0x%08lx",
              (unsigned long)st);
    throw std::runtime_error(msg);
  }
  std::string out = hex_encode(derived, 32);
  SecureZeroMemory(derived, sizeof(derived));
  return out;
}

static std::string hash_password(const std::string& password, std::string& outSalt) {
  outSalt = random_hex(16);
  return pbkdf2_hash(password, outSalt);
}

static bool constant_time_eq(const std::string& a, const std::string& b);

static bool verify_password(const std::string& password, const std::string& storedHash, const std::string& salt) {
  // pbkdf2_hash throws on RNG / KDF errors (Audit H5). Catch here so
  // the caller never sees an exception and a transient BCrypt fault
  // becomes a clean "invalid credentials" outcome rather than a 500.
  try {
    return constant_time_eq(pbkdf2_hash(password, salt), storedHash);
  } catch (const std::exception& ex) {
    std::fprintf(stderr, "[manager] verify_password: %s\n", ex.what());
    return false;
  }
}

// Audit H9: dummy salt + dummy hash used by the /auth/login handler
// to keep the unknown-user path's wall-clock cost equal to the
// known-user path. We compute the hash once on first use (PBKDF2 is
// ~30ms at 100k iterations and we don't want to pay it on every
// failed-but-valid-user login). Both helpers are thread-safe by
// virtue of static-local initialisation, which the compiler guards
// with a single-shot atomic flag.
static const std::string& dummy_login_salt() {
  static const std::string s = random_hex(16);
  return s;
}

static const std::string& dummy_login_hash() {
  // Compute against a literally fixed dummy password. The actual
  // value doesn't matter; an attacker who recovers it learns nothing
  // useful because there is no user with this hash in the database.
  static const std::string h = [] {
    try {
      return pbkdf2_hash("bsafe-dummy-login-timing-equalizer", dummy_login_salt());
    } catch (const std::exception& ex) {
      // If BCrypt is so broken we can't even compute the dummy hash,
      // fall back to a fixed string so the dummy verify still runs
      // a (much cheaper) constant-time compare. The login path will
      // be slower for real users in that mode but enumeration is
      // still defended because both paths run the same code.
      std::fprintf(stderr, "[manager] dummy_login_hash init failed: %s\n", ex.what());
      return std::string(64, '0');
    }
  }();
  return h;
}

// ---------------------------------------------------------------------------
// User database (XML file: users.bst)
// ---------------------------------------------------------------------------

struct UserRecord {
  std::string username;
  std::string passwordHash;
  std::string salt;
  std::string role; // superadmin, admin, operator, auditor, readonly, user
  std::string scopeMachines; // CSV of machine names
  std::string scopeGroups;   // CSV of group names
  bool mustChangePassword = false;
  std::string created;
  std::string lastLogin;
};

static fs::path users_db_path(const fs::path& dataDir) {
  return dataDir / "users.bst";
}

static std::string xml_escape(const std::string& s) {
  std::string out;
  for (char c : s) {
    if (c == '&') out += "&amp;";
    else if (c == '<') out += "&lt;";
    else if (c == '>') out += "&gt;";
    else if (c == '"') out += "&quot;";
    else out += c;
  }
  return out;
}

static std::string xml_unescape(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '&') {
      if (s.compare(i, 5, "&amp;") == 0)  { out += '&'; i += 4; }
      else if (s.compare(i, 4, "&lt;") == 0)   { out += '<'; i += 3; }
      else if (s.compare(i, 4, "&gt;") == 0)   { out += '>'; i += 3; }
      else if (s.compare(i, 6, "&quot;") == 0)  { out += '"'; i += 5; }
      else if (s.compare(i, 6, "&apos;") == 0)  { out += '\''; i += 5; }
      else out += s[i];
    } else {
      out += s[i];
    }
  }
  return out;
}

static std::string xml_attr(const std::string& xml, const std::string& tag, const std::string& attr) {
  std::string open = "<" + tag + " ";
  size_t pos = 0;
  while ((pos = xml.find(open, pos)) != std::string::npos) {
    size_t end = xml.find("/>", pos);
    if (end == std::string::npos) end = xml.find(">", pos);
    if (end == std::string::npos) break;
    std::string elem = xml.substr(pos, end - pos);
    std::string key = attr + "=\"";
    size_t kp = elem.find(key);
    if (kp != std::string::npos) {
      kp += key.size();
      size_t ep = elem.find('"', kp);
      if (ep != std::string::npos) return xml_unescape(elem.substr(kp, ep - kp));
    }
    pos = end + 1;
  }
  return "";
}

static std::vector<UserRecord> load_users(const fs::path& dbPath) {
  std::vector<UserRecord> users;
  std::ifstream f(dbPath, std::ios::binary);
  if (!f) return users;
  std::string xml((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());

  size_t pos = 0;
  while ((pos = xml.find("<user ", pos)) != std::string::npos) {
    size_t end = xml.find("/>", pos);
    if (end == std::string::npos) end = xml.find("</user>", pos);
    if (end == std::string::npos) break;
    std::string elem = xml.substr(pos, end + 2 - pos);
    UserRecord u;
    u.username = xml_attr(elem, "user", "username");
    u.passwordHash = xml_attr(elem, "user", "hash");
    u.salt = xml_attr(elem, "user", "salt");
    u.role = normalize_role(xml_attr(elem, "user", "role"));
    u.scopeMachines = xml_attr(elem, "user", "scopeMachines");
    u.scopeGroups = xml_attr(elem, "user", "scopeGroups");
    u.created = xml_attr(elem, "user", "created");
    u.lastLogin = xml_attr(elem, "user", "lastLogin");
    std::string mcp = xml_attr(elem, "user", "mustChangePassword");
    u.mustChangePassword = (mcp == "true" || mcp == "1");
    if (!u.username.empty()) users.push_back(u);
    pos = end + 2;
  }
  return users;
}

static void save_users(const fs::path& dbPath, const std::vector<UserRecord>& users) {
  fs::path tmpPath = dbPath;
  tmpPath += ".tmp";
  {
    std::ofstream f(tmpPath, std::ios::binary | std::ios::trunc);
    f << "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n";
    f << "<bsafe_users version=\"1\">\n";
    for (const auto& u : users) {
      f << "  <user username=\"" << xml_escape(u.username)
        << "\" hash=\"" << xml_escape(u.passwordHash)
        << "\" salt=\"" << xml_escape(u.salt)
        << "\" role=\"" << xml_escape(u.role)
        << "\" scopeMachines=\"" << xml_escape(u.scopeMachines)
        << "\" scopeGroups=\"" << xml_escape(u.scopeGroups)
        << "\" mustChangePassword=\"" << (u.mustChangePassword ? "true" : "false")
        << "\" created=\"" << xml_escape(u.created)
        << "\" lastLogin=\"" << xml_escape(u.lastLogin)
        << "\"/>\n";
    }
    f << "</bsafe_users>\n";
    f.flush();
  }
  std::error_code ec;
  fs::rename(tmpPath, dbPath, ec);
  if (ec) {
    fs::copy_file(tmpPath, dbPath, fs::copy_options::overwrite_existing, ec);
    fs::remove(tmpPath, ec);
  }
}

// Generate a 24-character bootstrap password from a CSPRNG, restricted to an
// alphabet that is unambiguous when read off a console / printout (no 0/O/1/l/I).
// PBKDF2-SHA256 protects the on-disk hash; this just keeps the printed value
// readable for the operator who will be typing it once.
static std::string generate_bootstrap_password() {
  static const char kAlphabet[] =
      "ABCDEFGHJKLMNPQRSTUVWXYZ"  // no I, O
      "abcdefghijkmnopqrstuvwxyz" // no l
      "23456789";                 // no 0, 1
  const size_t alphaLen = sizeof(kAlphabet) - 1;
  const int len = 24;
  std::vector<uint8_t> rnd(len);
  if (BCryptGenRandom(nullptr, rnd.data(), (ULONG)len, BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
    throw std::runtime_error("BCryptGenRandom failed for bootstrap password");
  }
  std::string out;
  out.resize(len);
  for (int i = 0; i < len; ++i) {
    out[i] = kAlphabet[rnd[i] % alphaLen];
  }
  return out;
}

// Lock down a file so only LocalSystem and the local Administrators group can
// read it. Used for the one-time bootstrap admin password file. Failure is
// non-fatal but loudly logged: we would rather the credential exist with
// default ACLs than not exist at all.
static void restrict_credentials_file_acl(const fs::path& path) {
  PSECURITY_DESCRIPTOR sd = nullptr;
  // SY = LocalSystem, BA = Builtin Administrators. GA = Generic All. No
  // entries for Users / Authenticated Users: anyone else gets access denied.
  if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
          L"D:P(A;;GA;;;SY)(A;;GA;;;BA)", SDDL_REVISION_1, &sd, nullptr)) {
    std::cerr << "  WARNING: could not build SD for credentials file\n";
    return;
  }
  BOOL daclPresent = FALSE, daclDefaulted = FALSE;
  PACL dacl = nullptr;
  if (GetSecurityDescriptorDacl(sd, &daclPresent, &dacl, &daclDefaulted) && daclPresent && dacl) {
    DWORD r = SetNamedSecurityInfoW((LPWSTR)path.wstring().c_str(), SE_FILE_OBJECT,
                                    DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                                    nullptr, nullptr, dacl, nullptr);
    if (r != ERROR_SUCCESS) {
      std::cerr << "  WARNING: SetNamedSecurityInfoW failed (" << r << ") on " << path.string() << "\n";
    }
  }
  LocalFree(sd);
}

// Write the one-time bootstrap credentials file. Operator is expected to read
// the password and delete the file. Logs a clear warning on first launch.
static fs::path write_bootstrap_credentials_file(const fs::path& dataDir,
                                                 const std::string& username,
                                                 const std::string& password,
                                                 const std::string& reason) {
  fs::path credPath = dataDir / "initial_admin_credentials.txt";
  std::ofstream f(credPath, std::ios::trunc | std::ios::binary);
  if (!f) {
    std::cerr << "  ERROR: could not write " << credPath.string() << "\n";
    return credPath;
  }
  f << "BSAFE Manager - bootstrap administrator credentials\r\n";
  f << "====================================================\r\n";
  f << "\r\n";
  f << "Reason:   " << reason << "\r\n";
  f << "Created:  " << iso_utc_now() << "\r\n";
  f << "\r\n";
  f << "Username: " << username << "\r\n";
  f << "Password: " << password << "\r\n";
  f << "\r\n";
  f << "First login REQUIRES a password change. After you have logged in and\r\n";
  f << "set a new password, DELETE THIS FILE. The password above grants full\r\n";
  f << "administrative control of the BSAFE manager.\r\n";
  f.close();
  restrict_credentials_file_acl(credPath);
  return credPath;
}

static void ensure_default_admin(const fs::path& dataDir) {
  std::lock_guard<std::mutex> ulock(g_userDbMtx);
  fs::path dbPath = users_db_path(dataDir);
  auto users = load_users(dbPath);
  for (const auto& u : users) {
    std::string r = normalize_role(u.role);
    if (r == "admin" || r == "superadmin") return; // at least one privileged admin exists
  }
  std::string password = generate_bootstrap_password();
  UserRecord admin;
  admin.username = "admin";
  std::string salt;
  admin.passwordHash = hash_password(password, salt);
  admin.salt = salt;
  admin.role = "admin";
  admin.mustChangePassword = true;
  admin.created = iso_utc_now();
  users.push_back(admin);
  save_users(dbPath, users);
  fs::path credPath = write_bootstrap_credentials_file(
      dataDir, "admin", password,
      "First-run bootstrap. No administrator existed in users.bst.");
  audit_event(dataDir, "admin_bootstrap", "SYSTEM", "admin", "success", "",
              "Bootstrap admin created. Credentials written to " + credPath.string() + ".");
  std::cout << con_dim()
            << "  ============================================================\n"
            << "  Created bootstrap admin 'admin'.\n"
            << "  Password written to: " << credPath.string() << "\n"
            << "  Open the file, log in, change the password, then DELETE it.\n"
            << "  ============================================================\n"
            << con_reset();
}

// ---------------------------------------------------------------------------
// Password reset via file
// ---------------------------------------------------------------------------

static bool check_admin_reset_file(const fs::path& dataDir) {
  fs::path resetFile = dataDir / "RESET_ADMIN_PASSWORD";
  std::error_code ec;
  if (!fs::exists(resetFile, ec)) return false;

  runtime_log(dataDir, "WARNING: RESET_ADMIN_PASSWORD file detected - regenerating admin password.");
  std::cerr << "\n  *** SECURITY WARNING: Admin password is being regenerated via RESET_ADMIN_PASSWORD file. ***\n"
            << "  *** If you did not create this file, investigate immediately. ***\n\n";

  std::string newPassword = generate_bootstrap_password();
  {
    std::lock_guard<std::mutex> ulock(g_userDbMtx);
    fs::path dbPath = users_db_path(dataDir);
    auto users = load_users(dbPath);

    bool found = false;
    for (auto& u : users) {
      if (u.username == "admin") {
        std::string salt;
        u.passwordHash = hash_password(newPassword, salt);
        u.salt = salt;
        u.mustChangePassword = true;
        found = true;
        break;
      }
    }

    if (!found) {
      UserRecord admin;
      admin.username = "admin";
      std::string salt;
      admin.passwordHash = hash_password(newPassword, salt);
      admin.salt = salt;
      admin.role = "admin";
      admin.mustChangePassword = true;
      admin.created = iso_utc_now();
      users.push_back(admin);
    }

    save_users(dbPath, users);
  }

  fs::path credPath = write_bootstrap_credentials_file(
      dataDir, "admin", newPassword,
      "RESET_ADMIN_PASSWORD trigger. Operator-requested password regeneration.");
  audit_event(dataDir, "admin_password_reset", "SYSTEM", "admin", "success", "",
              "Password reset via RESET_ADMIN_PASSWORD file. New credentials written to " + credPath.string() + ".");

  fs::remove(resetFile, ec);
  if (ec) {
    std::cerr << "  Warning: could not delete RESET_ADMIN_PASSWORD file: " << ec.message() << "\n";
  } else {
    std::cout << "  Admin password regenerated. New credentials written to:\n";
    std::cout << "    " << credPath.string() << "\n";
    std::cout << "  Log in, change the password, then DELETE that file.\n" << std::flush;
  }
  return true;
}

// ---------------------------------------------------------------------------
// Session management
// ---------------------------------------------------------------------------

struct Session {
  std::string token;
  std::string csrfToken;
  std::string username;
  std::string role;
  bool mustChangePassword = false;
  time_t created = 0;
  time_t lastAccess = 0;
};

static const int kSessionTimeoutSeconds = 3600 * 8; // 8 hours
static const int kSessionAbsoluteMaxSeconds = 3600 * 24; // 24 hours absolute lifetime

struct SessionStore {
  std::mutex mtx;
  std::unordered_map<std::string, Session> sessions;

  std::string create(const std::string& username, const std::string& role, bool mustChange) {
    std::lock_guard<std::mutex> lock(mtx);
    Session s;
    s.token = random_hex(32);
    s.csrfToken = random_hex(16);
    s.username = username;
    s.role = role;
    s.mustChangePassword = mustChange;
    s.created = time(nullptr);
    s.lastAccess = s.created;
    sessions[s.token] = s;
    return s.token;
  }

  std::string getCsrfToken(const std::string& token) {
    std::lock_guard<std::mutex> lock(mtx);
    auto it = sessions.find(token);
    if (it == sessions.end()) return "";
    return it->second.csrfToken;
  }

  bool validate(const std::string& token, Session& out) {
    std::lock_guard<std::mutex> lock(mtx);
    auto it = sessions.find(token);
    if (it == sessions.end()) return false;
    time_t now = time(nullptr);
    if ((now - it->second.lastAccess > kSessionTimeoutSeconds) ||
        (now - it->second.created > kSessionAbsoluteMaxSeconds)) {
      sessions.erase(it);
      return false;
    }
    it->second.lastAccess = now;
    out = it->second;
    return true;
  }

  void remove(const std::string& token) {
    std::lock_guard<std::mutex> lock(mtx);
    sessions.erase(token);
  }

  void clearExpired() {
    std::lock_guard<std::mutex> lock(mtx);
    time_t now = time(nullptr);
    for (auto it = sessions.begin(); it != sessions.end();) {
      if ((now - it->second.lastAccess > kSessionTimeoutSeconds) ||
          (now - it->second.created > kSessionAbsoluteMaxSeconds))
        it = sessions.erase(it);
      else
        ++it;
    }
  }

  void updateMustChange(const std::string& username, bool val) {
    std::lock_guard<std::mutex> lock(mtx);
    for (auto& kv : sessions) {
      if (kv.second.username == username)
        kv.second.mustChangePassword = val;
    }
  }

  void revokeUserSessions(const std::string& username, const std::string& exceptToken = "") {
    std::lock_guard<std::mutex> lock(mtx);
    for (auto it = sessions.begin(); it != sessions.end();) {
      if (it->second.username == username && (exceptToken.empty() || it->first != exceptToken)) {
        it = sessions.erase(it);
      } else {
        ++it;
      }
    }
  }
};

static std::string get_cookie(const HttpRequest& req, const std::string& name) {
  auto it = req.headers.find("cookie");
  if (it == req.headers.end()) return "";
  std::string cookies = it->second;
  size_t start = 0;
  while (start < cookies.size()) {
    size_t end = cookies.find(';', start);
    if (end == std::string::npos) end = cookies.size();
    std::string part = trim_copy(cookies.substr(start, end - start));
    size_t eq = part.find('=');
    if (eq != std::string::npos) {
      std::string key = trim_copy(part.substr(0, eq));
      if (key == name) return part.substr(eq + 1);
    }
    start = end + 1;
  }
  return "";
}

static std::string session_cookie_name(bool tlsEnabled) {
  return tlsEnabled ? "__Host-bsafe_session" : "bsafe_session";
}

static std::string make_session_cookie_header(const std::string& token, bool tlsEnabled) {
  std::string hdr = "Set-Cookie: " + session_cookie_name(tlsEnabled) + "=" + token
                  + "; Path=/; HttpOnly; SameSite=Strict";
  if (tlsEnabled) hdr += "; Secure";
  return hdr;
}

static std::string make_session_cookie_clear_header(bool tlsEnabled) {
  std::string hdr = "Set-Cookie: " + session_cookie_name(tlsEnabled)
                  + "=; Path=/; HttpOnly; SameSite=Strict; Max-Age=0";
  if (tlsEnabled) hdr += "; Secure";
  return hdr;
}

static bool valid_session_token_format(const std::string& token) {
  if (token.size() != 64) return false; // random_hex(32)
  for (unsigned char c : token) {
    if (!std::isxdigit(c)) return false;
  }
  return true;
}

static std::string get_session_cookie_token(const HttpRequest& req, bool tlsEnabled) {
  std::string token = get_cookie(req, session_cookie_name(tlsEnabled));
  // Backward compatibility for clients holding a previous cookie name.
  if (token.empty() && tlsEnabled) token = get_cookie(req, "bsafe_session");
  if (token.empty() && !tlsEnabled) token = get_cookie(req, "__Host-bsafe_session");
  if (!valid_session_token_format(token)) return "";
  return token;
}

static bool dashboard_origin_allowed(const HttpRequest& req, bool tlsEnabled) {
  auto originIt = req.headers.find("origin");
  if (originIt == req.headers.end()) return false;
  auto hostIt = req.headers.find("host");
  if (hostIt == req.headers.end()) return false;
  std::string origin = ascii_lower_copy(trim_copy(originIt->second));
  std::string host = ascii_lower_copy(trim_copy(hostIt->second));
  if (origin.empty() || host.empty()) return false;
  while (!origin.empty() && origin.back() == '/') origin.pop_back();
  const std::string expected = std::string(tlsEnabled ? "https://" : "http://") + host;
  return origin == expected;
}

static std::string query_param(const std::string& path, const std::string& key) {
  size_t q = path.find('?');
  if (q == std::string::npos) return "";
  std::string want = key + "=";
  size_t searchFrom = q + 1;
  while (true) {
    size_t p = path.find(want, searchFrom);
    if (p == std::string::npos) return "";
    if (p == q + 1 || path[p - 1] == '&') {
      p += want.size();
      size_t e = path.find('&', p);
      if (e == std::string::npos) e = path.size();
      return url_decode_component(path.substr(p, e - p));
    }
    searchFrom = p + 1;
  }
}

// ---------------------------------------------------------------------------
// Server state and request handler
// ---------------------------------------------------------------------------

// Remote command queued by dashboard for an agent to execute
struct RemoteCommand {
  std::string id;         // unique id
  std::string machine;    // target machine
  std::string planName;   // target plan on machine
  std::string command;    // backup, verify, gc, repack, etc.
  std::string args;       // extra args (e.g. "--volume C:")
  std::string scheduleUtc; // optional deferred execution time (UTC ISO-8601)
  std::string correlationId; // trace id from dashboard request
  std::string status;     // pending, running, completed, failed
  std::string createdUtc;
  std::string createdBy;  // dashboard user
  std::string resultMsg;  // filled by agent
  std::string finishedUtc;
  // SECURITY/UX (E1): when the agent transitions a command to "running" we
  // stamp ackedUtc; the background sweeper expires entries that stay running
  // longer than the watchdog (default 30 min) without a corresponding
  // heartbeat or activity update from the agent. Without this a crashed /
  // killed agent leaves commands forever stuck and the dashboard never lets
  // an operator retry them.
  std::string ackedUtc;
  uint32_t ackCount = 0;
  uint32_t resultCount = 0;
  uint32_t duplicateAckCount = 0;
  uint32_t duplicateResultCount = 0;
  // BUG FIX (audit 2026-05-20, mgr HIGH #12): every WS reconnect previously
  // re-broadcast all `pending` commands for the agent, even ones the agent
  // had already received on a prior connection and was actively executing.
  // The agent's local dedup would treat the second delivery as a duplicate
  // and post a synthetic "completed" result; the manager then double-counted
  // success. Worse, if the agent acked but had not yet posted /result, the
  // re-push could legitimately start a second execution on flaky links. We
  // track in-memory whether the command has been dispatched on the current
  // session and skip re-pushing dispatched commands; the flag is cleared on
  // result / failure / expiry. NOT persisted across manager restart: after a
  // restart we redeliver everything so an agent that completed silently
  // gets a fresh signal (its own dedup catches the duplicate).
  bool dispatched = false;
  std::string dispatchedUtc;  // diagnostics only
};

static std::string ws_command_json(const RemoteCommand& c) {
  std::ostringstream o;
  o << "{\"type\":\"command\",\"id\":\"" << json_escape(c.id)
    << "\",\"command\":\"" << json_escape(c.command)
    << "\",\"args\":\"" << json_escape(c.args)
    << "\",\"plan_name\":\"" << json_escape(c.planName)
    << "\",\"correlation_id\":\"" << json_escape(c.correlationId) << "\"}";
  return o.str();
}

// Live activity event from agents (in-memory only, not persisted)
struct ActivityEntry {
  std::string operation;    // backup, restore, verify, gc, repack
  std::string status;       // running, success, failure, cancelled
  std::string machine;
  std::string volume;
  std::string planName;
  std::string planType;
  std::string phase;
  std::string timestampUtc;
  uint64_t bytesProcessed = 0;
  int progressPct = -1;
  uint64_t avgBps = 0;
  uint64_t winBps = 0;
  uint64_t etaSec = 0;
  uint64_t elapsedSec = 0;
  std::string errorMessage;
  time_t receivedAt = 0;    // server-side wall clock for expiry
};

struct GroupMembership {
  std::string groupName;
  std::string description;
  std::string machine;
};

// Reserved manager-only site name: every registered agent is a member until moved to another site.
static constexpr const char* kDefaultSiteGroupName = "default";
static const char* kDefaultSiteDescription =
    "All agents are listed here until you assign them to another site in the Manager.";

struct ServerState {
  fs::path dataDir;
  std::string apiKey;
  bool tlsEnabled = false;
  uint16_t port = 8443;
  std::mutex mtx;
  std::mutex stateFileMtx;
  std::mutex portalCfgMtx;
  std::string portalBaseUrl;
  std::string portalJwt;
  std::string portalManagerAppId;
  /** Optional label for this Manager connection; pushed to licensing portal when saving (bsm_ + app id). */
  std::string portalConnectionLabel;
  SessionStore sessions;

  // Live activity: keyed by "machine|operation|volume" for upsert
  std::mutex activityMtx;
  std::unordered_map<std::string, ActivityEntry> activities;

  // Remote command queue
  std::mutex cmdMtx;
  std::vector<RemoteCommand> commands;

  // Machine groups and memberships
  std::mutex groupMtx;
  std::vector<GroupMembership> groups;

  // Heartbeat tracking: machine -> last heartbeat info (in-memory)
  struct HeartbeatInfo {
    std::string version;
    std::string os;
    uint64_t uptimeSec = 0;
    std::string lastSeenUtc;
    bool licensed = false;
    std::string licenseState;
    std::string licensePlan;
    std::string licensePlanId;
    bool licenseClearQueuedForUnreachable = false;
  };
  std::mutex heartbeatMtx;
  std::unordered_map<std::string, HeartbeatInfo> heartbeats;

  // Per-agent authentication tokens (machine_lowercase -> token)
  std::mutex agentTokenMtx;
  std::unordered_map<std::string, std::string> agentTokens;

  // Pre-shared enrollment tickets (machine_lowercase -> ticket) consumed on
  // first WS connect for a previously unknown machine. Without a ticket the
  // manager refuses to auto-mint an agent token unless BSAFE_ENROLLMENT_POLICY
  // is set to "tofu" (legacy). See W2.2 in docs/AUDIT_2026_04.md.
  struct EnrollmentTicket {
    std::string machine;     // canonical (as stored, lower-cased)
    std::string secretHash;  // sha256 hex of the pairing secret
    std::string createdUtc;
    std::string expiresUtc;  // empty = no expiry
    std::string createdBy;   // username
    std::string note;        // free-text label, optional
  };
  std::mutex enrollmentMtx;
  std::unordered_map<std::string, EnrollmentTicket> enrollments;

  std::mutex loginMtx;
  struct LoginAttempt { int failures = 0; time_t lockoutUntil = 0; };
  std::unordered_map<std::string, LoginAttempt> loginAttempts;
  bool checkLoginAllowed(const std::string& user) {
    std::lock_guard<std::mutex> lock(loginMtx);
    auto it = loginAttempts.find(user);
    if (it == loginAttempts.end()) return true;
    return time(nullptr) >= it->second.lockoutUntil;
  }
  void recordLoginFailure(const std::string& user) {
    std::lock_guard<std::mutex> lock(loginMtx);
    auto& a = loginAttempts[user];
    a.failures++;
    if (a.failures >= 5) a.lockoutUntil = time(nullptr) + (std::min)(30 * a.failures, 3600);
  }
  void clearLoginFailures(const std::string& user) {
    std::lock_guard<std::mutex> lock(loginMtx);
    loginAttempts.erase(user);
  }
  void pruneLoginAttempts() {
    std::lock_guard<std::mutex> lock(loginMtx);
    time_t now = time(nullptr);
    for (auto it = loginAttempts.begin(); it != loginAttempts.end(); ) {
      if (it->second.lockoutUntil > 0 && it->second.lockoutUntil < now - 3600) it = loginAttempts.erase(it);
      else ++it;
    }
  }
};

static fs::path unified_state_path(const ServerState& st) { return st.dataDir / "manager_state.db.jsonl"; }

static fs::path portal_account_path(const ServerState& st) { return st.dataDir / "portal_account.json"; }

static std::string effective_portal_base_unlocked(const ServerState& st) {
  std::string b = trim_copy(st.portalBaseUrl);
  return b.empty() ? std::string(kDefaultLicensingPortalBase) : b;
}

static void load_portal_account(ServerState& st) {
  std::ifstream f(portal_account_path(st), std::ios::binary);
  if (!f) return;
  std::string content((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  st.portalBaseUrl = trim_copy(jget_str(content, "portalBaseUrl"));
  st.portalManagerAppId = trim_copy(jget_str(content, "managerAppId"));
  st.portalConnectionLabel = trim_copy(jget_str(content, "portalConnectionLabel"));
  std::string mk = trim_copy(jget_str(content, "managerKey"));
  if (mk.empty()) mk = trim_copy(jget_str(content, "portalJwt"));
  st.portalJwt = std::move(mk);
}

static bool save_portal_account(ServerState& st) {
  std::string base, jwt, appId;
  std::string label;
  {
    std::lock_guard<std::mutex> pl(st.portalCfgMtx);
    base = st.portalBaseUrl;
    jwt = st.portalJwt;
    appId = st.portalManagerAppId;
    label = st.portalConnectionLabel;
  }
  fs::path p = portal_account_path(st);
  fs::path tmp = p;
  tmp += ".tmp";
  std::error_code ec;
  fs::create_directories(p.parent_path(), ec);
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out << "{\"portalBaseUrl\":\"" << json_escape(base) << "\",\"managerAppId\":\"" << json_escape(appId)
        << "\",\"managerKey\":\"" << json_escape(jwt) << "\",\"portalConnectionLabel\":\"" << json_escape(label)
        << "\"}\n";
    if (!out.flush()) return false;
  }
  fs::rename(tmp, p, ec);
  if (!ec) restrict_credentials_file_acl(p);
  return !ec;
}

static bool json_body_has_key_string(const std::string& j, const char* key) {
  if (!key || !*key) return false;
  const std::string wanted(key);
  int depth = 0;
  bool inStr = false;
  bool esc = false;
  for (size_t i = 0; i < j.size(); ++i) {
    char c = j[i];
    if (inStr) {
      if (esc) {
        esc = false;
        continue;
      }
      if (c == '\\') {
        esc = true;
        continue;
      }
      if (c == '"') inStr = false;
      continue;
    }
    if (c == '{') {
      ++depth;
      continue;
    }
    if (c == '}') {
      if (depth > 0) --depth;
      continue;
    }
    if (c != '"') continue;

    // Parse a JSON string token outside of string context.
    std::string token;
    for (++i; i < j.size(); ++i) {
      char ch = j[i];
      if (esc) {
        esc = false;
        token.push_back(ch);
        continue;
      }
      if (ch == '\\') {
        esc = true;
        continue;
      }
      if (ch == '"') break;
      token.push_back(ch);
    }
    if (i >= j.size()) return false;
    if (depth != 1 || token != wanted) continue;

    size_t p = i + 1;
    while (p < j.size() && (j[p] == ' ' || j[p] == '\t' || j[p] == '\r' || j[p] == '\n')) ++p;
    if (p < j.size() && j[p] == ':') return true;
  }
  return false;
}

static bool run_json_body_has_key_string_self_test() {
  struct Case {
    const char* name;
    std::string body;
    const char* key;
    bool want;
  };
  std::vector<Case> cases = {
    {"top-level string key", "{\"managerKey\":\"abc\"}", "managerKey", true},
    {"top-level bool key", "{\"clearPortalJwt\":true}", "clearPortalJwt", true},
    {"missing key", "{\"portalBaseUrl\":\"https://example.com\"}", "managerKey", false},
    {"key-like text in value", "{\"note\":\"contains \\\"managerKey\\\" text\"}", "managerKey", false},
    {"nested only key", "{\"outer\":{\"managerKey\":\"abc\"}}", "managerKey", false},
    {"array object only key", "{\"items\":[{\"managerKey\":\"abc\"}]}", "managerKey", false},
    {"spaced key", "{ \"managerAppId\" : \"bsapp_123\" }", "managerAppId", true},
    {"escaped quote before key text", "{\"x\":\"\\\\\\\"managerKey\\\\\\\"\"}", "managerKey", false},
    {"malicious mixed payload", "{\"portalBaseUrl\":\"https://x\",\"note\":\"managerKey\",\"extra\":{\"managerKey\":1}}", "managerKey", false},
    {"empty key reject", "{\"managerKey\":\"abc\"}", "", false},
    {"null key reject", "{\"managerKey\":\"abc\"}", nullptr, false},
  };

  bool ok = true;
  for (const auto& tc : cases) {
    bool got = json_body_has_key_string(tc.body, tc.key);
    if (got != tc.want) {
      ok = false;
      std::cerr << "[self-test] FAIL " << tc.name << " key=" << (tc.key ? tc.key : "<null>")
                << " got=" << (got ? "true" : "false")
                << " want=" << (tc.want ? "true" : "false") << "\n";
    }
  }
  if (ok) {
    std::cout << "[self-test] json_body_has_key_string passed (" << cases.size() << " cases)\n";
  }
  return ok;
}

/** Parse host as four IPv4 octets (no leading/trailing junk). */
static bool portal_parse_ipv4_octets(const std::string& h, int o[4]) {
  if (h.empty()) return false;
  int cur = -1;
  int seg = 0;
  for (size_t i = 0; i < h.size(); ++i) {
    char c = h[i];
    if (c >= '0' && c <= '9') {
      int d = c - '0';
      if (cur < 0)
        cur = d;
      else {
        if (cur > 25) return false;
        cur = cur * 10 + d;
        if (cur > 255) return false;
      }
    } else if (c == '.') {
      if (cur < 0) return false;
      o[seg++] = cur;
      cur = -1;
      if (seg > 3) return false;
    } else {
      return false;
    }
  }
  if (seg != 3 || cur < 0) return false;
  o[3] = cur;
  return true;
}

/** True if these IPv4 octets must not be used as the licensing portal host (SSRF mitigation). */
static bool portal_ipv4_octets_blocked_ssrf(int a, int b, int c, int d) {
  if (a == 127 && b == 0 && c == 0 && d == 1) return false;
  if (a == 10) return true;
  if (a == 172 && b >= 16 && b <= 31) return true;
  if (a == 192 && b == 168) return true;
  if (a == 169 && b == 254) return true;
  if (a == 100 && b >= 64 && b <= 127) return true;
  if (a == 127) return true;
  if (a == 0) return true;
  return false;
}

/**
 * Block private/link-local IPs and common cloud metadata hostnames for the portal base URL.
 * Prevents a compromised operator from pointing the Manager at an internal service.
 */
static bool portal_host_blocked_ssrf(const std::string& hostLower, std::string& err) {
  err.clear();
  if (hostLower == "localhost" || hostLower == "127.0.0.1" || hostLower == "::1" ||
      hostLower == "[::1]") {
    return false;
  }
  if (hostLower == "metadata.google.internal" || hostLower == "metadata.gce.internal" ||
      hostLower == "metadata") {
    err = "That portal hostname is not allowed.";
    return true;
  }
  int v4[4];
  if (portal_parse_ipv4_octets(hostLower, v4)) {
    if (portal_ipv4_octets_blocked_ssrf(v4[0], v4[1], v4[2], v4[3])) {
      err = "Private or link-local IP addresses cannot be used as the licensing portal URL.";
      return true;
    }
    return false;
  }
  std::string v6 = hostLower;
  if (v6.size() >= 2 && v6.front() == '[' && v6.back() == ']') v6 = v6.substr(1, v6.size() - 2);
  {
    size_t colon = v6.rfind(':');
    if (colon != std::string::npos && colon + 1 < v6.size()) {
      std::string tail = v6.substr(colon + 1);
      int v4e[4];
      if (portal_parse_ipv4_octets(tail, v4e)) {
        if (portal_ipv4_octets_blocked_ssrf(v4e[0], v4e[1], v4e[2], v4e[3])) {
          err = "Private or link-local IP addresses cannot be used as the licensing portal URL.";
          return true;
        }
      }
    }
  }
  if (v6.rfind("fe80:", 0) == 0) {
    err = "Link-local IPv6 addresses cannot be used as the licensing portal URL.";
    return true;
  }
  if (v6.rfind("fc", 0) == 0 || v6.rfind("fd", 0) == 0) {
    err = "Unique-local IPv6 addresses cannot be used as the licensing portal URL.";
    return true;
  }
  return false;
}

static bool portal_validate_base_url(const std::string& raw, std::string& err) {
  std::string u = trim_copy(raw);
  if (u.size() > 512) {
    err = "Portal base URL is too long.";
    return false;
  }
  if (u.size() < 8) {
    err = "Portal base URL is too short.";
    return false;
  }
  std::wstring w = widen(u);
  URL_COMPONENTS uc{};
  uc.dwStructSize = sizeof(uc);
  wchar_t hostBuf[512]{};
  wchar_t pathBuf[4096]{};
  wchar_t extraBuf[256]{};
  uc.lpszHostName = hostBuf;
  uc.dwHostNameLength = _countof(hostBuf);
  uc.lpszUrlPath = pathBuf;
  uc.dwUrlPathLength = _countof(pathBuf);
  uc.lpszExtraInfo = extraBuf;
  uc.dwExtraInfoLength = _countof(extraBuf);
  if (!WinHttpCrackUrl(w.c_str(), (DWORD)w.size(), 0, &uc)) {
    err = "Portal base URL is not a valid http(s) URL.";
    return false;
  }
  if (uc.nScheme != INTERNET_SCHEME_HTTPS && uc.nScheme != INTERNET_SCHEME_HTTP) {
    err = "Portal base URL must use https (or http for localhost only).";
    return false;
  }
  std::wstring hostW(uc.lpszHostName, uc.dwHostNameLength);
  std::string hostLower = ascii_lower_copy(narrow(hostW));
  bool local = (hostLower == "localhost" || hostLower == "127.0.0.1" || hostLower == "::1" ||
                hostLower == "[::1]");
  if (uc.nScheme == INTERNET_SCHEME_HTTP && !local) {
    err = "http is only allowed when the host is localhost.";
    return false;
  }
  if (portal_host_blocked_ssrf(hostLower, err)) return false;
  return true;
}

struct PortalHttpResult {
  DWORD statusCode = 0;
  std::string body;
  std::string error;
};

static void portal_https_get_path(const std::wstring& host, INTERNET_PORT port, bool useTls,
                                  const std::wstring& objectName, const std::string& bearerToken,
                                  const std::string& managerAppIdHeader, PortalHttpResult& out) {
  out = {};
  std::wstring ua = L"BSAFE-Manager/" + widen(kVersion);
  HINTERNET hSession = WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                   WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!hSession) {
    out.error = "WinHttpOpen failed.";
    return;
  }
  WinHttpSetTimeouts(hSession, 15000, 15000, 60000, 60000);
  HINTERNET hConnect = WinHttpConnect(hSession, host.c_str(), port, 0);
  if (!hConnect) {
    out.error = "WinHttpConnect failed.";
    WinHttpCloseHandle(hSession);
    return;
  }
  DWORD flags = useTls ? WINHTTP_FLAG_SECURE : 0;
  HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"GET", objectName.c_str(), nullptr,
                                          WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
  if (!hRequest) {
    out.error = "WinHttpOpenRequest failed.";
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return;
  }
  std::wstring authHdr = L"Authorization: Bearer " + widen(bearerToken);
  if (!WinHttpAddRequestHeaders(hRequest, authHdr.c_str(), (DWORD)-1L, WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE)) {
    out.error = "WinHttpAddRequestHeaders failed.";
    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return;
  }
  if (!managerAppIdHeader.empty()) {
    std::wstring appHdr = L"X-BSAFE-Manager-App-Id: " + widen(managerAppIdHeader);
    if (!WinHttpAddRequestHeaders(hRequest, appHdr.c_str(), (DWORD)-1L, WINHTTP_ADDREQ_FLAG_ADD)) {
      out.error = "WinHttpAddRequestHeaders (app id) failed.";
      WinHttpCloseHandle(hRequest);
      WinHttpCloseHandle(hConnect);
      WinHttpCloseHandle(hSession);
      return;
    }
  }
  if (!WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
    out.error = "WinHttpSendRequest failed.";
    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return;
  }
  if (!WinHttpReceiveResponse(hRequest, nullptr)) {
    out.error = "WinHttpReceiveResponse failed.";
    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return;
  }
  DWORD status = 0;
  DWORD sz = sizeof(status);
  if (WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                          WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX)) {
    out.statusCode = status;
  }
  constexpr size_t kMaxBody = 2 * 1024 * 1024;
  for (;;) {
    DWORD avail = 0;
    if (!WinHttpQueryDataAvailable(hRequest, &avail)) {
      out.error = "WinHttpQueryDataAvailable failed.";
      break;
    }
    if (avail == 0) break;
    if (out.body.size() + avail > kMaxBody) {
      out.error = "Response too large.";
      break;
    }
    std::vector<char> buf(avail);
    DWORD read = 0;
    if (!WinHttpReadData(hRequest, buf.data(), avail, &read)) {
      out.error = "WinHttpReadData failed.";
      break;
    }
    out.body.append(buf.data(), read);
  }
  WinHttpCloseHandle(hRequest);
  WinHttpCloseHandle(hConnect);
  WinHttpCloseHandle(hSession);
}

static void portal_https_post_path(const std::wstring& host, INTERNET_PORT port, bool useTls,
                                   const std::wstring& objectName, const std::string& bearerToken,
                                   const std::string& managerAppIdHeader, const std::string& jsonBody,
                                   PortalHttpResult& out) {
  out = {};
  std::wstring ua = L"BSAFE-Manager/" + widen(kVersion);
  HINTERNET hSession = WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                   WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!hSession) {
    out.error = "WinHttpOpen failed.";
    return;
  }
  WinHttpSetTimeouts(hSession, 15000, 15000, 120000, 120000);
  HINTERNET hConnect = WinHttpConnect(hSession, host.c_str(), port, 0);
  if (!hConnect) {
    out.error = "WinHttpConnect failed.";
    WinHttpCloseHandle(hSession);
    return;
  }
  DWORD flags = useTls ? WINHTTP_FLAG_SECURE : 0;
  HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"POST", objectName.c_str(), nullptr,
                                          WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
  if (!hRequest) {
    out.error = "WinHttpOpenRequest failed.";
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return;
  }
  std::wstring hdrs = L"Content-Type: application/json\r\nAuthorization: Bearer " + widen(bearerToken) + L"\r\n";
  if (!managerAppIdHeader.empty())
    hdrs += L"X-BSAFE-Manager-App-Id: " + widen(managerAppIdHeader) + L"\r\n";
  std::vector<char> body(jsonBody.begin(), jsonBody.end());
  if (!WinHttpSendRequest(hRequest, hdrs.c_str(), (DWORD)hdrs.size(),
                          body.empty() ? WINHTTP_NO_REQUEST_DATA : body.data(), (DWORD)body.size(),
                          (DWORD)body.size(), 0)) {
    out.error = "WinHttpSendRequest failed.";
    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return;
  }
  if (!WinHttpReceiveResponse(hRequest, nullptr)) {
    out.error = "WinHttpReceiveResponse failed.";
    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return;
  }
  DWORD status = 0;
  DWORD sz = sizeof(status);
  if (WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                          WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX)) {
    out.statusCode = status;
  }
  constexpr size_t kMaxBody = 2 * 1024 * 1024;
  for (;;) {
    DWORD avail = 0;
    if (!WinHttpQueryDataAvailable(hRequest, &avail)) {
      out.error = "WinHttpQueryDataAvailable failed.";
      break;
    }
    if (avail == 0) break;
    if (out.body.size() + avail > kMaxBody) {
      out.error = "Response too large.";
      break;
    }
    std::vector<char> buf(avail);
    DWORD read = 0;
    if (!WinHttpReadData(hRequest, buf.data(), avail, &read)) {
      out.error = "WinHttpReadData failed.";
      break;
    }
    out.body.append(buf.data(), read);
  }
  WinHttpCloseHandle(hRequest);
  WinHttpCloseHandle(hConnect);
  WinHttpCloseHandle(hSession);
}

static bool portal_build_api_object_name(const std::string& baseNormalized, const wchar_t* apiTailNoLeadingSlash,
                                        std::wstring& hostOut, INTERNET_PORT& portOut, bool& tlsOut,
                                        std::wstring& objectNameOut, std::string& err) {
  std::wstring w = widen(trim_copy(baseNormalized));
  URL_COMPONENTS uc{};
  uc.dwStructSize = sizeof(uc);
  wchar_t hostBuf[512]{};
  wchar_t pathBuf[4096]{};
  wchar_t extraBuf[256]{};
  uc.lpszHostName = hostBuf;
  uc.dwHostNameLength = _countof(hostBuf);
  uc.lpszUrlPath = pathBuf;
  uc.dwUrlPathLength = _countof(pathBuf);
  uc.lpszExtraInfo = extraBuf;
  uc.dwExtraInfoLength = _countof(extraBuf);
  if (!WinHttpCrackUrl(w.c_str(), (DWORD)w.size(), 0, &uc)) {
    err = "Invalid portal base URL.";
    return false;
  }
  if (uc.nScheme != INTERNET_SCHEME_HTTPS && uc.nScheme != INTERNET_SCHEME_HTTP) {
    err = "Portal URL must use https (or http for localhost only).";
    return false;
  }
  std::wstring hostW(uc.lpszHostName, uc.dwHostNameLength);
  std::string hostLower = ascii_lower_copy(narrow(hostW));
  bool local = (hostLower == "localhost" || hostLower == "127.0.0.1" || hostLower == "::1" ||
                hostLower == "[::1]");
  if (uc.nScheme == INTERNET_SCHEME_HTTP && !local) {
    err = "http is only allowed when the host is localhost.";
    return false;
  }
  if (portal_host_blocked_ssrf(hostLower, err)) return false;
  tlsOut = (uc.nScheme == INTERNET_SCHEME_HTTPS);
  portOut = uc.nPort;
  if (portOut == 0)
    portOut = tlsOut ? INTERNET_DEFAULT_HTTPS_PORT : INTERNET_DEFAULT_HTTP_PORT;
  std::wstring urlPath(uc.lpszUrlPath, uc.dwUrlPathLength);
  while (!urlPath.empty() && urlPath.back() == L'/') urlPath.pop_back();
  std::wstring tail = apiTailNoLeadingSlash;
  while (!tail.empty() && tail.front() == L'/') tail.erase(tail.begin());
  if (urlPath.empty()) objectNameOut = L"/" + tail;
  else objectNameOut = urlPath + L"/" + tail;
  hostOut = hostW;
  return true;
}

static bool portal_build_overview_object_name(const std::string& baseNormalized, std::wstring& hostOut,
                                              INTERNET_PORT& portOut, bool& tlsOut, std::wstring& objectNameOut,
                                              std::string& err) {
  return portal_build_api_object_name(baseNormalized, L"api/account/overview", hostOut, portOut, tlsOut,
                                     objectNameOut, err);
}

static void portal_https_patch_path(const std::wstring& host, INTERNET_PORT port, bool useTls,
                                    const std::wstring& objectName, const std::string& bearerToken,
                                    const std::string& managerAppIdHeader, const std::string& jsonBody,
                                    PortalHttpResult& out) {
  out = {};
  std::wstring ua = L"BSAFE-Manager/" + widen(kVersion);
  HINTERNET hSession = WinHttpOpen(ua.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                   WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!hSession) {
    out.error = "WinHttpOpen failed.";
    return;
  }
  WinHttpSetTimeouts(hSession, 15000, 15000, 120000, 120000);
  HINTERNET hConnect = WinHttpConnect(hSession, host.c_str(), port, 0);
  if (!hConnect) {
    out.error = "WinHttpConnect failed.";
    WinHttpCloseHandle(hSession);
    return;
  }
  DWORD flags = useTls ? WINHTTP_FLAG_SECURE : 0;
  HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"PATCH", objectName.c_str(), nullptr,
                                          WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
  if (!hRequest) {
    out.error = "WinHttpOpenRequest failed.";
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return;
  }
  std::wstring hdrs = L"Content-Type: application/json\r\nAuthorization: Bearer " + widen(bearerToken) + L"\r\n";
  if (!managerAppIdHeader.empty())
    hdrs += L"X-BSAFE-Manager-App-Id: " + widen(managerAppIdHeader) + L"\r\n";
  std::vector<char> body(jsonBody.begin(), jsonBody.end());
  if (!WinHttpSendRequest(hRequest, hdrs.c_str(), (DWORD)hdrs.size(),
                          body.empty() ? WINHTTP_NO_REQUEST_DATA : body.data(), (DWORD)body.size(),
                          (DWORD)body.size(), 0)) {
    out.error = "WinHttpSendRequest failed.";
    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return;
  }
  if (!WinHttpReceiveResponse(hRequest, nullptr)) {
    out.error = "WinHttpReceiveResponse failed.";
    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return;
  }
  DWORD status = 0;
  DWORD sz = sizeof(status);
  if (WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                          WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX)) {
    out.statusCode = status;
  }
  constexpr size_t kMaxBody = 2 * 1024 * 1024;
  for (;;) {
    DWORD avail = 0;
    if (!WinHttpQueryDataAvailable(hRequest, &avail)) {
      out.error = "WinHttpQueryDataAvailable failed.";
      break;
    }
    if (avail == 0) break;
    if (out.body.size() + avail > kMaxBody) {
      out.error = "Response too large.";
      break;
    }
    std::vector<char> buf(avail);
    DWORD read = 0;
    if (!WinHttpReadData(hRequest, buf.data(), avail, &read)) {
      out.error = "WinHttpReadData failed.";
      break;
    }
    out.body.append(buf.data(), read);
  }
  WinHttpCloseHandle(hRequest);
  WinHttpCloseHandle(hConnect);
  WinHttpCloseHandle(hSession);
}

/** After saving portal credentials, set connection label on licensing server (PATCH manager-tokens). */
static bool portal_push_connection_label(const std::string& portalBase, const std::string& bearerToken,
                                         const std::string& managerAppId, const std::string& label,
                                         std::string& errOut) {
  errOut.clear();
  std::wstring host, listPath;
  INTERNET_PORT port = 0;
  bool tls = true;
  std::string err;
  if (!portal_build_api_object_name(portalBase, L"api/account/manager-tokens", host, port, tls, listPath, err)) {
    errOut = err;
    return false;
  }
  PortalHttpResult listPr;
  portal_https_get_path(host, port, tls, listPath, bearerToken, trim_copy(managerAppId), listPr);
  if (!listPr.error.empty()) {
    errOut = listPr.error;
    return false;
  }
  if (listPr.statusCode != 200) {
    errOut = trim_copy(jget_str(listPr.body, "error"));
    if (errOut.empty()) errOut = "Could not list manager connections (HTTP " + std::to_string(listPr.statusCode) + ").";
    return false;
  }
  std::string tokenId;
  if (!portal_json_tokens_find_id_by_app_public_id(listPr.body, managerAppId, tokenId)) {
    errOut =
        "Could not find this manager app ID on the licensing server. Check the URL and app ID, or rename the "
        "connection on the website.";
    return false;
  }
  std::wstring idW = widen(tokenId);
  for (wchar_t c : idW) {
    if (!((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') || c == L'-' ||
          c == L'_')) {
      errOut = "Invalid manager token id in portal response.";
      return false;
    }
  }
  std::wstring patchObj = listPath;
  if (patchObj.empty() || patchObj.back() != L'/') patchObj += L"/";
  patchObj += idW;
  std::string patchJson = std::string("{\"label\":\"") + json_escape(label) + "\"}";
  PortalHttpResult patchPr;
  portal_https_patch_path(host, port, tls, patchObj, bearerToken, trim_copy(managerAppId), patchJson, patchPr);
  if (!patchPr.error.empty()) {
    errOut = patchPr.error;
    return false;
  }
  if (patchPr.statusCode != 200) {
    errOut = trim_copy(jget_str(patchPr.body, "error"));
    if (errOut.empty()) errOut = "Could not update connection name (HTTP " + std::to_string(patchPr.statusCode) + ").";
    return false;
  }
  return true;
}

static PortalHttpResult fetch_licensing_portal_overview(ServerState& st) {
  PortalHttpResult out;
  std::string base;
  std::string jwt;
  std::string mgrApp;
  {
    std::lock_guard<std::mutex> pl(st.portalCfgMtx);
    base = effective_portal_base_unlocked(st);
    jwt = st.portalJwt;
    mgrApp = st.portalManagerAppId;
  }
  if (jwt.empty()) {
    out.error = "No licensing connection configured.";
    return out;
  }
  std::wstring host, objectName;
  INTERNET_PORT port = 0;
  bool tls = true;
  std::string err;
  if (!portal_build_overview_object_name(base, host, port, tls, objectName, err)) {
    out.error = err;
    return out;
  }
  portal_https_get_path(host, port, tls, objectName, jwt, trim_copy(mgrApp), out);
  return out;
}

static bool valid_portal_license_key_field(const std::string& k) {
  std::string t = trim_copy(k);
  if (!valid_text_field(t, 64)) return false;
  if (t.size() < 10 || t.rfind("BSAFE-", 0) != 0) return false;
  return true;
}

static PortalHttpResult fetch_licensing_portal_revoke_activation(ServerState& st, const std::string& licenseKey,
                                                                   const std::string& machineId) {
  PortalHttpResult out;
  std::string base;
  std::string jwt;
  std::string mgrApp;
  {
    std::lock_guard<std::mutex> pl(st.portalCfgMtx);
    base = effective_portal_base_unlocked(st);
    jwt = st.portalJwt;
    mgrApp = st.portalManagerAppId;
  }
  if (jwt.empty()) {
    out.error = "No licensing connection configured.";
    return out;
  }
  std::wstring host, objectName;
  INTERNET_PORT port = 0;
  bool tls = true;
  std::string err;
  if (!portal_build_api_object_name(base, L"api/licenses/revoke", host, port, tls, objectName, err)) {
    out.error = err;
    return out;
  }
  std::ostringstream js;
  js << "{\"licenseKey\":\"" << json_escape(licenseKey) << "\",\"machineId\":\"" << json_escape(machineId) << "\"}";
  portal_https_post_path(host, port, tls, objectName, jwt, trim_copy(mgrApp), js.str(), out);
  return out;
}

static std::vector<std::string> read_jsonl_lines(const fs::path& p) {
  std::vector<std::string> out;
  std::ifstream f(p, std::ios::binary);
  if (!f) return out;
  std::string line;
  while (std::getline(f, line)) {
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
    if (!line.empty()) out.push_back(line);
  }
  return out;
}

static bool write_jsonl_lines_atomic(const fs::path& p, const std::vector<std::string>& lines) {
  std::error_code ec;
  fs::create_directories(p.parent_path(), ec);
  fs::path tmp = p;
  tmp += ".tmp";
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    for (const auto& line : lines) f << line << "\n";
    f.flush();
    if (!f.good()) return false;
  }
  restrict_credentials_file_acl(tmp);
  fs::rename(tmp, p, ec);
  if (ec) {
    ec.clear();
    fs::remove(p, ec);
    ec.clear();
    fs::rename(tmp, p, ec);
  }
  if (ec) {
    std::error_code ec2;
    fs::remove(tmp, ec2);
    return false;
  }
  restrict_credentials_file_acl(p);
  return true;
}

static std::string json_with_kind(const std::string& json, const std::string& kind) {
  std::string j = trim_copy(json);
  size_t end = j.rfind('}');
  if (end == std::string::npos) return "{\"kind\":\"" + json_escape(kind) + "\"}";
  j.insert(end, ",\"kind\":\"" + json_escape(kind) + "\"");
  return j;
}

static std::vector<std::string> read_state_kind_lines(ServerState& st, const std::string& kind) {
  std::lock_guard<std::mutex> lock(st.stateFileMtx);
  std::vector<std::string> out;
  auto lines = read_jsonl_lines(unified_state_path(st));
  for (const auto& line : lines) {
    if (iequals_ascii(jget_str(line, "kind"), kind)) out.push_back(line);
  }
  return out;
}

static bool write_state_kind_lines(ServerState& st, const std::string& kind, const std::vector<std::string>& kindLines) {
  std::lock_guard<std::mutex> lock(st.stateFileMtx);
  auto lines = read_jsonl_lines(unified_state_path(st));
  std::vector<std::string> merged;
  merged.reserve(lines.size() + kindLines.size());
  for (const auto& line : lines) {
    if (!iequals_ascii(jget_str(line, "kind"), kind)) merged.push_back(line);
  }
  merged.insert(merged.end(), kindLines.begin(), kindLines.end());
  return write_jsonl_lines_atomic(unified_state_path(st), merged);
}

// Fleet status probe: when the dashboard opens (or an operator calls
// POST /api/fleet/probe), nudge every registered agent to push heartbeat,
// live activity, and persisted <last_run> reports. WS-connected agents get
// an immediate {type:"sync_status"} frame; HTTP-polling agents are flagged
// for a one-shot sync_status on their next heartbeat response.
static std::mutex g_fleetProbeMtx;
static std::unordered_set<std::string> g_fleetProbeHttpPending;
static std::mutex g_fleetProbeDebounceMtx;
static std::chrono::steady_clock::time_point g_fleetProbeLastDash =
    std::chrono::steady_clock::time_point::min();
static constexpr int kFleetProbeDashDebounceSec = 25;

static std::vector<std::string> list_registered_agent_machines(ServerState& st) {
  std::vector<std::string> out;
  std::unordered_set<std::string> seen;
  std::lock_guard<std::mutex> lock(st.mtx);
  for (const auto& line : read_state_kind_lines(st, "agent")) {
    std::string machine = trim_copy(jget_str(line, "machine"));
    if (machine.empty() || iequals_ascii(machine, "unknown")) continue;
    std::string key = ascii_lower_copy(machine);
    if (!seen.insert(key).second) continue;
    out.push_back(machine);
  }
  return out;
}

static bool fleet_probe_take_http_sync_flag(const std::string& machine) {
  const std::string key = ascii_lower_copy(machine);
  std::lock_guard<std::mutex> lock(g_fleetProbeMtx);
  auto it = g_fleetProbeHttpPending.find(key);
  if (it == g_fleetProbeHttpPending.end()) return false;
  g_fleetProbeHttpPending.erase(it);
  return true;
}

static std::string fleet_probe_agents(ServerState& st) {
  const auto machines = list_registered_agent_machines(st);
  uint32_t wsPushed = 0;
  uint32_t httpFlagged = 0;
  {
    std::lock_guard<std::mutex> lock(g_fleetProbeMtx);
    g_fleetProbeHttpPending.clear();
    for (const auto& machine : machines) {
      if (ws_push_to_machine(machine, "{\"type\":\"sync_status\"}")) {
        wsPushed++;
      } else {
        g_fleetProbeHttpPending.insert(ascii_lower_copy(machine));
        httpFlagged++;
      }
    }
  }
  runtime_log(st.dataDir, "Fleet probe: machines=" + std::to_string(machines.size()) +
                              " ws=" + std::to_string(wsPushed) + " http_flagged=" + std::to_string(httpFlagged));
  std::ostringstream o;
  o << "{\"status\":\"ok\",\"machines\":" << machines.size()
    << ",\"ws_pushed\":" << wsPushed
    << ",\"http_flagged\":" << httpFlagged << "}\n";
  return o.str();
}

static void fleet_probe_agents_debounced_for_dashboard(ServerState& st) {
  const auto now = std::chrono::steady_clock::now();
  {
    std::lock_guard<std::mutex> lock(g_fleetProbeDebounceMtx);
    if (g_fleetProbeLastDash != std::chrono::steady_clock::time_point::min()) {
      const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(now - g_fleetProbeLastDash).count();
      if (elapsed < kFleetProbeDashDebounceSec) return;
    }
    g_fleetProbeLastDash = now;
  }
  (void)fleet_probe_agents(st);
}

static void save_groups_state(ServerState& st) {
  std::vector<std::string> lines;
  {
    std::lock_guard<std::mutex> lock(st.groupMtx);
    lines.reserve(st.groups.size());
    for (const auto& g : st.groups) {
      std::ostringstream o;
      o << "{\"group\":\"" << json_escape(g.groupName)
        << "\",\"description\":\"" << json_escape(g.description)
        << "\",\"machine\":\"" << json_escape(g.machine) << "\"}";
      lines.push_back(json_with_kind(o.str(), "group_membership"));
    }
  }
  write_state_kind_lines(st, "group_membership", lines);
}

static void load_groups_state(ServerState& st) {
  std::vector<GroupMembership> out;
  auto lines = read_state_kind_lines(st, "group_membership");
  for (const auto& json : lines) {
    GroupMembership g;
    g.groupName = trim_copy(jget_str(json, "group"));
    g.description = trim_copy(jget_str(json, "description"));
    g.machine = trim_copy(jget_str(json, "machine"));
    if (!g.groupName.empty()) out.push_back(g);
  }
  std::lock_guard<std::mutex> lock(st.groupMtx);
  st.groups.swap(out);
}

static bool is_default_site_name(const std::string& groupName) {
  return iequals_ascii(groupName, kDefaultSiteGroupName);
}

// Caller must hold st.groupMtx.
static void ensure_default_site_meta_row_unlocked(ServerState& st) {
  for (const auto& g : st.groups) {
    if (is_default_site_name(g.groupName) && g.machine.empty()) return;
  }
  GroupMembership meta;
  meta.groupName = kDefaultSiteGroupName;
  meta.description = kDefaultSiteDescription;
  meta.machine = "";
  st.groups.push_back(meta);
}

// If the machine is not in any site, add it to the default site (creates meta row if needed).
static void ensure_machine_in_default_site(ServerState& st, const std::string& machine) {
  if (!valid_name_field(machine, 128)) return;
  bool needSave = false;
  {
    std::lock_guard<std::mutex> lock(st.groupMtx);
    for (const auto& g : st.groups) {
      if (!g.machine.empty() && iequals_ascii(g.machine, machine)) return;
    }
    ensure_default_site_meta_row_unlocked(st);
    GroupMembership m;
    m.groupName = kDefaultSiteGroupName;
    m.description = "";
    m.machine = machine;
    st.groups.push_back(m);
    needSave = true;
  }
  if (needSave) save_groups_state(st);
}

// One-time / startup: assign any registered agent machine that has no site row yet.
static void backfill_agents_into_default_site(ServerState& st) {
  std::vector<std::string> machines;
  {
    std::lock_guard<std::mutex> lock(st.mtx);
    auto lines = read_state_kind_lines(st, "agent");
    std::unordered_set<std::string> seenLower;
    for (const auto& line : lines) {
      std::string m = trim_copy(jget_str(line, "machine"));
      if (m.empty()) continue;
      std::string lk = ascii_lower_copy(m);
      if (seenLower.count(lk)) continue;
      seenLower.insert(lk);
      machines.push_back(m);
    }
  }
  bool changed = false;
  {
    std::lock_guard<std::mutex> lock(st.groupMtx);
    for (const auto& mach : machines) {
      if (!valid_name_field(mach, 128)) continue;
      bool hasAny = false;
      for (const auto& g : st.groups) {
        if (!g.machine.empty() && iequals_ascii(g.machine, mach)) {
          hasAny = true;
          break;
        }
      }
      if (hasAny) continue;
      ensure_default_site_meta_row_unlocked(st);
      GroupMembership m;
      m.groupName = kDefaultSiteGroupName;
      m.description = "";
      m.machine = mach;
      st.groups.push_back(m);
      changed = true;
    }
  }
  if (changed) save_groups_state(st);
}

static bool upsert_group(ServerState& st, const std::string& groupName, const std::string& description) {
  if (!valid_name_field(groupName, 64)) return false;
  std::lock_guard<std::mutex> lock(st.groupMtx);
  bool found = false;
  for (auto& g : st.groups) {
    if (iequals_ascii(g.groupName, groupName)) {
      g.groupName = groupName;
      g.description = description;
      found = true;
    }
  }
  if (!found) {
    GroupMembership g;
    g.groupName = groupName;
    g.description = description;
    g.machine = "";
    st.groups.push_back(g);
  }
  return true;
}

static bool add_machine_to_group(ServerState& st, const std::string& groupName, const std::string& machine) {
  if (!valid_name_field(groupName, 64) || !valid_name_field(machine, 128)) return false;
  std::lock_guard<std::mutex> lock(st.groupMtx);
  if (is_default_site_name(groupName)) {
    for (auto it = st.groups.begin(); it != st.groups.end(); ) {
      if (!it->machine.empty() && iequals_ascii(it->machine, machine) && !is_default_site_name(it->groupName))
        it = st.groups.erase(it);
      else
        ++it;
    }
  } else {
    for (auto it = st.groups.begin(); it != st.groups.end(); ) {
      if (is_default_site_name(it->groupName) && !it->machine.empty() && iequals_ascii(it->machine, machine))
        it = st.groups.erase(it);
      else
        ++it;
    }
  }
  bool foundGroup = false;
  bool foundMembership = false;
  std::string desc;
  for (const auto& g : st.groups) {
    if (iequals_ascii(g.groupName, groupName)) {
      foundGroup = true;
      if (desc.empty()) desc = g.description;
      if (!g.machine.empty() && iequals_ascii(g.machine, machine)) foundMembership = true;
    }
  }
  if (!foundGroup) {
    GroupMembership meta;
    meta.groupName = groupName;
    meta.description = "";
    meta.machine = "";
    st.groups.push_back(meta);
  }
  if (!foundMembership) {
    GroupMembership m;
    m.groupName = groupName;
    m.description = desc;
    m.machine = machine;
    st.groups.push_back(m);
  }
  return true;
}

static size_t remove_machine_from_group(ServerState& st, const std::string& groupName, const std::string& machine) {
  std::lock_guard<std::mutex> lock(st.groupMtx);
  size_t removed = 0;
  for (auto it = st.groups.begin(); it != st.groups.end(); ) {
    if (iequals_ascii(it->groupName, groupName) && iequals_ascii(it->machine, machine) && !it->machine.empty()) {
      it = st.groups.erase(it);
      ++removed;
    } else {
      ++it;
    }
  }
  return removed;
}

// Remove this machine from every site row (including default). Caller saves state if return > 0.
static size_t remove_all_site_memberships_for_machine(ServerState& st, const std::string& machine) {
  if (!valid_name_field(machine, 128)) return 0;
  std::lock_guard<std::mutex> lock(st.groupMtx);
  size_t removed = 0;
  for (auto it = st.groups.begin(); it != st.groups.end(); ) {
    if (!it->machine.empty() && iequals_ascii(it->machine, machine)) {
      it = st.groups.erase(it);
      ++removed;
    } else {
      ++it;
    }
  }
  return removed;
}

static size_t delete_group(ServerState& st, const std::string& groupName) {
  std::lock_guard<std::mutex> lock(st.groupMtx);
  size_t removed = 0;
  for (auto it = st.groups.begin(); it != st.groups.end(); ) {
    if (iequals_ascii(it->groupName, groupName)) {
      it = st.groups.erase(it);
      ++removed;
    } else {
      ++it;
    }
  }
  return removed;
}

static bool machine_in_group(ServerState& st, const std::string& machine, const std::string& groupName) {
  std::lock_guard<std::mutex> lock(st.groupMtx);
  for (const auto& g : st.groups) {
    if (iequals_ascii(g.groupName, groupName) && !g.machine.empty() && iequals_ascii(g.machine, machine)) return true;
  }
  return false;
}

static std::string groups_json(ServerState& st) {
  struct GroupView {
    std::string name;
    std::string desc;
    std::vector<std::string> machines;
  };
  std::vector<GroupView> views;
  {
    std::lock_guard<std::mutex> lock(st.groupMtx);
    for (const auto& g : st.groups) {
      auto it = std::find_if(views.begin(), views.end(), [&](const GroupView& v){ return iequals_ascii(v.name, g.groupName); });
      if (it == views.end()) {
        GroupView v;
        v.name = g.groupName;
        v.desc = g.description;
        if (!g.machine.empty()) v.machines.push_back(g.machine);
        views.push_back(v);
      } else {
        if (!g.description.empty()) it->desc = g.description;
        if (!g.machine.empty()) {
          bool dup = false;
          for (const auto& m : it->machines) if (iequals_ascii(m, g.machine)) { dup = true; break; }
          if (!dup) it->machines.push_back(g.machine);
        }
      }
    }
  }
  std::sort(views.begin(), views.end(), [](const GroupView& a, const GroupView& b){ return ascii_lower_copy(a.name) < ascii_lower_copy(b.name); });
  std::ostringstream o;
  o << "[";
  for (size_t i = 0; i < views.size(); ++i) {
    if (i) o << ",";
    o << "{\"name\":\"" << json_escape(views[i].name)
      << "\",\"description\":\"" << json_escape(views[i].desc)
      << "\",\"machines\":[";
    for (size_t j = 0; j < views[i].machines.size(); ++j) {
      if (j) o << ",";
      o << "\"" << json_escape(views[i].machines[j]) << "\"";
    }
    o << "]}";
  }
  o << "]";
  return o.str();
}

// SECURITY (D2): non-admin users start with NO access. Empty scopes mean
// "this user has not been granted any machines yet" rather than the historic
// "this user implicitly sees everything", which silently elevated brand-new
// non-admin users to full visibility. To grant cross-fleet access an admin
// must now explicitly assign the literal '*' wildcard in scopeMachines (or
// '*' in scopeGroups for all groups).
static bool user_can_access_machine(ServerState& st, const Session& session, const std::string& machine) {
  std::string role = normalize_role(session.role);
  if (role == "superadmin" || role == "admin") return true;
  if (!valid_name_field(machine, 128)) return false;
  auto users = load_users(users_db_path(st.dataDir));
  auto it = std::find_if(users.begin(), users.end(), [&](const UserRecord& u){ return u.username == session.username; });
  if (it == users.end()) return false;
  auto machineScopes = split_csv_tokens(it->scopeMachines);
  auto groupScopes = split_csv_tokens(it->scopeGroups);
  // Explicit "all machines" wildcard (must be set deliberately by an admin).
  for (const auto& m : machineScopes) if (m == "*") return true;
  for (const auto& g : groupScopes)   if (g == "*") return true;
  // Empty scopes = no access (was previously "see everything").
  if (machineScopes.empty() && groupScopes.empty()) return false;
  for (const auto& m : machineScopes) if (iequals_ascii(m, machine)) return true;
  for (const auto& g : groupScopes) if (machine_in_group(st, machine, g)) return true;
  return false;
}

static void dash_broadcast_for_machine(ServerState& st, const std::string& machine, const std::string& json) {
  // E3: stamp every broadcast with a monotonic seq and remember it in the
  // ring buffer so reconnecting dashboards can ask for the delta.
  uint64_t seq = dash_next_seq();
  std::string framed = dash_wrap_seq(seq, json);
  dash_ring_record(seq, machine, framed);

  std::string machineLower = ascii_lower_copy(machine);
  std::vector<std::shared_ptr<DashClient>> targets;
  {
    std::lock_guard<std::mutex> lock(g_dashClientsMtx);
    for (auto& kv : g_dashClients) {
      auto& dc = kv.second;
      std::lock_guard<std::mutex> slock(dc->subMtx);
      if (!dc->subscribedMachines.count("*") && !dc->subscribedMachines.count(machineLower)) continue;
      Session scopeSession;
      scopeSession.username = dc->username;
      scopeSession.role = dc->role;
      if (!user_can_access_machine(st, scopeSession, machine)) continue;
      targets.push_back(dc);
    }
  }
  for (auto& dc : targets) dash_push(dc, framed);
}

// Dashboard read: same shape as groups_json but only machines the session may access (admins use groups_json).
static std::string groups_json_scoped(ServerState& st, const Session& session) {
  struct GroupView {
    std::string name;
    std::string desc;
    std::vector<std::string> machines;
  };
  std::vector<GroupView> views;
  {
    std::lock_guard<std::mutex> lock(st.groupMtx);
    for (const auto& g : st.groups) {
      auto it = std::find_if(views.begin(), views.end(), [&](const GroupView& v){ return iequals_ascii(v.name, g.groupName); });
      if (it == views.end()) {
        GroupView v;
        v.name = g.groupName;
        v.desc = g.description;
        if (!g.machine.empty()) v.machines.push_back(g.machine);
        views.push_back(std::move(v));
      } else {
        if (!g.description.empty()) it->desc = g.description;
        if (!g.machine.empty()) {
          bool dup = false;
          for (const auto& m : it->machines) if (iequals_ascii(m, g.machine)) { dup = true; break; }
          if (!dup) it->machines.push_back(g.machine);
        }
      }
    }
  }
  std::sort(views.begin(), views.end(), [](const GroupView& a, const GroupView& b){ return ascii_lower_copy(a.name) < ascii_lower_copy(b.name); });
  std::ostringstream o;
  o << "[";
  bool firstOut = true;
  for (const auto& v : views) {
    std::vector<std::string> visible;
    visible.reserve(v.machines.size());
    for (const auto& m : v.machines) {
      if (user_can_access_machine(st, session, m)) visible.push_back(m);
    }
    if (visible.empty()) continue;
    if (!firstOut) o << ",";
    firstOut = false;
    o << "{\"name\":\"" << json_escape(v.name)
      << "\",\"description\":\"" << json_escape(v.desc)
      << "\",\"machines\":[";
    for (size_t j = 0; j < visible.size(); ++j) {
      if (j) o << ",";
      o << "\"" << json_escape(visible[j]) << "\"";
    }
    o << "]}";
  }
  o << "]";
  return o.str();
}

static constexpr time_t kTerminalActivityTtlSec = 120;
static constexpr time_t kStaleRunningTtlSec     = 300;

// Persist the current activity map to the state file.  Caller must hold activityMtx.
static void persist_activities_locked(ServerState& st) {
  std::vector<std::string> lines;
  lines.reserve(st.activities.size());
  for (const auto& kv : st.activities) {
    const auto& e = kv.second;
    std::ostringstream o;
    o << "{\"operation\":\"" << json_escape(e.operation)
      << "\",\"status\":\"" << json_escape(e.status)
      << "\",\"machine\":\"" << json_escape(e.machine)
      << "\",\"volume\":\"" << json_escape(e.volume)
      << "\",\"plan_name\":\"" << json_escape(e.planName)
      << "\",\"plan_type\":\"" << json_escape(e.planType)
      << "\",\"phase\":\"" << json_escape(e.phase)
      << "\",\"timestamp\":\"" << json_escape(e.timestampUtc)
      << "\",\"bytes_processed\":" << e.bytesProcessed
      << ",\"progress_pct\":" << e.progressPct
      << ",\"avg_bps\":" << e.avgBps
      << ",\"win_bps\":" << e.winBps
      << ",\"eta_sec\":" << e.etaSec
      << ",\"elapsed_sec\":" << e.elapsedSec
      << ",\"error\":\"" << json_escape(e.errorMessage)
      << "\",\"received_at\":" << (uint64_t)e.receivedAt << "}";
    lines.push_back(json_with_kind(o.str(), "activity"));
  }
  write_state_kind_lines(st, "activity", lines);
}

// Expire stale entries.  Caller must hold activityMtx.  Returns true if anything was removed.
static bool expire_activities_locked(ServerState& st) {
  time_t now = time(nullptr);
  bool changed = false;
  for (auto it = st.activities.begin(); it != st.activities.end(); ) {
    const auto& e = it->second;
    bool terminal = (e.status != "running");
    bool staleRunning = (e.status == "running" && (now - e.receivedAt) > kStaleRunningTtlSec);
    if ((terminal && (now - e.receivedAt) > kTerminalActivityTtlSec) || staleRunning) {
      it = st.activities.erase(it);
      changed = true;
    } else {
      ++it;
    }
  }
  return changed;
}

// Upsert an activity event. Terminal statuses (success, failure, cancelled) are
// kept for 2 minutes so the dashboard can show the final state, then expired.
// Running entries with no update for 5 minutes are treated as stale and expired.
static void upsert_activity(ServerState& st, const std::string& json) {
  std::string op     = jget_str(json, "operation");
  std::string status = jget_str(json, "status");
  std::string machine= jget_str(json, "machine");
  std::string volume = jget_str(json, "volume");
  std::string planName = jget_str(json, "plan_name");
  std::string planType = jget_str(json, "plan_type");
  if (planName.empty()) planName = "default";

  ActivityEntry ae;
  ae.operation     = op;
  ae.status        = status;
  ae.machine       = machine;
  ae.volume        = volume;
  ae.planName      = planName;
  ae.planType      = planType;
  ae.phase         = jget_str(json, "phase");
  ae.timestampUtc  = jget_str(json, "timestamp");
  ae.errorMessage  = jget_str(json, "error");
  ae.receivedAt    = time(nullptr);

  ae.bytesProcessed = jget_u64(json, "bytes_processed");
  ae.progressPct    = (int)jget_u64(json, "progress_pct");
  ae.avgBps         = jget_u64(json, "avg_bps");
  ae.winBps         = jget_u64(json, "win_bps");
  ae.etaSec         = jget_u64(json, "eta_sec");
  ae.elapsedSec     = jget_u64(json, "elapsed_sec");
  if (json.find("\"progress_pct\"") == std::string::npos) ae.progressPct = -1;

  std::string key = machine + "|" + planName + "|" + op + "|" + volume;

  std::lock_guard<std::mutex> lock(st.activityMtx);
  expire_activities_locked(st);
  st.activities[key] = ae;
  persist_activities_locked(st);
}

// Reconcile activity state from a heartbeat.  If the agent reports idle,
// remove all "running" entries for that machine (they are stale).
// Returns the list of cleared keys for logging.
static std::vector<std::string> reconcile_heartbeat_activity(
    ServerState& st, const std::string& machine, const std::string& heartbeatJson) {
  std::string actStatus = trim_copy(jget_str(heartbeatJson, "activity_status"));
  std::vector<std::string> cleared;
  if (actStatus.empty()) return cleared;   // old agent without activity_status

  std::lock_guard<std::mutex> lock(st.activityMtx);

  if (actStatus == "idle") {
    for (auto it = st.activities.begin(); it != st.activities.end(); ) {
      if (it->second.status == "running" && iequals_ascii(it->second.machine, machine)) {
        cleared.push_back(it->first);
        it = st.activities.erase(it);
      } else {
        ++it;
      }
    }
  }

  expire_activities_locked(st);

  if (!cleared.empty())
    persist_activities_locked(st);

  return cleared;
}

static std::string load_activities_json(ServerState& st) {
  std::lock_guard<std::mutex> lock(st.activityMtx);
  expire_activities_locked(st);

  std::ostringstream o;
  o << "[";
  bool first = true;
  for (const auto& kv : st.activities) {
    const auto& e = kv.second;
    if (!first) o << ",";
    first = false;
    o << "{\"operation\":\"" << json_escape(e.operation)
      << "\",\"status\":\"" << json_escape(e.status)
      << "\",\"machine\":\"" << json_escape(e.machine)
      << "\",\"volume\":\"" << json_escape(e.volume)
      << "\",\"plan_name\":\"" << json_escape(e.planName)
      << "\",\"plan_type\":\"" << json_escape(e.planType)
      << "\",\"phase\":\"" << json_escape(e.phase)
      << "\",\"timestamp\":\"" << json_escape(e.timestampUtc)
      << "\",\"bytes_processed\":" << e.bytesProcessed
      << ",\"progress_pct\":" << e.progressPct
      << ",\"avg_bps\":" << e.avgBps
      << ",\"win_bps\":" << e.winBps
      << ",\"eta_sec\":" << e.etaSec
      << ",\"elapsed_sec\":" << e.elapsedSec;
    if (!e.errorMessage.empty())
      o << ",\"error\":\"" << json_escape(e.errorMessage) << "\"";
    o << "}";
  }
  o << "]";
  return o.str();
}

static void load_activities_state(ServerState& st) {
  std::lock_guard<std::mutex> lock(st.activityMtx);
  st.activities.clear();
  auto lines = read_state_kind_lines(st, "activity");
  for (const auto& json : lines) {
    ActivityEntry ae;
    ae.operation = jget_str(json, "operation");
    ae.status = jget_str(json, "status");
    ae.machine = jget_str(json, "machine");
    ae.volume = jget_str(json, "volume");
    ae.planName = jget_str(json, "plan_name");
    if (ae.planName.empty()) ae.planName = "default";
    ae.planType = jget_str(json, "plan_type");
    ae.phase = jget_str(json, "phase");
    ae.timestampUtc = jget_str(json, "timestamp");
    ae.errorMessage = jget_str(json, "error");
    ae.bytesProcessed = jget_u64(json, "bytes_processed");
    ae.progressPct = (int)jget_u64(json, "progress_pct");
    ae.avgBps = jget_u64(json, "avg_bps");
    ae.winBps = jget_u64(json, "win_bps");
    ae.etaSec = jget_u64(json, "eta_sec");
    ae.elapsedSec = jget_u64(json, "elapsed_sec");
    if (json.find("\"progress_pct\"") == std::string::npos) ae.progressPct = -1;
    ae.receivedAt = (time_t)jget_u64(json, "received_at");
    if (ae.receivedAt == 0) ae.receivedAt = time(nullptr);
    std::string key = ae.machine + "|" + ae.planName + "|" + ae.operation + "|" + ae.volume;
    st.activities[key] = ae;
  }
}

// ---------------------------------------------------------------------------
// Remote command queue helpers
// ---------------------------------------------------------------------------

static std::string gen_cmd_id() {
  // Simple unique ID: timestamp + random hex
  char buf[64];
  SYSTEMTIME st;
  GetSystemTime(&st);
  sprintf_s(buf, "%04d%02d%02d%02d%02d%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
  std::string id(buf);
  return id + "-" + random_hex(16);
}

static void save_commands_to_disk(ServerState& st) {
  std::vector<std::string> lines;
  lines.reserve(st.commands.size());
  for (const auto& c : st.commands) {
    std::ostringstream f;
    f << "{\"id\":\"" << json_escape(c.id) << "\",\"machine\":\"" << json_escape(c.machine)
      << "\",\"plan_name\":\"" << json_escape(c.planName)
      << "\",\"command\":\"" << json_escape(c.command) << "\",\"args\":\"" << json_escape(c.args)
      << "\",\"schedule_utc\":\"" << json_escape(c.scheduleUtc)
      << "\",\"correlation_id\":\"" << json_escape(c.correlationId)
      << "\",\"status\":\"" << json_escape(c.status) << "\",\"created\":\"" << json_escape(c.createdUtc)
      << "\",\"createdBy\":\"" << json_escape(c.createdBy) << "\",\"result\":\"" << json_escape(c.resultMsg)
      << "\",\"finished\":\"" << json_escape(c.finishedUtc)
      << "\",\"acked\":\"" << json_escape(c.ackedUtc)
      << "\",\"ack_count\":" << c.ackCount
      << ",\"result_count\":" << c.resultCount
      << ",\"dup_ack_count\":" << c.duplicateAckCount
      << ",\"dup_result_count\":" << c.duplicateResultCount << "}";
    lines.push_back(json_with_kind(f.str(), "command"));
  }
  write_state_kind_lines(st, "command", lines);
}

static void load_commands_from_disk(ServerState& st) {
  auto lines = read_state_kind_lines(st, "command");
  for (const auto& json : lines) {
    RemoteCommand c;
    c.id          = jget_str(json, "id");
    c.machine     = jget_str(json, "machine");
    c.planName    = jget_str(json, "plan_name");
    if (c.planName.empty()) c.planName = "default";
    c.command     = jget_str(json, "command");
    c.args        = jget_str(json, "args");
    c.scheduleUtc = trim_copy(jget_str(json, "schedule_utc"));
    c.correlationId = jget_str(json, "correlation_id");
    c.status      = jget_str(json, "status");
    c.createdUtc  = jget_str(json, "created");
    c.createdBy   = jget_str(json, "createdBy");
    c.resultMsg   = jget_str(json, "result");
    c.finishedUtc = jget_str(json, "finished");
    c.ackedUtc    = jget_str(json, "acked");
    c.ackCount = (uint32_t)jget_u64(json, "ack_count");
    c.resultCount = (uint32_t)jget_u64(json, "result_count");
    c.duplicateAckCount = (uint32_t)jget_u64(json, "dup_ack_count");
    c.duplicateResultCount = (uint32_t)jget_u64(json, "dup_result_count");
    if (!c.id.empty()) st.commands.push_back(c);
  }
  // Sort newest first
  std::sort(st.commands.begin(), st.commands.end(),
    [](const RemoteCommand& a, const RemoteCommand& b){ return a.createdUtc > b.createdUtc; });
}

static std::string commands_json_for_machine(ServerState& st, const std::string& machine, const std::string& planName) {
  std::lock_guard<std::mutex> lock(st.cmdMtx);
  std::ostringstream o;
  o << "[";
  bool first = true;
  for (const auto& c : st.commands) {
    if (!machine.empty() && !iequals_ascii(c.machine, machine)) continue;
    if (!planName.empty() && !iequals_ascii(c.planName, planName)) continue;
    if (!first) o << ",";
    first = false;
    o << "{\"id\":\"" << json_escape(c.id) << "\",\"machine\":\"" << json_escape(c.machine)
      << "\",\"plan_name\":\"" << json_escape(c.planName)
      << "\",\"command\":\"" << json_escape(c.command) << "\",\"args\":\"" << json_escape(c.args)
      << "\",\"schedule_utc\":\"" << json_escape(c.scheduleUtc)
      << "\",\"correlation_id\":\"" << json_escape(c.correlationId)
      << "\",\"status\":\"" << json_escape(c.status) << "\",\"created\":\"" << json_escape(c.createdUtc)
      << "\",\"createdBy\":\"" << json_escape(c.createdBy) << "\",\"result\":\"" << json_escape(c.resultMsg)
      << "\",\"finished\":\"" << json_escape(c.finishedUtc)
      << "\",\"ack_count\":" << c.ackCount
      << ",\"result_count\":" << c.resultCount
      << ",\"dup_ack_count\":" << c.duplicateAckCount
      << ",\"dup_result_count\":" << c.duplicateResultCount << "}";
  }
  o << "]";
  return o.str();
}

static std::string pending_commands_json(ServerState& st, const std::string& machine, const std::string& planName) {
  std::lock_guard<std::mutex> lock(st.cmdMtx);
  std::ostringstream o;
  o << "[";
  bool first = true;
  const std::string nowUtc = iso_utc_now();
  // NOTE: unlike the WS reconnect path, we intentionally do NOT filter by the
  // `dispatched` flag here. HTTP polling runs at a slow (~30s) cadence, so
  // redelivery is bounded and the agent's two-phase dedup (inflight +
  // persistent completed) catches duplicates cleanly. Filtering here would
  // turn a missed /result delivery into a silently lost command for HTTP
  // fallback agents that have no WS reconnect to retrigger.
  for (const auto& c : st.commands) {
    const bool due = c.scheduleUtc.empty() || c.scheduleUtc <= nowUtc;
    if (iequals_ascii(c.machine, machine) && c.status == "pending" && due) {
      if (!first) o << ",";
      first = false;
      o << "{\"id\":\"" << json_escape(c.id) << "\",\"command\":\"" << json_escape(c.command)
        << "\",\"args\":\"" << json_escape(c.args) << "\",\"plan_name\":\"" << json_escape(c.planName)
        << "\",\"schedule_utc\":\"" << json_escape(c.scheduleUtc)
        << "\",\"correlation_id\":\"" << json_escape(c.correlationId) << "\"}";
    }
  }
  o << "]";
  return o.str();
}

static void save_report(ServerState& st, const std::string& json) {
  std::lock_guard<std::mutex> lock(st.mtx);
  auto lines = read_state_kind_lines(st, "report");
  const std::string machine = trim_copy(jget_str(json, "machine"));
  const std::string op = trim_copy(jget_str(json, "operation"));
  const std::string finished = trim_copy(jget_str(json, "finished"));
  std::string plan = trim_copy(jget_str(json, "plan_name"));
  if (plan.empty()) plan = "default";
  const std::string row = json_with_kind(json, "report");
  if (!machine.empty() && !op.empty() && !finished.empty()) {
    for (auto& line : lines) {
      if (!iequals_ascii(trim_copy(jget_str(line, "machine")), machine)) continue;
      if (trim_copy(jget_str(line, "operation")) != op) continue;
      std::string linePlan = trim_copy(jget_str(line, "plan_name"));
      if (linePlan.empty()) linePlan = "default";
      if (linePlan != plan) continue;
      if (trim_copy(jget_str(line, "finished")) != finished) continue;
      line = row;
      write_state_kind_lines(st, "report", lines);
      return;
    }
  }
  lines.push_back(row);
  // Keep bounded report history.
  if (lines.size() > 5000) lines.erase(lines.begin(), lines.begin() + (lines.size() - 5000));
  write_state_kind_lines(st, "report", lines);
}

static void save_update_event(ServerState& st, const std::string& json) {
  std::lock_guard<std::mutex> lock(st.mtx);
  auto lines = read_state_kind_lines(st, "update_event");
  lines.push_back(json_with_kind(json, "update_event"));
  if (lines.size() > 5000) lines.erase(lines.begin(), lines.begin() + (lines.size() - 5000));
  write_state_kind_lines(st, "update_event", lines);
}

static constexpr size_t kMaxAgentLogLinesPersist = 15000;
static constexpr size_t kMaxAgentLogLinesReturn = 1200;

// Normalize and append one agent log row (without "kind"; json_with_kind adds it). Returns empty on reject.
static std::string normalize_agent_log_row(const std::string& rawJson) {
  std::string machine = trim_copy(jget_str(rawJson, "machine"));
  std::string level = ascii_lower_copy(trim_copy(jget_str(rawJson, "level")));
  std::string message = trim_copy(jget_str(rawJson, "message"));
  if (!valid_name_field(machine, 128)) return {};
  if (level != "info" && level != "warning" && level != "error") return {};
  if (!valid_text_field(message, 2048)) return {};

  std::string planName = trim_copy(jget_str(rawJson, "plan_name"));
  if (planName.empty()) planName = "default";
  if (!valid_name_field(planName, 64, true)) return {};

  std::string eventType = trim_copy(jget_str(rawJson, "event_type"));
  if (eventType.empty()) eventType = "agent";
  if (!valid_name_field(eventType, 64, true)) return {};

  std::string operation = trim_copy(jget_str(rawJson, "operation"));
  if (!operation.empty() && !valid_name_field(operation, 48, true)) return {};

  std::string source = trim_copy(jget_str(rawJson, "source"));
  if (!source.empty() && !valid_name_field(source, 32, true)) return {};

  std::string ts = trim_copy(jget_str(rawJson, "timestamp"));
  if (ts.empty() || !valid_text_field(ts, 48, true)) ts = iso_utc_now();

  std::string repo = trim_copy(jget_str(rawJson, "repo"));
  if (!valid_text_field(repo, 1024, true)) return {};

  std::string scheduleMode = trim_copy(jget_str(rawJson, "schedule_mode"));
  if (!valid_text_field(scheduleMode, 64, true)) return {};

  std::string scheduleTimeSpec = trim_copy(jget_str(rawJson, "schedule_time_spec"));
  if (!valid_text_field(scheduleTimeSpec, 128, true)) return {};

  std::string errSnip = trim_copy(jget_str(rawJson, "error_snippet"));
  if (!valid_text_field(errSnip, 2048, true)) return {};

  int64_t exitCode = (int64_t)jget_u64(rawJson, "exit_code");
  if (exitCode > 0x7fffffffLL) exitCode = 0x7fffffffLL;

  std::string id = trim_copy(jget_str(rawJson, "id"));
  if (id.empty() || !valid_name_field(id, 96, true)) id = std::string("log-") + random_hex(12);

  std::ostringstream o;
  o << "{\"id\":\"" << json_escape(id) << "\""
    << ",\"machine\":\"" << json_escape(machine) << "\""
    << ",\"plan_name\":\"" << json_escape(planName) << "\""
    << ",\"event_type\":\"" << json_escape(eventType) << "\""
    << ",\"level\":\"" << json_escape(level) << "\""
    << ",\"operation\":\"" << json_escape(operation) << "\""
    << ",\"source\":\"" << json_escape(source) << "\""
    << ",\"message\":\"" << json_escape(message) << "\""
    << ",\"timestamp\":\"" << json_escape(ts) << "\""
    << ",\"received_at\":" << (uint64_t)time(nullptr)
    << ",\"exit_code\":" << exitCode;
  if (!repo.empty()) o << ",\"repo\":\"" << json_escape(repo) << "\"";
  if (!scheduleMode.empty()) o << ",\"schedule_mode\":\"" << json_escape(scheduleMode) << "\"";
  if (!scheduleTimeSpec.empty()) o << ",\"schedule_time_spec\":\"" << json_escape(scheduleTimeSpec) << "\"";
  if (!errSnip.empty()) o << ",\"error_snippet\":\"" << json_escape(errSnip) << "\"";
  o << "}";
  return o.str();
}

static void save_agent_logs_batch(ServerState& st, const std::vector<std::string>& normalizedRows) {
  if (normalizedRows.empty()) return;
  std::lock_guard<std::mutex> lock(st.mtx);
  auto lines = read_state_kind_lines(st, "agent_log");
  for (const auto& row : normalizedRows) lines.push_back(json_with_kind(row, "agent_log"));
  if (lines.size() > kMaxAgentLogLinesPersist)
    lines.erase(lines.begin(), lines.begin() + (lines.size() - kMaxAgentLogLinesPersist));
  write_state_kind_lines(st, "agent_log", lines);
}

static std::string load_agent_logs_json(ServerState& st) {
  std::lock_guard<std::mutex> lock(st.mtx);
  auto lines = read_state_kind_lines(st, "agent_log");
  if (lines.size() > kMaxAgentLogLinesReturn) lines.erase(lines.begin(), lines.end() - kMaxAgentLogLinesReturn);
  std::ostringstream o;
  o << "[\n";
  bool first = true;
  for (size_t i = 0; i < lines.size(); ++i) {
    std::string json = lines[i];
    while (!json.empty() && (json.back() == '\n' || json.back() == '\r')) json.pop_back();
    if (!first) o << ",\n";
    o << json;
    first = false;
  }
  o << "\n]";
  return o.str();
}

static std::string load_agent_logs_json_scoped(ServerState& st, const Session& session) {
  std::string role = normalize_role(session.role);
  if (role == "superadmin" || role == "admin") return load_agent_logs_json(st);
  std::lock_guard<std::mutex> lock(st.mtx);
  auto lines = read_state_kind_lines(st, "agent_log");
  if (lines.size() > kMaxAgentLogLinesReturn) lines.erase(lines.begin(), lines.end() - kMaxAgentLogLinesReturn);
  std::ostringstream o;
  o << "[";
  bool first = true;
  for (const auto& line : lines) {
    std::string machine = trim_copy(jget_str(line, "machine"));
    if (!user_can_access_machine(st, session, machine)) continue;
    std::string json = line;
    while (!json.empty() && (json.back() == '\n' || json.back() == '\r')) json.pop_back();
    if (!first) o << ",";
    o << json;
    first = false;
  }
  o << "]";
  return o.str();
}

static size_t remove_agent_logs_for_agent(ServerState& st, const std::string& machine, const std::string& planName) {
  std::lock_guard<std::mutex> lock(st.mtx);
  auto lines = read_state_kind_lines(st, "agent_log");
  std::vector<std::string> kept;
  kept.reserve(lines.size());
  size_t removed = 0;
  for (const auto& json : lines) {
    std::string m = trim_copy(jget_str(json, "machine"));
    std::string p = trim_copy(jget_str(json, "plan_name"));
    if (p.empty()) p = "default";
    const bool match = iequals_ascii(m, machine) && (planName.empty() || iequals_ascii(p, planName));
    if (match)
      ++removed;
    else
      kept.push_back(json);
  }
  if (removed > 0) write_state_kind_lines(st, "agent_log", kept);
  return removed;
}

static size_t remove_agent_alert_logs_scoped(ServerState& st, const Session& session) {
  std::lock_guard<std::mutex> lock(st.mtx);
  auto lines = read_state_kind_lines(st, "agent_log");
  std::vector<std::string> kept;
  kept.reserve(lines.size());
  size_t removed = 0;
  for (const auto& json : lines) {
    std::string level = ascii_lower_copy(trim_copy(jget_str(json, "level")));
    bool isAlert = (level == "warning" || level == "error");
    if (isAlert) {
      std::string machine = trim_copy(jget_str(json, "machine"));
      if (user_can_access_machine(st, session, machine)) {
        ++removed;
        continue;
      }
    }
    kept.push_back(json);
  }
  if (removed > 0) write_state_kind_lines(st, "agent_log", kept);
  return removed;
}

static std::string load_reports_json(ServerState& st) {
  std::lock_guard<std::mutex> lock(st.mtx);
  auto lines = read_state_kind_lines(st, "report");
  if (lines.size() > 500) lines.erase(lines.begin(), lines.end() - 500);

  std::ostringstream o;
  o << "[\n";
  bool first = true;
  for (size_t i = 0; i < lines.size(); ++i) {
    std::string json = lines[i];
    while (!json.empty() && (json.back() == '\n' || json.back() == '\r')) json.pop_back();
    if (!first) o << ",\n";
    o << json;
    first = false;
  }
  o << "\n]";
  return o.str();
}

// ---------------------------------------------------------------------------
// Agent registration
// ---------------------------------------------------------------------------

static bool looks_uuid_machine_id(const std::string& s) {
  if (s.size() != 36) return false;
  for (size_t i = 0; i < s.size(); ++i) {
    const char c = s[i];
    if (i == 8 || i == 13 || i == 18 || i == 23) {
      if (c != '-') return false;
    } else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) {
      return false;
    }
  }
  return true;
}

static bool machine_has_any_agent_row(ServerState& st, const std::string& machine);
static bool remove_agent_token(ServerState& st, const std::string& machine);
static bool revoke_agent_enrollment(ServerState& st, const std::string& machine);
static bool purge_machine_fleet_identity(ServerState& st, const std::string& machine);
static void prune_orphan_agent_tokens(ServerState& st);
static bool remove_agent(ServerState& st, const std::string& machine, const std::string& planName,
                         bool purgeReports, size_t* outReportsRemoved, size_t* outActivitiesRemoved,
                         size_t* outCommandsRemoved);

static void remove_heartbeat_for_machine(ServerState& st, const std::string& machine) {
  if (machine.empty()) return;
  std::lock_guard<std::mutex> lock(st.heartbeatMtx);
  for (auto it = st.heartbeats.begin(); it != st.heartbeats.end();) {
    if (iequals_ascii(it->first, machine))
      it = st.heartbeats.erase(it);
    else
      ++it;
  }
}

static std::string agent_row_recency_key(ServerState& st, const std::string& machine, const std::string& line) {
  std::string seen = trim_copy(jget_str(line, "last_seen"));
  if (!seen.empty()) return seen;
  seen = trim_copy(jget_str(line, "timestamp"));
  if (!seen.empty()) return seen;
  seen = trim_copy(jget_str(line, "registered"));
  if (!seen.empty()) return seen;
  std::lock_guard<std::mutex> lock(st.heartbeatMtx);
  for (const auto& kv : st.heartbeats) {
    if (iequals_ascii(kv.first, machine) && !kv.second.lastSeenUtc.empty()) return kv.second.lastSeenUtc;
  }
  return {};
}

static bool agent_row_superseded_by_label(const std::string& rowMachine, const std::string& rowLabel,
                                          const std::string& canonicalMachine, const std::string& label) {
  if (iequals_ascii(rowMachine, canonicalMachine)) return false;
  if (iequals_ascii(rowMachine, label)) return true;
  if (!rowLabel.empty() && iequals_ascii(rowLabel, label)) return true;
  return false;
}

// Agents used to register with the NetBIOS name as `machine`. Current agents
// send a stable GUID as `machine` and the friendly name as `label`. Without
// cleanup, re-enrolling or reinstalling the same host creates duplicate cards
// (legacy hostname row and/or a second GUID with the same label).
static void remove_legacy_hostname_agent_alias(ServerState& st, const std::string& machineId,
                                               const std::string& label) {
  if (label.empty() || iequals_ascii(machineId, label)) return;
  if (!looks_uuid_machine_id(machineId)) return;

  const std::string labelKey = ascii_lower_copy(label);
  const std::string machineKey = ascii_lower_copy(machineId);
  bool prunedRows = false;
  std::vector<std::string> prunedMachines;

  {
    std::lock_guard<std::mutex> lock(st.mtx);
    auto lines = read_state_kind_lines(st, "agent");
    std::vector<std::string> kept;
    kept.reserve(lines.size());
    for (const auto& line : lines) {
      std::string m = trim_copy(jget_str(line, "machine"));
      std::string rowLabel = trim_copy(jget_str(line, "label"));
      if (agent_row_superseded_by_label(m, rowLabel, machineId, label)) {
        prunedRows = true;
        prunedMachines.push_back(m);
        continue;
      }
      kept.push_back(line);
    }
    if (prunedRows) {
      write_state_kind_lines(st, "agent", kept);
      runtime_log(st.dataDir, "Removed superseded agent row(s) for label=" + label +
                              " (canonical machine=" + machineId + ")");
    }
  }

  for (const auto& pruned : prunedMachines) {
    remove_heartbeat_for_machine(st, pruned);
    if (!machine_has_any_agent_row(st, pruned)) remove_agent_token(st, pruned);
  }

  bool migratedToken = false;
  {
    std::lock_guard<std::mutex> lock(st.agentTokenMtx);
    auto itLegacy = st.agentTokens.find(labelKey);
    auto itNew = st.agentTokens.find(machineKey);
    if (itLegacy != st.agentTokens.end() && itNew == st.agentTokens.end()) {
      st.agentTokens[machineKey] = itLegacy->second;
      st.agentTokens.erase(itLegacy);
      migratedToken = true;
    }
    for (const auto& pruned : prunedMachines) {
      if (iequals_ascii(pruned, machineId)) continue;
      const std::string prunedKey = ascii_lower_copy(pruned);
      if (st.agentTokens.erase(prunedKey) > 0) migratedToken = true;
    }
  }
  if (migratedToken) {
    std::vector<std::string> tokenLines;
    {
      std::lock_guard<std::mutex> lock(st.agentTokenMtx);
      for (const auto& kv : st.agentTokens) {
        tokenLines.push_back("{\"kind\":\"agent_token\",\"machine\":\"" + json_escape(kv.first) +
                             "\",\"token\":\"" + json_escape(kv.second) + "\"}");
      }
    }
    write_state_kind_lines(st, "agent_token", tokenLines);
    runtime_log(st.dataDir, "Migrated/revoked agent token for superseded label=" + label +
                            " canonical=" + machineId);
  }
}

// Startup pass: collapse duplicate persisted rows that share the same label+plan
// but different machine ids (common after agent reinstall generates a new GUID).
static void dedupe_agents_by_shared_label(ServerState& st) {
  struct RowRef {
    std::string machine;
    std::string plan;
    std::string line;
    std::string labelKey;
    std::string recency;
  };
  std::vector<RowRef> rows;
  {
    std::lock_guard<std::mutex> lock(st.mtx);
    for (const auto& line : read_state_kind_lines(st, "agent")) {
      std::string machine = trim_copy(jget_str(line, "machine"));
      if (machine.empty() || iequals_ascii(machine, "unknown")) continue;
      std::string rowLabel = trim_copy(jget_str(line, "label"));
      std::string labelKey;
      if (!rowLabel.empty())
        labelKey = ascii_lower_copy(rowLabel);
      else if (!looks_uuid_machine_id(machine))
        labelKey = ascii_lower_copy(machine);
      else
        continue;
      std::string plan = trim_copy(jget_str(line, "plan_name"));
      if (plan.empty()) plan = "default";
      rows.push_back({machine, plan, line, labelKey, agent_row_recency_key(st, machine, line)});
    }
  }

  std::unordered_map<std::string, std::vector<size_t>> groups;
  for (size_t i = 0; i < rows.size(); ++i) {
    const std::string key = rows[i].labelKey + "\t" + ascii_lower_copy(rows[i].plan);
    groups[key].push_back(i);
  }

  for (const auto& g : groups) {
    if (g.second.size() < 2) continue;
    std::vector<std::string> distinctMachines;
    for (size_t idx : g.second) {
      const std::string& m = rows[idx].machine;
      if (std::find_if(distinctMachines.begin(), distinctMachines.end(),
                       [&](const std::string& d) { return iequals_ascii(d, m); }) == distinctMachines.end())
        distinctMachines.push_back(m);
    }
    if (distinctMachines.size() < 2) continue;

    size_t keepIdx = g.second[0];
    std::string keepRecency = rows[keepIdx].recency;
    bool keepHasHb = false;
    {
      std::lock_guard<std::mutex> lock(st.heartbeatMtx);
      keepHasHb = std::any_of(st.heartbeats.begin(), st.heartbeats.end(),
                              [&](const auto& kv) { return iequals_ascii(kv.first, rows[keepIdx].machine); });
    }
    for (size_t idx : g.second) {
      if (idx == keepIdx) continue;
      if (iequals_ascii(rows[idx].machine, rows[keepIdx].machine)) continue;
      bool candHasHb = false;
      {
        std::lock_guard<std::mutex> lock(st.heartbeatMtx);
        candHasHb = std::any_of(st.heartbeats.begin(), st.heartbeats.end(),
                                [&](const auto& kv) { return iequals_ascii(kv.first, rows[idx].machine); });
      }
      const std::string& candRecency = rows[idx].recency;
      bool replace = false;
      if (candHasHb && !keepHasHb)
        replace = true;
      else if (candHasHb == keepHasHb && candRecency > keepRecency)
        replace = true;
      else if (candHasHb == keepHasHb && candRecency == keepRecency &&
               looks_uuid_machine_id(rows[idx].machine) && !looks_uuid_machine_id(rows[keepIdx].machine))
        replace = true;
      if (replace) {
        keepIdx = idx;
        keepRecency = candRecency;
        keepHasHb = candHasHb;
      }
    }

    const std::string& keeper = rows[keepIdx].machine;
    for (size_t idx : g.second) {
      if (iequals_ascii(rows[idx].machine, keeper)) continue;
      remove_agent(st, rows[idx].machine, rows[idx].plan, false, nullptr, nullptr, nullptr);
      remove_heartbeat_for_machine(st, rows[idx].machine);
      if (!machine_has_any_agent_row(st, rows[idx].machine)) remove_agent_token(st, rows[idx].machine);
      runtime_log(st.dataDir, "Deduped agent label=" + rows[idx].labelKey + " plan=" + rows[idx].plan +
                              " removed machine=" + rows[idx].machine + " kept=" + keeper);
    }
  }
}

static void dedupe_legacy_agent_aliases(ServerState& st) {
  std::vector<std::pair<std::string, std::string>> stableRows;
  {
    std::lock_guard<std::mutex> lock(st.mtx);
    for (const auto& line : read_state_kind_lines(st, "agent")) {
      std::string machine = trim_copy(jget_str(line, "machine"));
      std::string label = trim_copy(jget_str(line, "label"));
      if (machine.empty() || label.empty()) continue;
      if (!looks_uuid_machine_id(machine)) continue;
      stableRows.emplace_back(machine, label);
    }
  }
  for (const auto& row : stableRows) remove_legacy_hostname_agent_alias(st, row.first, row.second);
  dedupe_agents_by_shared_label(st);
}

static void save_agent(ServerState& st, const std::string& json) {
  std::string machine;
  std::string label;
  {
    std::lock_guard<std::mutex> lock(st.mtx);
    machine = trim_copy(jget_str(json, "machine"));
    label = trim_copy(jget_str(json, "label"));
    if (machine.empty()) machine = "unknown";
    const bool planMissingInJson = trim_copy(jget_str(json, "plan_name")).empty();
    std::string planName = trim_copy(jget_str(json, "plan_name"));
    if (planName.empty()) planName = "default";
    std::string normalized = json;
    if (planMissingInJson) {
      size_t end = normalized.rfind('}');
      if (end != std::string::npos) {
        normalized.insert(end, ",\"plan_name\":\"default\",\"plan_type\":\"incremental\"");
      }
    }
    auto lines = read_state_kind_lines(st, "agent");
    bool replaced = false;
    for (auto& line : lines) {
      std::string m = trim_copy(jget_str(line, "machine"));
      std::string p = trim_copy(jget_str(line, "plan_name"));
      if (p.empty()) p = "default";
      if (iequals_ascii(m, machine) && iequals_ascii(p, planName)) {
        line = json_with_kind(normalized, "agent");
        replaced = true;
        break;
      }
    }
    if (!replaced) lines.push_back(json_with_kind(normalized, "agent"));
    write_state_kind_lines(st, "agent", lines);
  }
  if (!label.empty() && machine != "unknown") remove_legacy_hostname_agent_alias(st, machine, label);
  if (machine != "unknown") ensure_machine_in_default_site(st, machine);
}

static bool machine_has_any_agent_row(ServerState& st, const std::string& machine) {
  std::lock_guard<std::mutex> lock(st.mtx);
  auto lines = read_state_kind_lines(st, "agent");
  for (const auto& line : lines) {
    if (iequals_ascii(trim_copy(jget_str(line, "machine")), machine)) return true;
  }
  return false;
}

static size_t remove_reports_for_agent(ServerState& st, const std::string& machine, const std::string& planName) {
  std::lock_guard<std::mutex> lock(st.mtx);
  auto lines = read_state_kind_lines(st, "report");
  std::vector<std::string> kept;
  kept.reserve(lines.size());
  size_t removed = 0;
  for (const auto& json : lines) {
    RunReport rr = report_from_json(json);
    const std::string rrPlan = rr.planName.empty() ? "default" : rr.planName;
    const bool m = iequals_ascii(rr.machine, machine);
    const bool p = planName.empty() || iequals_ascii(rrPlan, planName);
    if (m && p) ++removed;
    else kept.push_back(json);
  }
  if (removed > 0) write_state_kind_lines(st, "report", kept);
  return removed;
}

static void ws_disconnect_machine(const std::string& machine) {
  std::lock_guard<std::mutex> lock(g_wsClientsMtx);
  for (auto& kv : g_wsClients) {
    if (iequals_ascii(kv.first, machine)) kv.second->alive.store(false);
  }
}

static bool is_agent_admin_disconnected(ServerState& st, const std::string& machine) {
  std::lock_guard<std::mutex> lock(st.mtx);
  const std::string key = ascii_lower_copy(trim_copy(machine));
  for (const auto& line : read_state_kind_lines(st, "agent_disconnect")) {
    if (iequals_ascii(ascii_lower_copy(trim_copy(jget_str(line, "machine"))), key)) return true;
  }
  return false;
}

static void mark_agent_admin_disconnected(ServerState& st, const std::string& machine) {
  const std::string key = ascii_lower_copy(trim_copy(machine));
  if (key.empty()) return;
  std::lock_guard<std::mutex> lock(st.mtx);
  auto lines = read_state_kind_lines(st, "agent_disconnect");
  for (const auto& line : lines) {
    if (iequals_ascii(ascii_lower_copy(trim_copy(jget_str(line, "machine"))), key)) return;
  }
  std::ostringstream o;
  o << "{\"kind\":\"agent_disconnect\",\"machine\":\"" << json_escape(key)
    << "\",\"disconnected_utc\":\"" << json_escape(iso_utc_now()) << "\"}";
  lines.push_back(o.str());
  write_state_kind_lines(st, "agent_disconnect", lines);
  runtime_log(st.dataDir, "Agent marked administratively disconnected: " + key);
}

static void clear_agent_admin_disconnected(ServerState& st, const std::string& machine) {
  const std::string key = ascii_lower_copy(trim_copy(machine));
  if (key.empty()) return;
  std::lock_guard<std::mutex> lock(st.mtx);
  auto lines = read_state_kind_lines(st, "agent_disconnect");
  std::vector<std::string> kept;
  kept.reserve(lines.size());
  bool removed = false;
  for (const auto& line : lines) {
    if (iequals_ascii(ascii_lower_copy(trim_copy(jget_str(line, "machine"))), key)) {
      removed = true;
      continue;
    }
    kept.push_back(line);
  }
  if (removed) write_state_kind_lines(st, "agent_disconnect", kept);
}

static HttpResponse agent_admin_disconnected_error();

static bool remove_agent_token(ServerState& st, const std::string& machine) {
  const std::string key = ascii_lower_copy(trim_copy(machine));
  bool removed = false;
  {
    std::lock_guard<std::mutex> lock(st.agentTokenMtx);
    auto it = st.agentTokens.find(key);
    if (it != st.agentTokens.end()) {
      st.agentTokens.erase(it);
      removed = true;
    }
  }
  if (!removed) return false;
  std::vector<std::string> tokenLines;
  {
    std::lock_guard<std::mutex> lock(st.agentTokenMtx);
    for (const auto& kv : st.agentTokens) {
      tokenLines.push_back("{\"kind\":\"agent_token\",\"machine\":\"" + json_escape(kv.first) +
                           "\",\"token\":\"" + json_escape(kv.second) + "\"}");
    }
  }
  write_state_kind_lines(st, "agent_token", tokenLines);
  runtime_log(st.dataDir, "Agent token revoked for: " + machine);
  return true;
}

static bool remove_agent(ServerState& st, const std::string& machine, const std::string& planName,
                         bool purgeReports = false,
                         size_t* outReportsRemoved = nullptr,
                         size_t* outActivitiesRemoved = nullptr,
                         size_t* outCommandsRemoved = nullptr) {
  bool removedAgentFile = false;
  {
    std::lock_guard<std::mutex> lock(st.mtx);
    auto lines = read_state_kind_lines(st, "agent");
    std::vector<std::string> kept;
    kept.reserve(lines.size());
    for (const auto& line : lines) {
      std::string m = trim_copy(jget_str(line, "machine"));
      std::string p = trim_copy(jget_str(line, "plan_name"));
      if (p.empty()) p = "default";
      const bool match = iequals_ascii(m, machine) && (planName.empty() || iequals_ascii(p, planName));
      if (match) {
        removedAgentFile = true;
      } else {
        kept.push_back(line);
      }
    }
    if (removedAgentFile) write_state_kind_lines(st, "agent", kept);
  }

  if (removedAgentFile && !machine_has_any_agent_row(st, machine)) {
    if (remove_all_site_memberships_for_machine(st, machine) > 0) save_groups_state(st);
  }

  size_t removedActivities = 0;
  {
    std::lock_guard<std::mutex> lock(st.activityMtx);
    for (auto it = st.activities.begin(); it != st.activities.end(); ) {
      if (iequals_ascii(it->second.machine, machine) &&
          (planName.empty() || iequals_ascii(it->second.planName, planName))) {
        it = st.activities.erase(it);
        ++removedActivities;
      } else {
        ++it;
      }
    }
  }

  size_t removedCommands = 0;
  {
    std::lock_guard<std::mutex> lock(st.cmdMtx);
    for (auto it = st.commands.begin(); it != st.commands.end(); ) {
      if (iequals_ascii(it->machine, machine) &&
          (planName.empty() || iequals_ascii(it->planName, planName))) {
        it = st.commands.erase(it);
        ++removedCommands;
      } else {
        ++it;
      }
    }
    if (removedCommands > 0) save_commands_to_disk(st);
  }

  size_t removedReports = 0;
  if (purgeReports) {
    removedReports = remove_reports_for_agent(st, machine, planName);
    (void)remove_agent_logs_for_agent(st, machine, planName);
  }

  if (outReportsRemoved) *outReportsRemoved = removedReports;
  if (outActivitiesRemoved) *outActivitiesRemoved = removedActivities;
  if (outCommandsRemoved) *outCommandsRemoved = removedCommands;
  return removedAgentFile;
}

namespace AgentService {
struct DisconnectResult {
  bool found = false;
  bool agentFileRemoved = false;
  size_t reports = 0;
  size_t activities = 0;
  size_t commands = 0;
};

static DisconnectResult Disconnect(ServerState& st, const std::string& machine, const std::string& planName, bool purgeReports) {
  DisconnectResult r{};
  r.agentFileRemoved = remove_agent(st, machine, planName, purgeReports, &r.reports, &r.activities, &r.commands);
  // When no agent rows remain, drop token/enrollment/disconnect state so a
  // reinstall or re-added agent can enroll with Connection Key + Save (TOFU).
  bool identityPurged = false;
  if (!machine_has_any_agent_row(st, machine)) {
    identityPurged = purge_machine_fleet_identity(st, machine);
    ws_disconnect_machine(machine);
    if (identityPurged)
      runtime_log(st.dataDir, "Fleet identity purged for removed machine: " + machine);
  }
  r.found = r.agentFileRemoved || r.reports > 0 || r.activities > 0 || r.commands > 0 || identityPurged;
  return r;
}
} // namespace AgentService

namespace CommandService {
static RemoteCommand Queue(ServerState& st, const std::string& machine, const std::string& planName,
                           const std::string& command, const std::string& args, const std::string& scheduleUtc,
                           const std::string& createdBy, const std::string& correlationId) {
  RemoteCommand c;
  c.id = gen_cmd_id();
  c.machine = machine;
  c.planName = planName;
  c.command = command;
  c.args = args;
  c.scheduleUtc = trim_copy(scheduleUtc);
  c.correlationId = correlationId;
  c.status = "pending";
  c.createdUtc = iso_utc_now();
  c.createdBy = createdBy;
  {
    std::lock_guard<std::mutex> lock(st.cmdMtx);
    st.commands.insert(st.commands.begin(), c);
    save_commands_to_disk(st);
  }
  // Push to WebSocket-connected agent if command is immediately due. Mark the
  // command as dispatched so the WS reconnect handler does not push it again
  // on the next reconnect. The flag is cleared in the /result and expiry
  // paths so legitimate retries (timeout, agent died) re-deliver.
  if (c.scheduleUtc.empty() || c.scheduleUtc <= iso_utc_now()) {
    bool pushed = ws_push_to_machine(machine, ws_command_json(c));
    if (pushed) {
      std::lock_guard<std::mutex> lock(st.cmdMtx);
      for (auto& rc : st.commands) {
        if (rc.id == c.id) { rc.dispatched = true; rc.dispatchedUtc = iso_utc_now(); break; }
      }
    }
  }
  return c;
}
} // namespace CommandService

namespace AuditService {
static void Record(ServerState& st, const std::string& action, const std::string& actor,
                   const std::string& target, const std::string& outcome,
                   const std::string& requestId, const std::string& detail) {
  audit_event(st.dataDir, action, actor, target, outcome, requestId, detail);
}
} // namespace AuditService

// Remove one top-level "key": <string|bool|null|uint> entry from flat agent JSON (agent rows only).
static bool json_strip_scalar_field(std::string& j, const char* key) {
  const std::string patComma = std::string(",\"") + key + "\":";
  const std::string patBrace = std::string("{\"") + key + "\":";
  size_t eraseStart = std::string::npos;
  size_t scan = 0;
  size_t pos = j.find(patComma);
  if (pos != std::string::npos) {
    eraseStart = pos;
    scan = pos + patComma.size();
  } else {
    pos = j.find(patBrace);
    if (pos != std::string::npos) {
      eraseStart = pos + 1;
      scan = pos + patBrace.size();
    }
  }
  if (eraseStart == std::string::npos) return false;
  while (scan < j.size() && (j[scan] == ' ' || j[scan] == '\t')) ++scan;
  if (scan >= j.size()) return false;
  size_t valEnd = scan;
  if (j[scan] == '"') {
    size_t v = scan + 1;
    while (v < j.size()) {
      if (j[v] == '\\') {
        v += 2;
        continue;
      }
      if (j[v] == '"') {
        valEnd = v + 1;
        break;
      }
      ++v;
    }
    if (valEnd == scan) return false;
  } else if (scan + 4 <= j.size() && j.compare(scan, 4, "true") == 0) {
    valEnd = scan + 4;
  } else if (scan + 5 <= j.size() && j.compare(scan, 5, "false") == 0) {
    valEnd = scan + 5;
  } else if (scan + 4 <= j.size() && j.compare(scan, 4, "null") == 0) {
    valEnd = scan + 4;
  } else {
    while (valEnd < j.size() && j[valEnd] >= '0' && j[valEnd] <= '9') ++valEnd;
    if (valEnd == scan) return false;
  }
  size_t eraseEnd = valEnd;
  if (!(eraseStart > 0 && j[eraseStart] == ',') && eraseEnd < j.size() && j[eraseEnd] == ',') ++eraseEnd;
  j.erase(eraseStart, eraseEnd - eraseStart);
  return true;
}

// Keep persisted agent rows in sync with heartbeat license fields so /api/agents stays correct across manager restarts.
static void persist_agent_license_from_heartbeat(ServerState& st, const std::string& machine, const std::string& hbJson) {
  if (machine.empty()) return;
  const bool lic = jget_bool(hbJson, "licensed", false);
  const std::string ls = trim_copy(jget_str(hbJson, "license_state"));
  const std::string lp = trim_copy(jget_str(hbJson, "license_plan"));
  const std::string lpi = trim_copy(jget_str(hbJson, "license_plan_id"));

  std::lock_guard<std::mutex> lock(st.mtx);
  auto lines = read_state_kind_lines(st, "agent");
  bool changed = false;
  for (auto& line : lines) {
    if (!iequals_ascii(trim_copy(jget_str(line, "machine")), machine)) continue;
    if (jget_bool(line, "licensed", false) == lic && trim_copy(jget_str(line, "license_state")) == ls &&
        trim_copy(jget_str(line, "license_plan")) == lp && trim_copy(jget_str(line, "license_plan_id")) == lpi)
      continue;
    std::string cur = line;
    while (json_strip_scalar_field(cur, "license_plan_id")) {
    }
    while (json_strip_scalar_field(cur, "license_plan")) {
    }
    while (json_strip_scalar_field(cur, "license_state")) {
    }
    while (json_strip_scalar_field(cur, "licensed")) {
    }
    size_t end = cur.rfind('}');
    if (end == std::string::npos) continue;
    std::string frag;
    frag += ",\"licensed\":" + std::string(lic ? "true" : "false");
    if (!ls.empty()) frag += ",\"license_state\":\"" + json_escape(ls) + "\"";
    if (!lp.empty()) frag += ",\"license_plan\":\"" + json_escape(lp) + "\"";
    if (!lpi.empty()) frag += ",\"license_plan_id\":\"" + json_escape(lpi) + "\"";
    cur.insert(end, frag);
    if (cur != line) {
      line = std::move(cur);
      changed = true;
    }
  }
  if (changed) write_state_kind_lines(st, "agent", lines);
}

static std::string inject_heartbeat(const std::string& json, ServerState& st) {
  std::string machine = trim_copy(jget_str(json, "machine"));
  const bool wsConnected = machine_has_agent_websocket(machine);
  bool licensed = jget_bool(json, "licensed", false);
  std::string licenseState = trim_copy(jget_str(json, "license_state"));
  std::string licensePlan = trim_copy(jget_str(json, "license_plan"));
  std::string licensePlanId = trim_copy(jget_str(json, "license_plan_id"));
  std::string lastSeen;
  std::string hbVersion;
  std::string hbOs;
  uint64_t uptimeSec = 0;
  {
    std::lock_guard<std::mutex> lock(st.heartbeatMtx);
    auto it = st.heartbeats.find(machine);
    if (it == st.heartbeats.end()) {
      for (const auto& kv : st.heartbeats) {
        if (iequals_ascii(kv.first, machine)) {
          it = st.heartbeats.find(kv.first);
          break;
        }
      }
    }
    if (it != st.heartbeats.end()) {
      lastSeen = it->second.lastSeenUtc;
      hbVersion = it->second.version;
      hbOs = it->second.os;
      uptimeSec = it->second.uptimeSec;
      licensed = it->second.licensed;
      if (!it->second.licenseState.empty()) licenseState = it->second.licenseState;
      if (!it->second.licensePlan.empty()) licensePlan = it->second.licensePlan;
      if (!it->second.licensePlanId.empty()) licensePlanId = it->second.licensePlanId;
    }
  }
  size_t end = json.rfind('}');
  if (end == std::string::npos) return json;
  const std::string wsField = ",\"ws_connected\":" + std::string(wsConnected ? "true" : "false");
  std::string licExtra;
  licExtra += ",\"licensed\":" + std::string(licensed ? "true" : "false");
  if (!licenseState.empty()) licExtra += ",\"license_state\":\"" + json_escape(licenseState) + "\"";
  if (!licensePlan.empty()) licExtra += ",\"license_plan\":\"" + json_escape(licensePlan) + "\"";
  if (!licensePlanId.empty()) licExtra += ",\"license_plan_id\":\"" + json_escape(licensePlanId) + "\"";
  licExtra += wsField;
  if (machine.empty()) return json;
  std::string out = json;
  if (lastSeen.empty()) {
    out.insert(end, licExtra);
    return out;
  }
  std::string timeExtra;
  timeExtra += ",\"last_seen\":\"" + json_escape(lastSeen) + "\"";
  timeExtra += ",\"uptime_sec\":" + std::to_string(uptimeSec);
  if (!hbVersion.empty() && jget_str(json, "version").empty())
    timeExtra += ",\"version\":\"" + json_escape(hbVersion) + "\"";
  if (!hbOs.empty() && jget_str(json, "os").empty())
    timeExtra += ",\"os\":\"" + json_escape(hbOs) + "\"";
  out.insert(end, timeExtra + licExtra);
  return out;
}

static std::string load_agents_json(ServerState& st) {
  std::lock_guard<std::mutex> lock(st.mtx);
  auto lines = read_state_kind_lines(st, "agent");

  std::ostringstream o;
  o << "[\n";
  bool first = true;
  for (const auto& line : lines) {
    std::string json = line;
    while (!json.empty() && (json.back() == '\n' || json.back() == '\r')) json.pop_back();
    json = inject_heartbeat(json, st);
    if (!first) o << ",\n";
    o << json;
    first = false;
  }
  o << "\n]";
  return o.str();
}

static std::string load_reports_json_scoped(ServerState& st, const Session& session) {
  std::string role = normalize_role(session.role);
  if (role == "superadmin" || role == "admin") return load_reports_json(st);
  std::lock_guard<std::mutex> lock(st.mtx);
  auto lines = read_state_kind_lines(st, "report");
  std::ostringstream o;
  o << "[";
  bool first = true;
  for (const auto& line : lines) {
    RunReport rr = report_from_json(line);
    if (!user_can_access_machine(st, session, rr.machine)) continue;
    std::string json = line;
    while (!json.empty() && (json.back() == '\n' || json.back() == '\r')) json.pop_back();
    if (!first) o << ",";
    o << json;
    first = false;
  }
  o << "]";
  return o.str();
}

static std::string load_agents_json_scoped(ServerState& st, const Session& session) {
  std::string role = normalize_role(session.role);
  if (role == "superadmin" || role == "admin") return load_agents_json(st);
  std::lock_guard<std::mutex> lock(st.mtx);
  auto lines = read_state_kind_lines(st, "agent");
  std::ostringstream o;
  o << "[";
  bool first = true;
  for (const auto& line : lines) {
    std::string machine = trim_copy(jget_str(line, "machine"));
    if (!user_can_access_machine(st, session, machine)) continue;
    std::string json = line;
    while (!json.empty() && (json.back() == '\n' || json.back() == '\r')) json.pop_back();
    json = inject_heartbeat(json, st);
    if (!first) o << ",";
    o << json;
    first = false;
  }
  o << "]";
  return o.str();
}

static std::string load_activities_json_scoped(ServerState& st, const Session& session) {
  std::string role = normalize_role(session.role);
  if (role == "superadmin" || role == "admin") return load_activities_json(st);
  std::lock_guard<std::mutex> lock(st.activityMtx);
  std::ostringstream o;
  o << "[";
  bool first = true;
  for (const auto& kv : st.activities) {
    const auto& e = kv.second;
    if (!user_can_access_machine(st, session, e.machine)) continue;
    if (!first) o << ",";
    first = false;
    o << "{\"operation\":\"" << json_escape(e.operation)
      << "\",\"status\":\"" << json_escape(e.status)
      << "\",\"machine\":\"" << json_escape(e.machine)
      << "\",\"volume\":\"" << json_escape(e.volume)
      << "\",\"plan_name\":\"" << json_escape(e.planName)
      << "\",\"plan_type\":\"" << json_escape(e.planType)
      << "\",\"phase\":\"" << json_escape(e.phase)
      << "\",\"timestamp\":\"" << json_escape(e.timestampUtc)
      << "\",\"bytes_processed\":" << e.bytesProcessed
      << ",\"progress_pct\":" << e.progressPct;
    if (!e.errorMessage.empty()) o << ",\"error\":\"" << json_escape(e.errorMessage) << "\"";
    o << "}";
  }
  o << "]";
  return o.str();
}

static std::string commands_json_scoped(ServerState& st, const Session& session, const std::string& machine, const std::string& planName) {
  std::string role = normalize_role(session.role);
  if (role == "superadmin" || role == "admin") return commands_json_for_machine(st, machine, planName);
  std::lock_guard<std::mutex> lock(st.cmdMtx);
  std::ostringstream o;
  o << "[";
  bool first = true;
  for (const auto& c : st.commands) {
    if (!machine.empty() && !iequals_ascii(c.machine, machine)) continue;
    if (!planName.empty() && !iequals_ascii(c.planName, planName)) continue;
    if (!user_can_access_machine(st, session, c.machine)) continue;
    if (!first) o << ",";
    first = false;
    o << "{\"id\":\"" << json_escape(c.id) << "\",\"machine\":\"" << json_escape(c.machine)
      << "\",\"plan_name\":\"" << json_escape(c.planName)
      << "\",\"command\":\"" << json_escape(c.command) << "\",\"args\":\"" << json_escape(c.args)
      << "\",\"schedule_utc\":\"" << json_escape(c.scheduleUtc)
      << "\",\"correlation_id\":\"" << json_escape(c.correlationId)
      << "\",\"status\":\"" << json_escape(c.status) << "\",\"created\":\"" << json_escape(c.createdUtc)
      << "\",\"createdBy\":\"" << json_escape(c.createdBy) << "\",\"result\":\"" << json_escape(c.resultMsg)
      << "\",\"finished\":\"" << json_escape(c.finishedUtc) << "\"}";
  }
  o << "]";
  return o.str();
}

// ---------------------------------------------------------------------------
// Update distribution (managed mode): read current release from data-dir
// ---------------------------------------------------------------------------

static const char* kUpdateApiVersion = "2026-02-20";
static const char* kUpdateCheckContract = "updates.check.v1";
static const char* kUpdateReportContract = "updates.report.v1";

// SECURITY (D5): explicit agent<->manager wire protocol version.
// Bump kProtocolVersionCurrent on any breaking change to JSON schema or WS
// frame semantics; bump kProtocolVersionMin only when older agents/managers
// must be force-upgraded. The agent advertises its version in /api/register,
// /api/heartbeat, and the WS hello it sends; the manager rejects any value
// outside [min, current]. This replaces the previous "anything goes" handshake
// where a stale agent could silently send incompatible payloads to a new
// manager (or vice versa) and produce unpredictable behavior.
static constexpr int kProtocolVersionCurrent = 1;
static constexpr int kProtocolVersionMin = 1;

static int extract_protocol_version(const std::string& json) {
  std::string raw = trim_copy(jget_str(json, "protocol_version"));
  if (raw.empty()) return 0;
  try { return std::stoi(raw); } catch (...) { return -1; }
}

static bool protocol_version_supported(int v) {
  return v >= kProtocolVersionMin && v <= kProtocolVersionCurrent;
}

static HttpResponse protocol_version_error(int requested) {
  std::ostringstream o;
  o << "{\"status\":\"error\",\"errorCode\":\"protocol_version_unsupported\""
    << ",\"message\":\"Agent protocol_version " << requested
    << " not in supported range [" << kProtocolVersionMin << "," << kProtocolVersionCurrent << "]. Upgrade required.\""
    << ",\"protocol_version_min\":" << kProtocolVersionMin
    << ",\"protocol_version_current\":" << kProtocolVersionCurrent << "}\n";
  HttpResponse r;
  r.status = 426; r.statusText = "Upgrade Required";
  r.contentType = "application/json";
  r.body = o.str();
  return r;
}

// Returns true if releaseVer > currentVer (semver-style comparison).
static bool version_greater(const std::string& releaseVer, const std::string& currentVer) {
  auto parse = [](const std::string& s, std::vector<int>& out) {
    out.clear();
    std::string t;
    for (char c : s) {
      if (c == '.' || c == '-' || c == '+') {
        if (!t.empty()) { try { out.push_back(std::stoi(t)); } catch (...) { out.push_back(0); } t.clear(); }
        if (c != '.') break;
      } else if (c >= '0' && c <= '9') t += c;
    }
    if (!t.empty()) { try { out.push_back(std::stoi(t)); } catch (...) { out.push_back(0); } }
  };
  std::vector<int> r, c;
  parse(releaseVer, r);
  parse(currentVer, c);
  size_t n = (std::max)(r.size(), c.size());
  for (size_t i = 0; i < n; ++i) {
    int rv = (i < r.size()) ? r[i] : 0;
    int cv = (i < c.size()) ? c[i] : 0;
    if (rv > cv) return true;
    if (rv < cv) return false;
  }
  return false;
}

struct UpdateRelease {
  std::string version;
  std::string sha256;
  std::string notes;
  bool valid = false;
};

static UpdateRelease read_update_current(const fs::path& dataDir) {
  UpdateRelease out;
  fs::path p = dataDir / "updates" / "current.json";
  std::ifstream f(p, std::ios::binary);
  if (!f) return out;
  std::string content((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  f.close();
  std::string v = trim_copy(jget_str(content, "version"));
  if (v.empty() || v.size() > 64) return out;
  out.version = v;
  out.sha256 = trim_copy(jget_str(content, "sha256"));
  if (out.sha256.size() > 128) out.sha256.clear();
  out.notes = trim_copy(jget_str(content, "notes"));
  if (out.notes.size() > 2048) out.notes.resize(2048);
  out.valid = true;
  return out;
}

// Safe for path: only digits and dots, no path traversal.
static bool is_safe_version_string(const std::string& s) {
  if (s.empty() || s.size() > 32) return false;
  for (char c : s) if (c != '.' && (c < '0' || c > '9')) return false;
  return true;
}

// ---------------------------------------------------------------------------
// Request handler
// ---------------------------------------------------------------------------

static HttpResponse json_error(int status, const std::string& statusText, const std::string& msg) {
  HttpResponse r;
  r.status = status;
  r.statusText = statusText;
  r.contentType = "application/json";
  r.body = "{\"error\":\"" + json_escape(msg) + "\"}\n";
  return r;
}

static HttpResponse agent_admin_disconnected_error() {
  return json_error(403, "Forbidden",
                    "Agent was disconnected by administrator. Re-enrollment requires a new pairing secret.");
}

static HttpResponse json_ok(const std::string& body = "{\"status\":\"ok\"}\n") {
  HttpResponse r;
  r.contentType = "application/json";
  r.body = body;
  return r;
}

static HttpResponse redirect(const std::string& location) {
  HttpResponse r;
  r.status = 302;
  r.statusText = "Found";
  r.extraHeaders.push_back("Location: " + location);
  r.body = "";
  return r;
}

// Constant-time string equality. Returns true iff a == b.
//
// CRITICAL FIX (audit 2026-05-20): the previous implementation reduced the
// length difference into an `unsigned char` via `a.size() ^ b.size()`. If the
// two lengths differed by an exact multiple of 256 (e.g. 32 vs 288), the XOR
// modulo 256 was zero and the function would compare only the common prefix.
// For an attacker-controlled secondary input that effectively meant length
// differences could be ignored. Compare lengths first (cheap; not secret) and
// use a width-safe difference accumulator for the bytewise compare.
static bool constant_time_eq(const std::string& a, const std::string& b) {
  // Delegates to the shared bsafe::ct primitive (BENDOC Task 7). The
  // free function lives on so the existing six call sites in this file
  // don't churn; new code should call bsafe::ct::eq directly.
  return bsafe::ct::eq(a, b);
}

// Audit W6.1: previously this function default-allowed when st.apiKey was
// empty. That was only safe by accident because startup auto-generates a key,
// but a future refactor that legitimately created a ServerState with an empty
// apiKey (e.g. a test harness, an early-startup code path) would have silently
// turned every API endpoint into an open relay. Fail closed instead: if no
// server key is configured, every API request is rejected with a clear error
// so the operator notices and re-bootstraps the manager.
static bool check_api_key(const ServerState& st, const HttpRequest& req) {
  if (st.apiKey.empty()) {
    static std::atomic<bool> warned{false};
    if (!warned.exchange(true)) {
      std::cerr << "[" << iso_utc_now()
                << "] WARN  manager: rejecting API request because no apiKey is configured. "
                   "Run the manager bootstrap to provision one.\n"
                << std::flush;
    }
    return false;
  }
  auto it = req.headers.find("x-api-key");
  return (it != req.headers.end() && constant_time_eq(it->second, st.apiKey));
}

// SECURITY (D1, D4): every REST agent call (anything under /api/* that is
// reached by an agent rather than a browser session) must:
//   1. carry a valid X-API-Key
//   2. carry an X-Machine header naming the agent
//   3. if a per-agent token has already been issued for that machine, regular
//      calls must carry a matching X-Agent-Token. Wrong tokens are REJECTED
//      (no silent rotation, see D4).
//   4. allow token recovery only when a bootstrap caller presents an
//      admin-issued X-Pairing-Secret. The fleet API key alone must not recover
//      an existing machine's token. Presenting a wrong token is still rejected.
//
// Returns true on success; on failure populates `out` with the error response
// the caller should return.
struct AgentAuthOutcome {
  bool ok = false;
  HttpResponse error;
  std::string machine;     // canonicalized (trimmed) machine name on success
  bool needsEnrollment = false; // true when no token exists and bootstrap may mint one
};

// Forward declarations for token helpers used below.
static bool verify_agent_token(ServerState& st, const std::string& machine, const std::string& token);
static bool consume_agent_enrollment(ServerState& st, const std::string& machine,
                                     const std::string& presentedSecret);

static AgentAuthOutcome require_agent_auth(ServerState& st, const HttpRequest& req, bool allowBootstrap) {
  AgentAuthOutcome r;
  if (!check_api_key(st, req)) {
    r.error = json_error(403, "Forbidden", "Access denied.");
    return r;
  }
  std::string machine;
  auto mIt = req.headers.find("x-machine");
  if (mIt != req.headers.end()) machine = trim_copy(mIt->second);
  if (!valid_name_field(machine, 128)) {
    // Leave a log trail: silently 400'ing was a known footgun. When an
    // older agent (or a misconfigured caller) forgets the X-Machine
    // header on /api/report or /api/activity, the dashboard appears
    // empty with no operator-visible explanation.
    runtime_log(st.dataDir, "REST: rejecting " + req.method + " " + req.path +
                            " (missing or invalid X-Machine header)");
    r.error = json_error(400, "Bad Request", "X-Machine header required.");
    return r;
  }

  std::string machineLower = ascii_lower_copy(machine);
  bool hasStoredToken = false;
  {
    std::lock_guard<std::mutex> lock(st.agentTokenMtx);
    hasStoredToken = st.agentTokens.count(machineLower) > 0;
  }

  auto tIt = req.headers.find("x-agent-token");
  std::string presented = (tIt != req.headers.end()) ? trim_copy(tIt->second) : std::string();

  if (hasStoredToken) {
    if (presented.empty()) {
      std::string pairingSecret;
      if (allowBootstrap) {
        auto secIt = req.headers.find("x-pairing-secret");
        if (secIt != req.headers.end()) pairingSecret = trim_copy(secIt->second);
      }
      if (!allowBootstrap || !consume_agent_enrollment(st, machine, pairingSecret)) {
        runtime_log(st.dataDir, "REST: missing agent token for " + machine + " (pairing secret required for recovery)");
        r.error = json_error(401, "Unauthorized",
                             "Agent token missing. Administrator must issue a pairing secret to recover this machine.");
        return r;
      }
    } else if (!verify_agent_token(st, machine, presented)) {
      runtime_log(st.dataDir, "REST: agent token mismatch for " + machine + " (rejecting; admin must rotate to recover)");
      r.error = json_error(401, "Unauthorized",
                           "Agent token invalid. An administrator must rotate the agent token to recover.");
      return r;
    }
  } else {
    // No token on file. Only bootstrap endpoints (register/heartbeat) are
    // allowed to enter without a token; every other endpoint requires the
    // agent to enroll first.
    if (!allowBootstrap) {
      r.error = json_error(401, "Unauthorized",
                           "Agent has not enrolled (no agent token on file). Call /api/register first.");
      return r;
    }
    if (!presented.empty()) {
      // Treat as a re-enrollment: client thinks it has a token, but the
      // server has lost it (e.g. state file rebuilt). Reject so the agent
      // logs the issue rather than silently re-keying.
      runtime_log(st.dataDir, "REST: bootstrap call from " + machine +
                              " presented an X-Agent-Token but no record exists (rejecting)");
      r.error = json_error(401, "Unauthorized",
                           "Agent token presented but server has no record. An administrator must re-enroll this machine.");
      return r;
    }
    if (is_agent_admin_disconnected(st, machine)) {
      r.error = agent_admin_disconnected_error();
      return r;
    }
    r.needsEnrollment = true;
  }
  if (is_agent_admin_disconnected(st, machine)) {
    r.error = agent_admin_disconnected_error();
    return r;
  }
  r.ok = true;
  r.machine = machine;
  return r;
}

// ---------------------------------------------------------------------------
// WebSocket connection handler (/ws/agent)
// ---------------------------------------------------------------------------

// Per-agent token management: each agent gets a unique secret token issued on
// first connection.  The token is persisted in the state file and must be
// presented on subsequent connections via the X-Agent-Token header.
static void load_agent_tokens(ServerState& st) {
  std::lock_guard<std::mutex> lock(st.agentTokenMtx);
  auto lines = read_state_kind_lines(st, "agent_token");
  for (const auto& line : lines) {
    std::string m = ascii_lower_copy(trim_copy(jget_str(line, "machine")));
    std::string t = trim_copy(jget_str(line, "token"));
    if (!m.empty() && !t.empty()) st.agentTokens[m] = t;
  }
}

static std::string get_or_create_agent_token(ServerState& st, const std::string& machine) {
  std::string key = ascii_lower_copy(machine);
  std::string token;
  bool created = false;
  {
    std::lock_guard<std::mutex> lock(st.agentTokenMtx);
    auto it = st.agentTokens.find(key);
    if (it != st.agentTokens.end()) return it->second;
    token = random_hex(32);
    st.agentTokens[key] = token;
    created = true;
  }
  if (created) {
    std::string line = "{\"kind\":\"agent_token\",\"machine\":\"" + json_escape(machine) + "\",\"token\":\"" + json_escape(token) + "\"}";
    std::lock_guard<std::mutex> lock(st.stateFileMtx);
    auto lines = read_jsonl_lines(unified_state_path(st));
    lines.push_back(line);
    write_jsonl_lines_atomic(unified_state_path(st), lines);
    runtime_log(st.dataDir, "Agent token created for: " + machine);
  }
  return token;
}

static bool verify_agent_token(ServerState& st, const std::string& machine, const std::string& token) {
  std::string key = ascii_lower_copy(machine);
  std::lock_guard<std::mutex> lock(st.agentTokenMtx);
  auto it = st.agentTokens.find(key);
  if (it == st.agentTokens.end()) return false;
  return constant_time_eq(it->second, token);
}

static std::string rotate_agent_token(ServerState& st, const std::string& machine) {
  std::string key = ascii_lower_copy(machine);
  std::string newToken = random_hex(32);
  {
    std::lock_guard<std::mutex> lock(st.agentTokenMtx);
    st.agentTokens[key] = newToken;
  }
  // Rewrite persisted tokens
  std::vector<std::string> tokenLines;
  {
    std::lock_guard<std::mutex> lock(st.agentTokenMtx);
    for (const auto& kv : st.agentTokens) {
      tokenLines.push_back("{\"kind\":\"agent_token\",\"machine\":\"" + json_escape(kv.first) + "\",\"token\":\"" + json_escape(kv.second) + "\"}");
    }
  }
  write_state_kind_lines(st, "agent_token", tokenLines);
  runtime_log(st.dataDir, "Agent token rotated for: " + machine);
  return newToken;
}

// ---------------------------------------------------------------------------
// Agent enrollment (W2.2): pairing-secret pre-enrollment so the manager will
// not auto-mint an agent token for an unknown machine ID. The legacy "trust
// on first use" behaviour can be re-enabled by setting the environment
// variable BSAFE_ENROLLMENT_POLICY=tofu, but a loud warning is logged.
// ---------------------------------------------------------------------------

static std::string sha256_hex(const std::string& input) {
  BCRYPT_ALG_HANDLE hAlg = nullptr;
  if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) {
    return std::string();
  }
  BCRYPT_HASH_HANDLE hHash = nullptr;
  if (BCryptCreateHash(hAlg, &hHash, nullptr, 0, nullptr, 0, 0) < 0) {
    BCryptCloseAlgorithmProvider(hAlg, 0);
    return std::string();
  }
  BCryptHashData(hHash, (PUCHAR)input.data(), (ULONG)input.size(), 0);
  uint8_t digest[32]{};
  BCryptFinishHash(hHash, digest, 32, 0);
  BCryptDestroyHash(hHash);
  BCryptCloseAlgorithmProvider(hAlg, 0);
  return hex_encode(digest, 32);
}

enum class EnrollmentPolicy { PairingRequired, Tofu };

static EnrollmentPolicy load_enrollment_policy_once() {
  static std::once_flag once;
  static EnrollmentPolicy policy = EnrollmentPolicy::Tofu;
  std::call_once(once, []() {
    // Default TOFU: installer and Agent GUI only collect URL + API key; first
    // successful /api/register or /api/heartbeat (or WS connect) enrolls the
    // machine id. Enterprises set BSAFE_ENROLLMENT_POLICY=pairing-required
    // and deploy POST /api/agents/enroll secrets (optional MANAGER_PAIRING_SECRET on MSI).
    policy = EnrollmentPolicy::Tofu;
    char buf[64] = {};
    DWORD n = GetEnvironmentVariableA("BSAFE_ENROLLMENT_POLICY", buf, (DWORD)sizeof(buf));
    if (n > 0 && n < sizeof(buf)) {
      std::string v(buf, buf + n);
      std::transform(v.begin(), v.end(), v.begin(),
                     [](unsigned char c) { return (char)std::tolower(c); });
      v.erase(0, v.find_first_not_of(" \t\r\n"));
      v.erase(v.find_last_not_of(" \t\r\n") + 1);
      if (v.empty()) {
        policy = EnrollmentPolicy::Tofu;
      } else if (v == "pairing-required" || v == "strict") {
        policy = EnrollmentPolicy::PairingRequired;
      } else if (v == "tofu" || v == "trust-on-first-use" || v == "legacy") {
        policy = EnrollmentPolicy::Tofu;
      } else {
        policy = EnrollmentPolicy::PairingRequired;
      }
    }
    if (policy == EnrollmentPolicy::Tofu) {
      std::cerr << "BSAFE Manager: trust-on-first-use enrollment (default). New agents enroll with API key + machine id.\n"
                   "            Set BSAFE_ENROLLMENT_POLICY=pairing-required to require pairing secrets from POST /api/agents/enroll.\n";
    } else {
      std::cerr << "BSAFE Manager: pairing-required enrollment (BSAFE_ENROLLMENT_POLICY). Agents need a one-time pairing secret.\n";
    }
  });
  return policy;
}

static void load_agent_enrollments(ServerState& st) {
  std::lock_guard<std::mutex> lock(st.enrollmentMtx);
  auto lines = read_state_kind_lines(st, "agent_enrollment");
  st.enrollments.clear();
  for (const auto& line : lines) {
    ServerState::EnrollmentTicket t;
    t.machine = ascii_lower_copy(trim_copy(jget_str(line, "machine")));
    t.secretHash = trim_copy(jget_str(line, "secret_hash"));
    t.createdUtc = trim_copy(jget_str(line, "created_utc"));
    t.expiresUtc = trim_copy(jget_str(line, "expires_utc"));
    t.createdBy = trim_copy(jget_str(line, "created_by"));
    t.note = trim_copy(jget_str(line, "note"));
    if (!t.machine.empty() && !t.secretHash.empty()) {
      st.enrollments[t.machine] = std::move(t);
    }
  }
}

static void persist_agent_enrollments_unlocked(ServerState& st) {
  std::vector<std::string> lines;
  lines.reserve(st.enrollments.size());
  for (const auto& kv : st.enrollments) {
    const auto& t = kv.second;
    std::ostringstream o;
    o << "{\"kind\":\"agent_enrollment\""
      << ",\"machine\":\"" << json_escape(t.machine) << "\""
      << ",\"secret_hash\":\"" << json_escape(t.secretHash) << "\""
      << ",\"created_utc\":\"" << json_escape(t.createdUtc) << "\""
      << ",\"expires_utc\":\"" << json_escape(t.expiresUtc) << "\""
      << ",\"created_by\":\"" << json_escape(t.createdBy) << "\""
      << ",\"note\":\"" << json_escape(t.note) << "\"}";
    lines.push_back(o.str());
  }
  write_state_kind_lines(st, "agent_enrollment", lines);
}

// Issue a new pairing secret for `machine`. Overwrites any existing pending
// ticket (admin can rotate a stuck enrollment). Returns the plaintext secret
// once; only the SHA-256 is persisted.
static std::string create_agent_enrollment(ServerState& st, const std::string& machine,
                                           int ttlSeconds, const std::string& createdBy,
                                           const std::string& note) {
  std::string key = ascii_lower_copy(machine);
  // 32 random bytes -> 64-char hex secret. Long enough to resist guessing
  // even if the manager API is fronted by a slow rate-limiter.
  std::string secret = random_hex(32);
  ServerState::EnrollmentTicket t;
  t.machine = key;
  t.secretHash = sha256_hex(secret);
  t.createdUtc = iso_utc_now();
  if (ttlSeconds > 0) {
    time_t exp = time(nullptr) + ttlSeconds;
    char buf[32];
    struct tm tmv;
    gmtime_s(&tmv, &exp);
    strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tmv);
    t.expiresUtc = buf;
  }
  t.createdBy = createdBy;
  t.note = note;
  {
    std::lock_guard<std::mutex> lock(st.enrollmentMtx);
    st.enrollments[key] = t;
    persist_agent_enrollments_unlocked(st);
  }
  clear_agent_admin_disconnected(st, machine);
  runtime_log(st.dataDir, "Agent enrollment ticket created for: " + machine + " by " + createdBy);
  return secret;
}

static bool revoke_agent_enrollment(ServerState& st, const std::string& machine) {
  std::string key = ascii_lower_copy(machine);
  bool removed = false;
  {
    std::lock_guard<std::mutex> lock(st.enrollmentMtx);
    auto it = st.enrollments.find(key);
    if (it != st.enrollments.end()) {
      st.enrollments.erase(it);
      persist_agent_enrollments_unlocked(st);
      removed = true;
    }
  }
  return removed;
}

// Remove all per-machine auth/enrollment state when an agent is gone from the
// fleet. Without this, a stale agent_token leaves re-join failing with
// "Agent token missing" even though the dashboard shows no agent card.
static bool purge_machine_fleet_identity(ServerState& st, const std::string& machine) {
  if (trim_copy(machine).empty()) return false;
  bool any = false;
  if (is_agent_admin_disconnected(st, machine)) {
    clear_agent_admin_disconnected(st, machine);
    any = true;
  }
  if (remove_agent_token(st, machine)) any = true;
  if (revoke_agent_enrollment(st, machine)) any = true;
  remove_heartbeat_for_machine(st, machine);
  return any;
}

// Tokens can outlive agent rows (WS connect, failed UI save, reinstall).
static void prune_orphan_agent_tokens(ServerState& st) {
  std::vector<std::string> orphanKeys;
  {
    std::lock_guard<std::mutex> lock(st.agentTokenMtx);
    orphanKeys.reserve(st.agentTokens.size());
    for (const auto& kv : st.agentTokens) {
      if (!machine_has_any_agent_row(st, kv.first)) orphanKeys.push_back(kv.first);
    }
  }
  for (const auto& key : orphanKeys) {
    if (remove_agent_token(st, key))
      runtime_log(st.dataDir, "Pruned orphan agent token (no agent row): " + key);
  }
  std::vector<std::string> disconnectMachines;
  {
    std::lock_guard<std::mutex> lock(st.mtx);
    for (const auto& line : read_state_kind_lines(st, "agent_disconnect")) {
      std::string m = trim_copy(jget_str(line, "machine"));
      if (!m.empty()) disconnectMachines.push_back(m);
    }
  }
  for (const auto& m : disconnectMachines) {
    if (!machine_has_any_agent_row(st, m) && is_agent_admin_disconnected(st, m)) {
      clear_agent_admin_disconnected(st, m);
      runtime_log(st.dataDir, "Pruned orphan admin-disconnect flag (no agent row): " + m);
    }
  }
}

// Check the X-Pairing-Secret presented on first WS connect. On success the
// ticket is consumed (single-use) and the function returns true; on any
// validation failure (no ticket, expired, hash mismatch) it returns false
// and the caller MUST reject the connection.
static bool consume_agent_enrollment(ServerState& st, const std::string& machine,
                                     const std::string& presentedSecret) {
  if (presentedSecret.empty()) return false;
  std::string key = ascii_lower_copy(machine);
  std::string presentedHash = sha256_hex(presentedSecret);
  if (presentedHash.empty()) return false;
  std::lock_guard<std::mutex> lock(st.enrollmentMtx);
  auto it = st.enrollments.find(key);
  if (it == st.enrollments.end()) return false;
  if (!it->second.expiresUtc.empty()) {
    // Best-effort expiry check; non-parseable timestamps are treated as
    // expired so a corrupted state file fails closed.
    struct tm tmv {};
    int y, mo, d, h, mi, se;
    if (sscanf_s(it->second.expiresUtc.c_str(), "%4d-%2d-%2dT%2d:%2d:%2dZ",
                 &y, &mo, &d, &h, &mi, &se) == 6) {
      tmv.tm_year = y - 1900;
      tmv.tm_mon = mo - 1;
      tmv.tm_mday = d;
      tmv.tm_hour = h;
      tmv.tm_min = mi;
      tmv.tm_sec = se;
      time_t exp = _mkgmtime(&tmv);
      if (exp != (time_t)-1 && time(nullptr) > exp) {
        st.enrollments.erase(it);
        persist_agent_enrollments_unlocked(st);
        return false;
      }
    } else {
      st.enrollments.erase(it);
      persist_agent_enrollments_unlocked(st);
      return false;
    }
  }
  if (!constant_time_eq(it->second.secretHash, presentedHash)) {
    return false;
  }
  st.enrollments.erase(it);
  persist_agent_enrollments_unlocked(st);
  return true;
}

static bool require_http_bootstrap_enrollment(ServerState& st, const HttpRequest& req,
                                              const std::string& machine, HttpResponse& errorOut) {
  if (load_enrollment_policy_once() == EnrollmentPolicy::Tofu) return true;
  std::string pairingSecret;
  auto h = req.headers.find("x-pairing-secret");
  if (h != req.headers.end()) pairingSecret = trim_copy(h->second);
  if (pairingSecret.empty()) pairingSecret = trim_copy(jget_str(req.body, "pairing_secret"));
  if (!consume_agent_enrollment(st, machine, pairingSecret)) {
    runtime_log(st.dataDir, "HTTP bootstrap rejected for " + machine + " (missing or invalid pairing secret)");
    errorOut = json_error(401, "Unauthorized", "Pairing secret required for first-time agent enrollment.");
    return false;
  }
  runtime_log(st.dataDir, "HTTP bootstrap enrollment accepted for " + machine);
  return true;
}

// Auto-register an agent on heartbeat if it isn't already in the persisted
// agent list. Always re-check disk state: admins can delete/disconnect an
// agent while the Manager is running, and a reinstall/re-enroll must be able
// to add the same machine id back without restarting the Manager.
static void refresh_persisted_agent_from_heartbeat(ServerState& st, const std::string& machine,
                                                   const std::string& heartbeatJson) {
  const std::string newLabel = trim_copy(jget_str(heartbeatJson, "label"));
  const std::string newVersion = trim_copy(jget_str(heartbeatJson, "version"));
  const std::string newOs = trim_copy(jget_str(heartbeatJson, "os"));
  if (machine.empty() || (newLabel.empty() && newVersion.empty() && newOs.empty())) return;

  bool anyChanged = false;
  {
    std::lock_guard<std::mutex> lock(st.mtx);
    auto lines = read_state_kind_lines(st, "agent");
    for (auto& line : lines) {
      if (!iequals_ascii(trim_copy(jget_str(line, "machine")), machine)) continue;
      std::string updated = line;
      bool rowChanged = false;
      if (!newLabel.empty() && jget_str(line, "label") != newLabel) {
        updated = jset_str(updated, "label", newLabel);
        rowChanged = true;
      }
      if (!newVersion.empty() && jget_str(line, "version") != newVersion) {
        updated = jset_str(updated, "version", newVersion);
        rowChanged = true;
      }
      if (!newOs.empty() && jget_str(line, "os") != newOs) {
        updated = jset_str(updated, "os", newOs);
        rowChanged = true;
      }
      if (rowChanged) {
        line = updated;
        anyChanged = true;
      }
    }
    if (anyChanged) write_state_kind_lines(st, "agent", lines);
  }
  // remove_legacy_hostname_agent_alias acquires st.mtx; must not run under the lock above.
  if (anyChanged && !newLabel.empty())
    remove_legacy_hostname_agent_alias(st, machine, newLabel);
}

static void ensure_agent_registered(ServerState& st, const std::string& machine, const std::string& heartbeatJson) {
  bool exists = false;
  {
    std::lock_guard<std::mutex> lock(st.mtx);
    auto lines = read_state_kind_lines(st, "agent");
    for (const auto& line : lines) {
      if (iequals_ascii(trim_copy(jget_str(line, "machine")), machine)) { exists = true; break; }
    }
  }
  if (!exists) {
    if (is_agent_admin_disconnected(st, machine)) return;
    save_agent(st, heartbeatJson);
    runtime_log(st.dataDir, "Agent auto-registered via heartbeat: " + machine);
  }
  refresh_persisted_agent_from_heartbeat(st, machine, heartbeatJson);
}

static void ws_process_heartbeat(ServerState& st, const std::string& json, const std::string& authedMachine) {
  // Use the authenticated machine identity from the WS connection, not the JSON payload
  const std::string& machine = authedMachine;
  if (machine.empty()) return;
  ensure_agent_registered(st, machine, json);
  bool licenseServerUnreachable = jget_bool(json, "license_server_unreachable", false);
  {
    std::lock_guard<std::mutex> lock(st.heartbeatMtx);
    auto& hb = st.heartbeats[machine];
    hb.version = trim_copy(jget_str(json, "version"));
    hb.os = trim_copy(jget_str(json, "os"));
    std::string uptimeStr = trim_copy(jget_str(json, "uptime_sec"));
    if (!uptimeStr.empty()) {
      try { hb.uptimeSec = (uint64_t)std::stoull(uptimeStr); } catch (...) {}
    }
    hb.licensed = jget_bool(json, "licensed", false);
    hb.licenseState = trim_copy(jget_str(json, "license_state"));
    hb.licensePlan = trim_copy(jget_str(json, "license_plan"));
    hb.licensePlanId = trim_copy(jget_str(json, "license_plan_id"));
    hb.lastSeenUtc = iso_utc_now();
    if (licenseServerUnreachable && !hb.licenseClearQueuedForUnreachable) {
      hb.licenseClearQueuedForUnreachable = true;
      runtime_log(st.dataDir,
                  "Agent " + machine + " could not reach license server on last refresh; cached license retained");
    }
  }
  persist_agent_license_from_heartbeat(st, machine, json);
  auto cleared = reconcile_heartbeat_activity(st, machine, json);
  for (const auto& key : cleared) {
    runtime_log(st.dataDir, "Activity reconciled (stale running cleared via heartbeat): " + machine + " key=" + key);
    dash_broadcast_for_machine(st, machine, "{\"type\":\"activity_cleared\",\"machine\":\"" + json_escape(machine) + "\"}");
  }
  // Forward heartbeat to subscribed browser clients (mask any secrets in payload).
  // This path is only used when the agent sent the heartbeat over /ws/agent, so ws_connected is always true.
  dash_broadcast_for_machine(st, machine, "{\"type\":\"agent_heartbeat\",\"machine\":\"" + json_escape(machine) +
                                        "\",\"ws_connected\":true,\"payload\":" + mask_secret_fields(json) + "}");
}

static void ws_process_query_result(ServerState& st, const std::string& json) {
  std::string qid = trim_copy(jget_str(json, "id"));
  if (qid.empty()) return;
  std::shared_ptr<PendingQuery> pq;
  {
    std::lock_guard<std::mutex> lock(g_pendingQueryMtx);
    auto it = g_pendingQueries.find(qid);
    if (it == g_pendingQueries.end()) return;
    pq = it->second;
  }

  if (!pq->dashClientId.empty()) {
    // Async path: forward result to browser WebSocket client
    std::shared_ptr<DashClient> dc;
    {
      std::lock_guard<std::mutex> lock(g_dashClientsMtx);
      auto dit = g_dashClients.find(pq->dashClientId);
      if (dit != g_dashClients.end()) dc = dit->second;
    }
    if (dc) {
      std::string masked = mask_secret_fields(json);
      std::ostringstream wrapped;
      wrapped << "{\"type\":\"ipc_result\",\"reqId\":\"" << json_escape(pq->browserReqId)
              << "\",\"result\":" << masked << "}";
      dash_push(dc, wrapped.str());
    }
    std::lock_guard<std::mutex> lock(g_pendingQueryMtx);
    g_pendingQueries.erase(qid);
    return;
  }

  // Blocking path: wake the waiting HTTP thread
  {
    std::lock_guard<std::mutex> lock(pq->mtx);
    pq->result = json;
    pq->ready = true;
  }
  pq->cv.notify_one();
}

static void ws_process_ack(ServerState& st, const std::string& json, const std::string& authedMachine) {
  std::string cmdId = trim_copy(jget_str(json, "commandId"));
  if (cmdId.empty()) return;
  std::string machine;
  {
    std::lock_guard<std::mutex> lock(st.cmdMtx);
    for (auto& c : st.commands) {
      if (c.id == cmdId) {
        if (!iequals_ascii(c.machine, authedMachine)) {
          runtime_log(st.dataDir, "WS: ack rejected for cmd " + cmdId + " from " + authedMachine + " (owned by " + c.machine + ")");
          break;
        }
        c.ackCount++;
        if (c.status == "pending") { c.status = "running"; c.ackedUtc = iso_utc_now(); }
        else c.duplicateAckCount++;
        machine = c.machine;
        save_commands_to_disk(st);
        runtime_log(st.dataDir, "WS: command " + cmdId + " ack");
        break;
      }
    }
  }
  if (!machine.empty())
    dash_broadcast_for_machine(st, machine, "{\"type\":\"agent_ack\",\"machine\":\"" + json_escape(machine) +
                                        "\",\"payload\":" + mask_secret_fields(json) + "}");
}

static void ws_process_result(ServerState& st, const std::string& json, const std::string& authedMachine) {
  std::string cmdId = trim_copy(jget_str(json, "commandId"));
  std::string status = trim_copy(jget_str(json, "status"));
  std::string msg = jget_str(json, "message");
  std::string corr = jget_str(json, "correlation_id");
  if (cmdId.empty() || (status != "completed" && status != "failed")) return;
  std::string machine;
  {
    std::lock_guard<std::mutex> lock(st.cmdMtx);
    for (auto& c : st.commands) {
      if (c.id == cmdId) {
        if (!iequals_ascii(c.machine, authedMachine)) {
          runtime_log(st.dataDir, "WS: result rejected for cmd " + cmdId + " from " + authedMachine + " (owned by " + c.machine + ")");
          break;
        }
        c.resultCount++;
        if (c.status == "completed" || c.status == "failed" || c.status == "expired") {
          c.duplicateResultCount++;
        } else {
          c.status = status;
          c.resultMsg = msg;
          if (!corr.empty()) c.correlationId = corr;
          c.finishedUtc = iso_utc_now();
        }
        machine = c.machine;
        save_commands_to_disk(st);
        runtime_log(st.dataDir, "WS: command " + cmdId + " " + status + ": " + msg);
        break;
      }
    }
  }
  if (!machine.empty())
    dash_broadcast_for_machine(st, machine, "{\"type\":\"agent_result\",\"machine\":\"" + json_escape(machine) +
                                        "\",\"payload\":" + mask_secret_fields(json) + "}");
}

static bool handle_dashboard_websocket(ServerState& st, Connection& conn, const HttpRequest& req);

static bool handle_websocket(ServerState& st, Connection& conn, const HttpRequest& req) {
  auto upg = req.headers.find("upgrade");
  if (upg == req.headers.end()) return false;
  std::string upgVal = upg->second;
  for (auto& ch : upgVal) ch = (char)tolower((unsigned char)ch);
  if (upgVal != "websocket") return false;

  // We only support two WS endpoints; anything else falls through to
  // handle_request (where the rate limiter and 404 handling already
  // live). Filtering here before the rate-limit check below avoids
  // double-counting an unknown-path WS upgrade against the per-IP
  // limit (once here, once in handle_request).
  if (req.path != "/ws/agent" && req.path != "/ws/dashboard") return false;

  // Audit HIGH (deferred -> fixed): WebSocket upgrade frames used to
  // skip the per-IP REST rate limiter (`handle_websocket` runs in the
  // accept loop before `handle_request`, where the limiter lives).
  // An unauthenticated peer could therefore flood `/ws/agent` or
  // `/ws/dashboard` upgrade handshakes without ever hitting the
  // 50-req/s ceiling. Pin the same limiter onto the upgrade itself
  // so flood / DoS attempts are throttled consistently across HTTP
  // and WS surfaces. Post-upgrade frames are intentionally NOT rate
  // limited here -- that is the job of the per-session message
  // bookkeeping inside the dashboard / agent handlers.
  {
    const std::string rlKey = req.peerIp.empty() ? "unknown" : req.peerIp;
    if (!g_restRateLimiter.allow(rlKey)) {
      HttpResponse r;
      r.status = 429;
      r.statusText = "Too Many Requests";
      r.contentType = "application/json";
      r.body = "{\"error\":\"Rate limit exceeded. Try again shortly.\"}\n";
      r.extraHeaders.push_back("Retry-After: 1");
      send_response(conn, r);
      return true;
    }
  }

  if (req.path == "/ws/dashboard") return handle_dashboard_websocket(st, conn, req);

  // Authenticate with API key (shared key gates initial access). Fail closed
  // even if manager state is misconfigured with an empty API key.
  auto apiKeyIt = req.headers.find("x-api-key");
  if (st.apiKey.empty() || apiKeyIt == req.headers.end() || !constant_time_eq(apiKeyIt->second, st.apiKey)) {
    HttpResponse err;
    err.status = 403; err.statusText = "Forbidden";
    err.body = "Invalid API key";
    send_response(conn, err);
    return true;
  }

  // Get machine identity from header
  std::string machine;
  {
    auto it = req.headers.find("x-machine");
    if (it != req.headers.end()) machine = trim_copy(it->second);
  }
  if (machine.empty()) {
    HttpResponse err;
    err.status = 400; err.statusText = "Bad Request";
    err.body = "X-Machine header required";
    send_response(conn, err);
    return true;
  }

  // SECURITY (D5): negotiate wire protocol version up-front. Agents that
  // don't advertise X-Protocol-Version are tolerated for backward
  // compatibility (they will be assumed to be the legacy v1 dialect), but
  // agents that explicitly advertise an out-of-range version are rejected
  // with a clear "upgrade required" payload before we hand them a hello.
  {
    auto pit = req.headers.find("x-protocol-version");
    if (pit != req.headers.end() && !pit->second.empty()) {
      int agentProto = -1;
      try { agentProto = std::stoi(trim_copy(pit->second)); } catch (...) {}
      if (!protocol_version_supported(agentProto)) {
        runtime_log(st.dataDir, "WS: rejecting " + machine + " unsupported protocol_version=" + std::to_string(agentProto));
        HttpResponse err = protocol_version_error(agentProto);
        send_response(conn, err);
        return true;
      }
    }
  }

  // SECURITY (D4): per-agent token authentication. If the agent already has a
  // token on file, the connection MUST present a matching X-Agent-Token. We do
  // NOT silently rotate on mismatch (that historical behaviour let an attacker
  // who reached the API key trivially hijack any agent's identity). On
  // mismatch the connection is rejected; recovery requires an admin to call
  // POST /api/agents/<machine>/rotate-token, which intentionally invalidates
  // the prior credential.
  //
  // SECURITY (W2.2): for an unknown machine ID (no stored token), strict
  // enrollment requires a matching X-Pairing-Secret from POST /api/agents/enroll.
  // Default Manager policy is trust-on-first-use (see load_enrollment_policy_once);
  // set BSAFE_ENROLLMENT_POLICY=pairing-required on the Manager to enforce secrets.
  {
    std::string machineLower = ascii_lower_copy(machine);
    bool hasStoredToken = false;
    {
      std::lock_guard<std::mutex> lock(st.agentTokenMtx);
      hasStoredToken = st.agentTokens.count(machineLower) > 0;
    }
    if (hasStoredToken) {
      if (is_agent_admin_disconnected(st, machine)) {
        runtime_log(st.dataDir, "WS: rejecting administratively disconnected machine " + machine);
        send_response(conn, agent_admin_disconnected_error());
        return true;
      }
      auto tokenIt = req.headers.find("x-agent-token");
      if (tokenIt == req.headers.end() || !verify_agent_token(st, machine, tokenIt->second)) {
        runtime_log(st.dataDir, "WS: agent token mismatch for " + machine + " - rejecting (admin must rotate to recover)");
        HttpResponse err;
        err.status = 401; err.statusText = "Unauthorized";
        err.body = "Agent token missing or invalid. Administrator must rotate the agent token to recover.";
        send_response(conn, err);
        return true;
      }
    } else {
      EnrollmentPolicy policy = load_enrollment_policy_once();
      if (policy == EnrollmentPolicy::PairingRequired) {
        auto secIt = req.headers.find("x-pairing-secret");
        std::string presented = secIt != req.headers.end() ? trim_copy(secIt->second) : std::string();
        if (presented.empty() || !consume_agent_enrollment(st, machine, presented)) {
          runtime_log(st.dataDir, "WS: refusing first-connect for unknown machine " + machine +
                                     " (no valid X-Pairing-Secret; admin must POST /api/agents/enroll)");
          HttpResponse err;
          err.status = 401;
          err.statusText = "Unauthorized";
          err.body = "Unknown machine. Administrator must pre-enroll this machine via "
                     "POST /api/agents/enroll and the agent must present the pairing secret "
                     "in the X-Pairing-Secret header on first connect.";
          send_response(conn, err);
          return true;
        }
        runtime_log(st.dataDir, "WS: pairing secret accepted for new machine " + machine);
      } else {
        if (is_agent_admin_disconnected(st, machine)) {
          runtime_log(st.dataDir, "WS: refusing reconnect for administratively disconnected machine " + machine);
          HttpResponse err = agent_admin_disconnected_error();
          send_response(conn, err);
          return true;
        }
        // tofu mode: legacy auto-mint, already warned at startup. Log every
        // first-connect so the audit trail still shows what was added.
        runtime_log(st.dataDir, "WS: TOFU enrollment for new machine " + machine);
      }
    }
  }

  auto keyIt = req.headers.find("sec-websocket-key");
  if (keyIt == req.headers.end()) {
    HttpResponse err;
    err.status = 400; err.statusText = "Bad Request";
    err.body = "Missing Sec-WebSocket-Key";
    send_response(conn, err);
    return true;
  }

  std::string acceptKey = ws_compute_accept_key(trim_copy(keyIt->second));
  std::ostringstream hdr;
  hdr << "HTTP/1.1 101 Switching Protocols\r\n"
      << "Upgrade: websocket\r\n"
      << "Connection: Upgrade\r\n"
      << "Sec-WebSocket-Accept: " << acceptKey << "\r\n"
      << "\r\n";
  std::string hdrStr = hdr.str();
  conn.Send(hdrStr.data(), (int)hdrStr.size());

  auto client = std::make_shared<WsClient>();
  client->machine = machine;
  client->conn = &conn;
  ws_register_client(machine, client);
  runtime_log(st.dataDir, "WS: agent connected: " + machine);

  // Issue or confirm per-agent token and send it in a hello message.
  // Hello also advertises the manager's supported protocol_version range so
  // the agent can self-disable / log-and-upgrade if it is too old or too new.
  std::string agentToken = get_or_create_agent_token(st, machine);
  {
    std::ostringstream helloO;
    helloO << "{\"type\":\"hello\",\"machine\":\"" << json_escape(machine)
           << "\",\"agent_token\":\"" << json_escape(agentToken) << "\""
           << ",\"protocol_version_min\":" << kProtocolVersionMin
           << ",\"protocol_version_current\":" << kProtocolVersionCurrent << "}";
    std::lock_guard<std::mutex> slock(client->sendMtx);
    ws_send_frame(conn, WS_TEXT, helloO.str());
  }

  // Notify subscribed browsers that this agent reconnected
  dash_broadcast_for_machine(st, machine, "{\"type\":\"agent_connected\",\"machine\":\"" + json_escape(machine) + "\"}");

  // Push any already-pending commands for this machine.
  //
  // BUG FIX (audit mgr HIGH #12): previously this pushed EVERY pending command
  // on every reconnect, which double-delivered any command that was already
  // in-flight on a prior socket. The agent's local dedup caught most cases as
  // "duplicate" and posted a synthetic completed result, but the manager then
  // counted two completions and (worse) the agent could legitimately start a
  // second execution if /result had not yet been processed. We now skip
  // commands the agent was already told about (`dispatched`) and only push
  // commands that have either never been dispatched or that we expired /
  // failed (which clears the flag in the relevant handlers below).
  {
    std::lock_guard<std::mutex> lock(st.cmdMtx);
    const std::string nowUtc = iso_utc_now();
    for (auto& c : st.commands) {
      const bool due = c.scheduleUtc.empty() || c.scheduleUtc <= nowUtc;
      if (iequals_ascii(c.machine, machine) && c.status == "pending" && due && !c.dispatched) {
        {
          std::lock_guard<std::mutex> olock(client->cvMtx);
          client->outbox.push(ws_command_json(c));
        }
        c.dispatched = true;
        c.dispatchedUtc = nowUtc;
      }
    }
  }
  client->cv.notify_one();

  // Set a shorter recv timeout so the read loop can check outbox and send pings
  DWORD timeout = 2000;
  setsockopt(conn.sock, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout, sizeof(timeout));

  auto lastPing = std::chrono::steady_clock::now();
  auto lastPong = lastPing;

  while (client->alive.load() && !g_cancel.load()) {
    // Drain outbox
    {
      std::queue<std::string> batch;
      {
        std::lock_guard<std::mutex> lock(client->cvMtx);
        std::swap(batch, client->outbox);
      }
      while (!batch.empty()) {
        std::lock_guard<std::mutex> slock(client->sendMtx);
        if (!ws_send_frame(conn, WS_TEXT, batch.front())) goto done;
        batch.pop();
      }
    }

    // Try to read a frame (may time out after 2s)
    {
      WsFrame f;
      if (ws_read_frame(conn, f)) {
        if (f.opcode == WS_CLOSE) {
          // Echo the close frame back per RFC 6455 section 5.5.1
          std::lock_guard<std::mutex> slock(client->sendMtx);
          ws_send_frame(conn, WS_CLOSE, f.payload);
          break;
        }
        if (f.opcode == WS_PONG) {
          lastPong = std::chrono::steady_clock::now();
        } else if (f.opcode == WS_PING) {
          std::lock_guard<std::mutex> slock(client->sendMtx);
          ws_send_frame(conn, WS_PONG, f.payload);
        } else if (f.opcode == WS_TEXT && !f.payload.empty()) {
          std::string type = jget_str(f.payload, "type");
          if (type == "heartbeat") { ws_process_heartbeat(st, f.payload, client->machine); lastPong = std::chrono::steady_clock::now(); }
          else if (type == "ack") { ws_process_ack(st, f.payload, client->machine); lastPong = std::chrono::steady_clock::now(); }
          else if (type == "result") { ws_process_result(st, f.payload, client->machine); lastPong = std::chrono::steady_clock::now(); }
          else if (type == "query_result") { ws_process_query_result(st, f.payload); lastPong = std::chrono::steady_clock::now(); }
          else if (type == "pong") lastPong = std::chrono::steady_clock::now();
        }
      }
    }

    // Send periodic ping every 30s (both WS_PING frame and JSON ping for WinHTTP clients)
    auto now = std::chrono::steady_clock::now();
    if (std::chrono::duration_cast<std::chrono::seconds>(now - lastPing).count() >= 30) {
      lastPing = now;
      std::lock_guard<std::mutex> slock(client->sendMtx);
      if (!ws_send_frame(conn, WS_PING, "")) goto done;
      if (!ws_send_frame(conn, WS_TEXT, "{\"type\":\"ping\"}")) goto done;
    }

    // Stale client: no pong for 90s
    if (std::chrono::duration_cast<std::chrono::seconds>(now - lastPong).count() >= 90) {
      runtime_log(st.dataDir, "WS: stale agent (no pong in 90s): " + machine);
      try { std::lock_guard<std::mutex> slock(client->sendMtx); ws_send_frame(conn, WS_CLOSE, ws_close_payload(1001, "pong timeout")); } catch (...) {}
      break;
    }
  }

done:
  ws_unregister_client(machine, client);
  runtime_log(st.dataDir, "WS: agent disconnected: " + machine);
  dash_broadcast_for_machine(st, machine, "{\"type\":\"agent_disconnected\",\"machine\":\"" + json_escape(machine) + "\"}");
  // Send close frame with 1000 Normal Closure (best effort)
  try { ws_send_frame(conn, WS_CLOSE, ws_close_payload(1000, "goodbye")); } catch (...) {}
  return true;
}

// ---------------------------------------------------------------------------
// Browser/dashboard WebSocket handler: /ws/dashboard
// ---------------------------------------------------------------------------
static bool handle_dashboard_websocket(ServerState& st, Connection& conn, const HttpRequest& req) {
  // Authenticate via session cookie
  std::string sessionToken = get_session_cookie_token(req, st.tlsEnabled);
  Session session;
  if (!st.sessions.validate(sessionToken, session)) {
    HttpResponse err;
    err.status = 401; err.statusText = "Unauthorized";
    err.body = "Not logged in";
    send_response(conn, err);
    return true;
  }

  if (!dashboard_origin_allowed(req, st.tlsEnabled)) {
    HttpResponse err;
    err.status = 403; err.statusText = "Forbidden";
    err.body = "Invalid WebSocket origin";
    send_response(conn, err);
    return true;
  }

  auto keyIt = req.headers.find("sec-websocket-key");
  if (keyIt == req.headers.end()) {
    HttpResponse err;
    err.status = 400; err.statusText = "Bad Request";
    err.body = "Missing Sec-WebSocket-Key";
    send_response(conn, err);
    return true;
  }

  std::string acceptKey = ws_compute_accept_key(trim_copy(keyIt->second));
  std::ostringstream hdr;
  hdr << "HTTP/1.1 101 Switching Protocols\r\n"
      << "Upgrade: websocket\r\n"
      << "Connection: Upgrade\r\n"
      << "Sec-WebSocket-Accept: " << acceptKey << "\r\n"
      << "\r\n";
  std::string hdrStr = hdr.str();
  conn.Send(hdrStr.data(), (int)hdrStr.size());

  auto dc = std::make_shared<DashClient>();
  dc->id = random_hex(16);
  dc->username = session.username;
  dc->role = session.role;
  dc->conn = &conn;
  dash_register_client(dc->id, dc);
  runtime_log(st.dataDir, "WS/dash: browser connected: user=" + session.username + " id=" + dc->id);

  // Send welcome message. E3: include the manager's current event sequence
  // and the oldest event still in the resume ring buffer so the client knows
  // whether a {type:"resume",last_seq:N} would succeed.
  uint64_t curSeq = g_dashSeq.load();
  uint64_t oldestSeq = 0;
  {
    std::lock_guard<std::mutex> rlock(g_dashRingMtx);
    if (!g_dashRing.empty()) oldestSeq = g_dashRing.front().seq;
  }
  dash_push(dc, "{\"type\":\"hello\",\"user\":\"" + json_escape(session.username) +
            "\",\"role\":\"" + json_escape(session.role) +
            "\",\"current_seq\":" + std::to_string((unsigned long long)curSeq) +
            ",\"oldest_seq\":" + std::to_string((unsigned long long)oldestSeq) + "}");

  fleet_probe_agents_debounced_for_dashboard(st);

  DWORD timeout = 2000;
  setsockopt(conn.sock, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout, sizeof(timeout));

  auto lastPing = std::chrono::steady_clock::now();
  auto lastPong = lastPing;
  auto dashRlWindow = lastPing;
  int dashRlCount = 0;
  static constexpr int kDashMsgPerSec = 30;

  while (dc->alive.load() && !g_cancel.load()) {
    // Drain outbox
    {
      std::queue<std::string> batch;
      {
        std::lock_guard<std::mutex> lock(dc->outboxMtx);
        std::swap(batch, dc->outbox);
      }
      while (!batch.empty()) {
        std::lock_guard<std::mutex> slock(dc->sendMtx);
        if (!ws_send_frame(conn, WS_TEXT, batch.front())) goto dash_done;
        batch.pop();
      }
    }

    // Try to read a frame (may time out after 2s)
    {
      WsFrame f;
      if (ws_read_frame(conn, f)) {
        if (f.opcode == WS_CLOSE) {
          std::lock_guard<std::mutex> slock(dc->sendMtx);
          ws_send_frame(conn, WS_CLOSE, f.payload);
          break;
        }
        if (f.opcode == WS_PONG) {
          lastPong = std::chrono::steady_clock::now();
        } else if (f.opcode == WS_PING) {
          std::lock_guard<std::mutex> slock(dc->sendMtx);
          ws_send_frame(conn, WS_PONG, f.payload);
        } else if (f.opcode == WS_TEXT && !f.payload.empty()) {
          lastPong = std::chrono::steady_clock::now();
          // Per-connection message rate limiting
          {
            auto now2 = std::chrono::steady_clock::now();
            if (std::chrono::duration_cast<std::chrono::seconds>(now2 - dashRlWindow).count() >= 1) {
              dashRlWindow = now2;
              dashRlCount = 1;
            } else {
              dashRlCount++;
              if (dashRlCount > kDashMsgPerSec) {
                dash_push(dc, "{\"type\":\"error\",\"message\":\"Rate limit exceeded (" + std::to_string(kDashMsgPerSec) + " msg/s)\"}");
                continue;
              }
            }
          }
          std::string type = jget_str(f.payload, "type");

          if (type == "subscribe") {
            std::string machine = ascii_lower_copy(trim_copy(jget_str(f.payload, "machine")));
            if (!machine.empty()) {
              std::lock_guard<std::mutex> slock(dc->subMtx);
              dc->subscribedMachines.insert(machine);
            }
          } else if (type == "unsubscribe") {
            std::string machine = ascii_lower_copy(trim_copy(jget_str(f.payload, "machine")));
            if (!machine.empty()) {
              std::lock_guard<std::mutex> slock(dc->subMtx);
              dc->subscribedMachines.erase(machine);
            }
          } else if (type == "query") {
            // Forward IPC query to an agent over the agent WebSocket
            std::string machine = trim_copy(jget_str(f.payload, "machine"));
            std::string verb = trim_copy(jget_str(f.payload, "verb"));
            std::string reqId = trim_copy(jget_str(f.payload, "reqId"));
            std::string fieldsJson = jget_object(f.payload, "fields");

            if (machine.empty() || verb.empty() || reqId.empty()) {
              dash_push(dc, "{\"type\":\"ipc_result\",\"reqId\":\"" + json_escape(reqId) +
                        "\",\"result\":{\"ok\":false,\"message\":\"Missing machine, verb, or reqId\"}}");
            } else if (!role_can_operate_agents(dc->role)) {
              dash_push(dc, "{\"type\":\"ipc_result\",\"reqId\":\"" + json_escape(reqId) +
                        "\",\"result\":{\"ok\":false,\"message\":\"Operator access required\"}}");
            } else {
              // Verify user has access to this machine (scope check)
              Session scopeSession;
              scopeSession.username = dc->username;
              scopeSession.role = dc->role;
              if (!user_can_access_machine(st, scopeSession, machine)) {
                dash_push(dc, "{\"type\":\"ipc_result\",\"reqId\":\"" + json_escape(reqId) +
                          "\",\"result\":{\"ok\":false,\"message\":\"You do not have access to this machine\"}}");
                continue;
              }
              if (!is_allowed_ipc_verb(verb)) {
                dash_push(dc, "{\"type\":\"ipc_result\",\"reqId\":\"" + json_escape(reqId) +
                          "\",\"result\":{\"ok\":false,\"message\":\"Unknown or disallowed verb\"}}");
                continue;
              }
              // Rate-limit filesystem search/list verbs per agent.
              int rlLimit = 0;
              if (verb == "browse_filesystem") rlLimit = 10;
              else if (verb == "find_bsafe_bst") rlLimit = 2;
              else if (verb == "create_directory") rlLimit = 5;
              if (rlLimit > 0) {
                static std::mutex rlMtx;
                static std::unordered_map<std::string, std::pair<std::chrono::steady_clock::time_point, int>> rlCounters;
                std::lock_guard<std::mutex> rlLock(rlMtx);
                auto now2 = std::chrono::steady_clock::now();
                auto& entry = rlCounters[machine + "|" + verb];
                if (std::chrono::duration_cast<std::chrono::seconds>(now2 - entry.first).count() >= 1) {
                  entry.first = now2;
                  entry.second = 1;
                } else {
                  entry.second++;
                  if (entry.second > rlLimit) {
                    dash_push(dc, "{\"type\":\"ipc_result\",\"reqId\":\"" + json_escape(reqId) +
                              "\",\"result\":{\"ok\":false,\"message\":\"Rate limit exceeded for " + json_escape(verb) + " (" + std::to_string(rlLimit) + "/s)\"}}");
                    continue;
                  }
                }
              }

              // Audit log all IPC queries (structured); mutating verbs are flagged
              static const char* kMutatingVerbs[] = {
                "add_destination", "delete_destination", "set_destination_credentials",
                "set_backup_path", "plan_add", "plan_update", "plan_delete", "plan_run",
                "report_email_set", "report_email_clear", "report_email_test",
                "scheduler_catchup_set", "set_repo_encrypt_password", "delete_repo_encrypt_password",
                "backup_pause", "backup_resume", "backup_cancel", "cli_cancel",
                "license_activate", "license_refresh", "license_clear",
                "create_directory",
                nullptr
              };
              bool isMutating = false;
              for (int mi = 0; kMutatingVerbs[mi]; ++mi) {
                if (verb == kMutatingVerbs[mi]) { isMutating = true; break; }
              }
              if (isMutating) {
                audit_event(st.dataDir, "ipc_ws_mutate", dc->username, machine, "initiated", "", "verb=" + verb);
              }

              // Verify agent is connected (case-insensitive)
              bool agentFound = false;
              {
                std::lock_guard<std::mutex> lock(g_wsClientsMtx);
                for (const auto& kv : g_wsClients) {
                  if (iequals_ascii(kv.first, machine)) { machine = kv.first; agentFound = true; break; }
                }
              }
              if (!agentFound) {
                dash_push(dc, "{\"type\":\"ipc_result\",\"reqId\":\"" + json_escape(reqId) +
                          "\",\"result\":{\"ok\":false,\"message\":\"Agent not connected\"}}");
              } else {
                std::string qid = random_hex(16);
                auto pq = std::make_shared<PendingQuery>();
                pq->dashClientId = dc->id;
                pq->browserReqId = reqId;
                {
                  std::lock_guard<std::mutex> lock(g_pendingQueryMtx);
                  g_pendingQueries[qid] = pq;
                }
                std::ostringstream queryMsg;
                queryMsg << "{\"type\":\"query\",\"id\":\"" << json_escape(qid)
                         << "\",\"verb\":\"" << json_escape(verb)
                         << "\",\"fields\":" << fieldsJson << "}";
                ws_push_to_machine(machine, queryMsg.str());

                // Start a timeout thread to clean up stale queries (weak_ptr to avoid keeping dc alive)
                std::weak_ptr<DashClient> wdc = dc;
                std::thread([qid, wdc, reqId]() {
                  Sleep(15000);
                  std::shared_ptr<PendingQuery> stale;
                  {
                    std::lock_guard<std::mutex> lock(g_pendingQueryMtx);
                    auto it = g_pendingQueries.find(qid);
                    if (it != g_pendingQueries.end()) {
                      stale = it->second;
                      g_pendingQueries.erase(it);
                    }
                  }
                  if (stale) {
                    auto locked = wdc.lock();
                    if (locked && locked->alive.load()) {
                      dash_push(locked, "{\"type\":\"ipc_result\",\"reqId\":\"" + json_escape(reqId) +
                                "\",\"result\":{\"ok\":false,\"message\":\"Agent did not respond in time\"}}");
                    }
                  }
                }).detach();
              }
            }
          } else if (type == "pong") {
            // Browser pong -- already handled lastPong above
          } else if (type == "resume") {
            // E3: dashboard reconnect catch-up. Browser asks for every event
            // newer than the last seq it processed. We replay from the ring
            // buffer in order, filtered by the user's machine scope. If the
            // requested seq is older than what we still have buffered, we
            // tell the client to do a full /api/* refresh instead of risking
            // an inconsistent partial replay.
            uint64_t lastSeq = (uint64_t)jget_u64(f.payload, "last_seq");
            uint64_t serverSeq = g_dashSeq.load();
            std::vector<DashRingEntry> snapshot;
            uint64_t oldestAvail = 0;
            {
              std::lock_guard<std::mutex> rlock(g_dashRingMtx);
              if (!g_dashRing.empty()) oldestAvail = g_dashRing.front().seq;
              snapshot.assign(g_dashRing.begin(), g_dashRing.end());
            }
            if (lastSeq < oldestAvail && lastSeq != 0) {
              dash_push(dc,
                "{\"type\":\"resume_failed\",\"reason\":\"out_of_window\",\"oldest\":" +
                std::to_string((unsigned long long)oldestAvail) +
                ",\"current\":" + std::to_string((unsigned long long)serverSeq) + "}");
            } else {
              size_t replayed = 0;
              for (const auto& ent : snapshot) {
                if (ent.seq <= lastSeq) continue;
                Session scopeSession;
                scopeSession.username = dc->username;
                scopeSession.role = dc->role;
                if (!user_can_access_machine(st, scopeSession, ent.machine)) continue;
                dash_push(dc, ent.body);
                ++replayed;
              }
              dash_push(dc,
                "{\"type\":\"resume_complete\",\"replayed\":" + std::to_string((unsigned long long)replayed) +
                ",\"current\":" + std::to_string((unsigned long long)serverSeq) + "}");
            }
          }
        }
      }
    }

    // Send periodic ping every 30s
    auto now = std::chrono::steady_clock::now();
    if (std::chrono::duration_cast<std::chrono::seconds>(now - lastPing).count() >= 30) {
      lastPing = now;
      std::lock_guard<std::mutex> slock(dc->sendMtx);
      if (!ws_send_frame(conn, WS_PING, "")) goto dash_done;
    }

    // Stale browser: no pong for 90s
    if (std::chrono::duration_cast<std::chrono::seconds>(now - lastPong).count() >= 90) {
      runtime_log(st.dataDir, "WS/dash: stale browser (no pong in 90s): " + dc->id);
      try { std::lock_guard<std::mutex> slock(dc->sendMtx); ws_send_frame(conn, WS_CLOSE, ws_close_payload(1001, "pong timeout")); } catch (...) {}
      break;
    }
  }

dash_done:
  dash_unregister_client(dc->id, dc);
  runtime_log(st.dataDir, "WS/dash: browser disconnected: user=" + dc->username + " id=" + dc->id);
  try { ws_send_frame(conn, WS_CLOSE, ws_close_payload(1000, "goodbye")); } catch (...) {}
  return true;
}

static std::string mime_for_ext(const std::string& ext) {
  if (ext == ".css")  return "text/css; charset=utf-8";
  if (ext == ".js")   return "application/javascript; charset=utf-8";
  if (ext == ".html") return "text/html; charset=utf-8";
  if (ext == ".json") return "application/json";
  if (ext == ".svg")  return "image/svg+xml";
  if (ext == ".png")  return "image/png";
  if (ext == ".ico")  return "image/x-icon";
  if (ext == ".woff2") return "font/woff2";
  if (ext == ".woff") return "font/woff";
  return "application/octet-stream";
}

// Audit HIGH (deferred -> fixed): canonicalise the requested static
// path before any filesystem lookup.
//
// The original guard rejected only literal ".." substrings in the
// raw HTTP path. That was incomplete in two ways:
//
//   * Percent-encoded traversal (`/static/%2e%2e/...`) slips through
//     the substring check, and weakly_canonical does NOT decode
//     percent-escapes itself, so today the attack reduces to "404
//     because no directory literally named `%2e%2e` exists." A single
//     upstream URL-decode change (e.g. switching the HTTP parser to
//     decode paths inline) would turn this into an arbitrary file
//     read.
//   * The substring check is whole-string, so a legitimate file name
//     containing the bytes ".." anywhere (e.g. `foo..bar.png`) would
//     have been rejected even though it does not denote a traversal.
//
// New contract for the relative path arriving here:
//   1. URL-decode percent-escapes once. Reject if the result is empty,
//      contains a NUL byte, an explicit drive letter (`:`), or is
//      anchored to the root (`/` prefix).
//   2. Normalise backslashes to forward slashes (a `\` in a URL path
//      is not legal but cheap to defend against on Windows where the
//      filesystem treats it as a separator).
//   3. Split on `/`; reject if any component is `.`, `..`, or empty
//      (double slash). This is the canonical "no parent navigation,
//      no rooted paths" check that lexically_normal would do for us
//      AFTER the fact, but we want to fail before the join so the
//      filesystem layer never sees a hostile string.
//   4. After joining with each search root, weakly_canonical the
//      result AND the canonical root, and require the result to be
//      a child of the root (using path::lexically_relative against
//      the canonical root and checking the first component is not
//      `..`). This defends against the third search candidate
//      (`exeDir/../..`) escaping the static surface even if a future
//      relative path mutation reintroduced traversal.
static bool sanitize_static_relative_path(const std::string& raw,
                                          std::string& out) {
  std::string decoded = url_decode_component(raw);
  if (decoded.empty()) return false;
  if (decoded.find('\0') != std::string::npos) return false;
  // Reject absolute / rooted paths and drive letters / alt-streams.
  if (decoded.front() == '/' || decoded.front() == '\\') return false;
  if (decoded.find(':') != std::string::npos) return false;
  for (char& c : decoded) {
    if (c == '\\') c = '/';
  }
  std::string component;
  std::vector<std::string> parts;
  for (char c : decoded) {
    if (c == '/') {
      if (component.empty()) return false;  // "//" or leading slash
      if (component == "." || component == "..") return false;
      parts.push_back(std::move(component));
      component.clear();
    } else {
      component.push_back(c);
    }
  }
  if (component.empty()) return false;  // trailing slash
  if (component == "." || component == "..") return false;
  parts.push_back(std::move(component));
  // Re-assemble with forward slashes; fs::path on Windows accepts both
  // but emitting forward slashes keeps the audit trail readable.
  out.clear();
  for (size_t i = 0; i < parts.size(); ++i) {
    if (i) out.push_back('/');
    out += parts[i];
  }
  return !out.empty();
}

// Audit HIGH (deferred -> fixed): defence-in-depth check that a
// resolved candidate path is actually under the search root. Even
// with the per-component check above, the third search candidate is
// `exeDir/../../static/<name>` which canonicalises higher in the
// tree; if any future change ever loosened the per-component guard,
// this layer still refuses to serve a file outside the canonical
// root. Both arguments are weakly_canonicalised so we are comparing
// real, symlink-resolved paths.
static bool resolved_path_under_root(const fs::path& candidate,
                                     const fs::path& root) {
  std::error_code ec;
  fs::path cCand = fs::weakly_canonical(candidate, ec);
  if (ec) cCand = candidate;
  fs::path cRoot = fs::weakly_canonical(root, ec);
  if (ec) cRoot = root;
  fs::path rel = cCand.lexically_relative(cRoot);
  if (rel.empty()) return false;
  // lexically_relative returns "" if the paths are unrelated on
  // Windows when drive letters differ; we treat that as "not under
  // root". A `..` prefix in the relative path means we escaped the
  // root after canonicalisation.
  auto it = rel.begin();
  if (it != rel.end() && it->wstring() == L"..") return false;
  return true;
}

static HttpResponse serve_static_file(const fs::path& dataDir, const std::string& relativePath) {
  HttpResponse resp;

  std::string safe;
  if (!sanitize_static_relative_path(relativePath, safe)) {
    resp.status = 400;
    resp.statusText = "Bad Request";
    resp.body = "Invalid path";
    return resp;
  }

  // Search order: dataDir, exeDir, exeDir/../../.., CWD/bsafe_manager.
  // Each candidate is paired with the root it is allowed to descend
  // from; the resolved file path must canonicalise to a child of
  // that root or we refuse to read it.
  const auto& exeDir = get_exe_dir();
  fs::path cwdRoot = fs::current_path() / "bsafe_manager";
  struct Candidate {
    fs::path file;
    fs::path root;
  };
  const Candidate candidates[] = {
      {dataDir / safe, dataDir},
      {exeDir / safe, exeDir},
      {exeDir / ".." / ".." / safe, exeDir / ".." / ".."},
      {cwdRoot / safe, cwdRoot},
  };
  std::string content;
  for (const auto& c : candidates) {
    if (!resolved_path_under_root(c.file, c.root)) continue;
    content = try_read_file(c.file);
    if (!content.empty()) break;
  }
  // Re-bind relativePath downstream to the sanitised form so the
  // embedded-static fallback and the MIME-type detection see the
  // canonical key.
  const std::string& relativePathSafe = safe;
  // Fall back to embedded copy for known static assets (strip leading "static/" for lookup).
  // Text assets live in embedded_static.h, binary assets (banner/hero) live in
  // bsafe_manager.rc as RT_RCDATA and are pulled via load_embedded_binary().
  if (content.empty()) {
    std::string key = relativePathSafe;
    if (key.rfind("static/", 0) == 0) key = key.substr(7);
    const std::string& embedded = get_embedded_static(key);
    if (!embedded.empty()) content = embedded;
    else {
      std::string bin = bsafe::manager::load_embedded_binary(key);
      if (!bin.empty()) content = std::move(bin);
    }
  }
  if (content.empty()) {
    resp.status = 404; resp.statusText = "Not Found"; resp.contentType = "text/plain"; resp.body = "Not found.\n"; return resp;
  }
  fs::path p(relativePathSafe);
  std::string ext = p.extension().string();
  for (auto& ch : ext) ch = (char)tolower((unsigned char)ch);
  resp.contentType = mime_for_ext(ext);
  resp.body = std::move(content);
  bool isImage = (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".gif" || ext == ".ico" || ext == ".svg" || ext == ".webp" || ext == ".bmp");
  if (isImage)
    resp.extraHeaders.push_back("Cache-Control: public, max-age=3600");
  else
    resp.extraHeaders.push_back("Cache-Control: no-cache");
  return resp;
}

static HttpResponse handle_request(ServerState& st, const HttpRequest& req) {
  HttpResponse resp;

  if (req.method == "OPTIONS") {
    resp.status = 204;
    resp.statusText = "No Content";
    resp.body = "";
    return resp;
  }

  // Health check (no auth required)
  if (req.method == "GET" && req.path == "/api/health") {
    return json_ok("{\"status\":\"ok\"}\n");
  }

  // Global per-IP REST rate limiter (50 req/s per client IP)
  {
    std::string rlKey = req.peerIp.empty() ? "unknown" : req.peerIp;
    if (!g_restRateLimiter.allow(rlKey)) {
      HttpResponse r; r.status = 429; r.statusText = "Too Many Requests";
      r.contentType = "application/json";
      r.body = "{\"error\":\"Rate limit exceeded. Try again shortly.\"}\n";
      r.extraHeaders.push_back("Retry-After: 1");
      return r;
    }
  }

  // -----------------------------------------------------------------------
  // Auth endpoints (no session required)
  // -----------------------------------------------------------------------

  if (req.method == "GET" && req.path == "/login") {
    resp.body = load_static_file_prefer_datadir(st.dataDir, "login.html", kLoginHtmlFallback);
    return resp;
  }

  // Static file serving (CSS, JS, images) - no session required
  if (req.method == "GET" && req.path.rfind("/static/", 0) == 0 && req.path.size() > 8) {
    return serve_static_file(st.dataDir, req.path.substr(1)); // strip leading /
  }

  if (req.method == "POST" && req.path == "/auth/login") {
    std::string user = trim_copy(jget_str(req.body, "username"));
    std::string pass = jget_str(req.body, "password");
    if (!valid_name_field(user, 64) || !valid_text_field(pass, 512)) return json_error(400, "Bad Request", "Missing or invalid credentials.");
    if (!st.checkLoginAllowed(user)) return json_error(429, "Too Many Requests", "Too many login failures. Try again later.");

    std::lock_guard<std::mutex> ulock(g_userDbMtx);
    fs::path dbPath = users_db_path(st.dataDir);
    auto users = load_users(dbPath);
    const UserRecord* match = nullptr;
    for (auto& u : users) {
      if (u.username == user) {
        match = &u;
        break;
      }
    }

    // Audit H9: previously the unknown-user path returned immediately,
    // skipping the ~100k-iteration PBKDF2 the known-user path runs.
    // That left the wall-clock response time as a clean side channel
    // for user enumeration (unknown user: <1ms, known user: ~30ms).
    // We now always do exactly one verify_password() call: the real
    // one if the user exists, or a dummy verify against a sentinel
    // hash + salt so the runtime is statistically indistinguishable.
    // The dummy hash/salt are computed once at process start (see
    // dummy_login_hash / dummy_login_salt) so each login does a
    // single PBKDF2.
    bool ok = false;
    if (match) {
      ok = verify_password(pass, match->passwordHash, match->salt);
    } else {
      const std::string& dummyHash = dummy_login_hash();
      const std::string& dummySalt = dummy_login_salt();
      (void)verify_password(pass, dummyHash, dummySalt);
      ok = false;
    }

    if (ok && match) {
      std::string token = st.sessions.create(match->username, match->role, match->mustChangePassword);
      // Update lastLogin via a fresh search so we mutate the loaded
      // vector (match was a const* pointer; the lookup above kept it
      // const so the dummy-verify code path could not silently mutate
      // anything).
      for (auto& u : users) {
        if (u.username == match->username) {
          u.lastLogin = iso_utc_now();
          break;
        }
      }
      save_users(dbPath, users);

      resp.contentType = "application/json";
      resp.extraHeaders.push_back(make_session_cookie_header(token, st.tlsEnabled));
      std::string csrf = st.sessions.getCsrfToken(token);
      if (match->mustChangePassword) {
        resp.body = "{\"status\":\"ok\",\"mustChangePassword\":true,\"csrfToken\":\"" + json_escape(csrf) + "\"}\n";
      } else {
        resp.body = "{\"status\":\"ok\",\"mustChangePassword\":false,\"csrfToken\":\"" + json_escape(csrf) + "\"}\n";
      }
      st.clearLoginFailures(user);
      runtime_log(st.dataDir, "Login: " + user);
      audit_event(st.dataDir, "login", user, "", "success", "", "");
      return resp;
    }
    st.recordLoginFailure(user);
    audit_event(st.dataDir, "login_failed", user, "", "failure", "", "");
    return json_error(401, "Unauthorized", "Invalid username or password.");
  }

  if (req.method == "POST" && req.path == "/auth/logout") {
    std::string token = get_session_cookie_token(req, st.tlsEnabled);
    Session logoutSess;
    std::string logoutUser = "(unknown)";
    if (st.sessions.validate(token, logoutSess)) logoutUser = logoutSess.username;
    if (!token.empty()) st.sessions.remove(token);
    resp.extraHeaders.push_back(make_session_cookie_clear_header(st.tlsEnabled));
    resp.extraHeaders.push_back(make_session_cookie_clear_header(!st.tlsEnabled));
    audit_event(st.dataDir, "logout", logoutUser, "", "success", "", "");
    return json_ok();
  }

  // -----------------------------------------------------------------------
  // Agent API endpoints (use API key, not session)
  // -----------------------------------------------------------------------

  if (req.method == "POST" && req.path == "/api/report") {
    auto auth = require_agent_auth(st, req, /*allowBootstrap=*/false);
    if (!auth.ok) return auth.error;
    std::string machine = trim_copy(jget_str(req.body, "machine"));
    std::string op = trim_copy(jget_str(req.body, "operation"));
    std::string result = trim_copy(jget_str(req.body, "result"));
    if (!valid_name_field(machine, 128) || !valid_name_field(op, 48) || !valid_name_field(result, 32)) {
      return json_error(400, "Bad Request", "Invalid report payload.");
    }
    if (!iequals_ascii(machine, auth.machine)) return json_error(400, "Bad Request", "machine does not match X-Machine.");
    save_report(st, req.body);
    dash_broadcast_for_machine(st, machine, "{\"type\":\"report_update\",\"machine\":\"" + json_escape(machine) +
                                        "\",\"report\":" + mask_secret_fields(req.body) + "}");
    return json_ok();
  }

  if (req.method == "POST" && req.path == "/api/register") {
    auto auth = require_agent_auth(st, req, /*allowBootstrap=*/true);
    if (!auth.ok) return auth.error;
    std::string machine = trim_copy(jget_str(req.body, "machine"));
    std::string planName = trim_copy(jget_str(req.body, "plan_name"));
    if (!valid_name_field(machine, 128)) return json_error(400, "Bad Request", "machine is required.");
    if (!planName.empty() && !valid_name_field(planName, 64, true)) return json_error(400, "Bad Request", "Invalid plan_name.");
    if (!iequals_ascii(machine, auth.machine)) return json_error(400, "Bad Request", "machine does not match X-Machine.");
    int agentProto = extract_protocol_version(req.body);
    if (agentProto != 0 && !protocol_version_supported(agentProto)) {
      runtime_log(st.dataDir, "Register rejected: " + machine + " unsupported protocol_version=" + std::to_string(agentProto));
      return protocol_version_error(agentProto);
    }
    if (auth.needsEnrollment) {
      if (is_agent_admin_disconnected(st, machine)) return agent_admin_disconnected_error();
      HttpResponse enrollErr;
      if (!require_http_bootstrap_enrollment(st, req, machine, enrollErr)) return enrollErr;
    }
    clear_agent_admin_disconnected(st, machine);
    save_agent(st, req.body);
    if (planName.empty()) planName = "default";
    runtime_log(st.dataDir, "Agent registered: " + machine + " plan=" + planName +
                            (agentProto > 0 ? (" proto=" + std::to_string(agentProto)) : ""));
    std::string tok = get_or_create_agent_token(st, machine);
    std::string v = kVersion;
    std::ostringstream o;
    o << "{\"status\":\"ok\",\"server\":\"bsafe_manager\",\"version\":\"" << v << "\""
      << ",\"agent_token\":\"" << json_escape(tok) << "\""
      << ",\"protocol_version_min\":" << kProtocolVersionMin
      << ",\"protocol_version_current\":" << kProtocolVersionCurrent << "}\n";
    return json_ok(o.str());
  }

  if (req.method == "POST" && req.path == "/api/unregister") {
    auto auth = require_agent_auth(st, req, /*allowBootstrap=*/false);
    if (!auth.ok) return auth.error;
    std::string machine = trim_copy(jget_str(req.body, "machine"));
    std::string planName = trim_copy(jget_str(req.body, "plan_name"));
    if (!valid_name_field(machine, 128)) return json_error(400, "Bad Request", "machine is required.");
    if (!planName.empty() && !valid_name_field(planName, 64, true)) return json_error(400, "Bad Request", "Invalid plan_name.");
    if (!iequals_ascii(machine, auth.machine)) return json_error(400, "Bad Request", "machine does not match X-Machine.");
    size_t removedActs = 0, removedCmds = 0;
    bool removed = remove_agent(st, machine, planName, false, nullptr, &removedActs, &removedCmds);
    runtime_log(st.dataDir, "Agent unregistered: " + machine + (planName.empty() ? "" : (" plan=" + planName)) +
                           " (agent_file=" + (removed ? "yes" : "no") +
                           ", reports=" + std::to_string(removedActs) +
                           ", activities=" + std::to_string(removedCmds) +
                           ", commands=" + std::to_string(removedCmds) + ")");
    return json_ok("{\"status\":\"ok\"}\n");
  }

  if (req.method == "GET" && req.path == "/api/status") {
    // /api/status is a readiness probe used by both agents (post-enrollment)
    // and admin tooling. Require the API key but do not require a per-agent
    // token, so this can also serve as a deployment smoke test.
    if (!check_api_key(st, req))
      return json_error(401, "Unauthorized", "API key required.");
    std::string v = kVersion;
    return json_ok("{\"status\":\"running\",\"version\":\"" + v + "\"}\n");
  }

  // Agent update check (managed distribution): same contract as licensing server.
  if (req.method == "POST" && req.path == "/api/updates/check") {
    auto auth = require_agent_auth(st, req, /*allowBootstrap=*/true);
    if (!auth.ok) return auth.error;
    std::string currentVersion = trim_copy(jget_str(req.body, "currentVersion"));
    if (currentVersion.empty()) currentVersion = "0.0.0.0";
    std::string channel = trim_copy(jget_str(req.body, "channel"));
    if (channel.empty()) channel = "stable";
    UpdateRelease release = read_update_current(st.dataDir);
    bool updateAvailable = false;
    std::string version, downloadUrl, sha256, notes, mode = "managed", scheduleUtc;
    if (release.valid && version_greater(release.version, currentVersion)) {
      updateAvailable = true;
      version = release.version;
      sha256 = release.sha256;
      notes = release.notes;
      std::string host = "localhost";
      auto hit = req.headers.find("host");
      if (hit != req.headers.end() && !hit->second.empty()) host = trim_copy(hit->second);
      std::string scheme = st.tlsEnabled ? "https" : "http";
      downloadUrl = scheme + "://" + host + "/api/updates/download/" + version;
    }
    std::ostringstream o;
    o << "{\"apiVersion\":\"" << kUpdateApiVersion << "\",\"contract\":\"" << kUpdateCheckContract
      << "\",\"status\":\"ok\",\"errorCode\":\"ok\",\"message\":\"\",\"updateAvailable\":" << (updateAvailable ? "true" : "false")
      << ",\"channel\":\"" << json_escape(channel) << "\",\"version\":\"" << json_escape(version)
      << "\",\"downloadUrl\":\"" << json_escape(downloadUrl) << "\",\"sha256\":\"" << json_escape(sha256)
      << "\",\"notes\":\"" << json_escape(notes) << "\",\"mode\":\"" << json_escape(mode)
      << "\",\"scheduleUtc\":\"" << json_escape(scheduleUtc) << "\"}";
    HttpResponse r;
    r.contentType = "application/json";
    r.body = o.str() + "\n";
    return r;
  }

  // Serve MSI for managed distribution. File: <data-dir>/updates/releases/bsafe_agent.msi
  if (req.method == "GET" && req.path.rfind("/api/updates/download/", 0) == 0) {
    auto auth = require_agent_auth(st, req, /*allowBootstrap=*/true);
    if (!auth.ok) return auth.error;
    std::string version = req.path.substr(22); // after "/api/updates/download/"
    if (!is_safe_version_string(version)) return json_error(400, "Bad Request", "Invalid version.");
    fs::path msiPath = st.dataDir / "updates" / "releases" / ("bsafe_agent.msi");
    std::error_code ec;
    if (!fs::is_regular_file(msiPath, ec)) return json_error(404, "Not Found", "Release file not found.");
    std::ifstream f(msiPath, std::ios::binary | std::ios::ate);
    if (!f) return json_error(500, "Internal Server Error", "Could not read release file.");
    std::streamsize size = f.tellg();
    f.seekg(0, std::ios::beg);
    if (size <= 0 || size > 1024 * 1024 * 1024) { f.close(); return json_error(404, "Not Found", "Release file not found."); }
    HttpResponse r;
    r.status = 200;
    r.statusText = "OK";
    r.contentType = "application/octet-stream";
    r.extraHeaders.push_back("Content-Disposition: attachment; filename=\"bsafe_agent.msi\"");
    r.body.resize((size_t)size);
    if (!f.read(&r.body[0], size)) { r.body.clear(); return json_error(500, "Internal Server Error", "Could not read release file."); }
    return r;
  }

  // Agent update report (managed distribution): same contract as licensing server.
  if (req.method == "POST" && req.path == "/api/updates/report") {
    auto auth = require_agent_auth(st, req, /*allowBootstrap=*/false);
    if (!auth.ok) return auth.error;
    std::string machine = trim_copy(jget_str(req.body, "machineId"));
    if (machine.empty()) machine = trim_copy(jget_str(req.body, "machine"));
    if (!valid_name_field(machine, 128)) return json_error(400, "Bad Request", "machineId is required.");
    if (!iequals_ascii(machine, auth.machine)) return json_error(400, "Bad Request", "machineId does not match enrolled agent.");
    std::string eventType = trim_copy(jget_str(req.body, "eventType"));
    if (eventType.empty()) eventType = "unknown";
    if (!valid_name_field(eventType, 64, true)) return json_error(400, "Bad Request", "Invalid eventType.");
    std::string status = trim_copy(jget_str(req.body, "status"));
    if (!status.empty() && !valid_name_field(status, 32, true)) return json_error(400, "Bad Request", "Invalid status.");
    std::string fromVersion = trim_copy(jget_str(req.body, "fromVersion"));
    std::string toVersion = trim_copy(jget_str(req.body, "toVersion"));
    if (!valid_text_field(fromVersion, 64, true) || !valid_text_field(toVersion, 64, true))
      return json_error(400, "Bad Request", "Invalid version field.");
    std::string correlationId = trim_copy(jget_str(req.body, "correlationId"));
    if (!valid_text_field(correlationId, 128, true)) return json_error(400, "Bad Request", "Invalid correlationId.");
    std::string errorCode = trim_copy(jget_str(req.body, "errorCode"));
    std::string errorMessage = trim_copy(jget_str(req.body, "errorMessage"));
    if (!valid_text_field(errorCode, 64, true) || !valid_text_field(errorMessage, 600, true))
      return json_error(400, "Bad Request", "Invalid error field.");
    const std::string eventId = std::string("upd-") + random_hex(16);
    std::ostringstream stored;
    stored << "{\"id\":\"" << json_escape(eventId) << "\""
           << ",\"machine\":\"" << json_escape(machine) << "\""
           << ",\"event_type\":\"" << json_escape(eventType) << "\""
           << ",\"status\":\"" << json_escape(status) << "\""
           << ",\"from_version\":\"" << json_escape(fromVersion) << "\""
           << ",\"to_version\":\"" << json_escape(toVersion) << "\""
           << ",\"correlation_id\":\"" << json_escape(correlationId) << "\""
           << ",\"error_code\":\"" << json_escape(errorCode) << "\""
           << ",\"error_message\":\"" << json_escape(errorMessage) << "\""
           << ",\"timestamp\":\"" << json_escape(iso_utc_now()) << "\""
           << ",\"received_at\":" << (uint64_t)time(nullptr) << "}";
    save_update_event(st, stored.str());
    runtime_log(st.dataDir, "Update report: " + machine + " " + eventType + " " + status +
                            (toVersion.empty() ? "" : (" -> " + toVersion)));
    std::ostringstream o;
    o << "{\"apiVersion\":\"" << kUpdateApiVersion << "\",\"contract\":\"" << kUpdateReportContract
      << "\",\"status\":\"ok\",\"errorCode\":\"ok\",\"message\":\"\""
      << ",\"data\":{\"accepted\":true,\"eventId\":\"" << json_escape(eventId) << "\"}}";
    return json_ok(o.str());
  }

  if (req.method == "POST" && req.path == "/api/activity") {
    auto auth = require_agent_auth(st, req, /*allowBootstrap=*/false);
    if (!auth.ok) return auth.error;
    std::string machine = trim_copy(jget_str(req.body, "machine"));
    std::string op      = trim_copy(jget_str(req.body, "operation"));
    std::string status  = trim_copy(jget_str(req.body, "status"));
    if (!valid_name_field(machine, 128) || !valid_name_field(op, 48) || !valid_name_field(status, 16)) {
      return json_error(400, "Bad Request", "Invalid activity payload.");
    }
    if (!iequals_ascii(machine, auth.machine)) return json_error(400, "Bad Request", "machine does not match X-Machine.");
    if (status != "running" && status != "success" && status != "failure" && status != "cancelled") {
      return json_error(400, "Bad Request", "Invalid activity status.");
    }
    upsert_activity(st, req.body);
    runtime_log(st.dataDir, "Activity: " + machine + " " + op + " -> " + status);
    dash_broadcast_for_machine(st, machine, "{\"type\":\"activity_update\",\"machine\":\"" + json_escape(machine) +
                                        "\",\"activity\":" + mask_secret_fields(req.body) + "}");
    return json_ok();
  }

  // Agent-pushed durable log lines (backup schedule, retention/GC, etc.). Stored in manager_state JSONL.
  if (req.method == "POST" && req.path == "/api/agent_log") {
    auto auth = require_agent_auth(st, req, /*allowBootstrap=*/false);
    if (!auth.ok) return auth.error;
    if (!valid_name_field(auth.machine, 128)) {
      return json_error(400, "Bad Request", "Authenticated machine identifier is invalid.");
    }
    constexpr size_t kMaxBatch = 32;
    auto objs = agent_log_parse_post_payload(req.body, kMaxBatch);
    if (objs.empty()) return json_error(400, "Bad Request", "Invalid agent_log payload.");
    std::vector<std::string> norm;
    norm.reserve(objs.size());
    size_t rejectedSpoof = 0;
    for (const auto& raw : objs) {
      std::string row = normalize_agent_log_row(raw);
      if (row.empty()) continue;
      // Audit H10: previously any authenticated agent could POST a
      // row whose `machine` field named another agent, and the row
      // was persisted and broadcast verbatim. That let a compromised
      // agent forge log entries against any peer's dashboard panel
      // (potentially masking the attacker's own activity behind a
      // victim's name, or planting a fake "failed backup" alert).
      // normalize_agent_log_row already requires a non-empty machine
      // (rejects with {} otherwise), so we just need to enforce that
      // the claimed machine equals the authenticated X-Machine
      // header. Drop and audit-log any row that fails the check.
      std::string rowMachine = trim_copy(jget_str(row, "machine"));
      if (!iequals_ascii(rowMachine, auth.machine)) {
        ++rejectedSpoof;
        runtime_log(st.dataDir,
                    "Rejected agent_log row: agent=" + auth.machine +
                        " claimed machine=" + rowMachine);
        continue;
      }
      norm.push_back(std::move(row));
    }
    if (rejectedSpoof > 0) {
      audit_event(st.dataDir, "agent_log_spoof_attempt", auth.machine,
                  "", "rejected", "",
                  std::string("rows=") + std::to_string(rejectedSpoof));
    }
    if (norm.empty()) return json_error(400, "Bad Request", "No valid agent log events.");
    save_agent_logs_batch(st, norm);
    for (const auto& row : norm) {
      std::string m = trim_copy(jget_str(row, "machine"));
      dash_broadcast_for_machine(st, m, "{\"type\":\"agent_log_update\",\"machine\":\"" + json_escape(m) +
                                          "\",\"agent_log\":" + mask_secret_fields(row) + "}");
    }
    std::ostringstream ok;
    ok << "{\"status\":\"ok\",\"stored\":" << norm.size() << "}\n";
    return json_ok(ok.str());
  }

  // Agent heartbeat (updates last-seen time and machine info)
  if (req.method == "POST" && req.path == "/api/heartbeat") {
    auto auth = require_agent_auth(st, req, /*allowBootstrap=*/true);
    if (!auth.ok) return auth.error;
    std::string machine = trim_copy(jget_str(req.body, "machine"));
    if (!valid_name_field(machine, 128)) return json_error(400, "Bad Request", "machine is required.");
    if (!iequals_ascii(machine, auth.machine)) return json_error(400, "Bad Request", "machine does not match X-Machine.");
    int agentProto = extract_protocol_version(req.body);
    if (agentProto != 0 && !protocol_version_supported(agentProto)) {
      runtime_log(st.dataDir, "Heartbeat rejected: " + machine + " unsupported protocol_version=" + std::to_string(agentProto));
      return protocol_version_error(agentProto);
    }
    if (auth.needsEnrollment) {
      if (is_agent_admin_disconnected(st, machine)) return agent_admin_disconnected_error();
      HttpResponse enrollErr;
      if (!require_http_bootstrap_enrollment(st, req, machine, enrollErr)) return enrollErr;
    }
    if (is_agent_admin_disconnected(st, machine)) return agent_admin_disconnected_error();
    ensure_agent_registered(st, machine, req.body);
    bool licenseServerUnreachable = jget_bool(req.body, "license_server_unreachable", false);
    {
      std::lock_guard<std::mutex> lock(st.heartbeatMtx);
      auto& hb = st.heartbeats[machine];
      hb.version = trim_copy(jget_str(req.body, "version"));
      hb.os = trim_copy(jget_str(req.body, "os"));
      std::string uptimeStr = trim_copy(jget_str(req.body, "uptime_sec"));
      if (!uptimeStr.empty()) {
        try { hb.uptimeSec = (uint64_t)std::stoull(uptimeStr); } catch (...) {}
      }
      hb.licensed = jget_bool(req.body, "licensed", false);
      hb.licenseState = trim_copy(jget_str(req.body, "license_state"));
      hb.licensePlan = trim_copy(jget_str(req.body, "license_plan"));
      hb.licensePlanId = trim_copy(jget_str(req.body, "license_plan_id"));
      hb.lastSeenUtc = iso_utc_now();
      if (licenseServerUnreachable && !hb.licenseClearQueuedForUnreachable) {
        hb.licenseClearQueuedForUnreachable = true;
        runtime_log(st.dataDir,
                    "Agent " + machine + " could not reach license server on last refresh; cached license retained");
      }
    }
    persist_agent_license_from_heartbeat(st, machine, req.body);
    auto cleared = reconcile_heartbeat_activity(st, machine, req.body);
    for (const auto& key : cleared) {
      runtime_log(st.dataDir, "Activity reconciled (stale running cleared via heartbeat): " + machine + " key=" + key);
      dash_broadcast_for_machine(st, machine, "{\"type\":\"activity_cleared\",\"machine\":\"" + json_escape(machine) + "\"}");
    }
    runtime_log(st.dataDir, "Heartbeat: " + machine);
    const bool wsConn = machine_has_agent_websocket(machine);
    dash_broadcast_for_machine(st, machine, "{\"type\":\"agent_heartbeat\",\"machine\":\"" + json_escape(machine) +
                                        "\",\"ws_connected\":" + std::string(wsConn ? "true" : "false") +
                                        ",\"payload\":" + mask_secret_fields(req.body) + "}");
    std::string tok = get_or_create_agent_token(st, machine);
    const bool syncStatus = fleet_probe_take_http_sync_flag(machine);
    std::ostringstream o;
    o << "{\"status\":\"ok\",\"agent_token\":\"" << json_escape(tok) << "\""
      << ",\"protocol_version_min\":" << kProtocolVersionMin
      << ",\"protocol_version_current\":" << kProtocolVersionCurrent;
    if (syncStatus) o << ",\"sync_status\":true";
    o << "}\n";
    return json_ok(o.str());
  }

  // Agent polls for pending remote commands
  if (req.method == "GET" && req.path.rfind("/api/commands/pending", 0) == 0) {
    auto auth = require_agent_auth(st, req, /*allowBootstrap=*/false);
    if (!auth.ok) return auth.error;
    std::string machine = jget_str(req.body, "machine");
    std::string planName = jget_str(req.body, "plan_name");
    std::string qm = query_param(req.rawTarget, "machine");
    if (!qm.empty()) machine = qm;
    std::string qp = query_param(req.rawTarget, "plan");
    if (!qp.empty()) planName = qp;
    // Use X-Machine header as fallback
    {
      auto it = req.headers.find("x-machine");
      if (it != req.headers.end() && !it->second.empty()) machine = it->second;
    }
    {
      auto it = req.headers.find("x-plan");
      if (it != req.headers.end() && !it->second.empty()) planName = it->second;
    }
    if (!valid_name_field(machine, 128)) return json_error(400, "Bad Request", "machine is required.");
    if (!iequals_ascii(machine, auth.machine)) return json_error(403, "Forbidden", "machine does not match X-Machine.");
    if (!planName.empty() && !valid_name_field(planName, 64, true)) return json_error(400, "Bad Request", "Invalid plan.");
    return json_ok(pending_commands_json(st, machine, planName));
  }

  // Agent acknowledges command (marks as running)
  if (req.method == "POST" && req.path.rfind("/api/commands/", 0) == 0 && req.path.find("/ack") != std::string::npos) {
    auto auth = require_agent_auth(st, req, /*allowBootstrap=*/false);
    if (!auth.ok) return auth.error;
    size_t s = 14, e = req.path.find("/ack");
    std::string cmdId = req.path.substr(s, e - s);
    if (!valid_name_field(cmdId, 96, true)) return json_error(400, "Bad Request", "Invalid command id.");
    std::lock_guard<std::mutex> lock(st.cmdMtx);
    for (auto& c : st.commands) {
      if (c.id == cmdId) {
        if (!iequals_ascii(c.machine, auth.machine)) {
          runtime_log(st.dataDir, "REST: ack rejected for cmd " + cmdId + " from " + auth.machine + " (owned by " + c.machine + ")");
          return json_error(403, "Forbidden", "Command belongs to another machine.");
        }
        if (c.status == "pending") {
          c.ackCount++;
          c.status = "running";
          c.ackedUtc = iso_utc_now();
          save_commands_to_disk(st);
          runtime_log(st.dataDir, "Command " + cmdId + " ack by agent");
          std::ostringstream j;
          j << "{\"status\":\"ok\",\"duplicate\":false,\"ack_count\":" << c.ackCount
            << ",\"dup_ack_count\":" << c.duplicateAckCount << "}\n";
          return json_ok(j.str());
        }
        // Idempotent ack: allow duplicate ack for already-running command.
        if (c.status == "running") {
          c.ackCount++;
          c.duplicateAckCount++;
          save_commands_to_disk(st);
          std::ostringstream j;
          j << "{\"status\":\"ok\",\"duplicate\":true,\"ack_count\":" << c.ackCount
            << ",\"dup_ack_count\":" << c.duplicateAckCount << "}\n";
          return json_ok(j.str());
        }
        return json_error(409, "Conflict", "Command already terminal.");
      }
    }
    return json_error(404, "Not Found", "Command not found or not pending.");
  }

  // Agent reports command result
  if (req.method == "POST" && req.path.rfind("/api/commands/", 0) == 0 && req.path.find("/result") != std::string::npos) {
    auto auth = require_agent_auth(st, req, /*allowBootstrap=*/false);
    if (!auth.ok) return auth.error;
    size_t s = 14, e = req.path.find("/result");
    std::string cmdId = req.path.substr(s, e - s);
    std::string status = jget_str(req.body, "status");
    std::string msg = jget_str(req.body, "message");
    std::string corr = jget_str(req.body, "correlation_id");
    if (!valid_name_field(cmdId, 96, true)) return json_error(400, "Bad Request", "Invalid command id.");
    if (status != "completed" && status != "failed") return json_error(400, "Bad Request", "Invalid status.");
    // ipc_query results can be larger than regular command results
    bool isIpcQuery = false;
    { std::lock_guard<std::mutex> lk(g_pendingIpcCmdMtx); isIpcQuery = g_pendingIpcCmds.count(cmdId) > 0; }
    const size_t maxMsgLen = isIpcQuery ? (256 * 1024) : 4096;
    if (!valid_text_field(msg, maxMsgLen, true)) return json_error(400, "Bad Request", "Invalid command result message.");
    if (!valid_text_field(corr, 128, true)) return json_error(400, "Bad Request", "Invalid correlation_id.");
    // Signal any IPC-over-command waiter before taking cmdMtx to avoid lock-ordering issues
    {
      std::shared_ptr<PendingIpcCmd> ipcWaiter;
      {
        std::lock_guard<std::mutex> lk(g_pendingIpcCmdMtx);
        auto it = g_pendingIpcCmds.find(cmdId);
        if (it != g_pendingIpcCmds.end()) ipcWaiter = it->second;
      }
      if (ipcWaiter) {
        std::lock_guard<std::mutex> lk(ipcWaiter->mtx);
        ipcWaiter->result = msg;
        ipcWaiter->ready = true;
        ipcWaiter->cv.notify_one();
      }
    }
    std::lock_guard<std::mutex> lock(st.cmdMtx);
    for (auto& c : st.commands) {
      if (c.id == cmdId) {
        if (!iequals_ascii(c.machine, auth.machine)) {
          runtime_log(st.dataDir, "REST: result rejected for cmd " + cmdId + " from " + auth.machine + " (owned by " + c.machine + ")");
          return json_error(403, "Forbidden", "Command belongs to another machine.");
        }
        if (c.status == "completed" || c.status == "failed" || c.status == "expired") {
          c.resultCount++;
          c.duplicateResultCount++;
          save_commands_to_disk(st);
          runtime_log(st.dataDir, "Command " + cmdId + " duplicate result ignored corr=" + corr + " existing_corr=" + c.correlationId);
          std::ostringstream j;
          j << "{\"status\":\"ok\",\"duplicate\":true,\"result_count\":" << c.resultCount
            << ",\"dup_result_count\":" << c.duplicateResultCount << "}\n";
          return json_ok(j.str());
        }
        c.resultCount++;
        c.status = status;
        c.resultMsg = msg;
        if (!corr.empty() && !c.correlationId.empty() && !iequals_ascii(c.correlationId, corr)) {
          runtime_log(st.dataDir, "Command " + cmdId + " correlation override old=" + c.correlationId + " new=" + corr);
        }
        if (!corr.empty()) c.correlationId = corr;
        c.finishedUtc = iso_utc_now();
        save_commands_to_disk(st);
        runtime_log(st.dataDir, "Command " + cmdId + " " + status + " corr=" + c.correlationId + ": " + msg);
        std::ostringstream j;
        j << "{\"status\":\"ok\",\"duplicate\":false,\"result_count\":" << c.resultCount
          << ",\"dup_result_count\":" << c.duplicateResultCount << "}\n";
        return json_ok(j.str());
      }
    }
    return json_error(404, "Not Found", "Command not found.");
  }

  // -----------------------------------------------------------------------
  // Session-protected routes (dashboard, user management)
  // -----------------------------------------------------------------------

  std::string sessionToken = get_session_cookie_token(req, st.tlsEnabled);
  Session session;
  if (!st.sessions.validate(sessionToken, session)) {
    // Not logged in: redirect browser to login, return 401 for API
    if (req.path.rfind("/api/", 0) == 0 || req.path.rfind("/auth/", 0) == 0) {
      return json_error(401, "Unauthorized", "Not logged in.");
    }
    return redirect("/login");
  }

  // If user must change password, only allow change-password and logout
  if (session.mustChangePassword &&
      req.path != "/auth/change-password" && req.path != "/auth/me") {
    if (req.path.rfind("/api/", 0) == 0 || req.path.rfind("/auth/", 0) == 0) {
      return json_error(403, "Forbidden", "Must change password first.");
    }
    return redirect("/login");
  }

  // CSRF validation for state-changing requests (POST/PUT/DELETE)
  if (req.method == "POST" || req.method == "PUT" || req.method == "DELETE") {
    bool csrfExempt = (req.path == "/auth/logout");
    // Forced password change: user just authenticated, SameSite=Strict cookie
    // already prevents cross-origin submissions.
    if (session.mustChangePassword && req.path == "/auth/change-password")
      csrfExempt = true;
    if (!csrfExempt) {
      auto csrfIt = req.headers.find("x-csrf-token");
      std::string clientCsrf = (csrfIt != req.headers.end()) ? csrfIt->second : "";
      if (clientCsrf.empty() || !constant_time_eq(clientCsrf, session.csrfToken)) {
        return json_error(403, "Forbidden", "Invalid or missing CSRF token.");
      }
    }
  }

  // Auth: who am I?
  if (req.method == "GET" && req.path == "/auth/me") {
    auto users = load_users(users_db_path(st.dataDir));
    std::string scopeMachines, scopeGroups;
    for (const auto& u : users) {
      if (u.username == session.username) {
        scopeMachines = u.scopeMachines;
        scopeGroups = u.scopeGroups;
        break;
      }
    }
    return json_ok("{\"username\":\"" + session.username + "\",\"role\":\"" + normalize_role(session.role) +
                   "\",\"scopeMachines\":\"" + json_escape(scopeMachines) +
                   "\",\"scopeGroups\":\"" + json_escape(scopeGroups) +
                   "\",\"csrfToken\":\"" + json_escape(session.csrfToken) +
                   "\",\"mustChangePassword\":" + (session.mustChangePassword ? "true" : "false") + "}\n");
  }

  // Auth: change own password
  if (req.method == "POST" && req.path == "/auth/change-password") {
    std::string newPw = jget_str(req.body, "newPassword");
    if (newPw.empty() || newPw.size() < 8) return json_error(400, "Bad Request", "Password must be at least 8 characters.");

    std::lock_guard<std::mutex> ulock(g_userDbMtx);
    fs::path dbPath = users_db_path(st.dataDir);
    auto users = load_users(dbPath);

    if (!session.mustChangePassword) {
      std::string curPw = jget_str(req.body, "currentPassword");
      bool verified = false;
      for (const auto& u : users) {
        if (u.username == session.username && verify_password(curPw, u.passwordHash, u.salt)) {
          verified = true;
          break;
        }
      }
      if (!verified) return json_error(401, "Unauthorized", "Current password is incorrect.");
    }

    for (auto& u : users) {
      if (u.username == session.username) {
        std::string salt;
        u.passwordHash = hash_password(newPw, salt);
        u.salt = salt;
        u.mustChangePassword = false;
        break;
      }
    }
    save_users(dbPath, users);
    st.sessions.updateMustChange(session.username, false);
    // Invalidate other sessions after a credential change.
    st.sessions.revokeUserSessions(session.username, sessionToken);
    return json_ok();
  }

  // Dashboard
  if (req.method == "GET" && (req.path == "/" || req.path == "/index.html")) {
    resp.body = load_static_file_prefer_datadir(st.dataDir, "dashboard.html", kDashboardHtmlFallback);
    return resp;
  }

  // Dashboard API.
  //
  // The API key is the agent-enrollment shared secret for the entire fleet.
  // We never return it by default. Operators see a masked form (first 4 and
  // last 4 characters) which is enough to identify which key is in use without
  // letting a compromised browser session exfiltrate the raw value. Admin
  // users can request the raw key with `?reveal=1`; every reveal is audited.
  if (req.method == "GET" && req.path == "/api/manager/config") {
    if (!role_can_operate_agents(session.role)) return json_error(403, "Forbidden", "Operator access required.");
    bool wantReveal = false;
    {
      auto qpos = req.rawTarget.find('?');
      if (qpos != std::string::npos) {
        std::string qs = req.rawTarget.substr(qpos + 1);
        // tiny query-string scan: looking for reveal=1
        size_t i = 0;
        while (i < qs.size()) {
          size_t amp = qs.find('&', i);
          std::string pair = qs.substr(i, (amp == std::string::npos ? qs.size() : amp) - i);
          if (pair == "reveal=1" || pair == "reveal=true") { wantReveal = true; break; }
          if (amp == std::string::npos) break;
          i = amp + 1;
        }
      }
    }
    auto mask_key = [](const std::string& k) -> std::string {
      if (k.size() <= 8) return std::string(k.size(), '*');
      return k.substr(0, 4) + std::string("...") + k.substr(k.size() - 4);
    };
    resp.contentType = "application/json";
    if (wantReveal) {
      if (!role_can_manage_users(session.role)) {
        return json_error(403, "Forbidden",
                          "Admin role required to reveal the raw API key.");
      }
      audit_event(st.dataDir, "api_key_reveal", session.username, "manager", "success",
                  "", "Operator requested raw API key value.");
      resp.body = std::string("{\"apiKey\":\"") + json_escape(st.apiKey) +
                  "\",\"apiKeyMasked\":\"" + json_escape(mask_key(st.apiKey)) +
                  "\",\"revealed\":true}\n";
    } else {
      resp.body = std::string("{\"apiKeyMasked\":\"") + json_escape(mask_key(st.apiKey)) +
                  "\",\"apiKeyLength\":" + std::to_string(st.apiKey.size()) +
                  ",\"revealed\":false}\n";
    }
    return resp;
  }

  if (req.method == "GET" && req.path == "/api/reports") {
    resp.contentType = "application/json";
    resp.body = load_reports_json_scoped(st, session);
    return resp;
  }

  if (req.method == "GET" && req.path == "/api/agent_logs") {
    resp.contentType = "application/json";
    resp.body = load_agent_logs_json_scoped(st, session);
    return resp;
  }

  if (req.method == "DELETE" && req.path == "/api/agent_logs/alerts") {
    if (!role_can_operate_agents(session.role)) return json_error(403, "Forbidden", "Operator access required.");
    size_t removed = remove_agent_alert_logs_scoped(st, session);
    audit_event(st.dataDir, "agent_alerts.clear", session.username, "agent_logs", "ok", "",
                "removed=" + std::to_string(removed));
    return json_ok("{\"status\":\"ok\",\"removed\":" + std::to_string(removed) + "}\n");
  }

  if (req.method == "GET" && req.path == "/api/agents") {
    resp.contentType = "application/json";
    resp.body = load_agents_json_scoped(st, session);
    return resp;
  }

  if (req.method == "POST" && req.path == "/api/fleet/probe") {
    if (!role_can_operate_agents(session.role)) return json_error(403, "Forbidden", "Operator access required.");
    resp.contentType = "application/json";
    resp.body = fleet_probe_agents(st);
    audit_event(st.dataDir, "fleet.probe", session.username, "fleet", "ok", "", "");
    return resp;
  }

  // Remote IPC relay: POST /api/agents/<machine>/ipc
  // Sends a query to a connected agent and waits for the response.
  if (req.method == "POST" && req.path.rfind("/api/agents/", 0) == 0 &&
      req.path.size() > 4 && req.path.compare(req.path.size() - 4, 4, "/ipc") == 0) {
    if (!role_can_operate_agents(session.role)) return json_error(403, "Forbidden", "Operator access required.");
    // Use rawTarget (preserves original case) since req.path is lowercased for routing
    std::string rawPath = req.rawTarget;
    size_t qpos = rawPath.find('?');
    if (qpos != std::string::npos) rawPath.resize(qpos);
    std::string seg = rawPath.substr(12); // after "/api/agents/"
    auto slashPos = seg.find('/');
    if (slashPos == std::string::npos) return json_error(400, "Bad Request", "Missing machine name");
    std::string machine = url_decode_component(seg.substr(0, slashPos));
    if (machine.empty()) return json_error(400, "Bad Request", "Empty machine name");

    if (!user_can_access_machine(st, session, machine))
      return json_error(403, "Forbidden", "You do not have access to this machine.");

    std::string verb = jget_str(req.body, "verb");
    if (verb.empty()) return json_error(400, "Bad Request", "Missing verb");
    if (!is_allowed_ipc_verb(verb)) return json_error(400, "Bad Request", "Unknown or disallowed verb.");
    audit_event(st.dataDir, "ipc_relay", session.username, machine, "initiated", "", "verb=" + verb);

    std::string fieldsJson = jget_object(req.body, "fields");

    // Check agent is connected via WebSocket (case-insensitive lookup)
    bool wsFound = false;
    {
      std::lock_guard<std::mutex> lock(g_wsClientsMtx);
      for (const auto& kv : g_wsClients) {
        if (iequals_ascii(kv.first, machine)) { machine = kv.first; wsFound = true; break; }
      }
    }

    if (wsFound) {
      // Primary path: WebSocket IPC
      std::string qid = random_hex(16);
      auto pq = std::make_shared<PendingQuery>();
      {
        std::lock_guard<std::mutex> lock(g_pendingQueryMtx);
        g_pendingQueries[qid] = pq;
      }

      std::ostringstream queryMsg;
      queryMsg << "{\"type\":\"query\",\"id\":\"" << json_escape(qid)
               << "\",\"verb\":\"" << json_escape(verb)
               << "\",\"fields\":" << fieldsJson << "}";
      ws_push_to_machine(machine, queryMsg.str());

      bool got = false;
      {
        std::unique_lock<std::mutex> lock(pq->mtx);
        got = pq->cv.wait_for(lock, std::chrono::seconds(15), [&] { return pq->ready; });
      }
      {
        std::lock_guard<std::mutex> lock(g_pendingQueryMtx);
        g_pendingQueries.erase(qid);
      }
      if (!got) return json_error(504, "Gateway Timeout", "Agent did not respond in time");

      resp.contentType = "application/json";
      resp.body = pq->result;
      return resp;
    }

    // Fallback: route IPC through the command queue for HTTP-polling agents.
    // The agent picks this up on its next /api/commands/pending poll, executes
    // the query locally, and posts the result back, which wakes the waiter.
    // Require a heartbeat within the last 5 minutes to avoid queueing commands
    // for agents that disappeared long ago but still have a stale RAM entry.
    {
      bool heartbeatOnline = false;
      {
        std::lock_guard<std::mutex> lock(st.heartbeatMtx);
        auto it = st.heartbeats.find(machine);
        if (it == st.heartbeats.end()) {
          for (const auto& kv : st.heartbeats) {
            if (iequals_ascii(kv.first, machine)) { it = st.heartbeats.find(kv.first); break; }
          }
        }
        if (it != st.heartbeats.end() && !it->second.lastSeenUtc.empty()) {
          auto tp = parse_iso_utc(it->second.lastSeenUtc);
          auto age = std::chrono::system_clock::now() - tp;
          heartbeatOnline = std::chrono::duration_cast<std::chrono::seconds>(age).count() < 300;
        }
      }
      if (!heartbeatOnline)
        return json_error(502, "Bad Gateway", "Agent not connected (no WebSocket, no recent heartbeat)");
    }

    std::string cmdId = gen_cmd_id();
    std::string cmdArgs = "{\"verb\":\"" + json_escape(verb) + "\",\"fields\":" + fieldsJson + "}";
    auto pending = std::make_shared<PendingIpcCmd>();
    {
      std::lock_guard<std::mutex> lk(g_pendingIpcCmdMtx);
      g_pendingIpcCmds[cmdId] = pending;
    }
    {
      RemoteCommand c;
      c.id = cmdId;
      c.machine = machine;
      c.command = "ipc_query";
      c.args = cmdArgs;
      c.status = "pending";
      c.createdUtc = iso_utc_now();
      c.createdBy = session.username;
      std::lock_guard<std::mutex> lock(st.cmdMtx);
      st.commands.insert(st.commands.begin(), c);
      save_commands_to_disk(st);
    }
    runtime_log(st.dataDir, "IPC routed via command queue: " + verb + " for " + machine + " cmdId=" + cmdId);

    bool got = false;
    {
      std::unique_lock<std::mutex> lk(pending->mtx);
      got = pending->cv.wait_for(lk, std::chrono::seconds(20), [&] { return pending->ready; });
    }
    {
      std::lock_guard<std::mutex> lk(g_pendingIpcCmdMtx);
      g_pendingIpcCmds.erase(cmdId);
    }
    if (!got) return json_error(504, "Gateway Timeout",
      "Agent did not respond via command queue within 20 seconds. "
      "The agent polls every 15 seconds; it may be busy or unreachable.");

    resp.contentType = "application/json";
    resp.body = pending->result + "\n";
    return resp;
  }

  if (req.method == "GET" && req.path == "/api/groups") {
    resp.contentType = "application/json";
    if (role_can_manage_groups(session.role))
      resp.body = groups_json(st);
    else
      resp.body = groups_json_scoped(st, session);
    return resp;
  }

  if (req.method == "POST" && req.path == "/api/groups") {
    if (!role_can_manage_groups(session.role)) return json_error(403, "Forbidden", "Admin access required.");
    std::string group = trim_copy(jget_str(req.body, "name"));
    std::string desc = trim_copy(jget_str(req.body, "description"));
    if (!valid_name_field(group, 64)) return json_error(400, "Bad Request", "Invalid group name.");
    upsert_group(st, group, desc);
    save_groups_state(st);
    return json_ok();
  }

  if (req.method == "DELETE" && req.path == "/api/groups") {
    if (!role_can_manage_groups(session.role)) return json_error(403, "Forbidden", "Admin access required.");
    std::string group = trim_copy(query_param(req.rawTarget, "name"));
    if (!valid_name_field(group, 64)) return json_error(400, "Bad Request", "Invalid group name.");
    if (is_default_site_name(group))
      return json_error(400, "Bad Request", "The default site cannot be deleted.");
    size_t removed = delete_group(st, group);
    save_groups_state(st);
    if (removed == 0) return json_error(404, "Not Found", "Group not found.");
    backfill_agents_into_default_site(st);
    return json_ok();
  }

  if (req.method == "POST" && req.path == "/api/groups/memberships") {
    if (!role_can_manage_groups(session.role)) return json_error(403, "Forbidden", "Admin access required.");
    std::string group = trim_copy(jget_str(req.body, "group"));
    std::string machine = trim_copy(jget_str(req.body, "machine"));
    if (!add_machine_to_group(st, group, machine)) return json_error(400, "Bad Request", "Invalid group or machine.");
    save_groups_state(st);
    return json_ok();
  }

  if (req.method == "DELETE" && req.path == "/api/groups/memberships") {
    if (!role_can_manage_groups(session.role)) return json_error(403, "Forbidden", "Admin access required.");
    std::string group = trim_copy(query_param(req.rawTarget, "group"));
    std::string machine = trim_copy(query_param(req.rawTarget, "machine"));
    if (!valid_name_field(group, 64) || !valid_name_field(machine, 128)) return json_error(400, "Bad Request", "Invalid group or machine.");
    if (is_default_site_name(group)) {
      return json_error(400, "Bad Request",
                        "Cannot remove a machine from the default site. Add it to another site to move it.");
    }
    size_t removed = remove_machine_from_group(st, group, machine);
    save_groups_state(st);
    if (removed == 0) return json_error(404, "Not Found", "Membership not found.");
    ensure_machine_in_default_site(st, machine);
    return json_ok();
  }

  if (req.method == "DELETE" && req.path.rfind("/api/agents/", 0) == 0) {
    if (!role_can_operate_agents(session.role)) return json_error(403, "Forbidden", "Operator access required.");
    std::string requestId;
    {
      auto hit = req.headers.find("x-request-id");
      requestId = (hit != req.headers.end()) ? trim_copy(hit->second) : "";
      if (requestId.empty()) requestId = gen_request_id();
    }
    std::string machineAndQuery = req.rawTarget.size() >= 12 ? req.rawTarget.substr(12) : "";
    size_t q = machineAndQuery.find('?');
    std::string machine = url_decode_component(machineAndQuery.substr(0, q));
    std::string planName = query_param(req.rawTarget, "plan");
    std::string scope = trim_copy(query_param(req.rawTarget, "scope"));
    if (scope.empty()) scope = planName.empty() ? "machine" : "plan";
    bool scopePlan = iequals_ascii(scope, "plan");
    if (scopePlan && planName.empty()) return json_error(400, "Bad Request", "scope=plan requires plan query parameter.");
    if (!scopePlan) planName.clear();
    std::string purgeParam = trim_copy(query_param(req.rawTarget, "purgeReports"));
    bool purgeReports = false;
    if (!purgeParam.empty()) {
      std::string p = ascii_lower_copy(purgeParam);
      purgeReports = (p == "1" || p == "true" || p == "yes");
    }
    machine = trim_copy(machine);
    planName = trim_copy(planName);
    if (!valid_name_field(machine, 128)) return json_error(400, "Bad Request", "machine is required.");
    if (!planName.empty() && !valid_name_field(planName, 64, true)) return json_error(400, "Bad Request", "Invalid plan.");
    if (!user_can_access_machine(st, session, machine)) return json_error(403, "Forbidden", "Machine is outside your scope.");
    auto dr = AgentService::Disconnect(st, machine, planName, purgeReports);
    if (!dr.found && planName.empty()) {
      // Orphan fleet identity (token without agent row) after reinstall/WS-only enroll.
      if (purge_machine_fleet_identity(st, machine)) {
        ws_disconnect_machine(machine);
        dr.found = true;
        runtime_log(st.dataDir, "Purged orphaned fleet identity on disconnect: " + machine);
      }
    }
    if (!dr.found) {
      AuditService::Record(st, "agent.disconnect", session.username, machine + (planName.empty() ? "" : ("/" + planName)), "not_found", requestId,
                  "scope=" + scope + ",purgeReports=" + (purgeReports ? "1" : "0"));
      return json_error(404, "Not Found", "Agent not found.");
    }
    runtime_log(st.dataDir, "Agent disconnected by " + session.username + ": " + machine +
                           (planName.empty() ? "" : (" plan=" + planName)) +
                           " (agent_file=" + std::string(dr.agentFileRemoved ? "yes" : "no") +
                           ", reports=" + std::to_string(dr.reports) +
                           ", activities=" + std::to_string(dr.activities) +
                           ", commands=" + std::to_string(dr.commands) + ")");
    AuditService::Record(st, "agent.disconnect", session.username, machine + (planName.empty() ? "" : ("/" + planName)), "ok", requestId,
                "scope=" + scope + ",purgeReports=" + (purgeReports ? "1" : "0") +
                ",agent=" + (dr.agentFileRemoved ? "1" : "0") +
                ",reports=" + std::to_string(dr.reports) +
                ",activities=" + std::to_string(dr.activities) +
                ",commands=" + std::to_string(dr.commands));
    std::ostringstream ob;
    ob << "{\"status\":\"ok\",\"requestId\":\"" << json_escape(requestId)
       << "\",\"mode\":\"" << (scopePlan ? "plan" : "machine")
       << "\",\"machine\":\"" << json_escape(machine)
       << "\",\"plan\":\"" << json_escape(planName)
       << "\",\"removed\":{\"agentFileRemoved\":" << (dr.agentFileRemoved ? "true" : "false")
       << ",\"reports\":" << dr.reports
       << ",\"activities\":" << dr.activities
       << ",\"commands\":" << dr.commands << "}}\n";
    return json_ok(ob.str());
  }

  // GET /api/agents/tokens - list all agent tokens (admin only, masked)
  if (req.method == "GET" && req.path == "/api/agents/tokens") {
    if (session.role != "admin" && session.role != "superadmin")
      return json_error(403, "Forbidden", "Admin access required.");
    std::ostringstream o;
    o << "[";
    bool first = true;
    {
      std::lock_guard<std::mutex> lock(st.agentTokenMtx);
      for (const auto& kv : st.agentTokens) {
        if (!first) o << ",";
        first = false;
        std::string masked = kv.second.size() > 8 ? kv.second.substr(0, 8) + "..." : "***";
        o << "{\"machine\":\"" << json_escape(kv.first) << "\",\"token\":\"" << json_escape(masked) << "\"}";
      }
    }
    o << "]\n";
    return json_ok(o.str());
  }

  // POST /api/agents/:machine/rotate-token - rotate a specific agent's token (admin only)
  if (req.method == "POST" && req.path.rfind("/api/agents/", 0) == 0 &&
      req.path.size() > 13 && req.path.compare(req.path.size() - 13, 13, "/rotate-token") == 0) {
    if (session.role != "admin" && session.role != "superadmin")
      return json_error(403, "Forbidden", "Admin access required.");
    size_t prefixLen = 12;
    size_t suffixPos = req.path.find("/rotate-token");
    if (suffixPos == std::string::npos || suffixPos <= prefixLen)
      return json_error(400, "Bad Request", "Invalid path.");
    std::string machine = url_decode_component(req.rawTarget.substr(prefixLen, suffixPos - prefixLen));
    std::string newToken = rotate_agent_token(st, machine);
    audit_event(st.dataDir, "rotate_agent_token", session.username, machine, "ok", "", "");
    return json_ok("{\"status\":\"ok\",\"message\":\"Token rotated. Agent must reconnect.\"}\n");
  }

  // GET /api/agents/enroll - list pending enrollment tickets (admin only).
  // Returns metadata only, never the secret - the secret is shown exactly
  // once at creation time.
  if (req.method == "GET" && req.path == "/api/agents/enroll") {
    if (session.role != "admin" && session.role != "superadmin")
      return json_error(403, "Forbidden", "Admin access required.");
    std::ostringstream o;
    o << "{\"enrollments\":[";
    bool first = true;
    {
      std::lock_guard<std::mutex> lock(st.enrollmentMtx);
      for (const auto& kv : st.enrollments) {
        if (!first) o << ",";
        first = false;
        const auto& t = kv.second;
        o << "{\"machine\":\"" << json_escape(t.machine)
          << "\",\"createdUtc\":\"" << json_escape(t.createdUtc)
          << "\",\"expiresUtc\":\"" << json_escape(t.expiresUtc)
          << "\",\"createdBy\":\"" << json_escape(t.createdBy)
          << "\",\"note\":\"" << json_escape(t.note) << "\"}";
      }
    }
    EnrollmentPolicy policy = load_enrollment_policy_once();
    o << "],\"policy\":\""
      << (policy == EnrollmentPolicy::Tofu ? "tofu" : "pairing-required")
      << "\"}\n";
    return json_ok(o.str());
  }

  // POST /api/agents/enroll - create or rotate a pairing ticket for a machine.
  // Body: {"machine":"hostname-or-id","ttlSec":3600,"note":"..."}.
  // Returns the pairing secret exactly once; agents must present it in the
  // X-Pairing-Secret header on first connect or token recovery.
  if (req.method == "POST" && req.path == "/api/agents/enroll") {
    if (session.role != "admin" && session.role != "superadmin")
      return json_error(403, "Forbidden", "Admin access required.");
    std::string machine = trim_copy(jget_str(req.body, "machine"));
    if (machine.empty()) machine = trim_copy(jget_str(req.body, "machineId"));
    if (!valid_name_field(machine, 128))
      return json_error(400, "Bad Request", "machine is required and must be <=128 chars.");
    int ttlSec = 0;
    {
      std::string ttlStr = trim_copy(jget_str(req.body, "ttlSec"));
      if (ttlStr.empty()) ttlStr = trim_copy(jget_str(req.body, "ttl_sec"));
      if (!ttlStr.empty()) {
        try { ttlSec = std::stoi(ttlStr); } catch (...) { ttlSec = 0; }
      }
    }
    if (ttlSec <= 0) ttlSec = 3600;       // default 1h, plenty for an installer to phone home
    if (ttlSec > 7 * 24 * 3600) ttlSec = 7 * 24 * 3600; // cap at 7 days
    std::string note = trim_copy(jget_str(req.body, "note"));
    if (note.size() > 256) note.resize(256);
    std::string secret = create_agent_enrollment(st, machine, ttlSec, session.username, note);
    audit_event(st.dataDir, "enroll_agent", session.username, machine, "ok", "",
                "ttl=" + std::to_string(ttlSec));
    std::ostringstream o;
    o << "{\"status\":\"ok\",\"machine\":\"" << json_escape(machine)
      << "\",\"pairingSecret\":\"" << json_escape(secret) << "\""
      << ",\"ttlSec\":" << ttlSec
      << ",\"note\":\"This secret is shown once. Set it on the agent via "
      << "X-Pairing-Secret on first /ws/agent connect.\"}\n";
    return json_ok(o.str());
  }

  // DELETE /api/agents/enroll/<machine> - revoke a pending pairing ticket.
  if (req.method == "DELETE" && req.path.rfind("/api/agents/enroll/", 0) == 0) {
    if (session.role != "admin" && session.role != "superadmin")
      return json_error(403, "Forbidden", "Admin access required.");
    std::string suffix = req.rawTarget.substr(strlen("/api/agents/enroll/"));
    size_t qpos = suffix.find('?');
    if (qpos != std::string::npos) suffix = suffix.substr(0, qpos);
    std::string machine = url_decode_component(suffix);
    if (machine.empty()) return json_error(400, "Bad Request", "machine required.");
    bool removed = revoke_agent_enrollment(st, machine);
    audit_event(st.dataDir, "revoke_agent_enrollment", session.username, machine,
                removed ? "ok" : "not_found", "", "");
    if (!removed)
      return json_error(404, "Not Found", "No pending enrollment for that machine.");
    return json_ok("{\"status\":\"ok\"}\n");
  }

  if (req.method == "GET" && req.path == "/api/activity") {
    resp.contentType = "application/json";
    resp.body = load_activities_json_scoped(st, session);
    return resp;
  }

  // List commands for a machine: GET /api/commands?machine=X (or all)
  if (req.method == "GET" && req.path.rfind("/api/commands", 0) == 0 && req.path.find("pending") == std::string::npos) {
    std::string machine;
    std::string planName;
    machine = query_param(req.rawTarget, "machine");
    planName = query_param(req.rawTarget, "plan");
    resp.contentType = "application/json";
    resp.body = commands_json_scoped(st, session, machine, planName);
    return resp;
  }

  // Create command: POST /api/commands (admin only)
  if (req.method == "POST" && req.path == "/api/commands") {
    if (!role_can_operate_agents(session.role)) return json_error(403, "Forbidden", "Operator access required.");
    std::string requestId;
    {
      auto hit = req.headers.find("x-request-id");
      requestId = (hit != req.headers.end()) ? trim_copy(hit->second) : "";
      if (requestId.empty()) requestId = gen_request_id();
    }
    std::string machine = trim_copy(jget_str(req.body, "machine"));
    std::string planName = trim_copy(jget_str(req.body, "plan_name"));
    if (planName.empty()) planName = "default";
    std::string command = jget_str(req.body, "command");
    std::string args    = trim_copy(jget_str(req.body, "args"));
    std::string scheduleUtc = trim_copy(jget_str(req.body, "schedule_utc"));
    if (!valid_name_field(machine, 128) || !valid_name_field(command, 32)) return json_error(400, "Bad Request", "machine and command required.");
    if (!valid_name_field(planName, 64, true)) return json_error(400, "Bad Request", "Invalid plan_name.");
    if (!user_can_access_machine(st, session, machine)) return json_error(403, "Forbidden", "Machine is outside your scope.");
    if (!valid_text_field(args, 2048, true)) return json_error(400, "Bad Request", "args too long.");
    if (!valid_text_field(scheduleUtc, 64, true)) return json_error(400, "Bad Request", "schedule_utc too long.");
    if (!scheduleUtc.empty() && !normalize_iso_utc_seconds(scheduleUtc, scheduleUtc)) {
      return json_error(400, "Bad Request", "schedule_utc must be an ISO UTC timestamp (example: 2026-02-20T19:30:00Z).");
    }
    if (args.find_first_of("&|<>`^%$();\n\r\t") != std::string::npos) return json_error(400, "Bad Request", "args contain unsupported shell metacharacters.");
    // Validate command is a known BSAFE operation
    static const char* allowed[] = {
      "backup","restore","verify","gc","repack","status","diag",
      "put-details","get-details","store-bitlocker",
      "plan-add","plan-update","plan-delete","plan-list","plan-run",
      "license-status","license-refresh","license-clear-cache","license-activate",
      nullptr
    };
    bool valid = false;
    for (int i = 0; allowed[i]; i++) if (command == allowed[i]) { valid = true; break; }
    if (!valid)
      return json_error(400, "Bad Request",
                         "Unknown command. Allowed: backup, restore, verify, gc, repack, status, diag, put-details, "
                         "get-details, store-bitlocker, plan-add, plan-update, plan-delete, plan-list, plan-run, "
                         "license-status, license-refresh, license-clear-cache, license-activate.");
    if (command == "license-activate" && args.find("--license-key") == std::string::npos) {
      return json_error(400, "Bad Request", "license-activate requires --license-key in args.");
    }
    if ((command == "license-activate" || command == "license-refresh") &&
        args.find("--license-server") == std::string::npos) {
      args = "--license-server \"https://www.bsafesoft.com\" " + args;
    }
    RemoteCommand c = CommandService::Queue(st, machine, planName, command, args, scheduleUtc, session.username, requestId);
    runtime_log(st.dataDir, "Command queued: " + command + " for " + machine +
                           " plan=" + planName + " by " + session.username);
    AuditService::Record(st, "command.queue", session.username, machine + "/" + planName, "ok", requestId, command + " " + args);
    return json_ok("{\"id\":\"" + c.id + "\",\"requestId\":\"" + json_escape(requestId) + "\"}\n");
  }

  // Delete command: DELETE /api/commands/<id>
  if (req.method == "DELETE" && req.path.rfind("/api/commands/", 0) == 0 &&
      req.path.find("/ack") == std::string::npos && req.path.find("/result") == std::string::npos) {
    if (!role_can_operate_agents(session.role)) return json_error(403, "Forbidden", "Operator access required.");
    std::string requestId;
    {
      auto hit = req.headers.find("x-request-id");
      requestId = (hit != req.headers.end()) ? trim_copy(hit->second) : "";
      if (requestId.empty()) requestId = gen_request_id();
    }
    std::string cmdId = req.path.substr(14); // after "/api/commands/"
    std::lock_guard<std::mutex> lock(st.cmdMtx);
    auto it = std::find_if(st.commands.begin(), st.commands.end(), [&](const RemoteCommand& c){ return c.id == cmdId; });
    if (it == st.commands.end()) return json_error(404, "Not Found", "Command not found.");
    if (!user_can_access_machine(st, session, it->machine)) return json_error(403, "Forbidden", "Machine is outside your scope.");
    std::string target = it->machine + "/" + it->planName + " " + it->command;
    st.commands.erase(it);
    save_commands_to_disk(st);
    AuditService::Record(st, "command.delete", session.username, target, "ok", requestId, "cmdId=" + cmdId);
    return json_ok("{\"status\":\"ok\",\"requestId\":\"" + json_escape(requestId) + "\"}\n");
  }

  // Command quick actions.
  if (req.method == "POST" && req.path.rfind("/api/commands/", 0) == 0 &&
      (req.path.find("/run-now") != std::string::npos ||
       req.path.find("/skip-once") != std::string::npos ||
       req.path.find("/reschedule") != std::string::npos)) {
    if (!role_can_operate_agents(session.role)) return json_error(403, "Forbidden", "Operator access required.");
    const bool doRunNow = req.path.find("/run-now") != std::string::npos;
    const bool doSkipOnce = req.path.find("/skip-once") != std::string::npos;
    const bool doReschedule = req.path.find("/reschedule") != std::string::npos;
    size_t s = 14;
    size_t e = std::string::npos;
    if (doRunNow) e = req.path.find("/run-now");
    else if (doSkipOnce) e = req.path.find("/skip-once");
    else e = req.path.find("/reschedule");
    if (e == std::string::npos || e <= s) return json_error(400, "Bad Request", "Invalid command action path.");
    std::string cmdId = req.path.substr(s, e - s);
    std::string reschedUtc;
    if (doReschedule) {
      reschedUtc = trim_copy(jget_str(req.body, "schedule_utc"));
      if (!valid_text_field(reschedUtc, 64, true)) return json_error(400, "Bad Request", "schedule_utc too long.");
      if (!normalize_iso_utc_seconds(reschedUtc, reschedUtc)) {
        return json_error(400, "Bad Request", "schedule_utc must be an ISO UTC timestamp (example: 2026-02-20T19:30:00Z).");
      }
    }
    std::lock_guard<std::mutex> lock(st.cmdMtx);
    auto it = std::find_if(st.commands.begin(), st.commands.end(), [&](const RemoteCommand& c){ return c.id == cmdId; });
    if (it == st.commands.end()) return json_error(404, "Not Found", "Command not found.");
    if (!user_can_access_machine(st, session, it->machine)) return json_error(403, "Forbidden", "Machine is outside your scope.");
    if (it->status != "pending") return json_error(409, "Conflict", "Only pending commands can be changed.");
    if (doRunNow) {
      it->scheduleUtc.clear();
    } else if (doSkipOnce) {
      if (it->scheduleUtc.empty()) return json_error(400, "Bad Request", "Command is not scheduled.");
      std::string shifted;
      if (!add_hours_to_iso_utc(it->scheduleUtc, 24, shifted)) return json_error(400, "Bad Request", "Invalid existing schedule.");
      it->scheduleUtc = shifted;
    } else {
      it->scheduleUtc = reschedUtc;
    }
    save_commands_to_disk(st);
    return json_ok("{\"status\":\"ok\"}\n");
  }

  // -----------------------------------------------------------------------
  // Admin-only: user management
  // -----------------------------------------------------------------------

  if (req.path.rfind("/auth/users", 0) == 0 && !role_can_manage_users(session.role)) {
    return json_error(403, "Forbidden", "Admin access required.");
  }

  // List users
  if (req.method == "GET" && req.path == "/auth/users") {
    fs::path dbPath = users_db_path(st.dataDir);
    auto users = load_users(dbPath);
    std::ostringstream o;
    o << "[";
    for (size_t i = 0; i < users.size(); ++i) {
      if (i > 0) o << ",";
      o << "{\"username\":\"" << users[i].username
        << "\",\"role\":\"" << users[i].role
        << "\",\"scopeMachines\":\"" << json_escape(users[i].scopeMachines)
        << "\",\"scopeGroups\":\"" << json_escape(users[i].scopeGroups)
        << "\",\"created\":\"" << users[i].created
        << "\",\"lastLogin\":\"" << users[i].lastLogin
        << "\",\"mustChangePassword\":" << (users[i].mustChangePassword ? "true" : "false") << "}";
    }
    o << "]";
    return json_ok(o.str());
  }

  // Add user
  if (req.method == "POST" && req.path == "/auth/users") {
    std::string user = jget_str(req.body, "username");
    std::string pass = jget_str(req.body, "password");
    std::string role = normalize_role(jget_str(req.body, "role"));
    std::string scopeMachines = trim_copy(jget_str(req.body, "scopeMachines"));
    std::string scopeGroups = trim_copy(jget_str(req.body, "scopeGroups"));
    if (user.empty() || pass.empty()) return json_error(400, "Bad Request", "Username and password required.");
    if (pass.size() < 8) return json_error(400, "Bad Request", "Password must be at least 8 characters.");
    for (char c : user) {
      if (!isalnum((unsigned char)c) && c != '_' && c != '-' && c != '.')
        return json_error(400, "Bad Request", "Username may only contain letters, digits, underscore, dash, dot.");
    }

    std::lock_guard<std::mutex> ulock(g_userDbMtx);
    fs::path dbPath = users_db_path(st.dataDir);
    auto users = load_users(dbPath);
    for (const auto& u : users) {
      if (u.username == user) return json_error(409, "Conflict", "User already exists.");
    }
    UserRecord u;
    u.username = user;
    std::string salt;
    u.passwordHash = hash_password(pass, salt);
    u.salt = salt;
    u.role = role;
    u.scopeMachines = scopeMachines;
    u.scopeGroups = scopeGroups;
    u.mustChangePassword = false;
    u.created = iso_utc_now();
    users.push_back(u);
    save_users(dbPath, users);
    return json_ok();
  }

  // Delete user: /auth/users/<username>
  if (req.method == "DELETE" && req.path.rfind("/auth/users/", 0) == 0) {
    std::string requestId;
    {
      auto hit = req.headers.find("x-request-id");
      requestId = (hit != req.headers.end()) ? trim_copy(hit->second) : "";
      if (requestId.empty()) requestId = gen_request_id();
    }
    std::string rawPath = req.rawTarget;
    { size_t qp = rawPath.find('?'); if (qp != std::string::npos) rawPath.resize(qp); }
    size_t usrPos = rawPath.find("/auth/users/");
    std::string target = (usrPos != std::string::npos) ? rawPath.substr(usrPos + 12) : req.path.substr(12);
    if (target.empty()) return json_error(400, "Bad Request", "Username required.");
    if (target == session.username) return json_error(400, "Bad Request", "Cannot delete yourself.");

    std::lock_guard<std::mutex> ulock(g_userDbMtx);
    fs::path dbPath = users_db_path(st.dataDir);
    auto users = load_users(dbPath);
    auto it = std::find_if(users.begin(), users.end(), [&](const UserRecord& u){ return u.username == target; });
    if (it == users.end()) return json_error(404, "Not Found", "User not found.");
    users.erase(it);
    save_users(dbPath, users);
    st.sessions.revokeUserSessions(target);
    audit_event(st.dataDir, "user.delete", session.username, target, "ok", requestId, "");
    return json_ok("{\"status\":\"ok\",\"requestId\":\"" + json_escape(requestId) + "\"}\n");
  }

  // Reset password: /auth/users/<username>/reset-password
  if (req.method == "POST" && req.path.find("/reset-password") != std::string::npos &&
      req.path.rfind("/auth/users/", 0) == 0) {
    std::string requestId;
    {
      auto hit = req.headers.find("x-request-id");
      requestId = (hit != req.headers.end()) ? trim_copy(hit->second) : "";
      if (requestId.empty()) requestId = gen_request_id();
    }
    std::string rpRaw = req.rawTarget;
    { size_t qp = rpRaw.find('?'); if (qp != std::string::npos) rpRaw.resize(qp); }
    size_t rpUsrPos = rpRaw.find("/auth/users/");
    size_t rpNameEnd = rpRaw.find("/reset-password");
    std::string target = (rpUsrPos != std::string::npos && rpNameEnd != std::string::npos)
      ? rpRaw.substr(rpUsrPos + 12, rpNameEnd - (rpUsrPos + 12))
      : req.path.substr(12, req.path.find("/reset-password") - 12);
    std::string newPw = jget_str(req.body, "newPassword");
    if (target.empty() || newPw.empty()) return json_error(400, "Bad Request", "Username and new password required.");
    if (newPw.size() < 8) return json_error(400, "Bad Request", "Password must be at least 8 characters.");

    std::lock_guard<std::mutex> ulock(g_userDbMtx);
    fs::path dbPath = users_db_path(st.dataDir);
    auto users = load_users(dbPath);
    bool found = false;
    for (auto& u : users) {
      if (u.username == target) {
        std::string salt;
        u.passwordHash = hash_password(newPw, salt);
        u.salt = salt;
        u.mustChangePassword = true;
        found = true;
        break;
      }
    }
    if (!found) return json_error(404, "Not Found", "User not found.");
    save_users(dbPath, users);
    st.sessions.revokeUserSessions(target);
    audit_event(st.dataDir, "user.reset_password", session.username, target, "ok", requestId, "");
    return json_ok("{\"status\":\"ok\",\"requestId\":\"" + json_escape(requestId) + "\"}\n");
  }

  // Settings API
  if (req.method == "GET" && req.path == "/api/settings") {
    if (!role_can_operate_agents(session.role)) return json_error(403, "Forbidden", "Operator access required.");
    size_t agentCount = 0;
    { std::lock_guard<std::mutex> lock(g_wsClientsMtx); agentCount = g_wsClients.size(); }
    std::string portalBase, portalHint, managerAppIdOut, portalLabelOut;
    bool portalTok = false;
    {
      std::lock_guard<std::mutex> pl(st.portalCfgMtx);
      portalBase = effective_portal_base_unlocked(st);
      managerAppIdOut = st.portalManagerAppId;
      portalLabelOut = st.portalConnectionLabel;
      portalTok = !st.portalJwt.empty();
      if (portalTok && st.portalJwt.size() > 4)
        portalHint = "****" + st.portalJwt.substr(st.portalJwt.size() - 4);
      else if (portalTok) portalHint = "****";
    }
    // The settings payload is embedded in the dashboard for every operator.
    // We never include the raw apiKey here: a compromised browser session
    // would otherwise hand the entire fleet's enrollment secret to whatever
    // exfiltration endpoint the attacker chose. The "Reveal" button on the
    // settings page calls /api/manager/config?reveal=1, which requires the
    // admin role and is audit-logged.
    auto mask_key = [](const std::string& k) -> std::string {
      if (k.size() <= 8) return std::string(k.size(), '*');
      return k.substr(0, 4) + std::string("...") + k.substr(k.size() - 4);
    };
    std::ostringstream o;
    o << "{\"apiKeyMasked\":\"" << json_escape(mask_key(st.apiKey)) << "\""
      << ",\"apiKeyLength\":" << st.apiKey.size()
      << ",\"version\":\"" << json_escape(kVersion) << "\""
      << ",\"dataDir\":\"" << json_escape(st.dataDir.string()) << "\""
      << ",\"tls\":" << (st.tlsEnabled ? "true" : "false")
      << ",\"agentCount\":" << agentCount
      << ",\"port\":" << st.port
      << ",\"portalBaseUrl\":\"" << json_escape(portalBase) << "\""
      << ",\"managerAppId\":\"" << json_escape(managerAppIdOut) << "\""
      << ",\"portalConnectionLabel\":\"" << json_escape(portalLabelOut) << "\""
      << ",\"portalJwtConfigured\":" << (portalTok ? "true" : "false")
      << ",\"portalJwtHint\":\"" << json_escape(portalHint) << "\""
      << ",\"showLicenseDontVerifyCert\":" << (manager_registry_show_license_dont_verify_ui() ? "true" : "false")
      << "}\n";
    return json_ok(o.str());
  }

  if (req.method == "POST" && req.path == "/api/settings") {
    if (!role_can_operate_agents(session.role)) return json_error(403, "Forbidden", "Operator access required.");
    std::string requestId;
    {
      auto hit = req.headers.find("x-request-id");
      requestId = (hit != req.headers.end()) ? trim_copy(hit->second) : "";
      if (requestId.empty()) requestId = gen_request_id();
    }
    bool clearJwt = jget_bool(req.body, "clearPortalJwt", false);
    std::string newBase = trim_copy(jget_str(req.body, "portalBaseUrl"));
    std::string newJwt = trim_copy(jget_str(req.body, "portalJwt"));
    std::string newManagerKey = trim_copy(jget_str(req.body, "managerKey"));
    std::string newManagerAppId = trim_copy(jget_str(req.body, "managerAppId"));
    std::string newPortalConnectionLabel = trim_copy(jget_str(req.body, "portalConnectionLabel"));
    if (newJwt.size() > 32768 || newManagerKey.size() > 32768)
      return json_error(400, "Bad Request", "Connection secret is too long.");
    if (newManagerAppId.size() > 128) return json_error(400, "Bad Request", "Manager app ID is too long.");
    bool jwtKeyPresent = json_body_has_key_string(req.body, "portalJwt");
    bool managerKeyPresent = json_body_has_key_string(req.body, "managerKey");
    bool managerAppIdPresent = json_body_has_key_string(req.body, "managerAppId");
    bool portalLabelKeyPresent = json_body_has_key_string(req.body, "portalConnectionLabel");
    if (portalLabelKeyPresent && !valid_text_field(newPortalConnectionLabel, 120, true))
      return json_error(400, "Bad Request", "Connection name is too long or contains invalid characters.");
    if (!clearJwt && newBase.empty() && !jwtKeyPresent && !managerKeyPresent && !managerAppIdPresent &&
        !portalLabelKeyPresent)
      return json_error(400, "Bad Request", "No portal settings to update.");
    if (!newBase.empty()) {
      std::string verr;
      if (!portal_validate_base_url(newBase, verr)) return json_error(400, "Bad Request", verr);
    }

    std::string curKey, curApp;
    {
      std::lock_guard<std::mutex> pl(st.portalCfgMtx);
      curKey = st.portalJwt;
      curApp = st.portalManagerAppId;
    }
    std::string nextKey = curKey;
    std::string nextApp = curApp;
    if (clearJwt) {
      nextKey.clear();
      nextApp.clear();
    } else {
      if (managerKeyPresent) nextKey = newManagerKey;
      else if (jwtKeyPresent) nextKey = newJwt;
      if (managerAppIdPresent) nextApp = newManagerAppId;
    }
    if (!nextKey.empty() && nextKey.rfind("bsm_", 0) == 0 && trim_copy(nextApp).empty()) {
      return json_error(400, "Bad Request",
                         "Manager app ID is required with a manager key (bsm_...). Copy both values from the licensing "
                         "website under My account, BSAFE Manager connection.");
    }

    {
      std::lock_guard<std::mutex> pl(st.portalCfgMtx);
      if (clearJwt) {
        st.portalJwt.clear();
        st.portalManagerAppId.clear();
        st.portalConnectionLabel.clear();
      } else {
        st.portalJwt = nextKey;
        st.portalManagerAppId = nextApp;
        if (!newBase.empty()) st.portalBaseUrl = newBase;
        if (portalLabelKeyPresent) st.portalConnectionLabel = newPortalConnectionLabel;
      }
    }
    if (!save_portal_account(st))
      return json_error(500, "Internal Server Error", "Could not save portal settings.");

    std::string labelSyncErr;
    bool triedLabelPush = false;
    if (!clearJwt && portalLabelKeyPresent) {
      std::string baseEff, jwt, app, lbl;
      {
        std::lock_guard<std::mutex> pl(st.portalCfgMtx);
        baseEff = effective_portal_base_unlocked(st);
        jwt = st.portalJwt;
        app = st.portalManagerAppId;
        lbl = st.portalConnectionLabel;
      }
      if (!jwt.empty() && jwt.rfind("bsm_", 0) == 0 && !trim_copy(app).empty()) {
        triedLabelPush = true;
        if (!portal_push_connection_label(baseEff, jwt, app, lbl, labelSyncErr))
          runtime_log(st.dataDir, "Portal connection label sync: " + labelSyncErr);
      }
    }

    audit_event(st.dataDir, clearJwt ? "licensing.portal.disconnect" : "licensing.portal.save", session.username,
                "-", "ok", requestId, mask_secret_fields(req.body));
    std::ostringstream settingsResp;
    settingsResp << "{\"status\":\"ok\",\"requestId\":\"" << json_escape(requestId) << "\"";
    if (triedLabelPush && !labelSyncErr.empty())
      settingsResp << ",\"portalLabelSyncError\":\"" << json_escape(labelSyncErr) << "\"";
    settingsResp << "}\n";
    return json_ok(settingsResp.str());
  }

  if (req.method == "GET" && req.path == "/api/licensing/portal-overview") {
    if (!role_can_operate_agents(session.role)) return json_error(403, "Forbidden", "Operator access required.");
    PortalHttpResult pr = fetch_licensing_portal_overview(st);
    if (!pr.error.empty()) {
      runtime_log(st.dataDir, "Licensing portal overview: " + pr.error);
      return json_error(502, "Bad Gateway", pr.error);
    }
    if (pr.statusCode == 0) {
      runtime_log(st.dataDir, "Licensing portal overview: missing HTTP status");
      return json_error(502, "Bad Gateway", "Invalid portal response.");
    }
    if (pr.statusCode != 200) {
      std::string detail = trim_copy(jget_str(pr.body, "error"));
      if (detail.empty()) detail = "HTTP " + std::to_string(pr.statusCode);
      runtime_log(st.dataDir, "Licensing portal overview: status=" + std::to_string(pr.statusCode));
      return json_error(502, "Bad Gateway", detail);
    }
    HttpResponse r = json_ok(pr.body);
    r.contentType = "application/json";
    return r;
  }

  if (req.method == "POST" && req.path == "/api/licensing/portal-revoke-activation") {
    if (!role_can_operate_agents(session.role)) return json_error(403, "Forbidden", "Operator access required.");
    std::string licenseKey = trim_copy(jget_str(req.body, "licenseKey"));
    std::string machineId = trim_copy(jget_str(req.body, "machineId"));
    if (!valid_portal_license_key_field(licenseKey)) return json_error(400, "Bad Request", "licenseKey is invalid.");
    if (!valid_name_field(machineId, 128)) return json_error(400, "Bad Request", "machineId is invalid.");
    PortalHttpResult pr = fetch_licensing_portal_revoke_activation(st, licenseKey, machineId);
    if (!pr.error.empty()) {
      runtime_log(st.dataDir, "Portal revoke activation: " + pr.error);
      return json_error(502, "Bad Gateway", pr.error);
    }
    if (pr.statusCode == 0) {
      runtime_log(st.dataDir, "Portal revoke activation: missing HTTP status");
      return json_error(502, "Bad Gateway", "Invalid portal response.");
    }
    if (pr.statusCode != 200) {
      std::string detail = trim_copy(jget_str(pr.body, "error"));
      if (detail.empty()) detail = "HTTP " + std::to_string(pr.statusCode);
      runtime_log(st.dataDir, "Portal revoke activation: status=" + std::to_string(pr.statusCode));
      return json_error(502, "Bad Gateway", detail);
    }
    audit_event(st.dataDir, "licensing.portal_revoke_activation", session.username, machineId, "ok", "", "");
    HttpResponse r = json_ok("{\"status\":\"ok\"}\n");
    r.contentType = "application/json";
    return r;
  }

  // Audit log API - reads from audit.log (structured log format, one JSON per line)
  if (req.method == "GET" && req.path == "/api/audit") {
    if (!role_can_audit(session.role)) return json_error(403, "Forbidden", "Auditor access required.");
    fs::path auditPath = st.dataDir / "audit.log";
    std::ifstream af(auditPath);
    std::ostringstream out;
    out << "[";
    bool first = true;
    std::string line;
    std::vector<std::string> lines;
    while (std::getline(af, line)) {
      if (!line.empty()) lines.push_back(std::move(line));
    }
    size_t start = lines.size() > 500 ? lines.size() - 500 : 0;
    for (size_t i = start; i < lines.size(); ++i) {
      if (!first) out << ",";
      out << lines[i];
      first = false;
    }
    out << "]\n";
    return json_ok(out.str());
  }

  resp.status = 404;
  resp.statusText = "Not Found";
  resp.contentType = "text/plain";
  resp.body = "Not found.\n";
  return resp;
}

// ---------------------------------------------------------------------------
// API key generation
// ---------------------------------------------------------------------------

static std::string generate_api_key() {
  return random_hex(32);
}

// ---------------------------------------------------------------------------
// Help
// ---------------------------------------------------------------------------

static void print_help() {
  std::cout <<
    "BSAFE Manager v" << kVersion << "\n"
    "\n"
    "Usage:\n"
    "  bsafe_manager.exe [options]\n"
    "\n"
    "Windows service (MSI install):\n"
    "  The BSAFE Manager installer registers the service BSAFEManagerService (auto-start).\n"
    "  Service data directory: %ProgramData%\\BSAFE\\Manager (TLS cert and api_key.txt are created there).\n"
    "  Interactive console mode still uses --data-dir or .\\bsafe-server-data by default.\n"
    "\n"
    "OPTIONS:\n"
    "  --port N              Listen port (default: 8443)\n"
    "  --bind ADDR           Bind address (default: 0.0.0.0)\n"
    "  --api-key KEY         API key for agent authentication (auto-generated if omitted)\n"
    "  --data-dir PATH       Directory for report storage (default: .\\bsafe-server-data)\n"
    "\n"
    "TLS/HTTPS (default: auto-generates a self-signed certificate):\n"
    "  --cert FILE           Certificate file: .pfx/.p12 (PKCS#12) or .pem/.crt (PEM)\n"
    "  --cert-key FILE       Private key file (PEM) - required when --cert is a PEM cert\n"
    "  --cert-password PASS  Password for PFX/P12 file (default: empty)\n"
    "  --no-tls              Disable TLS, use plain HTTP. Only permitted when\n"
    "                        --bind is 127.0.0.1 or ::1. Set environment\n"
    "                        BSAFE_MANAGER_ALLOW_INSECURE=1 to override.\n"
    "  --self-test-json-keys Run regression tests for settings JSON key detection and exit\n"
    "\n"
    "  --help                Show this help\n"
    "\n"
    "CERTIFICATE FORMATS:\n"
    "  PFX/P12 (Windows native):  --cert server.pfx --cert-password mypass\n"
    "  PEM (cert + key):          --cert server.crt --cert-key server.key\n"
    "  Self-signed (default):     auto-generated, saved to <data-dir>\\server.pfx\n"
    "\n"
    "For self-signed certs, configure agents with: set-server ... --dont-verify-cert\n"
    "\n"
    "Agent configuration (machine-level, no repo required):\n"
    "  bsafe set-server --server-url https://<host>:<port> --api-key <key>\n"
    "Optional repo-scoped config:\n"
    "  bsafe set-server --repo <path> --server-url https://<host>:<port> --api-key <key>\n"
    "\n"
    "Dashboard:\n"
    "  Open https://localhost:<port>/ in a web browser.\n"
    "  Bootstrap login: username 'admin'. Password is generated on first run\n"
    "  and written to <data-dir>\\initial_admin_credentials.txt with an ACL\n"
    "  restricted to LocalSystem and Administrators. You will be required to\n"
    "  change it on first login. DELETE that file once you have logged in.\n"
    "\n"
    "Password reset:\n"
    "  If you lose the admin password, create an empty file named\n"
    "  RESET_ADMIN_PASSWORD in the data directory. The server detects it\n"
    "  within 5 seconds, regenerates a fresh random admin password, writes\n"
    "  it to initial_admin_credentials.txt, and deletes the trigger file.\n"
    "  The admin will be prompted to change the password on next login.\n";
}

// ---------------------------------------------------------------------------
// Entry point
// ---------------------------------------------------------------------------

static int run_manager_server(const ManagerRunOptions& opt) {
  const uint16_t port = opt.port;
  const std::string& bindAddr = opt.bindAddr;
  const std::string& certFile = opt.certFile;
  const std::string& certKeyFile = opt.certKeyFile;
  const std::string& certPassword = opt.certPassword;
  const bool noTls = opt.noTls;

  ServerState st;
  st.dataDir = opt.dataDir;
  st.apiKey = opt.apiKey;

  // Auto-generate or load API key
  if (st.apiKey.empty()) {
    fs::path keyFile = st.dataDir / "api_key.txt";
    std::error_code ec;
    fs::create_directories(st.dataDir, ec);
    std::ifstream kf(keyFile);
    if (kf) {
      std::getline(kf, st.apiKey);
      kf.close();
    }
    if (st.apiKey.empty()) {
      st.apiKey = generate_api_key();
      std::ofstream of(keyFile, std::ios::trunc);
      if (of) of << st.apiKey << "\n";
    }
    restrict_credentials_file_acl(keyFile);
  }

  // Ensure default admin user exists
  {
    std::error_code ec;
    fs::create_directories(st.dataDir, ec);
  }
  ensure_default_admin(st.dataDir);
  check_admin_reset_file(st.dataDir);
  load_commands_from_disk(st);
  load_activities_state(st);
  load_groups_state(st);
  backfill_agents_into_default_site(st);
  load_agent_tokens(st);
  dedupe_legacy_agent_aliases(st);
  prune_orphan_agent_tokens(st);
  load_agent_enrollments(st);
  // Initialise enrollment policy from the environment so any startup warning
  // is printed before we accept the first WS connection.
  (void)load_enrollment_policy_once();
  load_portal_account(st);

  // Refuse to disable TLS unless we are bound to loopback. Plain-HTTP on a
  // routable interface would broadcast session cookies and the API key. The
  // banner already warns operators about self-signed certs; disabling TLS on
  // a real interface is something we never want a customer to do by accident.
  bool useTls = !noTls;
  if (!useTls) {
    const bool isLoopbackBind = (bindAddr == "127.0.0.1" || bindAddr == "::1" || bindAddr == "localhost");
    bool overrideAllowed = false;
    char ovBuf[8] = {};
    if (GetEnvironmentVariableA("BSAFE_MANAGER_ALLOW_INSECURE", ovBuf, (DWORD)sizeof(ovBuf)) > 0) {
      std::string ov(ovBuf);
      std::transform(ov.begin(), ov.end(), ov.begin(),
                     [](unsigned char c) { return (char)std::tolower(c); });
      overrideAllowed = (ov == "1" || ov == "true" || ov == "yes");
    }
    if (!isLoopbackBind && !overrideAllowed) {
      std::cerr << "ERROR: --no-tls is only permitted when bound to a loopback\n"
                   "       address (127.0.0.1 or ::1). Current bind: " << bindAddr << "\n"
                   "       Plain HTTP on a routable interface leaks session cookies\n"
                   "       and the API key. Enable TLS, bind to loopback, or set\n"
                   "       BSAFE_MANAGER_ALLOW_INSECURE=1 to override (NOT recommended).\n";
      return 2;
    }
    if (overrideAllowed) {
      std::cerr << "WARNING: BSAFE_MANAGER_ALLOW_INSECURE=1 honored - serving plain HTTP\n"
                   "         on " << bindAddr << ":" << port << ". Sessions and API key are\n"
                   "         transmitted in clear. Do NOT use this in production.\n";
      runtime_log(st.dataDir, "WARNING: --no-tls allowed via BSAFE_MANAGER_ALLOW_INSECURE on " +
                                  bindAddr + ":" + std::to_string(port));
    }
  }
  st.tlsEnabled = useTls;
  st.port = port;
  TlsServer tlsServer;
  PCCERT_CONTEXT cert = nullptr;

  if (useTls) {
    if (!opt.service_mode) std::cout << con_dim() << "[setup] TLS certificate: " << con_reset();
    if (!certFile.empty()) {
      fs::path cp(certFile);
      std::wstring ext = cp.extension().wstring();
      for (auto& c : ext) c = towlower(c);
      if (ext == L".pfx" || ext == L".p12") {
        if (!opt.service_mode) std::cout << con_dim() << "loading PFX/P12...\n" << con_reset();
        cert = load_pfx_cert(cp, widen(certPassword));
      } else {
        // PEM cert (+ key file)
        if (certKeyFile.empty()) {
          std::cerr << "ERROR: PEM certificate requires --cert-key <keyfile>.\n";
          return 2;
        }
        if (!opt.service_mode) std::cout << con_dim() << "loading PEM...\n" << con_reset();
        cert = load_pem_cert(cp, fs::path(certKeyFile));
      }
    } else {
      if (!opt.service_mode) std::cout << con_dim() << "self-signed\n" << con_reset();
      cert = load_or_generate_self_signed(st.dataDir);
    }

    if (!cert) {
      std::cerr << "ERROR: Failed to load or generate TLS certificate.\n";
      return 2;
    }

    if (!tlsServer.Init(cert)) {
      std::cerr << "ERROR: Failed to initialize SChannel TLS.\n";
      return 2;
    }
  }

  // Winsock init
  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
    std::cerr << "WSAStartup failed.\n";
    return 2;
  }

  SOCKET listenSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (listenSock == INVALID_SOCKET) {
    std::cerr << "socket() failed: " << WSAGetLastError() << "\n";
    WSACleanup();
    return 2;
  }

  int yes = 1;
  setsockopt(listenSock, SOL_SOCKET, SO_REUSEADDR, (const char*)&yes, sizeof(yes));

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  inet_pton(AF_INET, bindAddr.c_str(), &addr.sin_addr);

  if (bind(listenSock, (sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR) {
    std::cerr << "bind() failed on " << bindAddr << ":" << port << " - " << WSAGetLastError() << "\n";
    closesocket(listenSock);
    WSACleanup();
    return 2;
  }

  if (listen(listenSock, SOMAXCONN) == SOCKET_ERROR) {
    std::cerr << "listen() failed: " << WSAGetLastError() << "\n";
    closesocket(listenSock);
    WSACleanup();
    return 2;
  }

  std::string proto = useTls ? "https" : "http";
  if (!opt.service_mode) {
    print_manager_ready_banner(proto, port, bindAddr, st.dataDir, st.apiKey, useTls, kVersion);
  } else {
    runtime_log(st.dataDir,
                "BSAFE Manager service listening on " + proto + "://" + bindAddr + ":" + std::to_string(port));
  }
  runtime_log(st.dataDir, "Server started on " + proto + "://" + bindAddr + ":" + std::to_string(port));

  if (opt.service_mode) {
    mgr_report_service_status(SERVICE_RUNNING);
  } else {
    SetConsoleCtrlHandler(console_handler, TRUE);
  }

  // Background thread: periodic admin reset file check + session cleanup + command expiry
  std::thread bgThread([&st]() {
    int tick = 0;
    while (!g_cancel.load()) {
      Sleep(5000);
      ++tick;
      check_admin_reset_file(st.dataDir);
      if (tick % 12 == 0) { st.sessions.clearExpired(); g_restRateLimiter.prune(); } // every 60s
      // SECURITY/UX (E1): expire commands stuck in "running" with no agent
      // contact for 30+ minutes. We sweep every minute (tick % 12 == 0)
      // separately from the hourly pending/prune sweep so operators don't
      // wait an hour to see a crashed agent's command flip to "failed".
      if (tick % 12 == 0) {
        time_t nowT = time(nullptr);
        auto fmt_iso = [](time_t t) {
          struct tm tmv{};
#if defined(_WIN32)
          gmtime_s(&tmv, &t);
#else
          gmtime_r(&t, &tmv);
#endif
          char buf[64] = {};
          strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tmv);
          return std::string(buf);
        };
        const std::string runningCutoff = fmt_iso(nowT - 30 * 60);
        const std::string heartbeatCutoff = fmt_iso(nowT - 90);

        std::vector<std::pair<std::string,std::string>> expired;
        {
          std::lock_guard<std::mutex> hlock(st.heartbeatMtx);
          std::lock_guard<std::mutex> lock(st.cmdMtx);
          for (auto& c : st.commands) {
            if (c.status != "running") continue;
            if (c.ackedUtc.empty() || c.ackedUtc >= runningCutoff) continue;
            auto hbIt = st.heartbeats.find(c.machine);
            std::string lastHb;
            if (hbIt != st.heartbeats.end()) lastHb = hbIt->second.lastSeenUtc;
            if (!lastHb.empty() && lastHb > heartbeatCutoff) continue;  // agent still alive
            c.status = "failed";
            c.resultMsg = "Command timed out (no agent heartbeat / activity for 30 min while running)";
            c.finishedUtc = iso_utc_now();
            expired.emplace_back(c.machine, c.id);
          }
          if (!expired.empty()) save_commands_to_disk(st);
        }
        for (const auto& mc : expired) {
          runtime_log(st.dataDir, "Command timeout: " + mc.second + " on " + mc.first + " (E1)");
          dash_broadcast_for_machine(st, mc.first,
            "{\"type\":\"command_timeout\",\"machine\":\"" + json_escape(mc.first) +
            "\",\"commandId\":\"" + json_escape(mc.second) + "\"}");
        }
      }
      if (tick % 720 == 0) { // every hour: expire stale pending commands (>24h old), prune old finished commands (>7d)
        std::string cutoff, pruneCutoff;
        if (add_hours_to_iso_utc(iso_utc_now(), -24, cutoff)) {
          std::lock_guard<std::mutex> lock(st.cmdMtx);
          for (auto& c : st.commands) {
            if (c.status == "pending" && !c.createdUtc.empty() && c.createdUtc < cutoff) {
              c.status = "expired";
              c.resultMsg = "Command expired (pending > 24h without agent pickup)";
              c.finishedUtc = iso_utc_now();
            }
          }
          if (add_hours_to_iso_utc(iso_utc_now(), -168, pruneCutoff)) {
            st.commands.erase(
              std::remove_if(st.commands.begin(), st.commands.end(),
                [&](const RemoteCommand& rc) {
                  return (rc.status == "expired" || rc.status == "completed" || rc.status == "failed")
                    && !rc.finishedUtc.empty() && rc.finishedUtc < pruneCutoff;
                }),
              st.commands.end());
            save_commands_to_disk(st);
          }
        }
        st.pruneLoginAttempts();
      }
    }
  });

  while (!g_cancel.load()) {
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(listenSock, &fds);
    timeval tv;
    tv.tv_sec = 1;
    tv.tv_usec = 0;
    int sel = select(0, &fds, nullptr, nullptr, &tv);
    if (sel <= 0) continue;

    sockaddr_storage clientAddr{};
    int addrLen = sizeof(clientAddr);
    SOCKET client = accept(listenSock, (sockaddr*)&clientAddr, &addrLen);
    if (client == INVALID_SOCKET) continue;

    // Audit HIGH (deferred -> fixed): bounded admission control.
    // If we are already at the concurrent-handler cap, refuse the
    // new connection immediately rather than spawning yet another
    // detached std::thread. We close the socket cleanly so a
    // well-behaved client sees a connection reset and can back off;
    // the rate log is throttled to once per second to keep a flood
    // from itself becoming the DoS vector.
    if (g_activeClientHandlers.load() >= kMaxConcurrentClientHandlers) {
      shutdown(client, SD_BOTH);
      closesocket(client);
      const long long nowSec = static_cast<long long>(time(nullptr));
      long long last = g_lastAcceptRejectLogSecond.load();
      if (nowSec > last &&
          g_lastAcceptRejectLogSecond.compare_exchange_strong(last, nowSec)) {
        runtime_log(st.dataDir,
                    "Refused incoming connection: concurrent handler cap "
                    "reached (" +
                        std::to_string(kMaxConcurrentClientHandlers) + ")");
      }
      continue;
    }

    // Extract peer IP for rate limiting
    char peerIpBuf[INET6_ADDRSTRLEN] = {};
    if (clientAddr.ss_family == AF_INET) {
      inet_ntop(AF_INET, &((sockaddr_in*)&clientAddr)->sin_addr, peerIpBuf, sizeof(peerIpBuf));
    } else if (clientAddr.ss_family == AF_INET6) {
      inet_ntop(AF_INET6, &((sockaddr_in6*)&clientAddr)->sin6_addr, peerIpBuf, sizeof(peerIpBuf));
    }
    std::string peerIp(peerIpBuf);

    // Reserve the handler slot here (before detach) so the cap
    // check above is monotonic with respect to spawn: the next
    // iteration of the accept loop sees the increment immediately.
    // The handler decrements via `done()` on every exit path.
    g_activeClientHandlers.fetch_add(1);

    // Wrap the thread construction itself in a try/catch: under
    // memory pressure / handle exhaustion, std::thread's constructor
    // (and .detach() in principle) can throw std::system_error. If
    // that happens after we have already reserved the slot, we must
    // release the slot and tear down the accepted socket here in the
    // accept loop, otherwise the cap drifts down over time and the
    // process eventually stops accepting connections entirely.
    try {
      std::thread([client, &st, useTls, &tlsServer, peerIp]() {
        // Slot was reserved by the accept loop (see fetch_add above)
        // to keep the admission cap monotonic. We just need to make
        // sure every exit path decrements via `done()`.
        auto done = [&]() {
          shutdown(client, SD_BOTH);
          closesocket(client);
          g_activeClientHandlers.fetch_sub(1);
        };
        TlsConn tlsConn;
        try {
          Connection conn;
          conn.sock = client;

          if (useTls) {
            tlsConn.sock = client;
            if (!tlsConn.Handshake(tlsServer)) {
              tlsConn.Close();
              done();
              return;
            }
            conn.tls = &tlsConn;
          }

          HttpRequest req = parse_request(conn);
          req.peerIp = peerIp;
          if (!req.method.empty()) {
            if (handle_websocket(st, conn, req)) {
              // WebSocket session completed; connection stays open until handler returns
            } else {
              HttpResponse resp = handle_request(st, req);
              send_response(conn, resp);
            }
          }

          if (useTls) tlsConn.Close();
          done();
        } catch (...) {
          if (useTls) try { tlsConn.Close(); } catch (...) {}
          done();
        }
      }).detach();
    } catch (...) {
      // Thread spawn failed; release the slot we reserved above so
      // the cap remains accurate, and tear down the accepted socket
      // so the peer sees a clean reset rather than a half-open
      // connection.
      g_activeClientHandlers.fetch_sub(1);
      shutdown(client, SD_BOTH);
      closesocket(client);
      runtime_log(st.dataDir,
                  "Failed to spawn connection handler thread; "
                  "closing accepted socket");
    }
  }

  if (!opt.service_mode) std::cout << "\nShutting down...\n";
  if (bgThread.joinable()) bgThread.join();
  DWORD waitMs = 0;
  while (g_activeClientHandlers.load() > 0 && waitMs < 10000) {
    Sleep(100);
    waitMs += 100;
  }
  closesocket(listenSock);
  if (useTls) tlsServer.Cleanup();
  if (cert) CertFreeCertificateContext(cert);
  WSACleanup();
  return 0;
}

int main(int argc, char** argv) {
  SERVICE_TABLE_ENTRYW svcTable[] = {
      {const_cast<LPWSTR>(kManagerServiceName), manager_service_main},
      {nullptr, nullptr}};
  if (!StartServiceCtrlDispatcherW(svcTable)) {
    const DWORD err = GetLastError();
    if (err != ERROR_FAILED_SERVICE_CONTROLLER_CONNECT) {
      return 1;
    }
  } else {
    return 0;
  }

  uint16_t port = 8443;
  std::string bindAddr = "0.0.0.0";
  std::string apiKey;
  std::string dataDir;
  std::string certFile;
  std::string certKeyFile;
  std::string certPassword;
  bool noTls = false;
  bool selfTestJsonKeys = false;

  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    auto need = [&](const char* name) -> std::string {
      if (i + 1 >= argc) {
        std::cerr << "ERROR: " << name << " requires a value.\n";
        exit(2);
      }
      return argv[++i];
    };

    if (arg == "--port") {
      port = (uint16_t)std::stoul(need("--port"));
    } else if (arg == "--bind") {
      bindAddr = need("--bind");
    } else if (arg == "--api-key") {
      apiKey = need("--api-key");
    } else if (arg == "--data-dir") {
      dataDir = need("--data-dir");
    } else if (arg == "--cert") {
      certFile = need("--cert");
    } else if (arg == "--cert-key") {
      certKeyFile = need("--cert-key");
    } else if (arg == "--cert-password") {
      certPassword = need("--cert-password");
    } else if (arg == "--no-tls") {
      noTls = true;
    } else if (arg == "--self-test-json-keys") {
      selfTestJsonKeys = true;
    } else if (arg == "--help" || arg == "-h" || arg == "/?") {
      print_help();
      return 0;
    } else {
      std::cerr << "Unknown argument: " << arg << "\n";
      print_help();
      return 1;
    }
  }

  console_init_styles();
  if (selfTestJsonKeys) {
    return run_json_body_has_key_string_self_test() ? 0 : 1;
  }

  ManagerRunOptions opt;
  opt.port = port;
  opt.bindAddr = bindAddr;
  opt.apiKey = apiKey;
  opt.dataDir = dataDir.empty() ? fs::current_path() / "bsafe-server-data" : fs::path(dataDir);
  opt.certFile = certFile;
  opt.certKeyFile = certKeyFile;
  opt.certPassword = certPassword;
  opt.noTls = noTls;
  opt.service_mode = false;

  return run_manager_server(opt);
}
