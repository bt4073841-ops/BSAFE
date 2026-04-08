#include "index_map_linux.hpp"

#include "crc32_linux.hpp"
#include "repo_paths.hpp"

#include <cstring>
#include <fstream>
#include <stdexcept>

namespace bsafe::index_map {

namespace {

uint32_t record_crc_v1(const packfmt::IndexRecord& rec) {
  return crc32::compute(reinterpret_cast<const uint8_t*>(&rec), sizeof(packfmt::IndexRecord) - sizeof(uint32_t));
}

uint32_t record_crc_v2(const packfmt::IndexRecordV2& rec) {
  return crc32::compute(reinterpret_cast<const uint8_t*>(&rec), sizeof(packfmt::IndexRecordV2) - sizeof(uint32_t));
}

} // namespace

bool RepoHasEncryptedChunksBestEffort(const std::filesystem::path& repoRoot) {
  namespace fs = std::filesystem;
  try {
    fs::path indexPath = bsafe::repo::RepoIndexPath(repoRoot);
    std::ifstream f(indexPath, std::ios::binary);
    if (!f) return false;

    uint32_t fileMagic = 0;
    if (!f.read(reinterpret_cast<char*>(&fileMagic), sizeof(fileMagic))) return false;
    if (fileMagic != packfmt::kIndexFileMagicV2) return false;

    uint32_t version = 0;
    if (!f.read(reinterpret_cast<char*>(&version), sizeof(version))) return false;

    constexpr uint32_t kMaxScanRecords = 20000;
    for (uint32_t i = 0; i < kMaxScanRecords; ++i) {
      packfmt::IndexRecordV2 rec{};
      if (!f.read(reinterpret_cast<char*>(&rec), sizeof(rec))) break;
      if (rec.magic != packfmt::kIndexMagic) break;
      if (record_crc_v2(rec) != rec.crc) break;
      const uint32_t stored = (rec.storedLength != 0) ? rec.storedLength : rec.length;
      if (stored > rec.length) return true;
    }
  } catch (...) {
  }
  return false;
}

ChunkIndexMap::ChunkIndexMap(const std::filesystem::path& repoRoot) {
  namespace fs = std::filesystem;
  fs::path indexPath = bsafe::repo::RepoIndexPath(repoRoot);
  std::ifstream f(indexPath, std::ios::binary);
  if (!f) throw std::runtime_error("Open index failed: " + indexPath.string());

  uint32_t fileMagic = 0;
  if (!f.read(reinterpret_cast<char*>(&fileMagic), sizeof(fileMagic))) return;

  if (fileMagic == packfmt::kIndexFileMagicV2) {
    uint32_t version = 0;
    if (!f.read(reinterpret_cast<char*>(&version), sizeof(version))) return;
    while (true) {
      packfmt::IndexRecordV2 rec{};
      if (!f.read(reinterpret_cast<char*>(&rec), sizeof(rec))) break;
      if (rec.magic != packfmt::kIndexMagic) break;
      if (record_crc_v2(rec) != rec.crc) break;
      ShaKey key{};
      std::memcpy(key.b.data(), rec.sha, 32);
      uint32_t stored = (rec.storedLength != 0) ? rec.storedLength : rec.length;
      map_[key] = packfmt::ChunkLoc{rec.packId, rec.offset, rec.length, stored};
    }
    return;
  }

  packfmt::IndexRecord rec{};
  rec.magic = fileMagic;
  const size_t kTail = sizeof(packfmt::IndexRecord) - sizeof(uint32_t); // sha..crc (52 bytes)
  if (f.read(reinterpret_cast<char*>(&rec.sha), static_cast<std::streamsize>(kTail)) &&
      f.gcount() == static_cast<std::streamsize>(kTail)) {
    if (rec.magic == packfmt::kIndexMagic && record_crc_v1(rec) == rec.crc) {
      ShaKey key{};
      std::memcpy(key.b.data(), rec.sha, 32);
      map_[key] = packfmt::ChunkLoc{rec.packId, rec.offset, rec.length, rec.length};
    }
  }
  while (true) {
    if (!f.read(reinterpret_cast<char*>(&rec), sizeof(rec))) break;
    if (rec.magic != packfmt::kIndexMagic) break;
    if (record_crc_v1(rec) != rec.crc) break;
    ShaKey key{};
    std::memcpy(key.b.data(), rec.sha, 32);
    map_[key] = packfmt::ChunkLoc{rec.packId, rec.offset, rec.length, rec.length};
  }
}

bool ChunkIndexMap::try_get(const std::array<uint8_t, 32>& sha, packfmt::ChunkLoc& out) const {
  ShaKey key{};
  key.b = sha;
  auto it = map_.find(key);
  if (it == map_.end()) return false;
  out = it->second;
  return true;
}

} // namespace bsafe::index_map
