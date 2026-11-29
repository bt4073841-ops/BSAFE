#pragma once
#include "bsafe_common.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// ---------------------------------------------------------------------------
// StorageBackend: repo I/O abstraction.
//
// WHY THIS EXISTS
//   Today every repo read/write is a direct std::filesystem / Win32 call on a
//   local or UNC/SMB path. That works, but it has two structural problems that
//   surface as the "backup wedged for days on an ETA of 60 hours" symptom:
//
//     1. A synchronous ReadFile/WriteFile/MoveFileEx against a stalled SMB
//        share can block for the OS SMB timeout (tens of seconds to minutes)
//        with no way for the caller to give up early. There is nothing to
//        cancel because the thread is parked inside a single syscall.
//     2. There is no seam at which to add a *different* store (S3, Azure Blob,
//        SFTP, WebDAV, ...). Every future protocol would otherwise have to be
//        threaded through dozens of call sites that assume a filesystem path.
//
//   StorageBackend is that seam. It expresses repo I/O as a small set of
//   key-addressed operations, each of which takes an OpContext carrying a
//   cooperative-cancel hook and a wall-clock deadline. The local backend
//   honors those by chunking large transfers and checking cancel/deadline
//   between chunks, so a wedged share can be abandoned in bounded time instead
//   of hanging a whole backup. Object-store backends map the same operations
//   onto their SDK's own timeouts.
//
// KEYS
//   Keys are repo-relative, forward-slash separated, e.g. "repo/packs/000001.bsp"
//   or "bsafe.bst". They are backend-neutral: the local backend joins them onto
//   its root path (rejecting traversal), an object backend joins them onto its
//   bucket/prefix. Callers never build absolute OS paths for backend I/O.
//
// SCOPE OF THIS FIRST STEP
//   This header plus the local backend establish the interface and a drop-in
//   implementation of the *current* behavior (local + UNC/SMB) with real
//   cancel/deadline support. Call sites are migrated incrementally afterward;
//   nothing is forced onto the new path until it is proven per-consumer. See
//   docs/developer/bsafe/STORAGE_BACKEND.html for the migration plan.
// ---------------------------------------------------------------------------

namespace bsafe::storage {

// Result of a backend operation. Distinguishes the cases callers must branch on
// (missing object vs. denied vs. timed out vs. cancelled) instead of collapsing
// everything into a thrown runtime_error the way the raw fs calls do.
enum class StorageError {
  Ok = 0,
  NotFound,      // key does not exist
  AccessDenied,  // permissions / share credentials
  Timeout,       // OpContext deadline elapsed
  Cancelled,     // OpContext.cancelled() returned true
  AlreadyExists, // create-new semantics violated
  NotSupported,  // capability not offered by this backend
  Io,            // generic transport/media error
  Invalid,       // bad key / arguments
};

struct Status {
  StorageError code = StorageError::Ok;
  std::string message;

  bool ok() const { return code == StorageError::Ok; }
  explicit operator bool() const { return ok(); }

  static Status OK() { return Status{}; }
  static Status Err(StorageError c, std::string m) { return Status{c, std::move(m)}; }
};

const char* StorageErrorName(StorageError e);

// Per-operation control. Every backend call takes one (defaulted). Both fields
// are optional; a default-constructed OpContext means "no cancel, backend
// default timeout".
struct OpContext {
  // Cooperative cancel. Polled at safe points (between I/O chunks, before
  // blocking syscalls where possible). When it returns true the operation
  // aborts with StorageError::Cancelled. May be empty.
  std::function<bool()> cancelled;

  // Wall-clock budget for the whole operation. Zero means "use the backend's
  // configured default". The local backend enforces this between chunks; it
  // cannot interrupt a single in-flight syscall, but bounded chunk sizes keep
  // each syscall short so the effective granularity is small.
  std::chrono::milliseconds timeout{0};

  // Short diagnostic label (e.g. "pack#42", "index-swap") echoed into log/WARN
  // lines and error messages, mirroring IoContext tagging.
  std::string tag;
};

// Metadata for a single key.
struct ObjectStat {
  bool exists = false;
  bool isDir = false;
  uint64_t size = 0;
  int64_t mtimeUnix = 0; // seconds since epoch (UTC), 0 if unknown
};

// One entry returned by List().
struct ObjectEntry {
  std::string key;       // full repo-relative key
  std::string name;      // leaf component
  bool isDir = false;
  uint64_t size = 0;
  int64_t mtimeUnix = 0;
};

// What a backend can and cannot do. Callers pick a safe strategy from these
// instead of assuming filesystem semantics (e.g. only rely on Commit() being
// atomic when atomicRename is true; fall back to write-then-verify otherwise).
struct BackendCaps {
  // Commit(temp, final) is atomic and durable (NTFS/SMB MoveFileEx). Object
  // stores generally set this false: a "rename" is copy + delete.
  bool atomicRename = false;
  // OpenWrite supports seeking / writing at arbitrary offsets (local: yes;
  // append-only or single-PUT object stores: no).
  bool randomWriteInPlace = false;
  // List() enumerates by prefix.
  bool listing = true;
  // Keys are case-sensitive (NTFS/SMB: false; S3: true). Affects how callers
  // may normalize/compare keys.
  bool caseSensitiveKeys = false;
  // A lockfile-style cross-process advisory lock is meaningful on this backend
  // (RepoLock semantics). Object stores need a different coordination scheme,
  // so this is false there and callers must not assume RepoLock works.
  bool crossProcessLock = false;
  // Largest single object the backend accepts, 0 = effectively unlimited.
  uint64_t maxSingleObjectBytes = 0;
};

// Streaming read handle for large objects (packs). Bounded per-Read; the owning
// backend's OpContext governs cancel/deadline across the read loop.
class ObjectReader {
public:
  virtual ~ObjectReader() = default;
  // Read up to len bytes at the current position. On success returns bytes read
  // (0 == EOF) and leaves st.ok(). On failure returns 0 and sets st.
  virtual size_t Read(void* buf, size_t len, Status& st) = 0;
  // Reposition for the next Read. Requires the object to be seekable.
  virtual bool Seek(uint64_t offset, Status& st) = 0;
  virtual uint64_t Size() const = 0;
};

// Streaming write handle. For temp-then-commit workflows the caller writes to a
// temp key, Close()s, then Commit()s temp -> final on the backend.
class ObjectWriter {
public:
  virtual ~ObjectWriter() = default;
  virtual bool Write(const void* data, size_t len, Status& st) = 0;
  virtual bool Flush(Status& st) = 0;
  // Seal the object (flush + durable close). After Close(), the writer is done.
  virtual bool Close(Status& st) = 0;
  // Discard partial data and best-effort remove any temp object. Safe to call
  // after a failed Write/Close; the destructor also aborts if not Closed.
  virtual void Abort() = 0;
};

class StorageBackend {
public:
  virtual ~StorageBackend() = default;

  // "file", "s3", "azure", "sftp", ...
  virtual const std::string& Scheme() const = 0;
  virtual BackendCaps Caps() const = 0;

  virtual Status Stat(const std::string& key, ObjectStat& out, const OpContext& ctx = {}) = 0;
  virtual bool Exists(const std::string& key, const OpContext& ctx = {}) = 0;

  // Whole-object convenience for small keys (manifests, index checksum, markers).
  virtual Status ReadAll(const std::string& key, std::string& out, const OpContext& ctx = {}) = 0;
  virtual Status WriteAll(const std::string& key, const void* data, size_t len, const OpContext& ctx = {}) = 0;

  virtual Status Remove(const std::string& key, const OpContext& ctx = {}) = 0;
  virtual Status List(const std::string& prefix, std::vector<ObjectEntry>& out, const OpContext& ctx = {}) = 0;
  // Ensure a "directory" key exists. No-op where directories are implicit
  // (object stores); creates intermediate dirs on the local backend.
  virtual Status MakeDir(const std::string& key, const OpContext& ctx = {}) = 0;

  virtual std::unique_ptr<ObjectReader> OpenRead(const std::string& key, Status& st, const OpContext& ctx = {}) = 0;
  virtual std::unique_ptr<ObjectWriter> OpenWrite(const std::string& key, Status& st, const OpContext& ctx = {}) = 0;

  // Make tempKey become finalKey. Atomic + durable when Caps().atomicRename;
  // otherwise best-effort copy + delete. Overwrites finalKey if present.
  virtual Status Commit(const std::string& tempKey, const std::string& finalKey, const OpContext& ctx = {}) = 0;
};

// Configuration for constructing a backend. Extended per-backend over time
// (region/endpoint/credentials for object stores); the local backend only
// needs the location.
struct StorageConfig {
  // Location. Accepted forms for the local backend:
  //   - a plain OS path:      C:\repos\acme   or   \\server\share\acme
  //   - a file URI:           file:///C:/repos/acme
  // Future backends key off the scheme: s3://bucket/prefix, azure://..., sftp://host/path
  std::string location;

  // Optional credentials (SMB connect, object-store auth). Interpreted by the
  // backend; empty means "use ambient/session credentials".
  std::string username;
  std::string password;

  // Default per-operation timeout when OpContext.timeout is zero.
  std::chrono::milliseconds defaultTimeout{std::chrono::minutes(10)};
};

// Split a location into scheme + remainder. Returns "file" for plain OS paths
// and file:// URIs. e.g. "s3://bucket/x" -> ("s3", "bucket/x").
std::string ParseStorageScheme(const std::string& location);

// Construct the backend for cfg.location. Returns nullptr and sets st on error
// (including StorageError::NotSupported for schemes not yet implemented). The
// local backend currently serves "file" (local paths, file:// URIs, and UNC).
std::unique_ptr<StorageBackend> MakeStorageBackend(const StorageConfig& cfg, Status& st);

}  // namespace bsafe::storage
