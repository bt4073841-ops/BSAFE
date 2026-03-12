#pragma once

#include "bsafe_common.h"
#include "engine_common.h"

#include <functional>

class IImageWriter;

namespace Engine {

struct RestoreManifestOptions {
  fs::path repoRoot;
  fs::path manifestPath;
  uint64_t baseOffset = 0;
  uint64_t progressEveryBytes = 0; // 0 = report each write
  uint64_t maxVolumeBytes = 0;      // 0 = no limit; when set, only restore chunks with off+len <= this (for shrinking)
  bool bestEffort = false;         // zero-fill missing chunks instead of failing
  uint32_t workers = 0;            // 0 = auto (hardware concurrency, capped)
  bool packOrder = false;          // group work by pack and sort by pack offset to reduce seeks
  const uint8_t* decryptionKey = nullptr; // AES-256 key (32 bytes) when repo is encrypted; null otherwise
};

struct RestoreResult {
  uint64_t chunksOk = 0;
  uint64_t chunksMissing = 0;    // missing from index
  uint64_t chunksPackMissing = 0; // in index but pack file gone
  uint64_t bytesWritten = 0;
  uint64_t bytesZeroFilled = 0;
};

// Restore a single volume manifest into an image writer at baseOffset.
// Returns RestoreResult with gap counts (only meaningful when bestEffort=true).
RestoreResult RestoreManifestIntoWriter(const RestoreManifestOptions& opt,
                                        IImageWriter& out,
                                        Reporter* reporter = nullptr);

// Maximum offset+length across manifest entries (bytes that will be written).
uint64_t ManifestUsedBytes(const fs::path& manifestPath);
uint64_t ManifestUsedBytes(const fs::path& repoRoot, const fs::path& manifestPath);

} // namespace Engine

