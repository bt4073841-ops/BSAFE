#include "pack_trailer_linux.hpp"

#include "crc32_linux.hpp"

#include <fstream>

namespace bsafe::packfmt {

namespace {

uint32_t pack_trailer_crc_compute(PackTrailer& t) {
  t.crc = 0;
  return bsafe::crc32::compute(reinterpret_cast<const uint8_t*>(&t), sizeof(PackTrailer) - sizeof(uint32_t));
}

} // namespace

bool ReadPackTrailer(const std::filesystem::path& packPath, PackTrailer& out) {
  out = PackTrailer{};
  std::error_code ec;
  const uint64_t sz = std::filesystem::file_size(packPath, ec);
  if (ec || sz < sizeof(PackTrailer)) return false;

  std::ifstream f(packPath, std::ios::binary);
  if (!f) return false;
  f.seekg(static_cast<std::streamoff>(sz - sizeof(PackTrailer)), std::ios::beg);
  PackTrailer t{};
  if (!f.read(reinterpret_cast<char*>(&t), sizeof(t))) return false;
  if (t.magic != kPackTrailerMagic) return false;
  const uint32_t want = t.crc;
  if (pack_trailer_crc_compute(t) != want) return false;
  out = t;
  return true;
}

} // namespace bsafe::packfmt
