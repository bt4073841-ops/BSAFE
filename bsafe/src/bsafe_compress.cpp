#include "bsafe_compress.h"
#include "bsafe_common.h"
#include "bsafe_crypto.h"

#include <windows.h>
#include <compressapi.h>

#pragma comment(lib, "Cabinet.lib")

bool CompressChunk(const uint8_t* data, uint32_t len, std::vector<uint8_t>& out) {
  out.clear();
  if (len == 0) return true;

  COMPRESSOR_HANDLE h = nullptr;
  if (!CreateCompressor(COMPRESS_ALGORITHM_XPRESS, nullptr, &h)) return false;

  SIZE_T compressedSize = 0;
  BOOL ok = Compress(h, data, len, nullptr, 0, &compressedSize);
  if (!ok && GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
    CloseCompressor(h);
    return false;
  }

  out.resize(compressedSize);
  ok = Compress(h, data, len, out.data(), compressedSize, &compressedSize);
  CloseCompressor(h);
  if (!ok) {
    out.clear();
    return false;
  }
  out.resize(compressedSize);
  return true;
}

bool DecompressChunk(const uint8_t* stored, uint32_t storedLen, uint8_t* out, uint32_t uncompressedLen) {
  if (uncompressedLen == 0) return (storedLen == 0);
  if (storedLen == 0) return false;

  DECOMPRESSOR_HANDLE h = nullptr;
  if (!CreateDecompressor(COMPRESS_ALGORITHM_XPRESS, nullptr, &h)) return false;

  SIZE_T decodedSize = uncompressedLen;
  BOOL ok = Decompress(h, stored, storedLen, out, uncompressedLen, &decodedSize);
  CloseDecompressor(h);
  return (ok && decodedSize == uncompressedLen);
}

void ReadChunkPayload(HANDLE hPack, const ChunkLoc& loc, uint8_t* out, const uint8_t* encryptionKey32) {
  uint32_t stored = loc.storedLength ? loc.storedLength : loc.length;
  // Safety: compression can only reduce size. If index reports storedLength > length, the stored data must
  // include encryption overhead (IV + tag). Without the decryption key, continuing would silently produce
  // corrupted output. Fail loudly as early as possible.
  if (!encryptionKey32 && loc.storedLength != 0 && loc.storedLength > loc.length) {
    throw std::runtime_error("Repo contains encrypted chunks but no decryption key supplied (missing --password)");
  }
  // Audit (decrypt fail-closed): when a decryption key IS supplied, every
  // encrypted chunk on disk must carry the IV (12) + GCM tag (16) framing, so
  // the stored length can never be smaller than 28. A smaller value means the
  // index record is truncated/corrupt or points at plaintext bytes. Falling
  // through to the plaintext/decompress path below would bypass authentication
  // entirely (returning unverified bytes). Fail loudly instead.
  if (encryptionKey32 && stored < kEncIVBytes + kEncTagBytes) {
    throw std::runtime_error("Encrypted chunk is too small to contain IV+tag (storedLength=" +
                             std::to_string(stored) + "); index record is corrupt");
  }
  LARGE_INTEGER li{}; li.QuadPart = (LONGLONG)loc.offset;
  if (!SetFilePointerEx(hPack, li, nullptr, FILE_BEGIN)) {
    DWORD e = GetLastError();
    throw std::runtime_error("Seek pack failed at offset " + std::to_string(loc.offset) + ": " + narrow(winerr(e)));
  }
  uint32_t plainStoredLen = stored;
  std::vector<uint8_t> plainBuf;
  if (encryptionKey32 && stored >= kEncIVBytes + kEncTagBytes) {
    uint32_t cipherLen = stored - (uint32_t)(kEncIVBytes + kEncTagBytes);
    std::vector<uint8_t> ivTagCipher(stored);
    read_all(hPack, ivTagCipher.data(), stored);
    plainBuf.resize(cipherLen);
    const uint8_t* iv = ivTagCipher.data();
    const uint8_t* cipher = ivTagCipher.data() + kEncIVBytes;
    const uint8_t* tag = ivTagCipher.data() + kEncIVBytes + cipherLen;
    if (!aes256_gcm_decrypt(encryptionKey32, iv, cipher, cipherLen, tag, plainBuf.data()))
      throw std::runtime_error("Chunk decryption failed");
    plainStoredLen = cipherLen;
    if (plainStoredLen < loc.length) {
      if (!DecompressChunk(plainBuf.data(), plainStoredLen, out, loc.length))
        throw std::runtime_error("Decompress chunk failed");
    } else {
      memcpy(out, plainBuf.data(), loc.length);
    }
    return;
  }
  if (stored < loc.length) {
    std::vector<uint8_t> tmp(stored);
    read_all(hPack, tmp.data(), stored);
    if (!DecompressChunk(tmp.data(), stored, out, loc.length))
      throw std::runtime_error("Decompress chunk failed");
  } else {
    read_all(hPack, out, loc.length);
  }
}
