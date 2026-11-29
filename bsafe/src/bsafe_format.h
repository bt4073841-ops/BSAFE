#pragma once
#include "bsafe_common.h"
#include "bsafe_crypto.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <string>
#include <vector>

// Shared time helpers for retention (gc, repack). ISO date or date+time -> UTC time_t.
bool ParseIsoTimestamp(const std::string& s, std::tm& out);
std::time_t TimeUtcFromTm(const std::tm& tm);
std::time_t TimeTFromFileTime(const fs::file_time_type& ftime);

// Sanitize a string for use as a single filename component on Windows.
// Replaces reserved characters (< > : " / \ | ? *) and control chars with '_',
// and trims trailing spaces/dots (which Windows forbids).
std::wstring SanitizeFilenameComponent(std::wstring s);

// Format a byte count as a human-readable string (e.g. "4 GiB", "512 MiB").
std::string FormatSizeBytes(uint64_t bytes);

static constexpr uint32_t kIndexMagic = 0x31534942u;   // 'BSI1' record (v1 index format)
static constexpr uint32_t kIndexFileMagicV2 = 0x32534942u; // 'BSI2' index file with compression support

#pragma pack(push, 1)
struct PackTrailer {
  uint32_t magic;      // 'BSPT'
  uint32_t ver;        // 1
  uint32_t packId;
  uint64_t payloadBytes;
  uint8_t  payloadSha256[32];
  uint32_t crc;        // CRC32 over bytes [magic..payloadSha256]
};
#pragma pack(pop)

#pragma pack(push, 1)
struct IndexChecksum {
  uint32_t magic;   // 'BSIC'
  uint32_t ver;     // 1
  uint64_t bytes;   // bytes of index file
  uint64_t records; // record count
  uint8_t  sha256[32];
  uint32_t crc;     // CRC32 over bytes [magic..sha256]
};
#pragma pack(pop)

#pragma pack(push, 1)
struct IndexRecord {
  uint32_t magic;
  uint8_t  sha[32];
  uint32_t packId;
  uint64_t offset;
  uint32_t length;
  uint32_t crc;  // CRC32 over bytes [magic..length]
};

// Index v2 record (after 8-byte file header): adds storedLength (bytes in pack; if < length, chunk is compressed)
struct IndexRecordV2 {
  uint32_t magic;   // kIndexMagic
  uint8_t  sha[32];
  uint32_t packId;
  uint64_t offset;
  uint32_t length;
  uint32_t storedLength; // bytes actually stored in pack (<= length; if < length, stored data is compressed)
  uint32_t crc;     // CRC32 over bytes [magic..storedLength]
};
#pragma pack(pop)

static_assert(sizeof(IndexRecord) == 56, "IndexRecord must be packed (56 bytes).");
static_assert(sizeof(IndexRecordV2) == 60, "IndexRecordV2 must be packed (60 bytes).");

struct ChunkLoc {
  uint32_t packId = 0;
  uint64_t offset = 0;
  uint32_t length = 0;       // uncompressed size
  uint32_t storedLength = 0; // bytes in pack (0 means same as length, i.e. uncompressed)
};

// Minimal manifest model (JSONL)
struct ManifestMeta {
  uint32_t ver = 0;
  uint64_t size = 0;
  uint32_t chunk = 0;
  std::string ts;
  std::string machine;
  std::string volume;
  std::string fs;
  std::string mode;
  // Optional fields (for delta-chain manifests).
  std::string parent;      // parent manifest filename (relative to manifests/), if any
  uint32_t chainDepth = 0; // 0 for full/base; increments for each delta
};

// Manifest mode strings (meta.mode). Keep consistent across code and docs.
static constexpr const char* kManifestModeNtfsUsedBlocks = "ntfs_used_blocks";
static constexpr const char* kManifestModeNtfsUsedBlocksDelta = "ntfs_used_blocks_delta";
static constexpr const char* kManifestModeNtfsUsedBlocksSynth = "ntfs_used_blocks_synth";

struct ManifestEntry {
  uint64_t off = 0;
  uint32_t len = 0;
  std::array<uint8_t,32> sha{};
};

struct ManifestSeal {
  bool present = false;
  // version=1: legacy stream_sha256 over plaintext bytes of every chunk (read from packs).
  // version=2: manifest_sha256 over (off|len|sha) per entry; no pack reads required.
  uint32_t version = 0;
  std::array<uint8_t,32> streamSha{}; // v1: stream SHA-256; v2: manifest SHA-256.
  uint64_t bytes = 0;                 // total chunk bytes
  uint64_t entries = 0;               // v2 only: number of entries hashed
};

ManifestMeta ReadManifestMeta(const fs::path& manifestPath);
void ReadManifestEntries(const fs::path& manifestPath, std::vector<ManifestEntry>& out);
bool ReadManifestSeal(const fs::path& manifestPath, ManifestSeal& out);

// Return the entries collapsed to a single per-offset last-write-wins copy,
// preserving first-occurrence order. Used by both seal computation and verify
// so a resume that re-emits a small tail still produces a self-consistent
// {entries, bytes, manifest_sha256} triple. Mirrors restore's last-wins logic
// in bsafe_manifest_chain.cpp.
std::vector<ManifestEntry> CanonicalManifestEntries(const std::vector<ManifestEntry>& entries);

// v2 seal: SHA-256 over a deterministic encoding of manifest entries.
// For each entry in supplied order: 8 bytes off LE || 4 bytes len LE || 32 bytes sha.
// Cheap to compute (no pack reads, no decryption) and fully captures manifest content.
std::array<uint8_t,32> ComputeManifestSealV2(const std::vector<ManifestEntry>& entries);

// JSON line, terminated with '\n', suitable for writing to a manifest as the seal:
//   {"seal":{"manifest_sha256":"<hex>","entries":N,"bytes":TOTAL,"v":2}}
std::string BuildManifestSealV2Line(const std::vector<ManifestEntry>& entries);

fs::path RepoDataDir(const fs::path& repoRoot);    // repo/  (all data lives here)
fs::path RepoPacksDir(const fs::path& repoRoot);
fs::path RepoManifestsDir(const fs::path& repoRoot);
fs::path RepoManifestsTempDir(const fs::path& repoRoot);
fs::path RepoIndexPath(const fs::path& repoRoot);
fs::path RepoIndexChkPath(const fs::path& repoRoot);
fs::path RepoBstPath(const fs::path& repoRoot);   // bsafe.bst at repo root (top level)
fs::path RepoLogDir(const fs::path& repoRoot);
fs::path RepoLogPath(const fs::path& repoRoot);
fs::path RepoBootDir(const fs::path& repoRoot);
// Unpacked driver packages for WinPE (copy contents to USB \BSAFE-PE-Drivers\).
fs::path RepoPeDriversDir(const fs::path& repoRoot);
fs::path RepoDisksDir(const fs::path& repoRoot);
// Resolve a plain .bsm filename under repo/manifests with traversal checks.
fs::path SafeRepoManifestPath(const fs::path& repoRoot, const std::wstring& filename);
// Resolve a plain .bdm filename under repo/disks with traversal checks.
fs::path SafeRepoDiskManifestPath(const fs::path& repoRoot, const std::wstring& filename);
// BSAFE on-disk extensions (Explorer type names via Agent/Manager/Flashback MSI):
//   .bst     repo / manager store (bsafe.bst, users.bst)
//   .bse     encrypted store
//   .bsm     volume snapshot manifest
//   .bdm     disk snapshot manifest
//   .bsi     chunk index
//   .bspack  pack payload
//   .bsb     binary blob (LiveGuard generation, gc_refs.bsb)
//   .bscat   file catalog
fs::path RepoGcDir(const fs::path& repoRoot);
fs::path RepoLockPath(const fs::path& repoRoot);
fs::path RepoReportsDir(const fs::path& repoRoot);

std::wstring PackName(uint32_t id);
fs::path PackPath(const fs::path& repoRoot, uint32_t id);
