#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <vector>

std::array<uint8_t, 32> sha256_bytes(const uint8_t* data, size_t len);
std::string hex_encode(const uint8_t* p, size_t n);
bool hex_decode_32(const std::string& hex, std::array<uint8_t,32>& out);

/** Base64 standard encode (RFC 4648). */
std::string base64_encode(const uint8_t* p, size_t n);

uint32_t crc32(const uint8_t* data, size_t len);

// --- Encryption at rest (optional) ---
// Fill buf with cryptographically secure random bytes.
void fill_random(uint8_t* buf, size_t len);

// AES-256-GCM: 12-byte IV (nonce), 16-byte tag. Chunk layout in pack: IV(12) || ciphertext || tag(16).
constexpr size_t kEncIVBytes = 12;
constexpr size_t kEncTagBytes = 16;

// Derive 32-byte key from password using PBKDF2-HMAC-SHA256.
std::array<uint8_t, 32> derive_key_pbkdf2_sha256(
  const char* password, size_t passwordLen,
  const uint8_t* salt, size_t saltLen,
  uint32_t iterations);

// One-shot encrypt: plainLen bytes -> cipherOut (same length) + tag (16 bytes). IV must be unique per chunk.
bool aes256_gcm_encrypt(
  const uint8_t* key32, const uint8_t* iv12,
  const uint8_t* plain, size_t plainLen,
  uint8_t* cipherOut, uint8_t* tag16);

// One-shot decrypt: cipherLen bytes + tag16 -> plainOut (same length as cipher).
bool aes256_gcm_decrypt(
  const uint8_t* key32, const uint8_t* iv12,
  const uint8_t* cipher, size_t cipherLen, const uint8_t* tag16,
  uint8_t* plainOut);

// Incremental SHA-256 (for stream sealing)
class Sha256Stream {
public:
  Sha256Stream();
  ~Sha256Stream();
  Sha256Stream(const Sha256Stream&) = delete;
  Sha256Stream& operator=(const Sha256Stream&) = delete;

  void Update(const uint8_t* data, size_t len);
  std::array<uint8_t,32> Final(); // invalidates stream (one-shot final)
  void Reset(); // re-initialize after Final() so the stream can be reused

private:
  void* alg_ = nullptr;
  void* hash_ = nullptr;
  std::vector<uint8_t> obj_;
};