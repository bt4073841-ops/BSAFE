#include "chunk_read_linux.hpp"

#include "ms_xpress_huffman.h"
#include "repo_crypto_linux.hpp"

#include <cstring>
#include <stdexcept>
#include <vector>

namespace bsafe::chunk_io {

namespace {
constexpr size_t kEncIVBytes = 12;
constexpr size_t kEncTagBytes = 16;
} // namespace

void ReadChunkPayload(std::ifstream& pack, const packfmt::ChunkLoc& loc, uint8_t* outPlain,
                      const uint8_t* decryptionKey32) {
  uint32_t stored = loc.storedLength ? loc.storedLength : loc.length;
  if (!decryptionKey32 && loc.storedLength != 0 && loc.storedLength > loc.length) {
    throw std::runtime_error("Repo contains encrypted chunks but no decryption key supplied (missing --password)");
  }

  pack.clear();
  pack.seekg(static_cast<std::streamoff>(loc.offset), std::ios::beg);
  if (!pack) throw std::runtime_error("Seek pack failed at offset " + std::to_string(loc.offset));

  auto read_all = [&](void* buf, size_t n) {
    if (!pack.read(static_cast<char*>(buf), static_cast<std::streamsize>(n)) ||
        static_cast<size_t>(pack.gcount()) != n)
      throw std::runtime_error("Read pack failed at offset " + std::to_string(loc.offset));
  };

  uint32_t plainStoredLen = stored;
  std::vector<uint8_t> plainBuf;

  if (decryptionKey32 && stored >= kEncIVBytes + kEncTagBytes) {
    uint32_t cipherLen = stored - static_cast<uint32_t>(kEncIVBytes + kEncTagBytes);
    std::vector<uint8_t> ivTagCipher(stored);
    read_all(ivTagCipher.data(), stored);
    plainBuf.resize(cipherLen);
    const uint8_t* iv = ivTagCipher.data();
    const uint8_t* cipher = ivTagCipher.data() + kEncIVBytes;
    const uint8_t* tag = ivTagCipher.data() + kEncIVBytes + cipherLen;
    if (!bsafe::repo_crypto::Aes256GcmDecrypt(decryptionKey32, iv, cipher, cipherLen, tag, plainBuf.data()))
      throw std::runtime_error("Chunk decryption failed");
    plainStoredLen = cipherLen;
    if (plainStoredLen < loc.length) {
      if (!xpress::DecompressHuffman(plainBuf.data(), plainStoredLen, outPlain, loc.length))
        throw std::runtime_error("Decompress chunk failed");
    } else {
      std::memcpy(outPlain, plainBuf.data(), loc.length);
    }
    return;
  }

  if (stored < loc.length) {
    std::vector<uint8_t> tmp(stored);
    read_all(tmp.data(), stored);
    if (!xpress::DecompressHuffman(tmp.data(), stored, outPlain, loc.length))
      throw std::runtime_error("Decompress chunk failed");
  } else {
    read_all(outPlain, loc.length);
  }
}

} // namespace bsafe::chunk_io
