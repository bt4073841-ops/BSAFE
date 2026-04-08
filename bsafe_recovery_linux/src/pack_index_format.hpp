#pragma once

#include <array>
#include <cstdint>

namespace bsafe::packfmt {

#pragma pack(push, 1)
struct IndexRecord {
  uint32_t magic = 0;
  uint8_t sha[32]{};
  uint32_t packId = 0;
  uint64_t offset = 0;
  uint32_t length = 0;
  uint32_t crc = 0;
};

struct IndexRecordV2 {
  uint32_t magic = 0;
  uint8_t sha[32]{};
  uint32_t packId = 0;
  uint64_t offset = 0;
  uint32_t length = 0;
  uint32_t storedLength = 0;
  uint32_t crc = 0;
};
#pragma pack(pop)

static_assert(sizeof(IndexRecord) == 56, "IndexRecord packed size");
static_assert(sizeof(IndexRecordV2) == 60, "IndexRecordV2 packed size");

constexpr uint32_t kIndexMagic = 0x31534942u;     // 'BSI1'
constexpr uint32_t kIndexFileMagicV2 = 0x32534942u; // 'BSI2'

struct ChunkLoc {
  uint32_t packId = 0;
  uint64_t offset = 0;
  uint32_t length = 0;
  uint32_t storedLength = 0;
};

struct ManifestEntry {
  uint64_t off = 0;
  uint32_t len = 0;
  std::array<uint8_t, 32> sha{};
};

} // namespace bsafe::packfmt
