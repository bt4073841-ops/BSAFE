#include "volume_reader_linux.hpp"

#include "chunk_read_linux.hpp"
#include "manifest_io_linux.hpp"
#include "repo_paths.hpp"

#include <cstring>
#include <stdexcept>

namespace bsafe::volume {

VolumeImageReader::VolumeImageReader(std::filesystem::path repoRoot, std::filesystem::path manifestPath,
                                     const uint8_t* decryptionKey32, bool bestEffort)
    : repoRoot_(std::move(repoRoot)), index_(repoRoot_), decryptionKey32_(decryptionKey32), bestEffort_(bestEffort) {
  entries_ = manifest_io::ResolveManifestChain(repoRoot_, manifestPath);
}

const packfmt::ManifestEntry* VolumeImageReader::find_entry_for_offset(uint64_t offset) const {
  if (entries_.empty()) return nullptr;
  size_t lo = 0, hi = entries_.size();
  while (lo < hi) {
    size_t mid = (lo + hi) / 2;
    if (entries_[mid].off <= offset) lo = mid + 1;
    else hi = mid;
  }
  if (lo == 0) return nullptr;
  const packfmt::ManifestEntry& e = entries_[lo - 1];
  if (offset >= e.off && offset < e.off + e.len) return &e;
  return nullptr;
}

VolumeImageReader::ChunkCacheEntry* VolumeImageReader::chunk_cache_get(uint64_t manifestOff) {
  for (auto& c : chunkCache_) {
    if (c.off == manifestOff && !c.data.empty()) {
      c.age = chunkCacheAge_++;
      return &c;
    }
  }
  return nullptr;
}

void VolumeImageReader::chunk_cache_put(uint64_t manifestOff, std::vector<uint8_t>&& data) {
  if (data.empty()) return;

  for (auto& c : chunkCache_) {
    if (c.off == manifestOff) {
      c.data = std::move(data);
      c.age = chunkCacheAge_++;
      return;
    }
  }

  if (chunkCache_.size() < kChunkCacheMax) {
    ChunkCacheEntry c{};
    c.off = manifestOff;
    c.data = std::move(data);
    c.age = chunkCacheAge_++;
    chunkCache_.push_back(std::move(c));
    return;
  }

  size_t ev = 0;
  uint64_t bestAge = chunkCache_[0].age;
  for (size_t i = 1; i < chunkCache_.size(); ++i) {
    if (chunkCache_[i].age < bestAge) {
      bestAge = chunkCache_[i].age;
      ev = i;
    }
  }
  chunkCache_[ev].off = manifestOff;
  chunkCache_[ev].data = std::move(data);
  chunkCache_[ev].age = chunkCacheAge_++;
}

std::ifstream& VolumeImageReader::pack_stream(uint32_t packId) {
  auto it = packs_.find(packId);
  if (it != packs_.end()) return *it->second;

  std::filesystem::path p = bsafe::repo::PackFilePath(repoRoot_, packId);
  auto f = std::make_unique<std::ifstream>(p, std::ios::binary);
  if (!*f) throw std::runtime_error("Open pack failed: " + p.string());
  std::ifstream& ref = *f;
  packs_[packId] = std::move(f);
  return ref;
}

void VolumeImageReader::read_entry_payload(const packfmt::ManifestEntry& e, std::vector<uint8_t>& outChunk) {
  if (ChunkCacheEntry* hit = chunk_cache_get(e.off)) {
    outChunk = hit->data;
    return;
  }

  outChunk.assign(e.len, 0);
  packfmt::ChunkLoc loc{};
  if (!index_.try_get(e.sha, loc)) {
    if (!bestEffort_) throw std::runtime_error("Missing chunk in index for manifest offset " + std::to_string(e.off));
    return;
  }
  try {
    std::ifstream& hp = pack_stream(loc.packId);
    outChunk.resize(loc.length);
    chunk_io::ReadChunkPayload(hp, loc, outChunk.data(), decryptionKey32_);
    if (outChunk.size() != e.len) {
      if (!bestEffort_)
        throw std::runtime_error("Chunk length mismatch at offset " + std::to_string(e.off));
      if (outChunk.size() > e.len) outChunk.resize(e.len);
      else outChunk.resize(e.len, 0);
    }
  } catch (...) {
    if (!bestEffort_) throw;
    outChunk.assign(e.len, 0);
  }

  chunk_cache_put(e.off, std::vector<uint8_t>(outChunk));
}

void VolumeImageReader::read_at(uint64_t offset, uint8_t* out, uint32_t len) {
  if (!out || len == 0) return;
  std::memset(out, 0, len);

  uint64_t pos = offset;
  uint32_t left = len;
  while (left > 0) {
    const packfmt::ManifestEntry* e = find_entry_for_offset(pos);
    if (!e) return;

    uint64_t eEnd = e->off + e->len;
    uint64_t take64 = eEnd - pos;
    uint32_t take = (take64 > left) ? left : static_cast<uint32_t>(take64);

    std::vector<uint8_t> chunk;
    read_entry_payload(*e, chunk);

    if (!chunk.empty()) {
      uint64_t rel = pos - e->off;
      if (rel < chunk.size()) {
        uint64_t avail = chunk.size() - static_cast<size_t>(rel);
        uint32_t copy = (avail < take) ? static_cast<uint32_t>(avail) : take;
        std::memcpy(out + (pos - offset), chunk.data() + static_cast<size_t>(rel), copy);
      }
    }

    pos += take;
    left -= take;
  }
}

} // namespace bsafe::volume
