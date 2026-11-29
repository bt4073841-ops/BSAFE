#pragma once

#include <cstddef>
#include <cstdint>

namespace bsafe::crc32 {

uint32_t compute(const uint8_t* data, size_t len);

}
