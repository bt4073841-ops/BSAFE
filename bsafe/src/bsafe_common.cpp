#include "bsafe_common.h"
#include "bsafe_log.h"

#include <chrono>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <thread>

const char kRepoRequiredMsg[] = "--repo is required";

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
namespace {
constexpr int kIoRetryAttempts = 10;      // 10 attempts = 9 retries (~4 min total backoff)
constexpr unsigned kIoRetryDelayMs = 2000;
constexpr unsigned kIoRetryMaxDelayMs = 30000;
constexpr unsigned kIoRetryBackoff = 2;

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

void sleep_backoff(int attempt) {
  unsigned ms = kIoRetryDelayMs;
  for (int i = 0; i < attempt && ms < kIoRetryMaxDelayMs; ++i)
    ms = (ms * kIoRetryBackoff <= kIoRetryMaxDelayMs) ? (ms * kIoRetryBackoff) : kIoRetryMaxDelayMs;
  std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}
}  // namespace

uint64_t file_size_bytes(HANDLE h) {
  LARGE_INTEGER li{};
  int attempt = 0;
  for (;;) {
    if (GetFileSizeEx(h, &li))
      return (uint64_t)li.QuadPart;
    DWORD e = GetLastError();
    if (!is_retryable_io_error(e) || attempt >= kIoRetryAttempts - 1)
      throw std::runtime_error("GetFileSizeEx failed: " + narrow(winerr(e)));
    sleep_backoff(attempt);
    ++attempt;
  }
}

void write_all(HANDLE h, const void* data, size_t len) {
  const uint8_t* p = (const uint8_t*)data;
  size_t left = len;
  while (left > 0) {
    DWORD chunk = (left > (1u << 20)) ? (1u << 20) : (DWORD)left;
    DWORD written = 0;
    int attempt = 0;
    for (;;) {
      DWORD startTick = GetTickCount();
      BOOL ok = WriteFile(h, p, chunk, &written, nullptr);
      DWORD elapsed = GetTickCount() - startTick;
      if (elapsed > 10000) {
        Log::Warn("io", "WriteFile took " + std::to_string(elapsed) + "ms for " +
                  std::to_string(chunk) + " bytes (attempt " + std::to_string(attempt) + ")");
      }
      if (ok) {
        p += written;
        left -= written;
        break;
      }
      DWORD e = GetLastError();
      Log::Warn("io", "WriteFile failed err=" + std::to_string(e) + " (" + narrow(winerr(e)) +
                ") attempt " + std::to_string(attempt) + " chunk=" + std::to_string(chunk));
      if (!is_retryable_io_error(e) || attempt >= kIoRetryAttempts - 1)
        throw std::runtime_error("WriteFile failed: " + narrow(winerr(e)));
      sleep_backoff(attempt);
      ++attempt;
    }
  }
}

void read_all(HANDLE h, void* data, size_t len) {
  uint8_t* p = (uint8_t*)data;
  size_t left = len;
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
      if (!is_retryable_io_error(e) || attempt >= kIoRetryAttempts - 1)
        throw std::runtime_error("ReadFile failed: " + narrow(winerr(e)));
      sleep_backoff(attempt);
      ++attempt;
    }
    p += got;
    left -= got;
  }
}

void flush_handle(HANDLE h) {
  int attempt = 0;
  for (;;) {
    DWORD startTick = GetTickCount();
    BOOL ok = FlushFileBuffers(h);
    DWORD elapsed = GetTickCount() - startTick;
    if (elapsed > 10000) {
      Log::Warn("io", "FlushFileBuffers took " + std::to_string(elapsed) + "ms (attempt " + std::to_string(attempt) + ")");
    }
    if (ok)
      return;
    DWORD e = GetLastError();
    Log::Warn("io", "FlushFileBuffers failed err=" + std::to_string(e) + " (" + narrow(winerr(e)) +
              ") attempt " + std::to_string(attempt));
    if (!is_retryable_io_error(e) || attempt >= kIoRetryAttempts - 1)
      throw std::runtime_error("FlushFileBuffers failed: " + narrow(winerr(e)));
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
