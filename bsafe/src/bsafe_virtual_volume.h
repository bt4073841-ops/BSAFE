#pragma once

#include "bsafe_common.h"
#include "bsafe_format.h"
#include "bsafe_repo.h"

#include <cstdint>
#include <unordered_map>
#include <vector>

// Virtual read-only volume view backed by a BSAFE manifest + repo packs.
// Supports random reads without reconstructing a full raw image.
class VirtualVolume {
public:
  struct Options {
    bool bestEffort = false;     // if true, missing chunks are returned as zeros
    size_t cacheChunks = 8;      // simple in-memory chunk cache (count)
    const uint8_t* decryptionKey = nullptr; // when repo is encrypted
  };

  VirtualVolume(const fs::path& repoRoot, const fs::path& manifestPath, Options opt = {});

  const ManifestMeta& meta() const { return meta_; }
  const fs::path& manifest_path() const { return manifestPath_; }

  // Read bytes at offset. If data is not present in the manifest, returns zeros.
  void ReadAt(uint64_t offset, uint8_t* out, uint32_t len);

private:
  struct CacheEntry {
    uint64_t off = 0;
    std::vector<uint8_t> data;
    uint64_t age = 0;
  };

  struct PackEntry {
    UniqueHandle h;
  };

  fs::path repoRoot_;
  fs::path manifestPath_;
  Options opt_;

  ManifestMeta meta_{};
  std::vector<ManifestEntry> entries_;
  IndexReader index_;

  // packId -> open handle (read-only)
  std::unordered_map<uint32_t, PackEntry> packs_;

  // simple LRU by age counter
  std::vector<CacheEntry> cache_;
  uint64_t age_ = 1;

  const ManifestEntry* find_entry_for_offset(uint64_t offset) const;
  void read_entry_payload(const ManifestEntry& e, std::vector<uint8_t>& outChunk);
  UniqueHandle& get_pack_handle(uint32_t packId);
  CacheEntry* cache_get(uint64_t off);
  void cache_put(uint64_t off, std::vector<uint8_t>&& data);
};

