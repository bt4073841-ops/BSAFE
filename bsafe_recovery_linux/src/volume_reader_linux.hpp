#pragma once

#include "index_map_linux.hpp"
#include "pack_index_format.hpp"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <cstddef>
#include <unordered_map>
#include <vector>

namespace bsafe::volume {

class VolumeImageReader {
public:
  VolumeImageReader(std::filesystem::path repoRoot, std::filesystem::path manifestPath, const uint8_t* decryptionKey32,
                    bool bestEffort);

  void read_at(uint64_t offset, uint8_t* out, uint32_t len);

private:
  const packfmt::ManifestEntry* find_entry_for_offset(uint64_t offset) const;
  std::ifstream& pack_stream(uint32_t packId);
  void read_entry_payload(const packfmt::ManifestEntry& e, std::vector<uint8_t>& outChunk);

  struct ChunkCacheEntry {
    uint64_t off = 0;
    std::vector<uint8_t> data;
    uint64_t age = 0;
  };
  ChunkCacheEntry* chunk_cache_get(uint64_t manifestOff);
  void chunk_cache_put(uint64_t manifestOff, std::vector<uint8_t>&& data);

  std::filesystem::path repoRoot_;
  std::vector<packfmt::ManifestEntry> entries_;
  bsafe::index_map::ChunkIndexMap index_;
  const uint8_t* decryptionKey32_ = nullptr;
  bool bestEffort_ = false;

  std::unordered_map<uint32_t, std::unique_ptr<std::ifstream>> packs_;
  std::vector<ChunkCacheEntry> chunkCache_;
  uint64_t chunkCacheAge_ = 0;
  static constexpr std::size_t kChunkCacheMax = 8;
};

} // namespace bsafe::volume
