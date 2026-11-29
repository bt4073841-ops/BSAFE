#pragma once
#include "bsafe_format.h"
#include "bsafe_crypto.h"

#include <array>
#include <atomic>
#include <chrono>
#include <memory>
#include <thread>
#include <unordered_map>

// Encryption at rest: repo.encrypted holds version + 16-byte salt. Key is derived via PBKDF2 from password + salt.
constexpr size_t kRepoEncryptionSaltBytes = 16;
bool IsRepoEncrypted(const fs::path& repoRoot);

// Best-effort detection: return true if the index indicates encrypted chunk payloads exist in this repo
// (storedLength > length in index v2 records). This is useful to detect inconsistent repos where the
// repo.encrypted marker is missing but encrypted data exists.
bool RepoHasEncryptedChunksBestEffort(const fs::path& repoRoot);

// repo.encrypted marker format (v2):
// - 1 byte version
// - 16 bytes salt (public)
// - 4 bytes PBKDF2 iterations (uint32 little-endian)
struct RepoEncryptionParams {
  std::array<uint8_t, kRepoEncryptionSaltBytes> salt{};
  uint32_t iterations = 0;
};

// Read v2 marker. Returns false if missing/invalid/unsupported.
bool ReadRepoEncryptionParams(const fs::path& repoRoot, RepoEncryptionParams& out);
void CreateRepoEncrypted(const fs::path& repoRoot, const RepoEncryptionParams& p);

// Get password from --password spec: "env:VARNAME", "file:path", or "stdin". Returns empty string on parse error or if source empty.
std::string GetPasswordFromSource(const std::string& passwordSource);

enum class PasswordSourceKind {
  Empty = 0,
  Env,
  File,
  Stdin,
  Literal,
};

// Classify the --password source string (does not read the password).
PasswordSourceKind ClassifyPasswordSource(const std::string& passwordSource);
inline bool PasswordSourceIsLiteral(const std::string& passwordSource) {
  return ClassifyPasswordSource(passwordSource) == PasswordSourceKind::Literal;
}

// Default PBKDF2 iterations for new encrypted repos (stored in repo.encrypted).
constexpr uint32_t kRepoEncryptionPBKDF2IterationsDefault = 600000;

// RAII: zeros key in destructor. Use with LoadDecryptionKeyIfNeeded or DeriveKeyFromPassword.
struct DecryptionKeyGuard {
  std::array<uint8_t, 32> key{};
  bool loaded = false;
  ~DecryptionKeyGuard() { if (loaded) SecureZeroMemory(key.data(), key.size()); }
};

// Load decryption key if repo is encrypted. Returns true if key loaded (use keyGuard.key.data()), false if repo not encrypted. Throws if encrypted but password missing or salt invalid.
bool LoadDecryptionKeyIfNeeded(const fs::path& repoRoot, const std::string& passwordSource, DecryptionKeyGuard& keyGuard);


// Derive key from password and salt; clear password after. For backup when creating new encrypted repo. Throws if password empty.
void DeriveKeyFromPassword(const std::string& passwordSource, const uint8_t* salt, size_t saltLen, uint32_t iterations, DecryptionKeyGuard& keyGuard);

class RepoLock {
public:
  explicit RepoLock(const fs::path& repoRoot);
  ~RepoLock();

  RepoLock(const RepoLock&) = delete;
  RepoLock& operator=(const RepoLock&) = delete;

private:
  fs::path lockPath_;
  UniqueHandle h_;
  // Long-job heartbeat: a detached worker bumps the lock-file mtime so other
  // processes can distinguish a live but quiet job from a dead one when deciding
  // whether to reap a stale lock. Only the stop flag is retained here; the thread
  // is detached (never joined) so a wedged network share cannot hang ~RepoLock.
  // The flag is a shared_ptr because the detached thread captures a copy and may
  // outlive this object briefly.
  std::shared_ptr<std::atomic<bool>> hbStop_;
};

class PackStore; // fwd decl for AtomicManifest::commit(PackStore*)

class AtomicManifest {
public:
  AtomicManifest(const fs::path& finalPath, const fs::path& tempDir, bool resume, bool keepOnFailure);
  ~AtomicManifest();

  AtomicManifest(const AtomicManifest&) = delete;
  AtomicManifest& operator=(const AtomicManifest&) = delete;

  void write_line(const std::string& line);
  void flush();
  void commit();

  // Phase 3 (W12.3): SMB session recovery for the manifest temp file.
  // RecoverFromSmbDrop reopens the temp manifest after a SmbHandleDeadError,
  // queries on-disk EOF, and truncates back to durableBytes (so the durable
  // tail is on a known boundary). Caller computes durableBytes from "bytes
  // written before the last successful flush()". The current byte position
  // we believe we have appended to is available via durable_bytes() AFTER
  // every successful flush() (a SmbHandleDeadError invalidates that, hence
  // the caller-provided value).
  void RecoverFromSmbDrop(uint64_t durableBytes);
  // Bytes durably on-disk in the temp manifest (only updated by flush()).
  uint64_t durable_bytes() const { return durableBytes_; }

  // Audit W11.1 P0: explicit durability dependency. When a manifest references
  // chunks that were just written to a PackStore, the caller must guarantee
  // the pack and index bytes are durably on disk *before* the manifest is
  // renamed into place; otherwise a power loss after the rename can leave a
  // committed manifest pointing at torn/zero-length pack bytes.
  //
  // This overload bakes the invariant into the call site: the PackStore is
  // flushed (FlushPending or Finalize) and only then is the manifest
  // committed. Use this whenever the manifest's chunk references depend on
  // writes that have not been Finalize()'d yet (e.g. the lightweight disk
  // backup intermediate manifests). For paths where the caller has already
  // called Finalize() (whole-volume backup) the no-arg commit() is fine; for
  // synthetic manifests that only reference pre-existing chunks, no flush is
  // needed (pass nullptr or use the no-arg overload).
  void commit(PackStore* dependentStore);

  fs::path tmp_path() const { return tmpPath_; }


private:
  fs::path finalPath_;
  fs::path tmpPath_;
  UniqueHandle h_;
  bool committed_ = false;
  bool keepOnFailure_ = false;
  // Phase 3: bytes appended since open. Updated by write_line; flush()
  // promotes pendingBytes_ into durableBytes_ once the OS confirms the
  // flush succeeded. RecoverFromSmbDrop rewinds to durableBytes_.
  uint64_t pendingBytes_ = 0;
  uint64_t durableBytes_ = 0;
};

bool WriteLatestPointerAtomic(const fs::path& repoRoot, const fs::path& manifestFileName);
bool ReadLatestPointer(const fs::path& repoRoot, fs::path& outManifestPath);

// Audit W5.4: Returns true when the repo has no committed data yet (no packs,
// no manifests, no encrypted-marker). Used to decide whether the operator is
// about to *create* a new plaintext repo (which now requires --allow-plaintext)
// vs. *append* to an existing one (which we leave alone for compatibility).
bool IsNewRepo(const fs::path& repoRoot);

// Resolve manifest path from repo and one of: --manifest path, --at prefix, --latest. Throws if none specified or not found.
fs::path ResolveManifestPath(const fs::path& repoRoot, const std::wstring& manifestPathArg, const std::string& atArg, bool useLatest);

// Write a small text file atomically: write temp then MoveFileEx(REPLACE_EXISTING|WRITE_THROUGH).
// Returns false on failure (no throw).
bool WriteTextFileAtomic(const fs::path& finalPath, const std::string& text);

// Read-only index
class IndexReader {
public:
  explicit IndexReader(const fs::path& repoRoot);
  bool TryGet(const std::array<uint8_t,32>& sha, ChunkLoc& out) const;

private:
  struct ShaKey {
    std::array<uint8_t, 32> b{};
    bool operator==(const ShaKey& o) const noexcept { return b == o.b; }
  };
  struct ShaKeyHash {
    size_t operator()(const ShaKey& k) const noexcept;
  };
  std::unordered_map<ShaKey, ChunkLoc, ShaKeyHash> map_;
};

// Sum of pack bytes (compressed/encrypted payload sizes) for unique chunk hashes referenced by the snapshot
// (delta chain resolved). SHA is counted once. Missing index entries are skipped. Returns 0 on failure.
uint64_t ManifestUniqueStoredBytes(const fs::path& repoRoot, const fs::path& manifestBsmPath,
                                   const IndexReader* reuseIndex = nullptr);

// Same for a disk manifest (.bdm): union of chunks from diskmeta and all volume manifests in the .bdm.
uint64_t DiskManifestUniqueStoredBytes(const fs::path& repoRoot, const fs::path& bdmPath);

// Writer store (packs + index)
class PackStore {
public:
  // If encryptionKey is non-null, chunk payloads are encrypted (AES-256-GCM) before writing to pack.
  PackStore(fs::path repoRoot, uint64_t packMaxBytes, bool useCompression = true,
            const std::array<uint8_t, 32>* encryptionKey = nullptr,
            bool telemetryOutput = false);
  ~PackStore();

  // Flush pack/index, finalize current pack, write index checksum, and close handles.
  // Call before committing the manifest so readers see a consistent index when they see the new manifest.
  void Finalize();

  // Audit W5.1: Flush in-flight pack and index writes so the bytes are durable on
  // disk, but DO NOT write the pack trailer or the index checksum (so the pack
  // can still be appended to by the next sub-operation that shares this repo).
  //
  // The disk-backup paths (cmd_backup_disk.cpp) write multiple intermediate
  // manifests against a single PackStore configured with SetLightweight(true).
  // Without this call the pack/index buffers stay in the OS cache until the
  // PackStore destructor runs, which is *after* AtomicManifest::commit(). A
  // power loss in that window leaves a durable manifest referencing chunks
  // whose pack/index bytes never made it to disk. Call FlushPending() right
  // before each intermediate manifest.commit() to close that window.
  void FlushPending();

  // When true, the destructor skips the expensive finalization (pack trailer + full-index SHA-256
  // checksum). Use for intermediate sub-operations in disk backup so only the final operation pays
  // the cost. Per-record CRC still validates the index on next load.
  void SetLightweight(bool v) { lightweight_ = v; }

  // Opt-in defense in depth: when true, Put() re-reads any chunk it would
  // otherwise reuse from the pack and confirms its SHA matches before
  // returning. Costs an extra read per dedup hit; off by default.
  void SetVerifyOnReuse(bool v) { verifyOnReuse_ = v; }

  // PHASE name to restore after smb_flush / smb_recover (e.g. backup_data_parallel).
  void SetTelemetryDataPhase(std::string phase) { telemetryDataPhase_ = std::move(phase); }

  ChunkLoc Put(const std::array<uint8_t,32>& sha, const uint8_t* data, uint32_t len, bool* storedNew);

  // True if this SHA is in the in-memory index (loaded at open plus Puts this run).
  // Safe after Finalize(); not safe concurrently with Put().
  bool Contains(const std::array<uint8_t, 32>& sha) const;

  // -- Phase 3 (W12.3): SMB session recovery --
  //
  // Writer-thread callback to record the highest task index whose chunks have
  // all been Put() so far. Called by cmd_backup's writer right before each
  // chunk it adds. If a later Put() throws SmbHandleDeadError, RecoverFromSmbDrop
  // will return the last task index that is fully durable on disk so the
  // writer can rewind nextTaskIndex and re-feed the worker queue.
  void NotePutTaskIndex(uint64_t taskIndex) { lastPutTaskIndex_ = taskIndex; }
  uint64_t LastFlushedTaskIndex() const { return lastFlushedTaskIndex_; }
  uint32_t LastFlushedPackId() const { return lastFlushedPackId_; }

  // Reopen pack + index handles after a SmbHandleDeadError, truncate pack/
  // index back to the last successful periodic-flush boundary, re-hash the
  // pack from disk to restore packHash_ state, and scrub map_ entries that
  // pointed to bytes we just discarded. Returns true on success; throws
  // (re-raises the underlying SmbHandleDeadError) if the share is still
  // unreachable after the per-handle retry budget. Caller must hold whatever
  // single-writer invariant is normally maintained (PackStore is not
  // thread-safe for concurrent Put/recovery).
  //
  // After this returns, currentPackId_ / currentPackPayloadBytes_ / packHash_
  // / indexRecordsWritten_ / map_ all reflect the durable-on-disk state at
  // the last checkpoint. The writer thread must drop any in-flight manifest
  // lines past lastFlushedTaskIndex_ and re-execute the corresponding
  // tasks. See cmd_backup.cpp writerThread for the integration.
  void RecoverFromSmbDrop();

private:
  fs::path repoRoot_;
  fs::path packsDir_;
  fs::path manifestsDir_;
  fs::path indexPath_;

  uint64_t packMaxBytes_;
  bool useCompression_ = true;
  const std::array<uint8_t, 32>* encryptionKey_ = nullptr;  // null = no encryption
  bool indexV2_ = false;  // true if we wrote v2 header (new repo)
  UniqueHandle hIndex_;
  UniqueHandle hPack_;

  uint32_t currentPackId_ = 1;
  uint64_t currentPackPayloadBytes_ = 0;
  Sha256Stream packHash_;
  uint64_t indexRecordsWritten_ = 0;

  // Periodic flush: flush pack+index every flushIntervalBytes_ instead of every Put().
  // On crash, at most flushIntervalBytes_ of pack data may be lost; index truncation
  // handles the mismatch on resume (CRC validation drops unmatched records).
  // Smaller for UNC paths to avoid FlushFileBuffers pushing too much at once (reduces ERROR_UNEXP_NET_ERR).
  uint64_t flushIntervalBytes_;
  uint64_t bytesSinceFlush_ = 0;
  // Anti-thrash time gate: on a fast share the byte threshold is reached every
  // couple of seconds, which would flush (and stall the writer) far more often
  // than durability needs. We additionally require a minimum wall-clock gap
  // between flushes, unless a hard byte cap is hit (which bounds crash / SMB-drop
  // recovery re-work regardless of speed). Set at construction.
  std::chrono::steady_clock::time_point lastFlushTime_{};
  bool lightweight_ = false;
  bool verifyOnReuse_ = false;

  // Phase 3: durable-on-disk checkpoint snapshot, refreshed inside Put()
  // right after each successful periodic flush (pack flushed AND index
  // flushed). RecoverFromSmbDrop rewinds in-memory state back to this
  // snapshot.
  uint32_t lastFlushedPackId_ = 0;
  uint64_t lastFlushedPackBytes_ = 0;
  uint64_t lastFlushedIndexRecords_ = 0;
  uint64_t lastFlushedTaskIndex_ = 0;  // copied from lastPutTaskIndex_ at flush time
  uint64_t lastPutTaskIndex_ = 0;      // last Put-task index seen via NotePutTaskIndex
  // Phase 3: callers can opt out via BSAFE_NO_SMB_REOPEN=1 (treats every
  // SMB session drop as fatal, restoring pre-W12.3 behavior).
  bool smbReopenEnabled_ = true;
  bool isRemoteRepo_ = false;
  bool telemetryOutput_ = false;
  std::string telemetryDataPhase_ = "backup_data";

  struct ShaKey {
    std::array<uint8_t, 32> b{};
    bool operator==(const ShaKey& o) const noexcept { return b == o.b; }
  };
  struct ShaKeyHash {
    size_t operator()(const ShaKey& k) const noexcept;
  };

  std::unordered_map<ShaKey, ChunkLoc, ShaKeyHash> map_;

  void open_or_create();
  void load_index();
  void open_current_pack();
  void rotate_pack_if_needed(uint32_t nextWriteLen);
  void flushDurable(HANDLE h, uint64_t bytesHint = 0, uint64_t thresholdHint = 0);
  void probeRemoteShareUntilLive();
  void recoverToEmptyCheckpoint();
};


bool WriteIndexChecksumAtomic(const fs::path& repoRoot, uint64_t indexBytes, uint64_t records, const std::array<uint8_t,32>& sha);
bool ReadIndexChecksum(const fs::path& repoRoot, IndexChecksum& out);

bool ReadPackTrailer(const fs::path& packPath, PackTrailer& out);
