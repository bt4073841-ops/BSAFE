#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif

#ifndef _WIN32_DCOM
#define _WIN32_DCOM
#endif

#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

// Shared error message for commands that require --repo (avoids string duplication).
extern const char kRepoRequiredMsg[];
// Log/stderr text when user passes a literal --password (shared across commands).
extern const char kPasswordCliWarn[];

extern std::atomic<bool> g_cancel;

// Install Ctrl+C / console close handler that sets g_cancel.
void InstallConsoleCancelHandler();

std::wstring winerr(DWORD e);
std::string  narrow(const std::wstring& w);
std::wstring widen(const std::string& s);

std::wstring iso_utc_now();
// NetBIOS computer name. Used for human-friendly labels and report display.
std::wstring get_machine_name();
// SECURITY (D6): canonical agent identity sent on the wire to the manager
// (X-Machine header, "machine" JSON field). Reads the DPAPI-protected GUID
// from HKLM\SOFTWARE\bsafe\Config\MachineIdProtected (written by the service),
// then MachineIdPlain if DPAPI decrypt fails. NetBIOS fallback applies only
// when no stable id exists yet (fresh install before first service start).
// Returns empty when MachineIdProtected exists but cannot be read; callers must
// skip manager pushes until the service has established identity.
std::string get_stable_machine_id();

// True when running inside WinPE (HKLM\...\Control\MiniNT exists).
bool running_on_winpe();

void ensure_dir(const fs::path& p);
void ensure_parent_dir(const fs::path& p);

// \\.\PhysicalDriveN after normalization (accepts \\?\, messy slashes, mistaken .img/.vhdx from path APIs).
bool IsPhysicalDriveDevicePath(const std::wstring& path);
// Canonicalize bare-metal disk targets to \\.\PhysicalDriveN; strips mistaken image extensions.
std::wstring StripDiskImageSuffixIfPhysicalDrive(std::wstring path);

// UNC path helpers (for credential lookup and connect).
bool IsUncPath(const std::wstring& path);
// UNC paths or repos on a mapped network drive (Z:\... backed by \\server\share).
bool IsRemoteRepoPath(const std::wstring& path);
// \\server\share for UNC repos, or the UNC target of a mapped drive letter. Empty if local.
std::wstring RepoShareRoot(const std::wstring& path);
// Normalize UNC to exactly two leading backslashes (\\\\server -> \\server). No-op for non-UNC.
std::string NormalizeUncPath(const std::string& path);
std::wstring NormalizeUncPath(const std::wstring& path);
std::wstring UncShareRoot(const std::wstring& uncPath);  // returns \\server\share or empty if not UNC
// For WNetAddConnection2: ".\Username" or "Username" (no backslash) -> "ServerName\Username"; "DOMAIN\user" unchanged.
std::wstring UncUserNameForWNet(const std::wstring& shareRoot, const std::wstring& user);

uint64_t parse_u64(const std::wstring& s);
// Parse size with optional K/M/G/T suffix (e.g. "100G", "512M"). Throws on invalid.
uint64_t parse_size_bytes(const std::wstring& s);

// Audit W5.6: minimal JSON-aware string-field readers for our manifest/disk
// manifest formats. These understand JSON escapes (\\", \\\\, \\/, \\n, \\r,
// \\t, \\b, \\f, \\uXXXX) so escaped quotes inside values do not truncate the
// returned string the way the previous regex-based scrapers did. They look
// for `"key":"value"` pairs anywhere in the text (whitespace-insensitive
// around `:` and around the key) and ignore matches that occur inside other
// JSON string values. Use these instead of std::regex when you need to read
// fields out of bsm/bdm files that may contain user-controlled paths or
// labels with embedded quotes / backslashes.
//
// JsonStringFindFirst returns the first matching value (or "" if not found).
// JsonStringFindAll returns every matching value in document order.
std::string JsonStringFindFirst(const std::string& text, const std::string& key);
std::vector<std::string> JsonStringFindAll(const std::string& text, const std::string& key);

// RAII for HANDLE
struct UniqueHandle {
  HANDLE h = INVALID_HANDLE_VALUE;
  UniqueHandle() = default;
  explicit UniqueHandle(HANDLE hh) : h(hh) {}
  ~UniqueHandle();

  UniqueHandle(const UniqueHandle&) = delete;
  UniqueHandle& operator=(const UniqueHandle&) = delete;

  UniqueHandle(UniqueHandle&& o) noexcept;
  UniqueHandle& operator=(UniqueHandle&& o) noexcept;

  void reset(HANDLE nh = INVALID_HANDLE_VALUE);
  HANDLE get() const;
  HANDLE release();
  explicit operator bool() const;
};

uint64_t file_size_bytes(HANDLE h);

void write_all(HANDLE h, const void* data, size_t len);
void read_all(HANDLE h, void* data, size_t len); // exact or throw
// Single ReadFile with transient network/share retries. On success, gotOut is bytes read (0 = EOF).
void read_file_once_or_eof(HANDLE h, void* buf, DWORD requestSize, DWORD& gotOut);
void flush_handle(HANDLE h);

// ---------------------------------------------------------------------------
// Phase 1 + Phase 3: I/O diagnostic context and typed SMB-drop exception.
//
// Callers that own long-lived handles (PackStore, AtomicManifest, RepoLock
// heartbeat) push a short tag describing the handle into IoContext before
// issuing writes/flushes; the retry helpers include the tag in every WARN
// log line so we can tell pack vs index vs manifest failures apart in the
// run report. The tag is also embedded in SmbHandleDeadError messages so
// the writer-thread recovery path can decide how to rewind.
//
// SmbHandleDeadError is thrown only after the per-handle retry budget is
// exhausted and the failing error is one of the "session/handle is dead"
// codes (ERROR_UNEXP_NET_ERR / ERROR_NETWORK_NAME_DELETED). Plain transient
// timeouts continue to surface as runtime_error so existing callers see no
// behavior change.
class SmbHandleDeadError : public std::runtime_error {
public:
  SmbHandleDeadError(DWORD winerr, const std::string& message)
      : std::runtime_error(message), winerr_(winerr) {}
  DWORD winerr() const noexcept { return winerr_; }
private:
  DWORD winerr_;
};

// RAII helper. Pushes a tag onto the thread-local IO context stack; the
// retry helpers consult the top tag for log lines and for the message on
// SmbHandleDeadError. Tags are short and printable, e.g. "pack#42:UNC".
class IoContext {
public:
  explicit IoContext(std::string tag);
  ~IoContext();
  IoContext(const IoContext&) = delete;
  IoContext& operator=(const IoContext&) = delete;
private:
  bool pushed_;
};

void set_file_size(HANDLE h, uint64_t size);

bool file_exists(const fs::path& p);

// True for per-partition .bsm filenames written during disk backup (repo/manifests); not standalone restore points.
bool IsDiskInternalBsmFilename(const std::wstring& filename);

// Minimal COM smart pointer (RAII)
template <typename T>
class ComPtr {
public:
  ComPtr() = default;
  ComPtr(const ComPtr&) = delete;
  ComPtr& operator=(const ComPtr&) = delete;
  ~ComPtr() { reset(); }

  T* get() const { return p_; }
  T** put() { reset(); return &p_; }
  T* operator->() const { return p_; }
  explicit operator bool() const { return p_ != nullptr; }

  void reset(T* p = nullptr) {
    if (p_) { p_->Release(); }
    p_ = p;
  }
  T* detach() {
    T* out = p_;
    p_ = nullptr;
    return out;
  }

private:
  T* p_ = nullptr;
};
