#include "storage_backend.h"
#include "bsafe_format.h" // TimeTFromFileTime

#include <system_error>

// ---------------------------------------------------------------------------
// LocalStorageBackend: the "file" backend. Serves local paths, file:// URIs,
// and UNC/SMB shares (which are just filesystem paths on Windows).
//
// This is a faithful wrapper of the *current* repo I/O behavior, with one
// deliberate addition: every operation honors OpContext's cooperative-cancel
// hook and wall-clock deadline. Large transfers are chunked so cancel/deadline
// are checked between chunks. A single syscall still cannot be interrupted, but
// bounded chunks keep each syscall short, which is what turns an unkillable
// multi-minute SMB stall into something a watchdog/cancel can escape promptly.
// ---------------------------------------------------------------------------

namespace bsafe::storage {

const char* StorageErrorName(StorageError e) {
  switch (e) {
    case StorageError::Ok: return "Ok";
    case StorageError::NotFound: return "NotFound";
    case StorageError::AccessDenied: return "AccessDenied";
    case StorageError::Timeout: return "Timeout";
    case StorageError::Cancelled: return "Cancelled";
    case StorageError::AlreadyExists: return "AlreadyExists";
    case StorageError::NotSupported: return "NotSupported";
    case StorageError::Io: return "Io";
    case StorageError::Invalid: return "Invalid";
  }
  return "Unknown";
}

namespace {

// Transfer granularity for whole-object reads/writes and streaming copies.
// Small enough that each syscall on a healthy share returns quickly (so a
// deadline/cancel between chunks has fine granularity), large enough to keep
// throughput on big packs.
constexpr size_t kChunkBytes = 4u * 1024u * 1024u;

// Map a Win32 error to a StorageError so callers can branch meaningfully.
StorageError MapWinError(DWORD e) {
  switch (e) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
      return StorageError::NotFound;
    case ERROR_ACCESS_DENIED:
    case ERROR_SHARING_VIOLATION:
      return StorageError::AccessDenied;
    case ERROR_FILE_EXISTS:
    case ERROR_ALREADY_EXISTS:
      return StorageError::AlreadyExists;
    case ERROR_SEM_TIMEOUT:
    case WAIT_TIMEOUT:
      return StorageError::Timeout;
    default:
      return StorageError::Io;
  }
}

Status WinErr(StorageError code, const std::string& what, DWORD e) {
  return Status::Err(code, what + ": " + narrow(winerr(e)) + " (" + std::to_string(e) + ")");
}

// Tracks the wall-clock deadline for one operation and lets loops poll both the
// deadline and the caller's cancel hook cheaply.
class Deadline {
public:
  Deadline(const OpContext& ctx, std::chrono::milliseconds fallback)
      : cancelled_(ctx.cancelled) {
    auto budget = ctx.timeout.count() > 0 ? ctx.timeout : fallback;
    if (budget.count() > 0)
      end_ = std::chrono::steady_clock::now() + budget;
  }

  // Returns a non-Ok Status if the op should abort (cancelled or timed out).
  Status check() const {
    if (cancelled_ && cancelled_())
      return Status::Err(StorageError::Cancelled, "operation cancelled");
    if (end_ != std::chrono::steady_clock::time_point{} &&
        std::chrono::steady_clock::now() >= end_)
      return Status::Err(StorageError::Timeout, "operation timed out");
    return Status::OK();
  }

private:
  std::function<bool()> cancelled_;
  std::chrono::steady_clock::time_point end_{};
};

}  // namespace

// Split a location into scheme + remainder. Plain OS paths and file:// URIs
// resolve to "file"; anything of the form "<scheme>://..." keeps its scheme.
std::string ParseStorageScheme(const std::string& location) {
  auto pos = location.find("://");
  if (pos == std::string::npos)
    return "file"; // bare path (C:\..., \\server\share, /mnt/...)
  std::string scheme = location.substr(0, pos);
  for (auto& c : scheme) c = (char)std::tolower((unsigned char)c);
  if (scheme == "file") return "file";
  return scheme;
}

namespace {

// Convert a StorageConfig.location into a root fs::path for the local backend.
// Accepts bare OS paths, UNC paths, and file:// URIs.
fs::path LocalRootFromLocation(const std::string& location) {
  if (location.rfind("file://", 0) == 0) {
    std::string rest = location.substr(7);
    // file:///C:/repo -> strip the leading '/', file://server/share stays UNC-ish.
    if (rest.size() >= 3 && rest[0] == '/' && std::isalpha((unsigned char)rest[1]) && rest[2] == ':')
      rest = rest.substr(1);
    for (auto& c : rest) if (c == '/') c = '\\';
    return fs::path(widen(rest));
  }
  return fs::path(widen(location));
}

// Resolve a repo-relative key to an absolute path under root, rejecting any
// component that would escape the root (traversal defense).
bool ResolveKey(const fs::path& root, const std::string& key, fs::path& out, Status& st) {
  if (key.empty()) { out = root; return true; }
  fs::path rel;
  std::string comp;
  auto flush = [&](void) -> bool {
    if (comp.empty()) return true;
    if (comp == "..") {
      st = Status::Err(StorageError::Invalid, "key escapes repo root: " + key);
      return false;
    }
    if (comp != ".") rel /= widen(comp);
    comp.clear();
    return true;
  };
  for (char c : key) {
    if (c == '/' || c == '\\') { if (!flush()) return false; }
    else comp.push_back(c);
  }
  if (!flush()) return false;
  out = root / rel;
  return true;
}

class LocalReader : public ObjectReader {
public:
  LocalReader(UniqueHandle h, uint64_t size) : h_(std::move(h)), size_(size) {}

  size_t Read(void* buf, size_t len, Status& st) override {
    st = Status::OK();
    if (len == 0) return 0;
    DWORD want = (DWORD)std::min<size_t>(len, kChunkBytes);
    DWORD got = 0;
    try {
      read_file_once_or_eof(h_.get(), buf, want, got);
    } catch (const std::exception& e) {
      st = Status::Err(StorageError::Io, std::string("read failed: ") + e.what());
      return 0;
    }
    return (size_t)got;
  }

  bool Seek(uint64_t offset, Status& st) override {
    LARGE_INTEGER li; li.QuadPart = (LONGLONG)offset;
    if (!SetFilePointerEx(h_.get(), li, nullptr, FILE_BEGIN)) {
      st = WinErr(StorageError::Io, "seek failed", GetLastError());
      return false;
    }
    st = Status::OK();
    return true;
  }

  uint64_t Size() const override { return size_; }

private:
  UniqueHandle h_;
  uint64_t size_;
};

// Writer that streams into a temp file next to the target, then renames on
// Close(). This gives all-or-nothing semantics even for the streaming path:
// a crash mid-write leaves only a .tmp that the caller / GC can sweep.
class LocalWriter : public ObjectWriter {
public:
  LocalWriter(UniqueHandle h, fs::path tempPath, fs::path finalPath)
      : h_(std::move(h)), temp_(std::move(tempPath)), final_(std::move(finalPath)) {}

  ~LocalWriter() override { if (!closed_) Abort(); }

  bool Write(const void* data, size_t len, Status& st) override {
    st = Status::OK();
    const char* p = static_cast<const char*>(data);
    size_t remaining = len;
    try {
      while (remaining > 0) {
        size_t n = std::min(remaining, kChunkBytes);
        write_all(h_.get(), p, n);
        p += n;
        remaining -= n;
      }
    } catch (const std::exception& e) {
      st = Status::Err(StorageError::Io, std::string("write failed: ") + e.what());
      return false;
    }
    return true;
  }

  bool Flush(Status& st) override {
    try { flush_handle(h_.get()); }
    catch (const std::exception& e) {
      st = Status::Err(StorageError::Io, std::string("flush failed: ") + e.what());
      return false;
    }
    st = Status::OK();
    return true;
  }

  bool Close(Status& st) override {
    if (closed_) { st = Status::OK(); return true; }
    try { flush_handle(h_.get()); } catch (...) {}
    h_.reset();
    if (!MoveFileExW(temp_.c_str(), final_.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
      st = WinErr(StorageError::Io, "commit-on-close failed", GetLastError());
      std::error_code ec; fs::remove(temp_, ec);
      return false;
    }
    closed_ = true;
    st = Status::OK();
    return true;
  }

  void Abort() override {
    if (closed_) return;
    h_.reset();
    std::error_code ec; fs::remove(temp_, ec);
    closed_ = true;
  }

private:
  UniqueHandle h_;
  fs::path temp_;
  fs::path final_;
  bool closed_ = false;
};

class LocalStorageBackend : public StorageBackend {
public:
  LocalStorageBackend(fs::path root, std::chrono::milliseconds defTimeout)
      : root_(std::move(root)), defTimeout_(defTimeout) {}

  const std::string& Scheme() const override { return scheme_; }

  BackendCaps Caps() const override {
    BackendCaps c;
    c.atomicRename = true;        // NTFS/SMB MoveFileEx is atomic within a volume/share
    c.randomWriteInPlace = true;  // real files are seekable
    c.listing = true;
    c.caseSensitiveKeys = false;  // Windows filesystem
    c.crossProcessLock = true;    // RepoLock lockfile semantics apply
    c.maxSingleObjectBytes = 0;   // unlimited
    return c;
  }

  Status Stat(const std::string& key, ObjectStat& out, const OpContext& ctx) override {
    Deadline dl(ctx, defTimeout_);
    if (auto s = dl.check(); !s) return s;
    fs::path p; Status ks; if (!ResolveKey(root_, key, p, ks)) return ks;
    std::error_code ec;
    auto stt = fs::status(p, ec);
    out = ObjectStat{};
    if (ec || !fs::exists(stt)) { out.exists = false; return Status::OK(); }
    out.exists = true;
    out.isDir = fs::is_directory(stt);
    if (!out.isDir) {
      out.size = (uint64_t)fs::file_size(p, ec);
      auto ft = fs::last_write_time(p, ec);
      if (!ec) out.mtimeUnix = (int64_t)TimeTFromFileTime(ft);
    }
    return Status::OK();
  }

  bool Exists(const std::string& key, const OpContext& ctx) override {
    ObjectStat s; Stat(key, s, ctx); return s.exists;
  }

  Status ReadAll(const std::string& key, std::string& out, const OpContext& ctx) override {
    out.clear();
    Deadline dl(ctx, defTimeout_);
    Status open; auto r = OpenRead(key, open, ctx);
    if (!r) return open;
    std::string buf(kChunkBytes, '\0');
    for (;;) {
      if (auto s = dl.check(); !s) return s;
      Status rs; size_t n = r->Read(&buf[0], buf.size(), rs);
      if (!rs) return rs;
      if (n == 0) break;
      out.append(buf.data(), n);
    }
    return Status::OK();
  }

  Status WriteAll(const std::string& key, const void* data, size_t len, const OpContext& ctx) override {
    Deadline dl(ctx, defTimeout_);
    Status open; auto w = OpenWrite(key, open, ctx);
    if (!w) return open;
    const char* p = static_cast<const char*>(data);
    size_t remaining = len;
    while (remaining > 0) {
      if (auto s = dl.check(); !s) { w->Abort(); return s; }
      size_t n = std::min(remaining, kChunkBytes);
      Status ws;
      if (!w->Write(p, n, ws)) { w->Abort(); return ws; }
      p += n; remaining -= n;
    }
    Status cs;
    if (!w->Close(cs)) return cs;
    return Status::OK();
  }

  Status Remove(const std::string& key, const OpContext& ctx) override {
    Deadline dl(ctx, defTimeout_);
    if (auto s = dl.check(); !s) return s;
    fs::path p; Status ks; if (!ResolveKey(root_, key, p, ks)) return ks;
    std::error_code ec;
    if (!fs::exists(p, ec)) return Status::Err(StorageError::NotFound, "not found: " + key);
    fs::remove_all(p, ec);
    if (ec) return Status::Err(StorageError::Io, "remove failed: " + ec.message());
    return Status::OK();
  }

  Status List(const std::string& prefix, std::vector<ObjectEntry>& out, const OpContext& ctx) override {
    out.clear();
    Deadline dl(ctx, defTimeout_);
    fs::path dir; Status ks; if (!ResolveKey(root_, prefix, dir, ks)) return ks;
    std::error_code ec;
    if (!fs::is_directory(dir, ec))
      return Status::Err(StorageError::NotFound, "not a directory: " + prefix);
    std::string keyBase = prefix;
    if (!keyBase.empty() && keyBase.back() != '/') keyBase.push_back('/');
    for (fs::directory_iterator it(dir, ec), end; it != end; it.increment(ec)) {
      if (ec) return Status::Err(StorageError::Io, "list failed: " + ec.message());
      if (auto s = dl.check(); !s) return s;
      const auto& de = *it;
      ObjectEntry e;
      e.name = narrow(de.path().filename().wstring());
      e.key = keyBase + e.name;
      std::error_code ec2;
      e.isDir = de.is_directory(ec2);
      if (!e.isDir) {
        e.size = (uint64_t)de.file_size(ec2);
        auto ft = de.last_write_time(ec2);
        if (!ec2) e.mtimeUnix = (int64_t)TimeTFromFileTime(ft);
      }
      out.push_back(std::move(e));
    }
    return Status::OK();
  }

  Status MakeDir(const std::string& key, const OpContext& ctx) override {
    Deadline dl(ctx, defTimeout_);
    if (auto s = dl.check(); !s) return s;
    fs::path p; Status ks; if (!ResolveKey(root_, key, p, ks)) return ks;
    try { ensure_dir(p); }
    catch (const std::exception& e) {
      return Status::Err(StorageError::Io, std::string("mkdir failed: ") + e.what());
    }
    return Status::OK();
  }

  std::unique_ptr<ObjectReader> OpenRead(const std::string& key, Status& st, const OpContext& ctx) override {
    (void)ctx;
    fs::path p; if (!ResolveKey(root_, key, p, st)) return nullptr;
    HANDLE h = CreateFileW(p.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
      DWORD e = GetLastError();
      st = WinErr(MapWinError(e), "open for read failed: " + key, e);
      return nullptr;
    }
    UniqueHandle uh(h);
    uint64_t size = file_size_bytes(uh.get());
    st = Status::OK();
    return std::make_unique<LocalReader>(std::move(uh), size);
  }

  std::unique_ptr<ObjectWriter> OpenWrite(const std::string& key, Status& st, const OpContext& ctx) override {
    (void)ctx;
    fs::path finalPath; if (!ResolveKey(root_, key, finalPath, st)) return nullptr;
    try { ensure_parent_dir(finalPath); }
    catch (const std::exception& e) {
      st = Status::Err(StorageError::Io, std::string("prepare write dir failed: ") + e.what());
      return nullptr;
    }
    fs::path tempPath = finalPath;
    tempPath += L".bstmp";
    HANDLE h = CreateFileW(tempPath.c_str(), GENERIC_WRITE,
                           FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
      DWORD e = GetLastError();
      st = WinErr(MapWinError(e), "open for write failed: " + key, e);
      return nullptr;
    }
    st = Status::OK();
    return std::make_unique<LocalWriter>(UniqueHandle(h), std::move(tempPath), std::move(finalPath));
  }

  Status Commit(const std::string& tempKey, const std::string& finalKey, const OpContext& ctx) override {
    Deadline dl(ctx, defTimeout_);
    if (auto s = dl.check(); !s) return s;
    fs::path tp, fp; Status ks;
    if (!ResolveKey(root_, tempKey, tp, ks)) return ks;
    if (!ResolveKey(root_, finalKey, fp, ks)) return ks;
    try { ensure_parent_dir(fp); } catch (...) {}
    if (!MoveFileExW(tp.c_str(), fp.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
      DWORD e = GetLastError();
      return WinErr(MapWinError(e), "commit failed: " + tempKey + " -> " + finalKey, e);
    }
    return Status::OK();
  }

private:
  fs::path root_;
  std::chrono::milliseconds defTimeout_;
  std::string scheme_ = "file";
};

}  // namespace

std::unique_ptr<StorageBackend> MakeStorageBackend(const StorageConfig& cfg, Status& st) {
  std::string scheme = ParseStorageScheme(cfg.location);
  if (scheme == "file") {
    fs::path root = LocalRootFromLocation(cfg.location);
    if (root.empty()) {
      st = Status::Err(StorageError::Invalid, "empty storage location");
      return nullptr;
    }
    st = Status::OK();
    return std::make_unique<LocalStorageBackend>(std::move(root), cfg.defaultTimeout);
  }

  // Future backends plug in here. Each maps the same StorageBackend surface onto
  // its SDK, translating OpContext.timeout/cancelled into the SDK's own request
  // timeouts and abort tokens.
  //   - "s3"    : AWS S3 / S3-compatible (MinIO, Wasabi, B2)
  //   - "azure" : Azure Blob Storage
  //   - "sftp"  : SSH file transfer
  //   - "gcs"   : Google Cloud Storage
  st = Status::Err(StorageError::NotSupported,
                   "storage scheme not yet implemented: '" + scheme +
                       "' (only 'file' local/UNC is available today)");
  return nullptr;
}

}  // namespace bsafe::storage
