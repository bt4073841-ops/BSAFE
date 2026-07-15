#include "bsafe_repo.h"
#include "bsafe_compress.h"
#include "bsafe_format.h"
#include "bsafe_log.h"
#include "bsafe_machine_output.h"
#include "bsafe_manifest_chain.h"
#include "bsafe_recovery.h"

#include <array>
#include <atomic>
#include <functional>
#include <fstream>
#include <iostream>
#include <iterator>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <unordered_set>
#include <cstdlib>
#include <thread>
#include <chrono>
#include <system_error>

namespace {
constexpr uint8_t kRepoEncryptedVersion = 2;
constexpr uint64_t kLocalFlushIntervalBytes = 64ull * 1024ull * 1024ull;
constexpr uint64_t kUncFirstFlushIntervalBytes = 64ull * 1024ull * 1024ull;
constexpr uint64_t kUncFlushIntervalBytes = 256ull * 1024ull * 1024ull;

// Anti-thrash flush gating (see PackStore::Put). The byte thresholds above say
// "enough data has accumulated to be worth a durability flush". On a fast share
// that condition can be true every ~2s, which flushes far more often than
// durability requires and stalls the writer each time. So once the byte
// threshold is met we still wait at least kMinFlushIntervalMs between flushes,
// UNLESS kFlushHardCapBytes has accumulated, in which case we flush now to bound
// how much data a crash / SMB session drop would force us to re-write.
constexpr uint64_t kMinFlushIntervalMs = 5000;                       // >= 5s between flushes
constexpr uint64_t kFlushHardCapBytes = 1024ull * 1024ull * 1024ull; // force flush at 1 GiB
const wchar_t* kRepoEncryptedName = L"repo.encrypted";

// Surfaces the "smb_flush" telemetry phase ONLY when a durability flush
// (FlushFileBuffers) actually blocks on a slow SMB/NAS share, then repeats
// roughly every 30s while it stays blocked.
//
// WHY THE GRACE PERIOD: on a healthy fast share the periodic pack/index flush
// completes in milliseconds and fires every flush interval (e.g. every 256 MiB,
// which at high throughput is every couple of seconds). If we emitted smb_flush
// on every flush, the UI phase label would rapidly flicker between "smb_flush"
// and the data phase (and the ETA would blink on/off) even though nothing is
// wrong. So we wait kVisibleAfterSec before the first emit: a normal fast flush
// finishes inside the grace window and is never shown, while a genuinely slow /
// stuck flush (the case the user actually needs to see, and that the service
// flush-phase watchdog cares about) still surfaces smb_flush and keeps emitting
// liveness heartbeats.
//
// On stop, if we ever emitted smb_flush we invoke onRestore so the UI returns
// to the data phase. If we never emitted (fast flush), we leave telemetry
// untouched so the data phase and its ETA are never disturbed.
class SmbFlushHeartbeat {
 public:
  static constexpr int kVisibleAfterSec = 4;

  SmbFlushHeartbeat(bool enabled, uint64_t bytes, uint64_t threshold,
                    std::function<void()> onRestore)
      : enabled_(enabled), onRestore_(std::move(onRestore)) {
    if (!enabled_) return;
    th_ = std::thread([this, bytes, threshold]() {
      // Grace window: a fast, healthy flush completes and stops us before this
      // elapses, so smb_flush is never emitted for it.
      for (int i = 0; i < kVisibleAfterSec; ++i) {
        if (done_.load(std::memory_order_relaxed)) return;
        std::this_thread::sleep_for(std::chrono::seconds(1));
      }
      emitted_.store(true, std::memory_order_relaxed);
      Machine::phase(true, "smb_flush", bytes, threshold);
      while (!done_.load(std::memory_order_relaxed)) {
        for (int i = 0; i < 30; ++i) {
          if (done_.load(std::memory_order_relaxed)) return;
          std::this_thread::sleep_for(std::chrono::seconds(1));
        }
        if (done_.load(std::memory_order_relaxed)) return;
        Machine::phase(true, "smb_flush", bytes, threshold);
      }
    });
  }
  ~SmbFlushHeartbeat() {
    done_.store(true);
    if (th_.joinable()) th_.join();
    // Only repaint the data phase if we actually showed smb_flush; otherwise
    // leave the current (data) phase and its ETA exactly as they were.
    if (emitted_.load(std::memory_order_relaxed) && onRestore_) onRestore_();
  }

 private:
  bool enabled_ = false;
  std::atomic<bool> done_{false};
  std::atomic<bool> emitted_{false};
  std::function<void()> onRestore_;
  std::thread th_;
};
} // namespace

static std::array<uint8_t,32> sha256_file(HANDLE h, uint64_t& outBytes);
static void finalize_pack_with_trailer(HANDLE hPack, uint32_t packId, uint64_t payloadBytes, const std::array<uint8_t,32>& payloadSha);

static uint32_t record_crc(const IndexRecord& rec) {
  return crc32(reinterpret_cast<const uint8_t*>(&rec), sizeof(IndexRecord) - sizeof(uint32_t));
}

static uint32_t record_v2_crc(const IndexRecordV2& rec) {
  return crc32(reinterpret_cast<const uint8_t*>(&rec), sizeof(IndexRecordV2) - sizeof(uint32_t));
}

static size_t hash_sha(const std::array<uint8_t,32>& b) noexcept {
  const uint64_t* p = reinterpret_cast<const uint64_t*>(b.data());
  uint64_t h = 1469598103934665603ull;
  for (int i = 0; i < 4; ++i) { h ^= p[i]; h *= 1099511628211ull; }
  return (size_t)h;
}

// --- Repo encryption marker (repo.encrypted v2: version 1 byte, salt 16 bytes, iterations u32) ---

static fs::path RepoEncryptedPath(const fs::path& repoRoot) {
  return RepoManifestsDir(repoRoot) / kRepoEncryptedName;
}

bool IsRepoEncrypted(const fs::path& repoRoot) {
  fs::path p = RepoEncryptedPath(repoRoot);
  std::error_code ec;
  return fs::is_regular_file(p, ec) && !ec;
}

bool RepoHasEncryptedChunksBestEffort(const fs::path& repoRoot) {
  try {
    fs::path indexPath = RepoIndexPath(repoRoot);
    UniqueHandle h(CreateFileW(indexPath.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!h) return false;

    DWORD got = 0;
    uint32_t fileMagic = 0;
    if (!ReadFile(h.get(), &fileMagic, sizeof(fileMagic), &got, nullptr) || got != sizeof(fileMagic)) return false;
    if (fileMagic != kIndexFileMagicV2) return false;

    uint32_t version = 0;
    if (!ReadFile(h.get(), &version, sizeof(version), &got, nullptr) || got != sizeof(version)) return false;

    // Scan a bounded number of records to keep status/restore fast even on huge repos.
    constexpr uint32_t kMaxScanRecords = 20000;
    for (uint32_t i = 0; i < kMaxScanRecords; ++i) {
      IndexRecordV2 rec{};
      if (!ReadFile(h.get(), &rec, sizeof(rec), &got, nullptr) || got != sizeof(rec)) break;
      if (rec.magic != kIndexMagic) break;
      if (record_v2_crc(rec) != rec.crc) break;
      const uint32_t stored = (rec.storedLength != 0) ? rec.storedLength : rec.length;
      if (stored > rec.length) {
        // Encryption adds IV+tag overhead, so stored bytes exceed plaintext length.
        return true;
      }
    }
  } catch (...) {
  }
  return false;
}

bool ReadRepoEncryptionParams(const fs::path& repoRoot, RepoEncryptionParams& out) {
  fs::path p = RepoEncryptedPath(repoRoot);
  std::ifstream f(p, std::ios::binary);
  if (!f) return false;
  uint8_t ver = 0;
  if (!f.read(reinterpret_cast<char*>(&ver), 1) || ver != kRepoEncryptedVersion) return false;
  if (!f.read(reinterpret_cast<char*>(out.salt.data()), out.salt.size())) return false;
  uint32_t it = 0;
  if (!f.read(reinterpret_cast<char*>(&it), sizeof(it))) return false;
  if (it == 0 || it > 50'000'000u) return false; // sanity bound
  out.iterations = it;
  return true;
}

void CreateRepoEncrypted(const fs::path& repoRoot, const RepoEncryptionParams& ep) {
  fs::path dir = RepoManifestsDir(repoRoot);
  ensure_dir(dir);
  fs::path p = RepoEncryptedPath(repoRoot);
  std::ofstream f(p, std::ios::binary);
  if (!f) throw std::runtime_error("Create repo.encrypted failed: " + narrow(p.wstring()));
  if (ep.iterations == 0) throw std::runtime_error("Create repo.encrypted failed: iterations was 0");
  uint8_t ver = kRepoEncryptedVersion;
  f.write(reinterpret_cast<const char*>(&ver), 1);
  f.write(reinterpret_cast<const char*>(ep.salt.data()), ep.salt.size());
  f.write(reinterpret_cast<const char*>(&ep.iterations), sizeof(ep.iterations));
  if (!f) throw std::runtime_error("Write repo.encrypted failed");
}

std::string GetPasswordFromSource(const std::string& passwordSource) {
  if (passwordSource.empty()) return "";
  if (passwordSource.size() >= 4 && passwordSource.compare(0, 4, "env:") == 0) {
    std::string var = passwordSource.substr(4);
    if (var.empty()) return "";
    // Use Win32 environment APIs instead of CRT getenv/putenv.
    // This avoids subtle issues when different CRT instances are present (e.g. mixed /MT and /MD code).
    DWORD need = GetEnvironmentVariableA(var.c_str(), nullptr, 0);
    if (need == 0) return ""; // missing or empty
    // need includes the trailing NUL terminator.
    std::string result;
    result.resize((size_t)need);
    DWORD got = GetEnvironmentVariableA(var.c_str(), result.data(), need);
    if (got == 0) return "";
    // got does not include the trailing NUL terminator.
    if (got <= need) result.resize((size_t)got);
    return result;
  }
  if (passwordSource.size() >= 5 && passwordSource.compare(0, 5, "file:") == 0) {
    std::string path = passwordSource.substr(5);
    std::ifstream f(path);
    if (!f) return "";
    std::string line;
    if (!std::getline(f, line)) return "";
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
    return line;
  }
  if (passwordSource == "stdin") {
    std::string line;
    if (!std::getline(std::cin, line)) return "";
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
    return line;
  }
  // Literal password on command line (e.g. --password mysecret). No prefix = use as-is.
  return passwordSource;
}

PasswordSourceKind ClassifyPasswordSource(const std::string& passwordSource) {
  if (passwordSource.empty()) return PasswordSourceKind::Empty;
  if (passwordSource == "stdin") return PasswordSourceKind::Stdin;
  if (passwordSource.size() >= 4 && passwordSource.compare(0, 4, "env:") == 0) return PasswordSourceKind::Env;
  if (passwordSource.size() >= 5 && passwordSource.compare(0, 5, "file:") == 0) return PasswordSourceKind::File;
  return PasswordSourceKind::Literal;
}

bool LoadDecryptionKeyIfNeeded(const fs::path& repoRoot, const std::string& passwordSource, DecryptionKeyGuard& keyGuard) {
  if (!IsRepoEncrypted(repoRoot)) return false;
  std::array<uint8_t, 32> escrowKey{};
  if (Recovery::PeekRepoDecryptKeyOverride(escrowKey)) {
    keyGuard.key = escrowKey;
    keyGuard.loaded = true;
    return true;
  }
  std::string password = GetPasswordFromSource(passwordSource);
  if (password.empty()) {
    throw std::runtime_error(
      "Repo is encrypted but no decryption key supplied (missing --password). "
      "BSAFE does not prompt. Use --password env:VAR, --password file:path, --password stdin, or --password <literal>.");
  }
  RepoEncryptionParams ep{};
  if (!ReadRepoEncryptionParams(repoRoot, ep)) throw std::runtime_error("Repo encryption marker missing, invalid, or unsupported");
  keyGuard.key = derive_key_pbkdf2_sha256(password.c_str(), password.size(), ep.salt.data(), ep.salt.size(), ep.iterations);
  keyGuard.loaded = true;
  if (!password.empty()) SecureZeroMemory(&password[0], password.size());
  password.clear();
  return true;
}


void DeriveKeyFromPassword(const std::string& passwordSource, const uint8_t* salt, size_t saltLen, uint32_t iterations, DecryptionKeyGuard& keyGuard) {
  std::string password = GetPasswordFromSource(passwordSource);
  if (password.empty()) {
    throw std::runtime_error(
      "Encryption enabled but no decryption key supplied (missing --password). "
      "BSAFE does not prompt. Use --password env:VAR, --password file:path, --password stdin, or --password <literal>.");
  }
  if (password.size() < 8)
    throw std::runtime_error("Encryption password must be at least 8 characters.");
  if (iterations == 0) throw std::runtime_error("Encryption enabled but KDF iterations was 0");
  keyGuard.key = derive_key_pbkdf2_sha256(password.c_str(), password.size(), salt, saltLen, iterations);
  keyGuard.loaded = true;
  if (!password.empty()) SecureZeroMemory(&password[0], password.size());
  password.clear();
}

// RepoLock
static std::string read_text_file_best_effort(const fs::path& p) {
  UniqueHandle h(CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!h) return "";

  std::string out;
  out.reserve(128);
  uint8_t buf[512];
  while (true) {
    DWORD got = 0;
    if (!ReadFile(h.get(), buf, (DWORD)sizeof(buf), &got, nullptr)) break;
    if (got == 0) break;
    out.append((const char*)buf, (size_t)got);
    if (out.size() > 4096) break;
  }
  return out;
}

static bool try_parse_lock_field(const std::string& s, const char* key, std::string& out) {
  std::istringstream iss(s);
  std::string line;
  const size_t klen = strlen(key);
  while (std::getline(iss, line)) {
    if (line.size() >= klen && line.compare(0, klen, key) == 0 &&
        (line.size() == klen || line[klen] == '=')) {
      if (line.size() > klen + 1) out = line.substr(klen + 1);
      else out.clear();
      // Strip trailing CR.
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

// Returns 0 when start time cannot be determined.
static uint64_t process_start_time_100ns(DWORD pid) {
  UniqueHandle ph(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
  if (!ph) return 0;
  FILETIME ftCreate{}, ftExit{}, ftKernel{}, ftUser{};
  if (!GetProcessTimes(ph.get(), &ftCreate, &ftExit, &ftKernel, &ftUser)) return 0;
  ULARGE_INTEGER u{};
  u.LowPart = ftCreate.dwLowDateTime;
  u.HighPart = ftCreate.dwHighDateTime;
  return (uint64_t)u.QuadPart;
}

static bool try_parse_lock_start(const std::string& s, uint64_t& startOut) {
  std::string v;
  if (!try_parse_lock_field(s, "start", v)) return false;
  try {
    startOut = (uint64_t)std::stoull(v);
    return true;
  } catch (...) {
    return false;
  }
}

static std::string lower_ascii(std::string s) {
  for (char& c : s) {
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
  }
  return s;
}

static std::string local_lock_host() {
  return lower_ascii(narrow(get_machine_name()));
}

static bool is_pid_running(DWORD pid) {
  UniqueHandle ph(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
  if (!ph) return false;
  DWORD code = 0;
  if (!GetExitCodeProcess(ph.get(), &code)) return false;
  return code == STILL_ACTIVE;
}

static const int kLockHeartbeatSecs = 30;
static const int kLockRemoteStaleSecs = 5 * 60;

static bool lock_mtime_is_stale(const fs::path& lockPath) {
  std::error_code ec;
  auto t = fs::last_write_time(lockPath, ec);
  if (ec) return false;
  auto now = decltype(t)::clock::now();
  auto age = std::chrono::duration_cast<std::chrono::seconds>(now - t).count();
  return age > kLockRemoteStaleSecs;
}

// Local locks are live only if the recorded PID/start signature still exists.
// Remote locks cannot be checked with OpenProcess, so their heartbeat mtime is
// used as the safety signal.
static bool lock_is_live(const std::string& lockText, const fs::path& lockPath) {
  std::string host;
  if (try_parse_lock_field(lockText, "host", host) && !host.empty()) {
    if (lower_ascii(host) != local_lock_host()) {
      return !lock_mtime_is_stale(lockPath);
    }
  }

  DWORD pid = 0;
  if (!try_parse_lock_pid(lockText, pid)) return false;
  if (!is_pid_running(pid)) return false;
  uint64_t recordedStart = 0;
  if (!try_parse_lock_start(lockText, recordedStart)) {
    // Older lock files only have pid; trust pid-running result.
    return true;
  }
  uint64_t actualStart = process_start_time_100ns(pid);
  if (actualStart == 0) {
    // Could not query start time (permissions); assume live to be safe.
    return true;
  }
  return actualStart == recordedStart;
}

RepoLock::RepoLock(const fs::path& repoRoot) : lockPath_(RepoLockPath(repoRoot)) {
  auto try_create = [&]() -> bool {
    h_.reset(CreateFileW(lockPath_.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                         FILE_ATTRIBUTE_NORMAL, nullptr));
    return (bool)h_;
  };

  // Try multiple rounds to safely heal stale lock races:
  // another process may create/delete between our check and acquire.
  for (int attempt = 0; attempt < 5; ++attempt) {
    if (try_create()) goto created;
    DWORD e = GetLastError();
    if (!(e == ERROR_FILE_EXISTS || e == ERROR_ALREADY_EXISTS)) {
      throw std::runtime_error("Failed to create repo.lock: " + narrow(winerr(e)));
    }

    std::string info = read_text_file_best_effort(lockPath_);
    DWORD pid = 0;
    bool havePid = try_parse_lock_pid(info, pid);
    const bool live = lock_is_live(info, lockPath_);

    // Local dead owners can be reaped immediately. Remote owners are only
    // considered stale after their heartbeat mtime stops moving.
    if (havePid && !live) {
      std::error_code ec;
      const bool removed = fs::remove(lockPath_, ec);
      if (removed || ec == std::errc::no_such_file_or_directory) {
        // Small backoff to reduce thrash when two healers race.
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        continue;
      }
      std::ostringstream oss;
      oss << "Repo is locked (repo.lock appears stale), but stale lock removal failed: " << ec.message()
          << ". lock info: " << info;
      throw std::runtime_error(oss.str());
    }

    std::ostringstream oss;
    oss << "Repo is locked (repo.lock exists).";
    if (!info.empty()) {
      oss << " lock info: " << info;
    }
    if (havePid) {
      oss << " pid " << pid << (live ? " is running." : " is not running (lock may be stale).");
    }
    oss << " If no other BSAFE is running, delete " << narrow(lockPath_.wstring()) << " and retry.";
    throw std::runtime_error(oss.str());
  }
  throw std::runtime_error("Repo lock acquisition failed after retries due to stale-lock race. Retry.");

created:
  DWORD pid = GetCurrentProcessId();
  std::wstring ts = iso_utc_now();
  uint64_t startTime = process_start_time_100ns(pid);
  std::ostringstream oss;
  oss << "pid=" << pid << "\n";
  oss << "start=" << startTime << "\n";
  oss << "host=" << local_lock_host() << "\n";
  oss << "ts=" << narrow(ts) << "\n";
  const std::string s = oss.str();
  write_all(h_.get(), s.data(), s.size());
  flush_handle(h_.get());

  // Spawn a heartbeat thread that bumps the lock-file mtime every kLockHeartbeatSecs
  // so other processes can distinguish a live but quiet job from a dead one.
  //
  // The thread is DETACHED, not joined at destruction. On a wedged network share
  // the bump (fs::last_write_time -> an SMB metadata write) can block in the
  // kernel indefinitely. If ~RepoLock joined such a thread it would hang the
  // whole process there even after the real work (e.g. a full GC) had finished,
  // which is exactly the "backup/retention stuck for hours" symptom. Detaching
  // lets teardown proceed immediately; the thread owns its captures (an
  // atomic<bool> and the path, both kept alive by the shared_ptr), checks the
  // stop flag before every write, and exits on its own once unblocked or when
  // the process ends. It never writes after stop is set, so it cannot race the
  // lock-file removal below.
  hbStop_ = std::make_shared<std::atomic<bool>>(false);
  {
    std::thread hb([path = lockPath_, stop = hbStop_]() {
      while (!stop->load()) {
        for (int i = 0; i < kLockHeartbeatSecs * 10 && !stop->load(); ++i) {
          std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        if (stop->load()) break;
        std::error_code ec;
        auto now = fs::file_time_type::clock::now();
        fs::last_write_time(path, now, ec);
      }
    });
    hb.detach();
  }
}

RepoLock::~RepoLock() {
  // Signal the detached heartbeat thread to stop. We deliberately do NOT join it
  // (see the constructor note): a join could block forever on a dead share.
  if (hbStop_) hbStop_->store(true);
  h_.reset();
  // On Windows the file may briefly remain locked by antivirus, search
  // indexers, or SMB oplocks even after we close our handle. Retry a few
  // times with a short sleep so transient holds don't leave repo.lock behind.
  for (int i = 0; i < 5; ++i) {
    std::error_code ec;
    if (fs::remove(lockPath_, ec) || !fs::exists(lockPath_, ec)) return;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
}

// AtomicManifest
AtomicManifest::AtomicManifest(const fs::path& finalPath, const fs::path& tempDir, bool resume, bool keepOnFailure)
  : finalPath_(finalPath), keepOnFailure_(keepOnFailure) {
  ensure_dir(tempDir);
  const std::wstring base = finalPath.filename().wstring();
  const std::wstring prefix = base + L".tmp.";

  // For resume, try to find and append to the previous temp manifest file.
  // RepoLock prevents concurrent writers, so reusing the previous temp file is safe and required for correctness.
  if (resume) {
    fs::path best;
    fs::file_time_type bestTime{};
    bool have = false;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(tempDir, ec)) {
      if (ec) break;
      if (!e.is_regular_file()) continue;
      const std::wstring name = e.path().filename().wstring();
      if (name.rfind(prefix, 0) != 0) continue;
      std::error_code tec;
      auto t = fs::last_write_time(e.path(), tec);
      if (tec) continue;
      if (!have || t > bestTime) {
        best = e.path();
        bestTime = t;
        have = true;
      }
    }
    if (have) tmpPath_ = best;
  }

  if (tmpPath_.empty()) {
    tmpPath_ = tempDir / (base + L".tmp." + std::to_wstring(GetCurrentProcessId()));
  }

  DWORD disp = resume ? OPEN_ALWAYS : CREATE_ALWAYS;
  // Allow read-sharing so we can re-open the temp manifest for reading (seal computation) while it is still open
  // for writes in this process. RepoLock prevents concurrent BSAFE writers.
  h_.reset(CreateFileW(tmpPath_.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, disp, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!h_) {
    DWORD e = GetLastError();
    throw std::runtime_error("Failed to open temp manifest: " + narrow(winerr(e)));
  }

  if (resume) {
    LARGE_INTEGER li{}; li.QuadPart = 0;
    if (!SetFilePointerEx(h_.get(), li, nullptr, FILE_END)) {
      DWORD e = GetLastError();
      throw std::runtime_error("Seek temp manifest end failed: " + narrow(winerr(e)));
    }
  }
}

AtomicManifest::~AtomicManifest() {
  try {
    h_.reset();
    if (!committed_ && !keepOnFailure_) {
      std::error_code ec;
      fs::remove(tmpPath_, ec);
    }
  } catch (...) {}
}

void AtomicManifest::write_line(const std::string& line) {
  // Phase 1: tag manifest writes so retry/SmbHandleDead failures name the
  // handle. The tag includes "@\\\\server\\share" when the manifest lives on
  // a UNC repo so the share-probe diagnostic kicks in.
  std::string ioTag = "manifest";
  if (IsUncPath(tmpPath_.wstring())) {
    std::wstring shareW = UncShareRoot(tmpPath_.wstring());
    if (!shareW.empty()) ioTag += "@" + narrow(shareW);
  }
  IoContext ioCtx(ioTag);
  write_all(h_.get(), line.data(), line.size());
  pendingBytes_ += line.size();
}

void AtomicManifest::flush() {
  if (!h_) return;
  std::string ioTag = "manifest";
  if (IsUncPath(tmpPath_.wstring())) {
    std::wstring shareW = UncShareRoot(tmpPath_.wstring());
    if (!shareW.empty()) ioTag += "@" + narrow(shareW);
  }
  IoContext ioCtx(ioTag);
  flush_handle(h_.get());
  durableBytes_ = pendingBytes_;
}

// Phase 3 (W12.3): Recover manifest temp file from a SMB session drop.
//
// Called by the backup writer thread after PackStore::RecoverFromSmbDrop
// successfully rewound the pack/index state. durableBytes is the byte
// offset of the last fully-written-and-flushed manifest line; any bytes
// past that on disk may be from chunks whose pack data was rolled back.
//
// We:
//  1. Drop the dead handle.
//  2. Reopen the same temp path (it was kept open for read-sharing only,
//     so the OS should already have closed our writer's side when the
//     SMB session died).
//  3. Query EOF and truncate back to durableBytes (whichever is shorter).
//  4. Seek to the truncated EOF so subsequent write_line continues from
//     the right place.
void AtomicManifest::RecoverFromSmbDrop(uint64_t durableBytes) {
  h_.reset();
  // Use OPEN_ALWAYS so a vanished temp file (rare; we set FILE_SHARE_READ
  // only, not FILE_SHARE_DELETE, so the file should still exist) can be
  // recreated as empty; the subsequent truncate will then no-op.
  h_.reset(CreateFileW(tmpPath_.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                       OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!h_) {
    DWORD e = GetLastError();
    throw std::runtime_error("AtomicManifest: cannot reopen temp manifest during recovery: " + narrow(winerr(e)));
  }
  uint64_t onDisk = file_size_bytes(h_.get());
  uint64_t target = std::min(onDisk, durableBytes);
  LARGE_INTEGER li{}; li.QuadPart = (LONGLONG)target;
  if (!SetFilePointerEx(h_.get(), li, nullptr, FILE_BEGIN) || !SetEndOfFile(h_.get())) {
    DWORD e = GetLastError();
    throw std::runtime_error("AtomicManifest: SetEndOfFile failed during recovery: " + narrow(winerr(e)));
  }
  flush_handle(h_.get());
  pendingBytes_ = target;
  durableBytes_ = target;
  Log::Warn("repo", "AtomicManifest: SMB recovery truncated temp manifest to " +
                       std::to_string(target) + " bytes (was " + std::to_string(onDisk) + ")");
}

void AtomicManifest::commit() {
  if (committed_) return;

  flush_handle(h_.get());
  h_.reset();

  ensure_dir(finalPath_.parent_path());

  if (!MoveFileExW(tmpPath_.c_str(), finalPath_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    DWORD e = GetLastError();
    throw std::runtime_error("MoveFileExW(manifest) failed: " + narrow(winerr(e)));
  }

  committed_ = true;
}

void AtomicManifest::commit(PackStore* dependentStore) {
  // Audit W11.1: ensure pack/index bytes are durable BEFORE the manifest
  // rename. Otherwise a power loss after the rename can leave a committed
  // manifest referencing pack bytes that never made it past the OS cache.
  if (dependentStore) {
    dependentStore->FlushPending();
  }
  commit();
}

bool WriteTextFileAtomic(const fs::path& finalPath, const std::string& text) {
  ensure_parent_dir(finalPath);
  fs::path tmp = finalPath;
  tmp += L".tmp.";
  tmp += std::to_wstring(GetCurrentProcessId());

  UniqueHandle h(CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!h) return false;
  write_all(h.get(), text.data(), text.size());
  flush_handle(h.get());
  h.reset();

  if (!MoveFileExW(tmp.c_str(), finalPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    std::error_code ec;
    fs::remove(tmp, ec);
    return false;
  }
  return true;
}

// Audit W5.4: A repo is considered "new" iff it has no committed payload
// (no .bspack files, no .bsm/.bdm manifests, and no repo.encrypted marker).
// Side-effect dirs created earlier in the backup pipeline (e.g. manifests/
// incomplete/, packs/, repo.lock) are explicitly ignored, because they exist
// even on the first run before any data is written. This is the gate that
// the "encrypted by default" policy uses to decide whether to require
// --allow-plaintext from the operator.
bool IsNewRepo(const fs::path& repoRoot) {
  std::error_code ec;
  if (!fs::exists(repoRoot, ec) || ec) return true;
  if (!fs::is_directory(repoRoot, ec) || ec) return false;
  if (IsRepoEncrypted(repoRoot)) return false;
  fs::path packsDir = RepoPacksDir(repoRoot);
  if (fs::is_directory(packsDir, ec)) {
    for (const auto& de : fs::directory_iterator(packsDir, ec)) {
      if (de.is_regular_file() && de.path().extension() == L".bspack") return false;
    }
  }
  fs::path manifestsDir = RepoManifestsDir(repoRoot);
  if (fs::is_directory(manifestsDir, ec)) {
    for (const auto& de : fs::directory_iterator(manifestsDir, ec)) {
      if (de.is_regular_file()) {
        auto ext = de.path().extension();
        if (ext == L".bsm" || ext == L".bdm") return false;
      }
    }
  }
  return true;
}

bool WriteLatestPointerAtomic(const fs::path& repoRoot, const fs::path& manifestFileName) {
  // Updates bsafe.bst <latest> element.
  return Recovery::UpdateLatestInBst(repoRoot, manifestFileName);
}

bool ReadLatestPointer(const fs::path& repoRoot, fs::path& outManifestPath) {
  std::wstring fromBst = Recovery::ReadLatestFromBst(repoRoot);
  if (!fromBst.empty()) {
    outManifestPath = SafeRepoManifestPath(repoRoot, fs::path(fromBst).filename().wstring());
    return true;
  }
  return false;
}

fs::path ResolveManifestPath(const fs::path& repoRoot, const std::wstring& manifestPathArg, const std::string& atArg, bool useLatest) {
  fs::path manifestPath;
  if (!atArg.empty()) {
    std::string prefix = atArg;
    fs::path best;
    for (const auto& de : fs::directory_iterator(RepoManifestsDir(repoRoot))) {
      if (!de.is_regular_file()) continue;
      fs::path p = de.path();
      if (p.extension() != L".bsm") continue;
      ManifestMeta m = ReadManifestMeta(p);
      bool match = (!m.ts.empty() && m.ts.rfind(prefix, 0) == 0);
      if (!match) {
        std::string fn = narrow(p.filename().wstring());
        if (fn.find(prefix) != std::string::npos) match = true;
      }
      if (!match) continue;
      if (best.empty() || p.filename().wstring() > best.filename().wstring()) best = p;
    }
    if (best.empty()) throw std::runtime_error("No manifest matched --at " + prefix);
    manifestPath = best;
  } else if (!manifestPathArg.empty()) {
    manifestPath = SafeRepoManifestPath(repoRoot, fs::path(manifestPathArg).filename().wstring());
  } else if (useLatest) {
    fs::path latest;
    if (!ReadLatestPointer(repoRoot, latest)) throw std::runtime_error("Latest manifest not found (no <latest> in bsafe.bst; run a backup first)");
    manifestPath = latest;
  } else {
    throw std::runtime_error("Specify --manifest <file.bsm> or --latest or --at <prefix>");
  }
  if (!fs::exists(manifestPath)) throw std::runtime_error("Manifest not found: " + narrow(manifestPath.wstring()));
  return manifestPath;
}

// IndexReader
size_t IndexReader::ShaKeyHash::operator()(const ShaKey& k) const noexcept { return hash_sha(k.b); }

IndexReader::IndexReader(const fs::path& repoRoot) {
  fs::path indexPath = RepoIndexPath(repoRoot);
  UniqueHandle h(CreateFileW(indexPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!h) {
    DWORD e = GetLastError();
    throw std::runtime_error("Open index failed: " + narrow(winerr(e)));
  }

  // Validate index checksum if present. A stale checksum (from a crash before ~PackStore ran)
  // is treated as a warning, not a hard error, since per-record CRC validation still protects data.
  IndexChecksum chk{};
  if (ReadIndexChecksum(repoRoot, chk)) {
    uint64_t bytes = 0;
    auto sha = sha256_file(h.get(), bytes);
    if (bytes != chk.bytes || memcmp(sha.data(), chk.sha256, 32) != 0) {
      Log::Warn("repo", "Index checksum mismatch (index.bsi.chk). The checksum may be stale from a previous crash. Per-record CRC validation will be used instead.");
    }
    LARGE_INTEGER li{}; li.QuadPart = 0;
    if (!SetFilePointerEx(h.get(), li, nullptr, FILE_BEGIN)) {
      DWORD e = GetLastError();
      throw std::runtime_error("Seek index begin failed: " + narrow(winerr(e)));
    }
  }

  uint32_t fileMagic = 0;
  DWORD got = 0;
  if (!ReadFile(h.get(), &fileMagic, sizeof(fileMagic), &got, nullptr) || got != sizeof(fileMagic)) return;

  if (fileMagic == kIndexFileMagicV2) {
    uint32_t version = 0;
    if (!ReadFile(h.get(), &version, sizeof(version), &got, nullptr) || got != sizeof(version)) return;
    while (true) {
      IndexRecordV2 rec{};
      if (!ReadFile(h.get(), &rec, sizeof(rec), &got, nullptr)) break;
      if (got != sizeof(rec)) break;
      if (rec.magic != kIndexMagic) break;
      if (record_v2_crc(rec) != rec.crc) break;
      ShaKey key{};
      memcpy(key.b.data(), rec.sha, 32);
      uint32_t stored = (rec.storedLength != 0) ? rec.storedLength : rec.length;
      map_[key] = ChunkLoc{rec.packId, rec.offset, rec.length, stored};
    }
  } else {
    IndexRecord rec{};
    rec.magic = fileMagic;
    if (ReadFile(h.get(), &rec.sha, sizeof(IndexRecord) - sizeof(uint32_t), &got, nullptr) && got == sizeof(IndexRecord) - sizeof(uint32_t)) {
      if (rec.magic == kIndexMagic && record_crc(rec) == rec.crc) {
        ShaKey key{};
        memcpy(key.b.data(), rec.sha, 32);
        map_[key] = ChunkLoc{rec.packId, rec.offset, rec.length, rec.length};
      }
    }
    while (true) {
      if (!ReadFile(h.get(), &rec, sizeof(rec), &got, nullptr)) break;
      if (got != sizeof(rec)) break;
      if (rec.magic != kIndexMagic) break;
      if (record_crc(rec) != rec.crc) break;
      ShaKey key{};
      memcpy(key.b.data(), rec.sha, 32);
      map_[key] = ChunkLoc{rec.packId, rec.offset, rec.length, rec.length};
    }
  }
}

bool IndexReader::TryGet(const std::array<uint8_t,32>& sha, ChunkLoc& out) const {
  ShaKey key{sha};
  auto it = map_.find(key);
  if (it == map_.end()) return false;
  out = it->second;
  return true;
}

namespace {

struct StoredSha {
  std::array<uint8_t, 32> b{};
  bool operator==(const StoredSha& o) const noexcept { return b == o.b; }
};
struct StoredShaHash {
  size_t operator()(const StoredSha& k) const noexcept { return hash_sha(k.b); }
};

static void manifest_collect_unique_shas(const fs::path& repoRoot, const fs::path& manifestBsmPath,
                                           std::unordered_set<StoredSha, StoredShaHash>& out) {
  try {
    ManifestChain::Options opt;
    opt.allowMissingParent = true;
    ManifestChain::Chain ch = ManifestChain::Resolve(repoRoot, manifestBsmPath, opt);
    for (const auto& e : ch.resolvedEntriesByOffset) {
      StoredSha s;
      s.b = e.sha;
      out.insert(s);
    }
  } catch (...) {
  }
}

static uint64_t sum_stored_for_shas(const IndexReader& idx, const std::unordered_set<StoredSha, StoredShaHash>& shas) {
  uint64_t sum = 0;
  for (const auto& s : shas) {
    ChunkLoc loc{};
    if (idx.TryGet(s.b, loc)) {
      uint32_t st = loc.storedLength ? loc.storedLength : loc.length;
      sum += st;
    }
  }
  return sum;
}

} // namespace

uint64_t ManifestUniqueStoredBytes(const fs::path& repoRoot, const fs::path& manifestBsmPath,
                                   const IndexReader* reuseIndex) {
  std::unordered_set<StoredSha, StoredShaHash> shas;
  manifest_collect_unique_shas(repoRoot, manifestBsmPath, shas);
  if (reuseIndex) return sum_stored_for_shas(*reuseIndex, shas);
  try {
    IndexReader idx(repoRoot);
    return sum_stored_for_shas(idx, shas);
  } catch (...) {
    return 0;
  }
}

uint64_t DiskManifestUniqueStoredBytes(const fs::path& repoRoot, const fs::path& bdmPath) {
  std::unordered_set<StoredSha, StoredShaHash> shas;
  try {
    std::error_code ec;
    if (!fs::is_regular_file(bdmPath, ec) || ec) return 0;
    std::ifstream f(bdmPath, std::ios::binary);
    std::string txt((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    static const std::regex diskmetaRg("\"diskmeta_manifest\"\\s*:\\s*\"([^\"]*)\"");
    static const std::regex manRg("\"manifest\"\\s*:\\s*\"([^\"]*)\"");
    std::smatch dm;
    auto append_manifest_if_valid = [&](const std::string& rel) {
      fs::path base = fs::path(rel).filename();
      if (base.empty() || base.native() == L"." || base.native() == L"..") return;
      std::wstring ext = base.extension().wstring();
      if (ext.empty() || _wcsicmp(ext.c_str(), L".bsm") != 0) return;
      fs::path full = RepoManifestsDir(repoRoot) / base;
      if (fs::exists(full)) manifest_collect_unique_shas(repoRoot, full, shas);
    };
    if (std::regex_search(txt, dm, diskmetaRg)) append_manifest_if_valid(dm[1].str());
    for (auto it = std::sregex_iterator(txt.begin(), txt.end(), manRg), en = std::sregex_iterator(); it != en; ++it)
      append_manifest_if_valid((*it)[1].str());
  } catch (...) {
  }
  try {
    IndexReader idx(repoRoot);
    return sum_stored_for_shas(idx, shas);
  } catch (...) {
    return 0;
  }
}

// PackStore
size_t PackStore::ShaKeyHash::operator()(const ShaKey& k) const noexcept { return hash_sha(k.b); }

PackStore::PackStore(fs::path repoRoot, uint64_t packMaxBytes, bool useCompression,
                     const std::array<uint8_t, 32>* encryptionKey, bool telemetryOutput)
  : repoRoot_(std::move(repoRoot)), packMaxBytes_(packMaxBytes), useCompression_(useCompression),
    encryptionKey_(encryptionKey), isRemoteRepo_(IsRemoteRepoPath(repoRoot_.wstring())),
    telemetryOutput_(telemetryOutput),
    flushIntervalBytes_(isRemoteRepo_ ? kUncFlushIntervalBytes : kLocalFlushIntervalBytes),
    lastFlushTime_(std::chrono::steady_clock::now()) {
  // Phase 3: BSAFE_NO_SMB_REOPEN=1 disables the W12.3 SMB recovery path
  // and restores pre-W12.3 behavior (any session drop is fatal). Provides
  // an operator escape hatch if the recovery logic itself misbehaves on
  // some NAS implementation.
  size_t needed = 0;
  if (getenv_s(&needed, nullptr, 0, "BSAFE_NO_SMB_REOPEN") == 0 && needed > 0 && needed < 8) {
    std::string buf(needed, '\0');
    if (getenv_s(&needed, buf.data(), buf.size(), "BSAFE_NO_SMB_REOPEN") == 0) {
      if (buf == "1" || buf == "true" || buf == "TRUE") smbReopenEnabled_ = false;
    }
  }
  open_or_create();
  load_index();
  open_current_pack();
}

void PackStore::open_or_create() {
  ensure_dir(repoRoot_);
  packsDir_ = RepoPacksDir(repoRoot_);
  manifestsDir_ = RepoManifestsDir(repoRoot_);
  indexPath_ = RepoIndexPath(repoRoot_);

  ensure_dir(packsDir_);
  ensure_dir(manifestsDir_);

  const bool needIndexV2 = (useCompression_ || encryptionKey_ != nullptr);
  bool createdNewIndex = false;
  hIndex_.reset(CreateFileW(indexPath_.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!hIndex_) {
    DWORD e = GetLastError();
    if (e != ERROR_FILE_NOT_FOUND) {
      throw std::runtime_error("Open index failed: " + narrow(winerr(e)));
    }
    hIndex_.reset(CreateFileW(indexPath_.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ,
                              nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!hIndex_) {
      DWORD e2 = GetLastError();
      throw std::runtime_error("Create index failed: " + narrow(winerr(e2)));
    }
    createdNewIndex = true;
  }

  // Determine index version. Index v2 is required when compression or encryption are enabled, because it
  // stores storedLength (bytes in pack). Index v1 cannot represent compressed or encrypted payload sizes
  // and would lead to silent corruption on restore/verify.
  {
    LARGE_INTEGER li{}; li.QuadPart = 0;
    if (!SetFilePointerEx(hIndex_.get(), li, nullptr, FILE_BEGIN)) {
      DWORD e = GetLastError();
      throw std::runtime_error("Seek index begin failed: " + narrow(winerr(e)));
    }
    DWORD got = 0;
    uint32_t fileMagic = 0;
    bool indexEmpty = false;
    if (!ReadFile(hIndex_.get(), &fileMagic, sizeof(fileMagic), &got, nullptr) || got != sizeof(fileMagic)) {
      indexEmpty = true;
    }
    // Reset file pointer for later reads/appends.
    li.QuadPart = 0;
    if (!SetFilePointerEx(hIndex_.get(), li, nullptr, FILE_BEGIN)) {
      DWORD e = GetLastError();
      throw std::runtime_error("Seek index begin failed: " + narrow(winerr(e)));
    }

    if (indexEmpty) {
      // Treat as a new empty index file.
      createdNewIndex = true;
    } else if (fileMagic == kIndexFileMagicV2) {
      indexV2_ = true;
    } else {
      indexV2_ = false;
      if (needIndexV2) {
        throw std::runtime_error(
          "Repo index is v1 and cannot safely store compressed or encrypted chunks. "
          "Use --no-compress for unencrypted backups, or use a new repo / run diag rebuild-index to upgrade the index.");
      }
    }
  }

  // Write v2 header when needed and index file is new/empty.
  if (createdNewIndex && needIndexV2) {
    indexV2_ = true;
    const uint32_t header[2] = { kIndexFileMagicV2, 1u };
    write_all(hIndex_.get(), header, sizeof(header));
    flush_handle(hIndex_.get());  // Ensure header is durable before any records
  }

  uint32_t maxId = 0;
  for (auto& e : fs::directory_iterator(packsDir_)) {
    if (!e.is_regular_file()) continue;
    auto name = e.path().filename().wstring();
    if (name.size() != 13) continue;
    if (name.substr(6) != L".bspack") continue;
    uint32_t id = 0;
    try { id = (uint32_t)std::stoul(name.substr(0, 6)); }
    catch (...) { continue; }
    maxId = (id > maxId) ? id : maxId;
  }
  // Use highest existing pack so we can append to it if incomplete (resume); otherwise open_current_pack will create next.
  currentPackId_ = (maxId == 0) ? 1u : maxId;
}

// Audit W5.1: Helper. Returns the durable payload extent of a pack file:
//   - If the pack has a valid trailer matching this packId, returns trailer.payloadBytes
//     (data before the trailer is durable and intact).
//   - Else returns the on-disk file size (the pack is mid-write; everything in
//     the file has been at least journaled by NTFS, but no trailer yet).
//   - If the pack file is missing or unreadable, returns 0.
static uint64_t pack_durable_extent_bytes(const fs::path& repoRoot, uint32_t packId) {
  fs::path p = PackPath(repoRoot, packId);
  std::error_code ec;
  if (!fs::exists(p, ec) || ec) return 0;
  PackTrailer t{};
  if (ReadPackTrailer(p, t) && t.packId == packId) {
    return t.payloadBytes;
  }
  uint64_t sz = (uint64_t)fs::file_size(p, ec);
  if (ec) return 0;
  return sz;
}

void PackStore::load_index() {
  LARGE_INTEGER li{}; li.QuadPart = 0;
  if (!SetFilePointerEx(hIndex_.get(), li, nullptr, FILE_BEGIN)) {
    DWORD e = GetLastError();
    throw std::runtime_error("Seek index begin failed: " + narrow(winerr(e)));
  }

  uint32_t fileMagic = 0;
  DWORD got = 0;
  if (!ReadFile(hIndex_.get(), &fileMagic, sizeof(fileMagic), &got, nullptr) || got != sizeof(fileMagic)) {
    li.QuadPart = 0;
    if (!SetFilePointerEx(hIndex_.get(), li, nullptr, FILE_END)) {
      DWORD e = GetLastError();
      throw std::runtime_error("Seek index end failed: " + narrow(winerr(e)));
    }
    return;
  }

  // Audit W5.1: Parse all CRC-valid records into a temporary list first,
  // remembering the byte offset in the index file at which each record starts.
  // We then validate each record against the durable extent of its pack file
  // (see pack_durable_extent_bytes) and discard any record whose
  // (offset + storedLength) exceeds that extent. This catches the "torn write"
  // case where a crash mid-Put left the pack file shorter on disk than the
  // index claims (or where a write reordered between pack and index handles
  // made the index land first).
  struct ParsedRec {
    uint64_t filePos;       // byte offset of this record in the index file
    size_t   recBytes;      // sizeof(IndexRecord) or sizeof(IndexRecordV2)
    uint32_t packId;
    uint64_t offset;
    uint32_t length;
    uint32_t storedLength;
    std::array<uint8_t, 32> sha;
  };
  std::vector<ParsedRec> parsed;
  uint64_t headerBytes = 0;

  if (fileMagic == kIndexFileMagicV2) {
    indexV2_ = true;  // Must be set so Put() writes V2 records to match the header
    uint32_t version = 0;
    if (!ReadFile(hIndex_.get(), &version, sizeof(version), &got, nullptr) || got != sizeof(version)) {
      li.QuadPart = 0;
      if (!SetFilePointerEx(hIndex_.get(), li, nullptr, FILE_END)) {
        DWORD e = GetLastError();
        throw std::runtime_error("Seek index end failed: " + narrow(winerr(e)));
      }
      return;
    }
    headerBytes = sizeof(uint32_t) * 2;  // past 8-byte header
    uint64_t curPos = headerBytes;
    while (true) {
      IndexRecordV2 rec{};
      if (!ReadFile(hIndex_.get(), &rec, sizeof(rec), &got, nullptr)) break;
      if (got != sizeof(rec)) break;
      if (rec.magic != kIndexMagic) break;
      if (record_v2_crc(rec) != rec.crc) break;
      ParsedRec pr{};
      pr.filePos = curPos;
      pr.recBytes = sizeof(IndexRecordV2);
      pr.packId = rec.packId;
      pr.offset = rec.offset;
      pr.length = rec.length;
      pr.storedLength = (rec.storedLength != 0) ? rec.storedLength : rec.length;
      memcpy(pr.sha.data(), rec.sha, 32);
      parsed.push_back(pr);
      curPos += sizeof(IndexRecordV2);
    }
  } else {
    // V1 index: first 4 bytes are first record's magic; read rest of first record
    headerBytes = 0;
    uint64_t curPos = 0;
    IndexRecord rec{};
    rec.magic = fileMagic;
    if (ReadFile(hIndex_.get(), &rec.sha, sizeof(IndexRecord) - sizeof(uint32_t), &got, nullptr) && got == sizeof(IndexRecord) - sizeof(uint32_t)) {
      if (rec.magic == kIndexMagic && record_crc(rec) == rec.crc) {
        ParsedRec pr{};
        pr.filePos = curPos;
        pr.recBytes = sizeof(IndexRecord);
        pr.packId = rec.packId;
        pr.offset = rec.offset;
        pr.length = rec.length;
        pr.storedLength = rec.length;  // v1 has no compression/encryption
        memcpy(pr.sha.data(), rec.sha, 32);
        parsed.push_back(pr);
        curPos = sizeof(IndexRecord);
      }
    }
    while (true) {
      if (!ReadFile(hIndex_.get(), &rec, sizeof(rec), &got, nullptr)) break;
      if (got != sizeof(rec)) break;
      if (rec.magic != kIndexMagic) break;
      if (record_crc(rec) != rec.crc) break;
      ParsedRec pr{};
      pr.filePos = curPos;
      pr.recBytes = sizeof(IndexRecord);
      pr.packId = rec.packId;
      pr.offset = rec.offset;
      pr.length = rec.length;
      pr.storedLength = rec.length;
      memcpy(pr.sha.data(), rec.sha, 32);
      parsed.push_back(pr);
      curPos += sizeof(IndexRecord);
    }
  }

  // Audit W5.1: Now validate each record against the durable extent of its
  // pack file. Stop at the FIRST record that points past the durable extent;
  // every record after it is suspect (the index is append-only, so torn
  // writes always live at the tail). Truncating mid-stream would risk
  // discarding a chain of subsequent valid records that just happen to
  // dedup-target the same pack range.
  std::unordered_map<uint32_t, uint64_t> packExtentCache;
  auto get_extent = [&](uint32_t pid) -> uint64_t {
    auto it = packExtentCache.find(pid);
    if (it != packExtentCache.end()) return it->second;
    uint64_t e = pack_durable_extent_bytes(repoRoot_, pid);
    packExtentCache[pid] = e;
    return e;
  };

  // Highest valid (offset + storedLength) per pack across surviving records.
  std::unordered_map<uint32_t, uint64_t> packMaxValidExtent;
  size_t kept = 0;
  uint64_t validEndPos = headerBytes;
  bool truncated = false;
  uint32_t firstBadPack = 0;
  uint64_t firstBadOffsetEnd = 0;
  uint64_t firstBadDurable = 0;

  for (const auto& pr : parsed) {
    uint64_t durable = get_extent(pr.packId);
    uint64_t end = pr.offset + pr.storedLength;
    if (end > durable) {
      truncated = true;
      firstBadPack = pr.packId;
      firstBadOffsetEnd = end;
      firstBadDurable = durable;
      break;
    }
    ShaKey key{};
    memcpy(key.b.data(), pr.sha.data(), 32);
    map_[key] = ChunkLoc{pr.packId, pr.offset, pr.length, pr.storedLength};
    auto& m = packMaxValidExtent[pr.packId];
    if (end > m) m = end;
    ++kept;
    validEndPos = pr.filePos + pr.recBytes;
  }

  indexRecordsWritten_ = kept;

  if (truncated) {
    Log::Warn("repo",
              "Index recovery: discarded " + std::to_string(parsed.size() - kept) +
              " trailing index record(s); first bad record references pack " +
              std::to_string(firstBadPack) + " range end " +
              std::to_string(firstBadOffsetEnd) + " > durable extent " +
              std::to_string(firstBadDurable) +
              ". This indicates a previous backup was interrupted; the surviving index is intact.");

    // Defense in depth: any pack file that still has bytes past the highest
    // surviving record (and has no trailer) is "dead" tail data from the same
    // interrupted run. Truncate it so the next backup appends cleanly and we
    // do not include garbage bytes in the eventual pack hash.
    for (const auto& kv : packMaxValidExtent) {
      uint32_t pid = kv.first;
      uint64_t validEnd = kv.second;
      fs::path pp = PackPath(repoRoot_, pid);
      PackTrailer t{};
      if (ReadPackTrailer(pp, t) && t.packId == pid) continue;  // sealed; leave alone
      std::error_code ec;
      uint64_t sz = (uint64_t)fs::file_size(pp, ec);
      if (ec) continue;
      if (sz <= validEnd) continue;
      UniqueHandle h(CreateFileW(pp.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
      if (!h) continue;
      LARGE_INTEGER liT{}; liT.QuadPart = (LONGLONG)validEnd;
      if (!SetFilePointerEx(h.get(), liT, nullptr, FILE_BEGIN)) continue;
      if (!SetEndOfFile(h.get())) continue;
      try { flush_handle(h.get()); } catch (...) {}
      Log::Warn("repo",
                "Index recovery: truncated unsealed pack " + std::to_string(pid) +
                " from " + std::to_string(sz) + " to " + std::to_string(validEnd) +
                " bytes (dead tail past last valid index record).");
    }
  }

  // Truncate any partial/corrupt trailing bytes so new records append cleanly.
  li.QuadPart = (LONGLONG)validEndPos;
  if (!SetFilePointerEx(hIndex_.get(), li, nullptr, FILE_BEGIN)) {
    DWORD e = GetLastError();
    throw std::runtime_error("Seek index to valid end failed: " + narrow(winerr(e)));
  }
  SetEndOfFile(hIndex_.get());
}

void PackStore::open_current_pack() {
  fs::path p = PackPath(repoRoot_, currentPackId_);
  hPack_.reset(CreateFileW(p.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!hPack_) {
    DWORD e = GetLastError();
    if (e == ERROR_FILE_NOT_FOUND) {
      hPack_.reset(CreateFileW(p.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ,
                               nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
      if (!hPack_) {
        DWORD e2 = GetLastError();
        throw std::runtime_error("Create pack failed: " + narrow(winerr(e2)));
      }
      currentPackPayloadBytes_ = 0;
      packHash_.Reset();
      LARGE_INTEGER li{}; li.QuadPart = 0;
      if (!SetFilePointerEx(hPack_.get(), li, nullptr, FILE_END)) {
        DWORD e3 = GetLastError();
        throw std::runtime_error("Seek pack end failed: " + narrow(winerr(e3)));
      }
      return;
    }
    throw std::runtime_error("Open pack failed: " + narrow(winerr(e)));
  }

  PackTrailer trailer{};
  if (ReadPackTrailer(p, trailer)) {
    CloseHandle(hPack_.release());
    hPack_.reset();
    currentPackId_++;
    open_current_pack();
    return;
  }

  currentPackPayloadBytes_ = 0;
  packHash_.Reset();
  LARGE_INTEGER li{}; li.QuadPart = 0;
  if (!SetFilePointerEx(hPack_.get(), li, nullptr, FILE_BEGIN)) {
    DWORD e = GetLastError();
    throw std::runtime_error("Seek pack begin failed: " + narrow(winerr(e)));
  }
  const uint32_t bufSz = 1u << 20;
  std::vector<uint8_t> buf(bufSz);
  while (true) {
    DWORD got = 0;
    try {
      read_file_once_or_eof(hPack_.get(), buf.data(), bufSz, got);
    } catch (const std::exception& e) {
      throw std::runtime_error(std::string("Read pack for hash failed: ") + e.what());
    }
    if (got == 0) break;
    currentPackPayloadBytes_ += got;
    packHash_.Update(buf.data(), got);
  }
  li.QuadPart = (LONGLONG)currentPackPayloadBytes_;
  if (!SetFilePointerEx(hPack_.get(), li, nullptr, FILE_BEGIN)) {
    DWORD e = GetLastError();
    throw std::runtime_error("Seek pack end for append failed: " + narrow(winerr(e)));
  }
}

void PackStore::rotate_pack_if_needed(uint32_t nextWriteLen) {
  const uint64_t size = file_size_bytes(hPack_.get());
  if (size <= packMaxBytes_ && (packMaxBytes_ - size) >= nextWriteLen) return;
  // Seal current pack
  {
    auto digest = packHash_.Final();
    finalize_pack_with_trailer(hPack_.get(), currentPackId_, currentPackPayloadBytes_, digest);
    CloseHandle(hPack_.release());
  }
  currentPackId_++;
  open_current_pack();
}

ChunkLoc PackStore::Put(const std::array<uint8_t,32>& sha, const uint8_t* data, uint32_t len, bool* storedNew) {
  // Phase 1: tag every pack/index io done from inside this Put() with
  // "pack#N@\\server\share" (or just "pack#N" for local). The retry logger
  // and SmbHandleDeadError message include this tag so a failure trace makes
  // clear which file died, and the share-probe diagnostic kicks in when a
  // UNC share is involved.
  std::string ioTag = "pack#" + std::to_string(currentPackId_);
  if (isRemoteRepo_) {
    std::wstring shareW = RepoShareRoot(repoRoot_.wstring());
    if (!shareW.empty()) ioTag += "@" + narrow(shareW);
  }
  IoContext ioCtx(ioTag);

  ShaKey key{sha};
  auto it = map_.find(key);
  if (it != map_.end()) {
    // Chunk content already in repo (same SHA). Return existing location; no duplicate write.
    if (verifyOnReuse_) {
      // Defense in depth: re-read the existing chunk and confirm its SHA still matches.
      // Detects silent pack corruption before we promote a possibly-bad chunk into a new manifest.
      const ChunkLoc& loc = it->second;
      try {
        const fs::path packPath = PackPath(repoRoot_, loc.packId);
        UniqueHandle hp(CreateFileW(packPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                     OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!hp) {
          throw std::runtime_error("verify_on_reuse: cannot open pack " + std::to_string(loc.packId));
        }
        std::vector<uint8_t> buf(loc.length);
        ReadChunkPayload(hp.get(), loc, buf.data(), encryptionKey_ ? encryptionKey_->data() : nullptr);
        std::array<uint8_t, 32> got = sha256_bytes(buf.data(), loc.length);
        if (got != sha) {
          throw std::runtime_error("verify_on_reuse: SHA mismatch for chunk in pack " +
                                   std::to_string(loc.packId) +
                                   " (repo corruption detected; refusing to reuse)");
        }
      } catch (const std::exception& e) {
        Log::Error("repo", std::string("verify_on_reuse failed: ") + e.what());
        throw;
      }
    }
    if (storedNew) *storedNew = false;
    return it->second;
  }

  uint32_t plainStoredLen = len;
  std::vector<uint8_t> compressed;
  const uint8_t* payloadPtr = data;
  if (useCompression_ && len > 0) {
    if (CompressChunk(data, len, compressed) && compressed.size() < len) {
      plainStoredLen = (uint32_t)compressed.size();
      payloadPtr = compressed.data();
    }
  }

  uint32_t storedLen = plainStoredLen;
  if (encryptionKey_) {
    storedLen = (uint32_t)(kEncIVBytes + plainStoredLen + kEncTagBytes);
  }
  rotate_pack_if_needed(storedLen);

  uint64_t off = 0;
  try {
    off = file_size_bytes(hPack_.get());
  } catch (const std::exception& e) {
    Log::Error("repo", std::string("file_size_bytes(pack) failed in Put: ") + e.what() +
               " packId=" + std::to_string(currentPackId_));
    throw;
  }
  if (encryptionKey_) {
    uint8_t iv[kEncIVBytes];
    fill_random(iv, kEncIVBytes);
    std::vector<uint8_t> cipher(plainStoredLen);
    uint8_t tag[kEncTagBytes];
    if (!aes256_gcm_encrypt(encryptionKey_->data(), iv, payloadPtr, plainStoredLen, cipher.data(), tag))
      throw std::runtime_error("Chunk encryption failed");
    write_all(hPack_.get(), iv, kEncIVBytes);
    packHash_.Update(iv, kEncIVBytes);
    write_all(hPack_.get(), cipher.data(), plainStoredLen);
    packHash_.Update(cipher.data(), plainStoredLen);
    write_all(hPack_.get(), tag, kEncTagBytes);
    packHash_.Update(tag, kEncTagBytes);
  } else {
    write_all(hPack_.get(), payloadPtr, plainStoredLen);
    packHash_.Update(payloadPtr, plainStoredLen);
  }
  currentPackPayloadBytes_ += storedLen;
  bytesSinceFlush_ += storedLen;

  // Periodic flush: flush pack+index every flushIntervalBytes_ instead of every Put().
  // This dramatically improves throughput on USB/network drives where FlushFileBuffers is expensive.
  // UNC repos flush more often than local (but still batched) so each SMB durability wait is
  // shorter, recovery checkpoints arrive sooner, and the service watchdog sees liveness.
  // On crash, at most one flush interval of unflushed data may be lost. The index truncation
  // logic (load_index CRC validation) handles the mismatch on resume: records referencing
  // unflushed pack data will have valid CRCs but point to truncated/missing pack bytes,
  // which is detected and the records are discarded.
  //
  // Note: FlushFileBuffers on SMB has no user-mode timeout. A slow or stuck NAS can block here
  // for a long time; the backup writer then stalls and parallel readers back up (write queue full).
  const uint64_t flushThreshold =
      (isRemoteRepo_ && lastFlushedPackId_ == 0) ? kUncFirstFlushIntervalBytes : flushIntervalBytes_;
  // Flush when enough bytes have accumulated AND at least kMinFlushIntervalMs
  // has elapsed since the last flush, so a fast share does not thrash on tiny,
  // frequent flushes. A hard byte cap overrides the time gate to keep the
  // crash / SMB-drop recovery window bounded even at very high throughput.
  const auto nowT = std::chrono::steady_clock::now();
  const uint64_t msSinceFlush = (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
      nowT - lastFlushTime_).count();
  const bool firstFlush = (lastFlushedPackId_ == 0); // get an early recovery checkpoint promptly
  const bool byteReady = (bytesSinceFlush_ >= flushThreshold);
  const bool timeReady = firstFlush || (msSinceFlush >= kMinFlushIntervalMs);
  const bool hardCap = (bytesSinceFlush_ >= kFlushHardCapBytes);
  bool doFlush = hardCap || (byteReady && timeReady);
  uint64_t flushBytes = 0;
  if (doFlush) {
    flushBytes = bytesSinceFlush_;
    const auto tFlush0 = std::chrono::steady_clock::now();
    if (isRemoteRepo_) {
      Log::Info("repo", std::string("PackStore: SMB pack flush starting (") + std::to_string(flushBytes) +
                           " bytes since last flush). If backup appears hung, it was last observed in a durability flush.");
    }
    flushDurable(hPack_.get(), flushBytes, flushThreshold);
    bytesSinceFlush_ = 0;
    lastFlushTime_ = std::chrono::steady_clock::now();
    const auto packMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - tFlush0).count();
    if (isRemoteRepo_) {
      const std::string msg = std::string("PackStore: SMB pack flush completed in ") + std::to_string(packMs) + "ms";
      if (packMs >= 3000) Log::Warn("repo", msg);
      else Log::Info("repo", msg);
    }
  }

  ChunkLoc loc{currentPackId_, off, len, storedLen};

  if (indexV2_) {
    IndexRecordV2 rec{};
    rec.magic = kIndexMagic;
    memcpy(rec.sha, sha.data(), 32);
    rec.packId = loc.packId;
    rec.offset = loc.offset;
    rec.length = loc.length;
    rec.storedLength = loc.storedLength;
    rec.crc = record_v2_crc(rec);
    write_all(hIndex_.get(), &rec, sizeof(rec));
  } else {
    IndexRecord rec{};
    rec.magic = kIndexMagic;
    memcpy(rec.sha, sha.data(), 32);
    rec.packId = loc.packId;
    rec.offset = loc.offset;
    rec.length = loc.length;
    rec.crc = crc32(reinterpret_cast<const uint8_t*>(&rec), sizeof(IndexRecord) - sizeof(uint32_t));
    write_all(hIndex_.get(), &rec, sizeof(rec));
  }

  if (doFlush) {
    const auto tIdx0 = std::chrono::steady_clock::now();
    if (isRemoteRepo_)
      Log::Info("repo", "PackStore: SMB index flush starting");
    flushDurable(hIndex_.get(), flushBytes, flushThreshold);
    const auto idxMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - tIdx0).count();
    if (isRemoteRepo_) {
      const std::string msg = std::string("PackStore: SMB index flush completed in ") + std::to_string(idxMs) + "ms";
      if (idxMs >= 3000) Log::Warn("repo", msg);
      else Log::Info("repo", msg);
      // Phase restore is handled by flushDurable's heartbeat and only when a
      // slow flush actually surfaced smb_flush; a fast flush emits nothing.
    }
  }

  map_.emplace(key, loc);
  indexRecordsWritten_++;
  if (storedNew) *storedNew = true;

  // Phase 3: AFTER everything in this Put has been issued (including the
  // post-Put pack flush if doFlush was true), refresh the durable
  // checkpoint snapshot. Once we get here, the current pack/index extents
  // and the most recent NotePutTaskIndex value are all consistent on disk.
  // RecoverFromSmbDrop will rewind back to this point if SMB later dies.
  if (doFlush) {
    lastFlushedPackId_     = currentPackId_;
    lastFlushedPackBytes_  = currentPackPayloadBytes_;
    lastFlushedIndexRecords_ = indexRecordsWritten_;
    lastFlushedTaskIndex_  = lastPutTaskIndex_;
  }
  return loc;
}

void PackStore::flushDurable(HANDLE h, uint64_t bytesHint, uint64_t thresholdHint) {
  // The heartbeat only shows smb_flush if this flush blocks past its grace
  // window; if it does, restore the data phase afterward so the UI does not get
  // stuck on "smb_flush". Fast flushes emit nothing and leave the phase/ETA
  // untouched (no flicker).
  const bool tel = telemetryOutput_ && isRemoteRepo_;
  SmbFlushHeartbeat hb(tel, bytesHint, thresholdHint, [this]() {
    if (telemetryOutput_) Machine::phase(true, telemetryDataPhase_, 0, 0);
  });
  flush_handle(h);
}

void PackStore::probeRemoteShareUntilLive() {
  if (!isRemoteRepo_) return;
  const std::wstring shareW = RepoShareRoot(repoRoot_.wstring());
  if (shareW.empty()) return;
  const std::string share = narrow(shareW);
  const int probeBudgetSec = 30 * 60;
  int waited = 0;
  while (true) {
    (void)Recovery::ConnectUncRepoIfNeeded(repoRoot_);
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (GetFileAttributesExW(shareW.c_str(), GetFileExInfoStandard, &fa)) {
      Log::Info("repo", "PackStore: share probe ok after " + std::to_string(waited) + "s");
      return;
    }
    if (waited >= probeBudgetSec) {
      DWORD pe = GetLastError();
      throw SmbHandleDeadError(pe,
          std::string("PackStore: share ") + share + " still unreachable after " +
          std::to_string(waited) + "s; aborting recovery (err=" + std::to_string(pe) + ")");
    }
    std::this_thread::sleep_for(std::chrono::seconds(10));
    waited += 10;
    if (telemetryOutput_) {
      Machine::phase(true, "smb_recover", static_cast<uint64_t>(waited),
                     static_cast<uint64_t>(probeBudgetSec));
    }
  }
}

void PackStore::recoverToEmptyCheckpoint() {
  hPack_.reset();
  hIndex_.reset();
  probeRemoteShareUntilLive();

  const uint32_t maxPackId = currentPackId_;
  for (uint32_t pid = 2; pid <= maxPackId; ++pid) {
    fs::path stale = PackPath(repoRoot_, pid);
    std::error_code rmEc;
    fs::remove(stale, rmEc);
    if (!rmEc)
      Log::Info("repo", "PackStore: discarded pack#" + std::to_string(pid) + " during empty recovery");
  }

  currentPackId_ = 1;
  fs::path packPath = PackPath(repoRoot_, currentPackId_);
  hPack_.reset(CreateFileW(packPath.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!hPack_) {
    DWORD e = GetLastError();
    throw std::runtime_error("PackStore: cannot reopen pack for empty recovery: " + narrow(winerr(e)));
  }
  LARGE_INTEGER li{}; li.QuadPart = 0;
  if (!SetFilePointerEx(hPack_.get(), li, nullptr, FILE_BEGIN) || !SetEndOfFile(hPack_.get())) {
    DWORD e = GetLastError();
    throw std::runtime_error("PackStore: SetEndOfFile(pack empty) failed: " + narrow(winerr(e)));
  }
  flushDurable(hPack_.get(), 0, 0);
  packHash_.Reset();
  currentPackPayloadBytes_ = 0;
  bytesSinceFlush_ = 0;

  hIndex_.reset(CreateFileW(indexPath_.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ,
                            nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!hIndex_) {
    DWORD e = GetLastError();
    throw std::runtime_error("PackStore: cannot reopen index for empty recovery: " + narrow(winerr(e)));
  }
  const uint64_t headerBytes = indexV2_ ? (sizeof(uint32_t) * 2) : 0;
  li.QuadPart = (LONGLONG)headerBytes;
  if (!SetFilePointerEx(hIndex_.get(), li, nullptr, FILE_BEGIN) || !SetEndOfFile(hIndex_.get())) {
    DWORD e = GetLastError();
    throw std::runtime_error("PackStore: SetEndOfFile(index empty) failed: " + narrow(winerr(e)));
  }
  flushDurable(hIndex_.get(), 0, 0);
  indexRecordsWritten_ = 0;
  map_.clear();
  lastFlushedPackId_ = 0;
  lastFlushedPackBytes_ = 0;
  lastFlushedIndexRecords_ = 0;
  lastFlushedTaskIndex_ = 0;
  Log::Warn("repo", "PackStore: empty SMB recovery complete; will replay from task 0");
}

// Phase 3 (W12.3): Recover from a mid-backup SMB session drop.
//
// Pre: Put() (or another PackStore path) just threw SmbHandleDeadError; both
//      hPack_ and hIndex_ are presumed dead.
// Post: handles reopened against the live share, pack/index files truncated
//       back to the last successful periodic-flush checkpoint, packHash_
//       rebuilt from the surviving pack bytes, map_ scrubbed of entries
//       that pointed past the checkpoint, currentPackId_ / payload bytes /
//       index record count reset to checkpoint values.
//
// Throws SmbHandleDeadError if the share is still unreachable when the
// retry budget expires, or runtime_error if a non-recoverable inconsistency
// is detected (pack on disk shorter than checkpoint - means we never had
// a coherent state to fall back to; backup must abort).
void PackStore::RecoverFromSmbDrop() {
  if (!smbReopenEnabled_) {
    throw std::runtime_error("PackStore: BSAFE_NO_SMB_REOPEN is set; refusing to attempt SMB session recovery");
  }

  if (telemetryOutput_) Machine::phase(true, "smb_recover", 0, 0);
  if (lastFlushedPackId_ == 0) {
    recoverToEmptyCheckpoint();
    if (telemetryOutput_) Machine::phase(true, telemetryDataPhase_, 0, 0);
    return;
  }

  const std::wstring shareW = RepoShareRoot(repoRoot_.wstring());
  const std::string share = narrow(shareW);

  Log::Warn("repo", std::string("PackStore: recovering from SMB drop; will rewind to checkpoint pack#") +
                       std::to_string(lastFlushedPackId_) + " bytes=" + std::to_string(lastFlushedPackBytes_) +
                       " indexRecords=" + std::to_string(lastFlushedIndexRecords_) +
                       " taskIndex=" + std::to_string(lastFlushedTaskIndex_) +
                       (share.empty() ? "" : (" share=" + share)));

  hPack_.reset();
  hIndex_.reset();
  probeRemoteShareUntilLive();

  // Step 3: truncate any pack file with id > lastFlushedPackId_ (rotated
  // pack created between the checkpoint and the drop). We don't need its
  // content. Best-effort fs::remove.
  for (uint32_t pid = lastFlushedPackId_ + 1; pid <= currentPackId_; ++pid) {
    fs::path stale = PackPath(repoRoot_, pid);
    std::error_code rmEc;
    fs::remove(stale, rmEc);
    if (!rmEc)
      Log::Info("repo", "PackStore: discarded post-checkpoint pack#" + std::to_string(pid));
  }

  // Step 4: open the checkpoint pack, truncate to lastFlushedPackBytes_,
  // recompute packHash_ from disk content.
  currentPackId_ = lastFlushedPackId_;
  fs::path packPath = PackPath(repoRoot_, currentPackId_);
  hPack_.reset(CreateFileW(packPath.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!hPack_) {
    DWORD e = GetLastError();
    throw std::runtime_error("PackStore: cannot reopen checkpoint pack: " + narrow(winerr(e)));
  }
  uint64_t packSize = file_size_bytes(hPack_.get());
  if (packSize < lastFlushedPackBytes_) {
    throw std::runtime_error("PackStore: checkpoint pack shorter on disk than recorded checkpoint (" +
                             std::to_string(packSize) + " < " + std::to_string(lastFlushedPackBytes_) + ")");
  }
  // Truncate the pack back to checkpoint length (drops any post-checkpoint
  // bytes including a partial trailer if the pack had started rotating).
  LARGE_INTEGER li{}; li.QuadPart = (LONGLONG)lastFlushedPackBytes_;
  if (!SetFilePointerEx(hPack_.get(), li, nullptr, FILE_BEGIN) || !SetEndOfFile(hPack_.get())) {
    DWORD e = GetLastError();
    throw std::runtime_error("PackStore: SetEndOfFile(pack) failed during recovery: " + narrow(winerr(e)));
  }
  flushDurable(hPack_.get(), lastFlushedPackBytes_, 0);

  // Rehash the truncated pack so packHash_ matches the current EOF. For a
  // 4 GiB max pack on a local snapshot this is seconds; on UNC it's tens
  // of seconds. Acceptable for a rare recovery event.
  packHash_.Reset();
  li.QuadPart = 0;
  if (!SetFilePointerEx(hPack_.get(), li, nullptr, FILE_BEGIN)) {
    DWORD e = GetLastError();
    throw std::runtime_error("PackStore: seek(pack 0) failed during recovery: " + narrow(winerr(e)));
  }
  {
    constexpr DWORD kReadBuf = 1u << 20;
    std::vector<uint8_t> buf(kReadBuf);
    uint64_t remaining = lastFlushedPackBytes_;
    while (remaining > 0) {
      DWORD want = (remaining > kReadBuf) ? kReadBuf : (DWORD)remaining;
      DWORD got = 0;
      if (!ReadFile(hPack_.get(), buf.data(), want, &got, nullptr) || got == 0) {
        DWORD e = GetLastError();
        throw std::runtime_error("PackStore: rehash ReadFile failed during recovery: " + narrow(winerr(e)));
      }
      packHash_.Update(buf.data(), got);
      remaining -= got;
    }
  }
  // Position for append at the end.
  li.QuadPart = (LONGLONG)lastFlushedPackBytes_;
  if (!SetFilePointerEx(hPack_.get(), li, nullptr, FILE_BEGIN)) {
    DWORD e = GetLastError();
    throw std::runtime_error("PackStore: seek(pack end-after-rehash) failed: " + narrow(winerr(e)));
  }
  currentPackPayloadBytes_ = lastFlushedPackBytes_;
  bytesSinceFlush_ = 0;

  // Step 5: reopen index, truncate to lastFlushedIndexRecords boundary.
  hIndex_.reset(CreateFileW(indexPath_.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!hIndex_) {
    DWORD e = GetLastError();
    throw std::runtime_error("PackStore: cannot reopen index: " + narrow(winerr(e)));
  }
  const uint64_t recBytes = indexV2_ ? sizeof(IndexRecordV2) : sizeof(IndexRecord);
  const uint64_t headerBytes = indexV2_ ? (sizeof(uint32_t) * 2) : 0;
  const uint64_t durableIndexBytes = headerBytes + lastFlushedIndexRecords_ * recBytes;
  li.QuadPart = (LONGLONG)durableIndexBytes;
  if (!SetFilePointerEx(hIndex_.get(), li, nullptr, FILE_BEGIN) || !SetEndOfFile(hIndex_.get())) {
    DWORD e = GetLastError();
    throw std::runtime_error("PackStore: SetEndOfFile(index) failed during recovery: " + narrow(winerr(e)));
  }
  flushDurable(hIndex_.get(), lastFlushedIndexRecords_, 0);
  indexRecordsWritten_ = lastFlushedIndexRecords_;

  // Step 6: scrub map_ of any entry whose loc points past the checkpoint
  // (entries inserted between the last flush and the SMB drop). These
  // ChunkLocs are now stale and would lead to reads past EOF.
  size_t scrubbed = 0;
  for (auto it = map_.begin(); it != map_.end();) {
    const ChunkLoc& loc = it->second;
    bool stale = (loc.packId > lastFlushedPackId_) ||
                 (loc.packId == lastFlushedPackId_ && loc.offset >= lastFlushedPackBytes_);
    if (stale) {
      it = map_.erase(it);
      ++scrubbed;
    } else {
      ++it;
    }
  }

  Log::Warn("repo", "PackStore: SMB recovery complete. scrubbed " + std::to_string(scrubbed) +
                       " stale map entries; replay will resume from task " +
                       std::to_string(lastFlushedTaskIndex_ + 1));

  if (telemetryOutput_) Machine::phase(true, telemetryDataPhase_, 0, 0);
}


static uint32_t pack_trailer_crc(PackTrailer& t) {
  t.crc = 0;
  return crc32(reinterpret_cast<const uint8_t*>(&t), sizeof(PackTrailer) - sizeof(uint32_t));
}

static uint32_t index_checksum_crc(IndexChecksum& c) {
  c.crc = 0;
  return crc32(reinterpret_cast<const uint8_t*>(&c), sizeof(IndexChecksum) - sizeof(uint32_t));
}

static std::array<uint8_t,32> sha256_file(HANDLE h, uint64_t& outBytes) {
  LARGE_INTEGER li{}; li.QuadPart = 0;
  if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN)) {
    DWORD e = GetLastError();
    throw std::runtime_error("Seek file begin failed: " + narrow(winerr(e)));
  }
  Sha256Stream s;
  const uint32_t bufSz = 1u << 20; // 1 MiB
  std::vector<uint8_t> buf(bufSz);
  uint64_t total = 0;
  while (true) {
    DWORD got = 0;
    if (!ReadFile(h, buf.data(), bufSz, &got, nullptr)) {
      DWORD e = GetLastError();
      throw std::runtime_error("Read file failed: " + narrow(winerr(e)));
    }
    if (got == 0) break;
    total += got;
    s.Update(buf.data(), got);
  }
  outBytes = total;
  return s.Final();
}

static void write_index_checksum_atomic(const fs::path& repoRoot, uint64_t indexBytes, uint64_t records, const std::array<uint8_t,32>& sha) {
  IndexChecksum c{};
  c.magic = 0x43495342u; // 'BSIC'
  c.ver = 1;
  c.bytes = indexBytes;
  c.records = records;
  memcpy(c.sha256, sha.data(), 32);
  c.crc = index_checksum_crc(c);

  fs::path chk = RepoIndexChkPath(repoRoot);
  fs::path tmp = RepoManifestsDir(repoRoot) / "index.bsi.chk.tmp";
  UniqueHandle h(CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!h) { DWORD e = GetLastError(); throw std::runtime_error("Create index checksum tmp failed: " + narrow(winerr(e))); }
  write_all(h.get(), &c, sizeof(c));
  flush_handle(h.get());
  CloseHandle(h.release());
  if (!MoveFileExW(tmp.c_str(), chk.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    DWORD e = GetLastError(); throw std::runtime_error("Swap index checksum failed: " + narrow(winerr(e)));
  }
}

static void finalize_pack_with_trailer(HANDLE hPack, uint32_t packId, uint64_t payloadBytes, const std::array<uint8_t,32>& payloadSha) {
  // Seek to end (should be payload end)
  LARGE_INTEGER li{}; li.QuadPart = 0;
  if (!SetFilePointerEx(hPack, li, nullptr, FILE_END)) {
    DWORD e = GetLastError();
    throw std::runtime_error("Seek pack end failed: " + narrow(winerr(e)));
  }

  PackTrailer t{};
  t.magic = 0x54505342u; // 'BSPT'
  t.ver = 1;
  t.packId = packId;
  t.payloadBytes = payloadBytes;
  memcpy(t.payloadSha256, payloadSha.data(), 32);
  t.crc = pack_trailer_crc(t);

  write_all(hPack, &t, sizeof(t));
  flush_handle(hPack);
}

void PackStore::Finalize() {
  // flushDurable surfaces smb_flush itself only if these final flushes block on
  // a slow share, so no eager phase emit here (that only caused UI churn).
  if (hPack_) {
    flushDurable(hPack_.get(), currentPackPayloadBytes_, 0);
  }
  if (hIndex_) {
    flushDurable(hIndex_.get(), indexRecordsWritten_, 0);
  }

  if (hPack_) {
    auto digest = packHash_.Final();
    finalize_pack_with_trailer(hPack_.get(), currentPackId_, currentPackPayloadBytes_, digest);
    CloseHandle(hPack_.release());
  }

  if (hIndex_) {
    uint64_t bytes = 0;
    auto sha = sha256_file(hIndex_.get(), bytes);
    write_index_checksum_atomic(repoRoot_, bytes, indexRecordsWritten_, sha);
    CloseHandle(hIndex_.release());
  }
}

void PackStore::FlushPending() {
  // Audit W5.1: Make sure every chunk that has been Put() so far is durably on
  // disk before the caller commits a manifest that references those chunks.
  // We deliberately flush pack BEFORE index so that, on crash, the index can
  // never be ahead of the pack (we may legitimately lose trailing index
  // records, but they will not point to non-existent pack bytes; load_index()
  // also re-validates this on the next open).
  if (hPack_) {
    flushDurable(hPack_.get(), currentPackPayloadBytes_, 0);
  }
  if (hIndex_) {
    flushDurable(hIndex_.get(), indexRecordsWritten_, 0);
  }
  bytesSinceFlush_ = 0;
  lastFlushTime_ = std::chrono::steady_clock::now();
}

PackStore::~PackStore() {
  try {
    if (lightweight_) {
      if (hPack_) flush_handle(hPack_.get());
      if (hIndex_) flush_handle(hIndex_.get());
    } else {
      Finalize();
    }
  } catch (...) {
    // best-effort: do not throw from destructor
  }
}

bool ReadIndexChecksum(const fs::path& repoRoot, IndexChecksum& out) {
  fs::path chk = RepoIndexChkPath(repoRoot);
  if (!fs::exists(chk)) return false;
  UniqueHandle h(CreateFileW(chk.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!h) return false;
  DWORD got=0;
  IndexChecksum c{};
  if (!ReadFile(h.get(), &c, sizeof(c), &got, nullptr) || got != sizeof(c)) return false;
  if (c.magic != 0x43495342u) return false;
  uint32_t want = c.crc;
  if (index_checksum_crc(c) != want) return false;
  out = c;
  return true;
}

bool WriteIndexChecksumAtomic(const fs::path& repoRoot, uint64_t indexBytes, uint64_t records, const std::array<uint8_t,32>& sha) {
  try { write_index_checksum_atomic(repoRoot, indexBytes, records, sha); return true; }
  catch (...) { return false; }
}

bool ReadPackTrailer(const fs::path& packPath, PackTrailer& out) {
  UniqueHandle h(CreateFileW(packPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!h) return false;
  LARGE_INTEGER sz{};
  if (!GetFileSizeEx(h.get(), &sz) || sz.QuadPart < (LONGLONG)sizeof(PackTrailer)) return false;
  LARGE_INTEGER li{};
  li.QuadPart = -(LONGLONG)sizeof(PackTrailer);
  if (!SetFilePointerEx(h.get(), li, nullptr, FILE_END)) return false;
  DWORD got=0;
  PackTrailer t{};
  if (!ReadFile(h.get(), &t, sizeof(t), &got, nullptr) || got != sizeof(t)) return false;
  if (t.magic != 0x54505342u) return false;
  uint32_t want = t.crc;
  if (pack_trailer_crc(t) != want) return false;
  out = t;
  return true;
}
