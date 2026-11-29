#pragma once
#include "bsafe_common.h"
#include "bsafe_format.h"
#include <vector>

// Uses Windows Compression API (XPRESS). Returns compressed bytes, or empty on failure.
// If compressed size >= uncompressed, caller should store uncompressed.
bool CompressChunk(const uint8_t* data, uint32_t len, std::vector<uint8_t>& out);

// Decompress storedLen bytes from pack into buffer of size uncompressedLen.
bool DecompressChunk(const uint8_t* stored, uint32_t storedLen, uint8_t* out, uint32_t uncompressedLen);

// Read chunk from pack handle (seek to loc.offset, read storedLength bytes; if encryptionKey32 non-null, decrypt first then decompress/copy into out of size loc.length).
void ReadChunkPayload(HANDLE hPack, const ChunkLoc& loc, uint8_t* out, const uint8_t* encryptionKey32 = nullptr);
