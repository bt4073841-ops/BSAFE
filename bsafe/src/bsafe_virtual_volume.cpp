#include "bsafe_virtual_volume.h"

#include "bsafe_compress.h"
#include "bsafe_log.h"
#include "bsafe_manifest_chain.h"

#include <algorithm>
#include <stdexcept>

VirtualVolume::VirtualVolume(const fs::path& repoRoot, const fs::path& manifestPath, Options opt)
  : repoRoot_(repoRoot), manifestPath_(manifestPath), opt_(opt), index_(repoRoot)
{
  if (repoRoot_.empty()) throw std::runtime_error("VirtualVolume: repoRoot is required");
  if (manifestPath_.empty()) throw std::runtime_error("VirtualVolume: manifestPath is required");

  meta_ = ReadManifestMeta(manifestPath_);
  {
    auto chain = ManifestChain::Resolve(repoRoot_, manifestPath_);
    entries_ = std::move(chain.resolvedEntriesByOffset);
  }

  if (opt_.cacheChunks == 0) opt_.cacheChunks = 1;
  cache_.reserve(opt_.cacheChunks);
}

const ManifestEntry* VirtualVolume::find_entry_for_offset(uint64_t offset) const {
  // Find the last entry whose off <= offset, then ensure offset < off+len.
  if (entries_.empty()) return nullptr;
  size_t lo = 0, hi = entries_.size();
  while (lo < hi) {
    size_t mid = (lo + hi) / 2;
    if (entries_[mid].off <= offset) lo = mid + 1;
    else hi = mid;
  }
  if (lo == 0) return nullptr;
  const ManifestEntry& e = entries_[lo - 1];
  if (offset >= e.off && offset < e.off + e.len) return &e;
  return nullptr;
}

UniqueHandle& VirtualVolume::get_pack_handle(uint32_t packId) {
  auto it = packs_.find(packId);
  if (it != packs_.end()) return it->second.h;

  fs::path p = PackPath(repoRoot_, packId);
  UniqueHandle h(CreateFileW(p.c_str(), GENERIC_READ,
    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
    FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!h) {
    DWORD e = GetLastError();
    throw std::runtime_error("Open pack failed: " + narrow(p.wstring()) + " : " + narrow(winerr(e)));
  }
  auto ins = packs_.emplace(packId, PackEntry{});
  ins.first->second.h = std::move(h);
  return ins.first->second.h;
}

void VirtualVolume::read_entry_payload(const ManifestEntry& e, std::vector<uint8_t>& outChunk) {
  outChunk.assign(e.len, 0);

  ChunkLoc loc{};
  if (!index_.TryGet(e.sha, loc)) {
    if (!opt_.bestEffort) {
      throw std::runtime_error("Missing chunk in index for sha " + hex_encode(e.sha.data(), e.sha.size()));
    }
    return;
  }

  try {
    UniqueHandle& hp = get_pack_handle(loc.packId);
    outChunk.resize(loc.length);
    ReadChunkPayload(hp.get(), loc, outChunk.data(), opt_.decryptionKey);
    if (outChunk.size() != e.len) {
      if (!opt_.bestEffort) {
        throw std::runtime_error("Chunk length mismatch between manifest and index for sha "
          + hex_encode(e.sha.data(), e.sha.size()) + " manifest_len=" + std::to_string(e.len)
          + " index_len=" + std::to_string(outChunk.size()));
      }
      // Best-effort: truncate or pad for safety.
      if (outChunk.size() > e.len) outChunk.resize(e.len);
      else outChunk.resize(e.len, 0);
    }
  } catch (const std::exception&) {
    if (!opt_.bestEffort) throw;
    outChunk.assign(e.len, 0);
  }
}

VirtualVolume::CacheEntry* VirtualVolume::cache_get(uint64_t off) {
  for (auto& c : cache_) {
    if (c.off == off && !c.data.empty()) {
      c.age = age_++;
      return &c;
    }
  }
  return nullptr;
}

void VirtualVolume::cache_put(uint64_t off, std::vector<uint8_t>&& data) {
  if (data.empty()) return;

  // Replace existing
  for (auto& c : cache_) {
    if (c.off == off) {
      c.data = std::move(data);
      c.age = age_++;
      return;
    }
  }

  if (opt_.cacheChunks == 0) return;
  if (cache_.size() < opt_.cacheChunks) {
    CacheEntry c{};
    c.off = off;
    c.data = std::move(data);
    c.age = age_++;
    cache_.push_back(std::move(c));
    return;
  }

  // Evict LRU (cache_ is non-empty because cacheChunks >= 1 and size >= cacheChunks)
  if (cache_.empty()) return;
  size_t ev = 0;
  uint64_t bestAge = cache_[0].age;
  for (size_t i = 1; i < cache_.size(); ++i) {
    if (cache_[i].age < bestAge) { bestAge = cache_[i].age; ev = i; }
  }
  cache_[ev].off = off;
  cache_[ev].data = std::move(data);
  cache_[ev].age = age_++;
}

void VirtualVolume::ReadAt(uint64_t offset, uint8_t* out, uint32_t len) {
  if (!out || len == 0) return;
  std::memset(out, 0, len);

  uint64_t pos = offset;
  uint32_t left = len;
  while (left > 0) {
    const ManifestEntry* e = find_entry_for_offset(pos);
    if (!e) {
      // Hole: advance to end.
      return; // remaining stays zero
    }

    uint64_t eEnd = e->off + e->len;
    uint64_t take64 = eEnd - pos;
    uint32_t take = (take64 > left) ? left : (uint32_t)take64;

    CacheEntry* c = cache_get(e->off);
    if (!c) {
      std::vector<uint8_t> chunk;
      read_entry_payload(*e, chunk);
      cache_put(e->off, std::move(chunk));
      c = cache_get(e->off);
    }

    if (c && !c->data.empty()) {
      uint64_t rel = pos - e->off;
      if (rel < c->data.size()) {
        uint64_t avail = c->data.size() - (size_t)rel;
        uint32_t copy = (avail < take) ? (uint32_t)avail : take;
        std::memcpy(out + (pos - offset), c->data.data() + (size_t)rel, copy);
      }
    }

    pos += take;
    left -= take;
  }
}

