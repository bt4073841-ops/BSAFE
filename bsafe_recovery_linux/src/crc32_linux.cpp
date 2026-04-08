#include "crc32_linux.hpp"

#include <array>
#include <mutex>

namespace bsafe::crc32 {
namespace {

std::once_flag g_once;
std::array<uint32_t, 256> g_table{};

void init_table() {
  for (uint32_t i = 0; i < 256; ++i) {
    uint32_t c = i;
    for (int k = 0; k < 8; ++k) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
    g_table[i] = c;
  }
}

} // namespace

uint32_t compute(const uint8_t* data, size_t len) {
  std::call_once(g_once, init_table);
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < len; ++i) c = g_table[(c ^ data[i]) & 0xFFu] ^ (c >> 8);
  return c ^ 0xFFFFFFFFu;
}

} // namespace bsafe::crc32
