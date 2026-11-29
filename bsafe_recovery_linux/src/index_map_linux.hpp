#pragma once

#include "pack_index_format.hpp"

#include <array>
#include <filesystem>
#include <unordered_map>

namespace bsafe::index_map {

// Scan index.bsi (v2) for storedLength > length (encrypted chunk layout), bounded like Windows get.
bool RepoHasEncryptedChunksBestEffort(const std::filesystem::path& repoRoot);

class ChunkIndexMap {
public:
  explicit ChunkIndexMap(const std::filesystem::path& repoRoot);

  bool try_get(const std::array<uint8_t, 32>& sha, packfmt::ChunkLoc& out) const;

private:
  struct ShaKey {
    std::array<uint8_t, 32> b{};
    bool operator==(const ShaKey& o) const noexcept { return b == o.b; }
  };
  struct ShaHash {
    size_t operator()(const ShaKey& k) const noexcept {
      const uint64_t* p = reinterpret_cast<const uint64_t*>(k.b.data());
      uint64_t h = 1469598103934665603ull;
      for (int i = 0; i < 4; ++i) {
        h ^= p[i];
        h *= 1099511628211ull;
      }
      return static_cast<size_t>(h);
    }
  };
  std::unordered_map<ShaKey, packfmt::ChunkLoc, ShaHash> map_;
};

} // namespace bsafe::index_map
