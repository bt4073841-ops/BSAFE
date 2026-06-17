#include "bsafe_common.h"
#include "bsafe_log.h"

#include <windows.h>
#include <winnetwk.h>

#include <chrono>
#include <cwchar>
#include <mutex>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <vector>

const char kRepoRequiredMsg[] = "--repo is required";
const char kPasswordCliWarn[] =
  "WARNING: Literal --password on the command line is visible to other users "
  "(process list, shell history). Use env:VAR, file:path, or stdin.";

std::atomic<bool> g_cancel{false};

static BOOL WINAPI bsafe_console_ctrl(DWORD type) {
  switch (type) {
    case CTRL_C_EVENT:
    case CTRL_BREAK_EVENT:
    case CTRL_CLOSE_EVENT:
    case CTRL_LOGOFF_EVENT:
    case CTRL_SHUTDOWN_EVENT:
      g_cancel.store(true);
      return TRUE;
    default:
      return FALSE;
  }
}

void InstallConsoleCancelHandler() {
  SetConsoleCtrlHandler(bsafe_console_ctrl, TRUE);
}

std::wstring winerr(DWORD e) {
  wchar_t* buf = nullptr;
  FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                 nullptr, e, 0, (LPWSTR)&buf, 0, nullptr);
  std::wstring msg = buf ? buf : L"";
  if (buf) LocalFree(buf);
  return msg;
}

std::string narrow(const std::wstring& w) {
  if (w.empty()) return "";
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  std::string s((size_t)n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
  return s;
}

std::wstring widen(const std::string& s) {
  if (s.empty()) return L"";
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
  if (n <= 0) return L"";  // error or empty result; avoid (size_t)n overflow
  std::wstring w((size_t)n, L'\0');
  if (MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n) == 0)
    return L"";
  return w;
}

std::wstring iso_utc_now() {
  using namespace std::chrono;
  auto now = system_clock::now();
  std::time_t t = system_clock::to_time_t(now);
  std::tm tm{};
  gmtime_s(&tm, &t);
  wchar_t b[64];
  swprintf_s(b, L"%04d-%02d-%02dT%02d-%02d-%02dZ",
             tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
             tm.tm_hour, tm.tm_min, tm.tm_sec);
  return b;
}

std::wstring get_machine_name() {
  wchar_t buf[MAX_COMPUTERNAME_LENGTH + 1];
  DWORD sz = (DWORD)std::size(buf);
  if (!GetComputerNameW(buf, &sz)) return L"unknown";
  return std::wstring(buf, sz);
}

// ---------------------------------------------------------------------------
// SECURITY (D6): stable machine identity (DPAPI-protected GUID).
// The service generates and writes MachineIdProtected on first start; here we
// only need to read and decrypt so the bsafe.exe CLI uses the same identifier
// for any /api/* call it makes. Plaintext fallback (MachineIdPlain) supports
// installs where DPAPI is unavailable.
// ---------------------------------------------------------------------------
#include <wincrypt.h>
#pragma comment(lib, "crypt32.lib")

namespace {
std::vector<uint8_t> b64_decode(const std::string& s) {
  static int8_t inv[256];
  static bool initd = false;
  if (!initd) {
    for (int i = 0; i < 256; ++i) inv[i] = -1;
    const char* tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (int i = 0; i < 64; ++i) inv[(unsigned char)tbl[i]] = (int8_t)i;
    initd = true;
  }
  std::vector<uint8_t> out;
  uint32_t buf = 0; int bits = 0;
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
std::string read_reg_sz(const wchar_t* name) {
  HKEY h = nullptr;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", 0, KEY_READ, &h) != ERROR_SUCCESS) return {};
  wchar_t buf[2048] = {}; DWORD type = 0, cb = sizeof(buf);
  std::string out;
  if (RegQueryValueExW(h, name, nullptr, &type, (BYTE*)buf, &cb) == ERROR_SUCCESS &&
      (type == REG_SZ || type == REG_EXPAND_SZ)) {
    out = narrow(std::wstring(buf));
  }
  RegCloseKey(h);
  return out;
}
bool looks_uuid(const std::string& s) {
  if (s.size() != 36) return false;
  for (size_t i = 0; i < s.size(); ++i) {
    char c = s[i];
    if (i == 8 || i == 13 || i == 18 || i == 23) { if (c != '-') return false; }
    else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  }
  return true;
}
}  // namespace

bool running_on_winpe() {
  HKEY h = nullptr;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                    L"SYSTEM\\CurrentControlSet\\Control\\MiniNT",
                    0, KEY_READ, &h) == ERROR_SUCCESS) {
    RegCloseKey(h);
    return true;
  }
  return false;
}

std::string get_stable_machine_id() {
  static std::mutex mtx;
  static std::string cached;
  std::lock_guard<std::mutex> lock(mtx);
  if (!cached.empty()) return cached;

  const std::string protectedB64 = read_reg_sz(L"MachineIdProtected");
  if (!protectedB64.empty()) {
    std::vector<uint8_t> raw = b64_decode(protectedB64);
    if (!raw.empty()) {
      DATA_BLOB in{}; in.pbData = raw.data(); in.cbData = (DWORD)raw.size();
      DATA_BLOB out{};
      if (CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr,
                             CRYPTPROTECT_LOCAL_MACHINE, &out)) {
        std::string p((char*)out.pbData, out.cbData);
        LocalFree(out.pbData);
        if (looks_uuid(p)) { cached = p; return cached; }
      }
    }
    Log::Warn("machine-id",
              "MachineIdProtected is present but could not be decrypted; not using NetBIOS fallback");
    const std::string plain = read_reg_sz(L"MachineIdPlain");
    if (looks_uuid(plain)) { cached = plain; return cached; }
    return cached;
  }
  const std::string plain = read_reg_sz(L"MachineIdPlain");
  if (looks_uuid(plain)) { cached = plain; return cached; }
  cached = narrow(get_machine_name());
  return cached;
}

void ensure_dir(const fs::path& p) {
  std::error_code ec;
  fs::create_directories(p, ec);
  if (ec) throw std::runtime_error("create_directories failed: " + ec.message());
}
void ensure_parent_dir(const fs::path& p) {
  auto parent = p.parent_path();
  if (!parent.empty()) ensure_dir(parent);
}

bool IsUncPath(const std::wstring& path) {
  return path.size() >= 2 && path[0] == L'\\' && path[1] == L'\\';
}

static std::wstring drive_root_from_path(const std::wstring& path) {
  if (path.size() >= 2 && path[1] == L':') return path.substr(0, 2) + L"\\";
  return {};
}

bool IsRemoteRepoPath(const std::wstring& path) {
  if (IsUncPath(path)) return true;
  const std::wstring root = drive_root_from_path(path);
  if (root.empty()) return false;
  return GetDriveTypeW(root.c_str()) == DRIVE_REMOTE;
}

std::wstring RepoShareRoot(const std::wstring& path) {
  if (IsUncPath(path)) return UncShareRoot(path);
  const std::wstring root = drive_root_from_path(path);
  if (root.empty() || GetDriveTypeW(root.c_str()) != DRIVE_REMOTE) return {};
  wchar_t remote[1024]{};
  DWORD size = (DWORD)(sizeof(remote) / sizeof(remote[0]));
  const DWORD err = WNetGetConnectionW(root.c_str(), remote, &size);
  if (err != NO_ERROR || remote[0] == L'\0') return {};
  std::wstring s(remote);
  while (s.size() > 1 && (s.back() == L'\\' || s.back() == L'/')) s.pop_back();
  return s;
}

std::string NormalizeUncPath(const std::string& path) {
  if (path.size() < 2 || path[0] != '\\' || path[1] != '\\') return path;
  size_t i = 2;
  while (i < path.size() && path[i] == '\\') ++i;
  return "\\\\" + path.substr(i);
}

std::wstring NormalizeUncPath(const std::wstring& path) {
  if (path.size() < 2 || path[0] != L'\\' || path[1] != L'\\') return path;
  size_t i = 2;
  while (i < path.size() && path[i] == L'\\') ++i;
  return L"\\\\" + path.substr(i);
}

std::wstring UncShareRoot(const std::wstring& uncPath) {
  if (!IsUncPath(uncPath)) return {};
  size_t slash = uncPath.find(L'\\', 2);
  if (slash == std::wstring::npos) return uncPath;
  size_t second = uncPath.find(L'\\', slash + 1);
  if (second == std::wstring::npos) return uncPath;
  return uncPath.substr(0, second);
}

std::wstring UncUserNameForWNet(const std::wstring& shareRoot, const std::wstring& user) {
  if (user.empty()) return user;
  size_t slash = shareRoot.find(L'\\', 2);
  if (slash == std::wstring::npos || slash <= 2) return user;
  std::wstring server = shareRoot.substr(2, slash - 2);
  std::wstring namePart;
  if (user.size() >= 2 && user[0] == L'.' && user[1] == L'\\')
    namePart = user.substr(2);  // ".\Admin" -> "Admin"
  else if (user.find(L'\\') == std::wstring::npos)
    namePart = user;  // "Admin" (no backslash) -> treat as local on remote server
  else
    return user;  // "DOMAIN\user" -> use as-is
  if (namePart.empty()) return user;
  return server + L"\\" + namePart;
}

namespace {

// True if the path ends with \PhysicalDriveN (case-insensitive), N decimal digits, with a device-ish char before \.
// Avoids false positives like D:\myPhysicalDrive0 (no backslash before PhysicalDrive).
bool PathEndsWithPhysicalDriveIndex(const std::wstring& p) {
  std::wstring low = p;
  for (auto& c : low)
    if (c >= L'A' && c <= L'Z') c = (wchar_t)(c - L'A' + L'a');
  const wchar_t needle[] = L"\\physicaldrive";
  const size_t nl = (sizeof(needle) / sizeof(needle[0])) - 1;
  const auto pos = low.rfind(needle);
  if (pos == std::wstring::npos) return false;
  if (pos > 0) {
    const wchar_t prev = low[pos - 1];
    if (prev != L'\\' && prev != L'/' && prev != L'.' && prev != L'?') return false;
  }
  const size_t after = pos + nl;
  if (after >= p.size()) return false;
  for (size_t i = after; i < p.size(); ++i) {
    if (p[i] < L'0' || p[i] > L'9') return false;
  }
  return true;
}

// Strips mistaken .img/.vhdx/.vhd, then rewrites to \\.\PhysicalDriveN (Win32 device path).
std::wstring CanonicalPhysicalDriveRawOut(std::wstring p) {
  for (auto& c : p)
    if (c == L'/') c = L'\\';
  for (;;) {
    bool changed = false;
    static const wchar_t* kSfx[] = {L".img", L".vhdx", L".vhd"};
    for (const wchar_t* ext : kSfx) {
      const size_t n = std::wcslen(ext);
      if (p.size() <= n || _wcsicmp(p.c_str() + p.size() - n, ext) != 0) continue;
      std::wstring base = p.substr(0, p.size() - n);
      if (PathEndsWithPhysicalDriveIndex(base)) {
        p = std::move(base);
        changed = true;
        break;
      }
    }
    if (!changed) break;
  }
  if (!PathEndsWithPhysicalDriveIndex(p)) return p;
  std::wstring low = p;
  for (auto& c : low)
    if (c >= L'A' && c <= L'Z') c = (wchar_t)(c - L'A' + L'a');
  const wchar_t needle[] = L"\\physicaldrive";
  const size_t nl = (sizeof(needle) / sizeof(needle[0])) - 1;
  const size_t pos = low.rfind(needle);
  return std::wstring(L"\\\\.\\PhysicalDrive") + p.substr(pos + nl);
}

} // namespace

bool IsPhysicalDriveDevicePath(const std::wstring& path) {
  const std::wstring c = CanonicalPhysicalDriveRawOut(path);
  const wchar_t pfx[] = L"\\\\.\\physicaldrive";
  const size_t ln = (sizeof(pfx) / sizeof(pfx[0])) - 1;
  if (c.size() <= ln) return false;
  std::wstring low = c;
  for (auto& w : low)
    if (w >= L'A' && w <= L'Z') w = (wchar_t)(w - L'A' + L'a');
  if (low.compare(0, ln, pfx) != 0) return false;
  for (size_t i = ln; i < low.size(); ++i) {
    if (low[i] < L'0' || low[i] > L'9') return false;
  }
  return true;
}

std::wstring StripDiskImageSuffixIfPhysicalDrive(std::wstring path) {
  return CanonicalPhysicalDriveRawOut(std::move(path));
}

uint64_t parse_u64(const std::wstring& s) {
  try {
    size_t idx = 0;
    unsigned long long v = std::stoull(s, &idx, 10);
    if (idx != s.size()) throw std::runtime_error("bad number");
    return (uint64_t)v;
  } catch (...) {
    throw std::runtime_error("Invalid numeric value: " + narrow(s));
  }
}

uint64_t parse_size_bytes(const std::wstring& s) {
  if (s.empty()) throw std::runtime_error("Empty size value");
  size_t idx = 0;
  while (idx < s.size() && (s[idx] == L' ' || s[idx] == L'\t')) ++idx;
  size_t start = idx;
  while (idx < s.size() && s[idx] >= L'0' && s[idx] <= L'9') ++idx;
  if (idx == start) throw std::runtime_error("Invalid size: " + narrow(s));
  unsigned long long v = std::stoull(s.substr(start, idx - start), nullptr, 10);
  while (idx < s.size() && (s[idx] == L' ' || s[idx] == L'\t')) ++idx;
  uint64_t mult = 1;
  if (idx < s.size()) {
    wchar_t c = s[idx];
    if (c >= L'a') c -= (wchar_t)(L'a' - L'A');
    if (c == L'K') mult = 1024ull;
    else if (c == L'M') mult = 1024ull * 1024ull;
    else if (c == L'G') mult = 1024ull * 1024ull * 1024ull;
    else if (c == L'T') mult = 1024ull * 1024ull * 1024ull * 1024ull;
    else throw std::runtime_error("Invalid size suffix (use K/M/G/T): " + narrow(s));
    ++idx;
  }
  if (idx != s.size()) throw std::runtime_error("Invalid size: " + narrow(s));
  if (v > (UINT64_MAX / mult)) throw std::runtime_error("Size overflow: " + narrow(s));
  return (uint64_t)v * mult;
}

UniqueHandle::~UniqueHandle() { reset(); }
UniqueHandle::UniqueHandle(UniqueHandle&& o) noexcept : h(o.h) { o.h = INVALID_HANDLE_VALUE; }
UniqueHandle& UniqueHandle::operator=(UniqueHandle&& o) noexcept {
  if (this != &o) {
    reset();
    h = o.h;
    o.h = INVALID_HANDLE_VALUE;
  }
  return *this;
}
void UniqueHandle::reset(HANDLE nh) {
  if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
  h = nh;
}
HANDLE UniqueHandle::get() const { return h; }
UniqueHandle::operator bool() const { return h != INVALID_HANDLE_VALUE; }

// Retry policy for network/share I/O (transient errors). Same pattern as rescue reads.
//
// Phase 2 (W12.2): the attempt budget is now UNC-aware and operator-tunable
// via the BSAFE_IO_RETRY_MINUTES environment variable. The previous fixed
// ~4 minute budget killed a 12 hour SMB backup outright on a single brief
// session drop; with the new defaults a transient ~30 min NAS hiccup is
// tolerated on UNC paths while local I/O retries still cap quickly.
namespace {
constexpr int kIoRetryAttemptsLocal = 10;      // 10 attempts = 9 retries (~4 min total backoff)
constexpr int kIoRetryAttemptsUncDefault = 60; // ~30 min total at 30s cap
constexpr unsigned kIoRetryDelayMs = 2000;
constexpr unsigned kIoRetryMaxDelayMs = 30000;
constexpr unsigned kIoRetryBackoff = 2;
constexpr unsigned kShareProbeEveryAttempts = 4; // probe share-root every N attempts during retries

inline bool is_retryable_io_error(DWORD e) {
  switch (e) {
    case 29:   // ERROR_WRITE_FAULT
    case 30:   // ERROR_READ_FAULT
    case 31:   // ERROR_GEN_FAILURE
    case 54:   // ERROR_NETWORK_BUSY
    case 59:   // ERROR_UNEXP_NET_ERR - "An unexpected network error occurred"
    case 64:   // ERROR_NETWORK_NAME_DELETED
    case 121:  // ERROR_SEM_TIMEOUT
    case 170:  // ERROR_BUSY
    case 1222: // ERROR_NO_NETWORK
    case 1231: // ERROR_NETWORK_UNREACHABLE
    case 1236: // ERROR_CONNECTION_ABORTED
    case 1240: // ERROR_CANNOT_CONNECT
    case 1241: // ERROR_CONNECTION_REFUSED
      return true;
    default:
      return false;
  }
}

// Phase 3: errors that mean the FILE HANDLE itself is now dead (SMB session
// torn down or share unmounted). Retrying on the same handle will never
// recover; the caller must close+reopen to make progress. Other retryable
// errors are typically transient blips where the same handle can be reused.
inline bool is_smb_handle_dead_error(DWORD e) {
  switch (e) {
    case 59:   // ERROR_UNEXP_NET_ERR
    case 64:   // ERROR_NETWORK_NAME_DELETED
    case 1236: // ERROR_CONNECTION_ABORTED
      return true;
    default:
      return false;
  }
}

void sleep_backoff(int attempt) {
  unsigned ms = kIoRetryDelayMs;
  for (int i = 0; i < attempt && ms < kIoRetryMaxDelayMs; ++i)
    ms = (ms * kIoRetryBackoff <= kIoRetryMaxDelayMs) ? (ms * kIoRetryBackoff) : kIoRetryMaxDelayMs;
  std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

// Phase 1 + Phase 3: thread-local IO context stack. Set by PackStore /
// AtomicManifest / RepoLock so the retry logger and the typed
// SmbHandleDeadError message can name the failing handle.
//
// Stored as a vector so nested contexts (e.g. pack-write inside a recovery
// reopen) compose; the topmost tag is what gets reported.
thread_local std::vector<std::string> tls_io_context;

const char* current_io_context_or_default() {
  if (tls_io_context.empty()) return "io";
  return tls_io_context.back().c_str();
}

// Phase 2: BSAFE_IO_RETRY_MINUTES overrides the per-handle budget. Cached so
// we don't hit getenv on every IO retry attempt.
unsigned io_retry_attempts_for_path() {
  static int cached = -1;
  if (cached >= 0) return (unsigned)cached;
  unsigned attempts = kIoRetryAttemptsUncDefault;
  size_t needed = 0;
  if (getenv_s(&needed, nullptr, 0, "BSAFE_IO_RETRY_MINUTES") == 0 && needed > 0 && needed < 16) {
    std::string buf(needed, '\0');
    if (getenv_s(&needed, buf.data(), buf.size(), "BSAFE_IO_RETRY_MINUTES") == 0) {
      try {
        long minutes = std::stol(buf.c_str());
        if (minutes < 1) minutes = 1;
        if (minutes > 24 * 60) minutes = 24 * 60;
        // Each attempt sleeps up to kIoRetryMaxDelayMs (30s); two attempts/min.
        attempts = (unsigned)(minutes * 60 * 1000 / kIoRetryMaxDelayMs);
        if (attempts < 4) attempts = 4;
      } catch (...) {}
    }
  }
  cached = (int)attempts;
  return attempts;
}

// Phase 2: when the IO context tag carries a "@\\server\share" suffix the
// retry loop periodically probes the share to give the operator a clear
// signal in the log: "share probe ok / failed". Pure diagnostic, no
// behavior change to the retry budget itself.
void maybe_probe_share_root(int attempt) {
  if (tls_io_context.empty()) return;
  const std::string& tag = tls_io_context.back();
  auto pos = tag.find("@\\\\");
  if (pos == std::string::npos) return;
  if (attempt == 0 || (attempt % kShareProbeEveryAttempts) != 0) return;
  std::string share = tag.substr(pos + 1);
  std::wstring shareW = widen(share);
  WIN32_FILE_ATTRIBUTE_DATA fa{};
  if (GetFileAttributesExW(shareW.c_str(), GetFileExInfoStandard, &fa)) {
    Log::Info(current_io_context_or_default(),
              "share probe ok " + share + " attempt=" + std::to_string(attempt));
  } else {
    DWORD pe = GetLastError();
    Log::Info(current_io_context_or_default(),
              "share probe failed " + share + " err=" + std::to_string(pe) +
              " attempt=" + std::to_string(attempt));
  }
}
}  // namespace

IoContext::IoContext(std::string tag) : pushed_(false) {
  if (!tag.empty()) {
    tls_io_context.push_back(std::move(tag));
    pushed_ = true;
  }
}
IoContext::~IoContext() {
  if (pushed_ && !tls_io_context.empty()) tls_io_context.pop_back();
}

uint64_t file_size_bytes(HANDLE h) {
  LARGE_INTEGER li{};
  int attempt = 0;
  const unsigned budget = io_retry_attempts_for_path();
  for (;;) {
    if (GetFileSizeEx(h, &li))
      return (uint64_t)li.QuadPart;
    DWORD e = GetLastError();
    if (!is_retryable_io_error(e) || (unsigned)attempt + 1 >= budget) {
      if (is_smb_handle_dead_error(e))
        throw SmbHandleDeadError(e, std::string("GetFileSizeEx failed [") + current_io_context_or_default() +
                                        "]: " + narrow(winerr(e)));
      throw std::runtime_error("GetFileSizeEx failed: " + narrow(winerr(e)));
    }
    maybe_probe_share_root(attempt);
    sleep_backoff(attempt);
    ++attempt;
  }
}

void write_all(HANDLE h, const void* data, size_t len) {
  const uint8_t* p = (const uint8_t*)data;
  size_t left = len;
  const unsigned budget = io_retry_attempts_for_path();
  const char* ctx = current_io_context_or_default();
  while (left > 0) {
    DWORD chunk = (left > (1u << 20)) ? (1u << 20) : (DWORD)left;
    DWORD written = 0;
    int attempt = 0;
    for (;;) {
      DWORD startTick = GetTickCount();
      BOOL ok = WriteFile(h, p, chunk, &written, nullptr);
      DWORD elapsed = GetTickCount() - startTick;
      if (elapsed > 10000) {
        Log::Warn(ctx, "WriteFile took " + std::to_string(elapsed) + "ms for " +
                  std::to_string(chunk) + " bytes (attempt " + std::to_string(attempt) + ")");
      }
      if (ok) {
        p += written;
        left -= written;
        break;
      }
      DWORD e = GetLastError();
      Log::Warn(ctx, "WriteFile failed err=" + std::to_string(e) + " (" + narrow(winerr(e)) +
                ") attempt " + std::to_string(attempt) + " chunk=" + std::to_string(chunk));
      if (!is_retryable_io_error(e) || (unsigned)attempt + 1 >= budget) {
        if (is_smb_handle_dead_error(e))
          throw SmbHandleDeadError(e, std::string("WriteFile failed [") + ctx + "]: " + narrow(winerr(e)));
        throw std::runtime_error("WriteFile failed: " + narrow(winerr(e)));
      }
      maybe_probe_share_root(attempt);
      sleep_backoff(attempt);
      ++attempt;
    }
  }
}

void read_all(HANDLE h, void* data, size_t len) {
  uint8_t* p = (uint8_t*)data;
  size_t left = len;
  const unsigned budget = io_retry_attempts_for_path();
  const char* ctx = current_io_context_or_default();
  while (left > 0) {
    DWORD chunk = (left > (1u << 20)) ? (1u << 20) : (DWORD)left;
    DWORD got = 0;
    int attempt = 0;
    for (;;) {
      if (ReadFile(h, p, chunk, &got, nullptr)) {
        if (got == 0)
          throw std::runtime_error("Unexpected EOF while reading");
        break;
      }
      DWORD e = GetLastError();
      if (!is_retryable_io_error(e) || (unsigned)attempt + 1 >= budget) {
        if (is_smb_handle_dead_error(e))
          throw SmbHandleDeadError(e, std::string("ReadFile failed [") + ctx + "]: " + narrow(winerr(e)));
        throw std::runtime_error("ReadFile failed: " + narrow(winerr(e)));
      }
      maybe_probe_share_root(attempt);
      sleep_backoff(attempt);
      ++attempt;
    }
    p += got;
    left -= got;
  }
}

void read_file_once_or_eof(HANDLE h, void* buf, DWORD requestSize, DWORD& gotOut) {
  int attempt = 0;
  const unsigned budget = io_retry_attempts_for_path();
  const char* ctx = current_io_context_or_default();
  for (;;) {
    if (ReadFile(h, buf, requestSize, &gotOut, nullptr))
      return;
    DWORD e = GetLastError();
    if (!is_retryable_io_error(e) || (unsigned)attempt + 1 >= budget) {
      if (is_smb_handle_dead_error(e))
        throw SmbHandleDeadError(e, std::string("ReadFile failed [") + ctx + "]: " + narrow(winerr(e)));
      throw std::runtime_error("ReadFile failed: " + narrow(winerr(e)));
    }
    maybe_probe_share_root(attempt);
    sleep_backoff(attempt);
    ++attempt;
  }
}

void flush_handle(HANDLE h) {
  int attempt = 0;
  const unsigned budget = io_retry_attempts_for_path();
  const char* ctx = current_io_context_or_default();
  for (;;) {
    DWORD startTick = GetTickCount();
    BOOL ok = FlushFileBuffers(h);
    DWORD elapsed = GetTickCount() - startTick;
    if (elapsed > 10000) {
      Log::Warn(ctx, "FlushFileBuffers took " + std::to_string(elapsed) + "ms (attempt " + std::to_string(attempt) + ")");
    }
    if (ok)
      return;
    DWORD e = GetLastError();
    Log::Warn(ctx, "FlushFileBuffers failed err=" + std::to_string(e) + " (" + narrow(winerr(e)) +
              ") attempt " + std::to_string(attempt));
    if (!is_retryable_io_error(e) || (unsigned)attempt + 1 >= budget) {
      if (is_smb_handle_dead_error(e))
        throw SmbHandleDeadError(e, std::string("FlushFileBuffers failed [") + ctx + "]: " + narrow(winerr(e)));
      throw std::runtime_error("FlushFileBuffers failed: " + narrow(winerr(e)));
    }
    maybe_probe_share_root(attempt);
    sleep_backoff(attempt);
    ++attempt;
  }
}

void set_file_size(HANDLE h, uint64_t size) {
  LARGE_INTEGER li{};
  li.QuadPart = (LONGLONG)size;
  if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN)) {
    DWORD e = GetLastError();
    throw std::runtime_error("SetFilePointerEx failed: " + narrow(winerr(e)));
  }
  if (!SetEndOfFile(h)) {
    DWORD e = GetLastError();
    throw std::runtime_error("SetEndOfFile failed: " + narrow(winerr(e)));
  }
  li.QuadPart = 0;
  if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN)) {
    DWORD e = GetLastError();
    throw std::runtime_error("SetFilePointerEx failed: " + narrow(winerr(e)));
  }
}

bool file_exists(const fs::path& p) {
  std::error_code ec;
  return fs::exists(p, ec) && !ec;
}

bool IsDiskInternalBsmFilename(const std::wstring& filename) {
  if (filename.size() < 12) return false;
  const wchar_t* s = filename.c_str();
  const size_t n = filename.size();
  if (n < 4 || _wcsicmp(s + n - 4, L".bsm") != 0) return false;
  static const std::wregex re(LR"(-disk\d+-(?:meta-|part\d+-))", std::regex_constants::icase);
  return std::regex_search(filename, re);
}

HANDLE UniqueHandle::release() {
  HANDLE out = h;
  h = INVALID_HANDLE_VALUE;
  return out;
}

// =============================================================================
// JSON-aware string field readers (Audit W5.6).
// =============================================================================
//
// We deliberately implement a small, focused parser instead of pulling in a
// full JSON library: BSAFE manifests are line-oriented and we only need to
// look up named string fields safely. The parser:
//   * walks the text and tracks whether it is inside a JSON string value;
//   * inside a string, honours \\, \", \/, \b, \f, \n, \r, \t and \uXXXX so it
//     never mistakes an escaped quote for a string terminator (which is the
//     bug the regex-based scanner had);
//   * outside a string, recognises `"key"` followed by a colon (with optional
//     whitespace) as a candidate; the next token must be `"…"` to be a match.
// It does NOT validate full JSON shape; it is a pragmatic key-finder hardened
// against the failure modes the audit called out.

namespace {

// Decode one JSON string starting at text[pos], where text[pos] == '"'.
// On success returns the decoded value and advances pos to the character
// AFTER the closing quote. On failure (unterminated string, bad escape)
// returns false and leaves pos unspecified.
bool decode_json_string(const std::string& text, size_t& pos, std::string& out) {
  if (pos >= text.size() || text[pos] != '"') return false;
  ++pos;
  out.clear();
  while (pos < text.size()) {
    char c = text[pos++];
    if (c == '"') return true;
    if (c != '\\') {
      out.push_back(c);
      continue;
    }
    if (pos >= text.size()) return false;
    char esc = text[pos++];
    switch (esc) {
      case '"': out.push_back('"'); break;
      case '\\': out.push_back('\\'); break;
      case '/': out.push_back('/'); break;
      case 'b': out.push_back('\b'); break;
      case 'f': out.push_back('\f'); break;
      case 'n': out.push_back('\n'); break;
      case 'r': out.push_back('\r'); break;
      case 't': out.push_back('\t'); break;
      case 'u': {
        if (pos + 4 > text.size()) return false;
        unsigned cp = 0;
        for (int i = 0; i < 4; ++i) {
          char hx = text[pos++];
          unsigned v;
          if (hx >= '0' && hx <= '9') v = (unsigned)(hx - '0');
          else if (hx >= 'a' && hx <= 'f') v = (unsigned)(10 + hx - 'a');
          else if (hx >= 'A' && hx <= 'F') v = (unsigned)(10 + hx - 'A');
          else return false;
          cp = (cp << 4) | v;
        }
        // Encode codepoint as UTF-8. Surrogate pairs aren't decoded here; we
        // emit the lone surrogate as 3-byte UTF-8 (lossy but consistent with
        // how std::regex would have behaved).
        if (cp < 0x80) {
          out.push_back((char)cp);
        } else if (cp < 0x800) {
          out.push_back((char)(0xC0 | (cp >> 6)));
          out.push_back((char)(0x80 | (cp & 0x3F)));
        } else {
          out.push_back((char)(0xE0 | (cp >> 12)));
          out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
          out.push_back((char)(0x80 | (cp & 0x3F)));
        }
        break;
      }
      default:
        // Unknown escape: keep both bytes verbatim so callers can spot it.
        out.push_back('\\');
        out.push_back(esc);
        break;
    }
  }
  return false;  // ran out of input before closing quote
}

// Scan past whitespace.
inline void skip_ws(const std::string& text, size_t& pos) {
  while (pos < text.size()) {
    char c = text[pos];
    if (c != ' ' && c != '\t' && c != '\r' && c != '\n') return;
    ++pos;
  }
}

// Visit every "key":"value" pair at the top level (i.e. NOT nested inside
// another string). Stops when `cb` returns false.
template <class Cb>
void visit_string_fields(const std::string& text, const std::string& key, Cb cb) {
  size_t pos = 0;
  while (pos < text.size()) {
    if (text[pos] != '"') { ++pos; continue; }
    size_t keyStart = pos;
    std::string parsedKey;
    if (!decode_json_string(text, pos, parsedKey)) {
      pos = keyStart + 1;
      continue;
    }
    skip_ws(text, pos);
    if (pos >= text.size() || text[pos] != ':') continue;
    ++pos;
    skip_ws(text, pos);
    if (pos >= text.size()) return;
    if (text[pos] != '"') continue;  // not a string-valued field; skip
    std::string parsedVal;
    size_t valStart = pos;
    if (!decode_json_string(text, pos, parsedVal)) {
      pos = valStart + 1;
      continue;
    }
    if (parsedKey == key) {
      if (!cb(parsedVal)) return;
    }
  }
}

}  // namespace

std::string JsonStringFindFirst(const std::string& text, const std::string& key) {
  std::string out;
  visit_string_fields(text, key, [&](const std::string& v) {
    out = v;
    return false;
  });
  return out;
}

std::vector<std::string> JsonStringFindAll(const std::string& text, const std::string& key) {
  std::vector<std::string> out;
  visit_string_fields(text, key, [&](const std::string& v) {
    out.push_back(v);
    return true;
  });
  return out;
}
