#include "guid_random_linux.hpp"

#include <fstream>
#include <random>
#include <stdexcept>

namespace bsafe::guid {

namespace {

// Try /dev/urandom first (the canonical entropy source on the live ISO; gives
// kernel-quality entropy with zero allocations). Returns true on success.
bool fill_from_urandom(uint8_t* dst, size_t len) {
  std::ifstream f("/dev/urandom", std::ios::binary);
  if (!f) return false;
  f.read(reinterpret_cast<char*>(dst), static_cast<std::streamsize>(len));
  return f.gcount() == static_cast<std::streamsize>(len);
}

// Portable fallback used on Windows dev hosts (where MSVC's std::random_device
// pulls from BCryptGenRandom / RtlGenRandom). 16 bytes is well within the
// quality budget of std::random_device on every platform we ship to and is
// only ever used to generate VHD/VHDX file-format unique IDs - we need
// uniqueness, not cryptographic guarantees.
void fill_from_random_device(uint8_t* dst, size_t len) {
  std::random_device rd;
  size_t i = 0;
  while (i < len) {
    uint32_t v = rd();
    for (int b = 0; b < 4 && i < len; ++b, ++i) {
      dst[i] = static_cast<uint8_t>((v >> (b * 8)) & 0xFFu);
    }
  }
}

} // namespace

std::array<uint8_t, 16> Generate() {
  std::array<uint8_t, 16> g{};
  if (!fill_from_urandom(g.data(), g.size())) {
    fill_from_random_device(g.data(), g.size());
  }
  // RFC 4122 v4 layout. Byte 7 stores the Data3 high octet; the version nibble
  // sits in its high 4 bits (xxxx........ where x = 0100). Byte 8 stores the
  // Data4 high octet; the variant bits sit in its top 2 bits (10xxxxxx).
  g[7] = static_cast<uint8_t>((g[7] & 0x0Fu) | 0x40u);
  g[8] = static_cast<uint8_t>((g[8] & 0x3Fu) | 0x80u);
  return g;
}

} // namespace bsafe::guid
