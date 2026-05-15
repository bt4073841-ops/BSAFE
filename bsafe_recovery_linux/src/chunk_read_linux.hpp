#pragma once

#include "pack_index_format.hpp"

#include <cstdint>
#include <fstream>

namespace bsafe::chunk_io {

// Extra context after XPRESS decompress failure (successful decrypt narrows troubleshooting).
[[noreturn]] void ThrowChunkDecompressFailed(const packfmt::ChunkLoc& loc, bool afterDecrypt);

// Read one chunk from pack stream (seek to loc.offset). Matches Windows ReadChunkPayload semantics.
void ReadChunkPayload(std::ifstream& pack, const packfmt::ChunkLoc& loc, uint8_t* outPlain,
                      const uint8_t* decryptionKey32);

} // namespace bsafe::chunk_io
