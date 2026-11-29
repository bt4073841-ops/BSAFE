#pragma once

#include <cstddef>
#include <cstdint>

namespace bsafe::xpress {

// Decompress one XPRESS Huffman block (Windows Compress API / WIM-style XPRESS).
// Returns false on corrupt input or size mismatch.
bool DecompressHuffman(const uint8_t* compressed, size_t compressed_size, uint8_t* out, size_t out_size);

} // namespace bsafe::xpress
