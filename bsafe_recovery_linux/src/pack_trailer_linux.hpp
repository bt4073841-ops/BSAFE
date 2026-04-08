#pragma once

#include <cstdint>
#include <filesystem>

namespace bsafe::packfmt {

#pragma pack(push, 1)
struct PackTrailer {
  uint32_t magic = 0;
  uint32_t ver = 0;
  uint32_t packId = 0;
  uint64_t payloadBytes = 0;
  uint8_t payloadSha256[32]{};
  uint32_t crc = 0;
};
#pragma pack(pop)

static_assert(sizeof(PackTrailer) == 56, "PackTrailer size");

constexpr uint32_t kPackTrailerMagic = 0x54505342u; // 'BSPT'

// Validates CRC and magic; returns false if file too small or invalid.
bool ReadPackTrailer(const std::filesystem::path& packPath, PackTrailer& out);

} // namespace bsafe::packfmt
