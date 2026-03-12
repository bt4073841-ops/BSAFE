#include "bsafe_crypto.h"

#include <windows.h>
#include <bcrypt.h>

#include <mutex>
#include <stdexcept>
#include <vector>

#pragma comment(lib, "bcrypt.lib")

#ifndef BCRYPT_CHAIN_MODE_GCM
#define BCRYPT_CHAIN_MODE_GCM L"ChainingModeGCM"
#endif
#ifndef BCRYPT_INIT_AUTH_MODE_INFO
#define BCRYPT_INIT_AUTH_MODE_INFO(v) do { (v).cbSize = sizeof(v); (v).dwInfoVersion = 1; (v).pbNonce = nullptr; (v).cbNonce = 0; (v).pbAuthData = nullptr; (v).cbAuthData = 0; (v).pbTag = nullptr; (v).cbTag = 0; (v).pbMacContext = nullptr; (v).cbMacContext = 0; (v).cbAAD = 0; (v).cbData = 0; (v).dwFlags = 0; } while(0)
#endif

struct BcryptAlg {
  BCRYPT_ALG_HANDLE h = nullptr;
  BcryptAlg() {
    if (BCryptOpenAlgorithmProvider(&h, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0)
      throw std::runtime_error("BCryptOpenAlgorithmProvider failed");
  }
  ~BcryptAlg() { if (h) BCryptCloseAlgorithmProvider(h, 0); }
};

std::array<uint8_t, 32> sha256_bytes(const uint8_t* data, size_t len) {
  BcryptAlg alg;

  DWORD objLen = 0, cb = 0;
  if (BCryptGetProperty(alg.h, BCRYPT_OBJECT_LENGTH, (PUCHAR)&objLen, sizeof(objLen), &cb, 0) != 0)
    throw std::runtime_error("BCryptGetProperty(OBJECT_LENGTH) failed");

  DWORD hashLen = 0;
  if (BCryptGetProperty(alg.h, BCRYPT_HASH_LENGTH, (PUCHAR)&hashLen, sizeof(hashLen), &cb, 0) != 0)
    throw std::runtime_error("BCryptGetProperty(HASH_LENGTH) failed");
  if (hashLen != 32) throw std::runtime_error("Unexpected SHA-256 length");

  std::vector<uint8_t> obj(objLen);
  BCRYPT_HASH_HANDLE hHash = nullptr;
  if (BCryptCreateHash(alg.h, &hHash, obj.data(), objLen, nullptr, 0, 0) != 0)
    throw std::runtime_error("BCryptCreateHash failed");

  if (BCryptHashData(hHash, (PUCHAR)data, (ULONG)len, 0) != 0) {
    BCryptDestroyHash(hHash);
    throw std::runtime_error("BCryptHashData failed");
  }

  std::array<uint8_t, 32> out{};
  if (BCryptFinishHash(hHash, out.data(), (ULONG)out.size(), 0) != 0) {
    BCryptDestroyHash(hHash);
    throw std::runtime_error("BCryptFinishHash failed");
  }

  BCryptDestroyHash(hHash);
  return out;
}

std::string hex_encode(const uint8_t* p, size_t n) {
  static const char* hexd = "0123456789abcdef";
  std::string s;
  s.resize(n * 2);
  for (size_t i = 0; i < n; ++i) {
    s[i * 2 + 0] = hexd[(p[i] >> 4) & 0xF];
    s[i * 2 + 1] = hexd[p[i] & 0xF];
  }
  return s;
}

static const char* kBase64Chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string base64_encode(const uint8_t* p, size_t n) {
  std::string out;
  out.reserve(((n + 2) / 3) * 4);
  for (size_t i = 0; i < n; i += 3) {
    unsigned a = p[i];
    unsigned b = (i + 1 < n) ? p[i + 1] : 0;
    unsigned c = (i + 2 < n) ? p[i + 2] : 0;
    out.push_back(kBase64Chars[a >> 2]);
    out.push_back(kBase64Chars[((a & 3) << 4) | (b >> 4)]);
    out.push_back((i + 1 < n) ? kBase64Chars[((b & 15) << 2) | (c >> 6)] : '=');
    out.push_back((i + 2 < n) ? kBase64Chars[c & 63] : '=');
  }
  return out;
}

static int hexval(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
  if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
  return -1;
}

bool hex_decode_32(const std::string& hex, std::array<uint8_t,32>& out) {
  if (hex.size() != 64) return false;
  for (size_t i = 0; i < 32; ++i) {
    int hi = hexval(hex[i*2]);
    int lo = hexval(hex[i*2+1]);
    if (hi < 0 || lo < 0) return false;
    out[i] = (uint8_t)((hi << 4) | lo);
  }
  return true;
}

// CRC32
static uint32_t crc32_table[256];
static std::once_flag crc32_once;

static void crc32_init() {
  for (uint32_t i = 0; i < 256; ++i) {
    uint32_t c = i;
    for (int k = 0; k < 8; ++k) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
    crc32_table[i] = c;
  }
}

uint32_t crc32(const uint8_t* data, size_t len) {
  std::call_once(crc32_once, crc32_init);
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < len; ++i) c = crc32_table[(c ^ data[i]) & 0xFF] ^ (c >> 8);
  return c ^ 0xFFFFFFFFu;
}


// ---- incremental SHA-256 via CNG ----
#include <bcrypt.h>

Sha256Stream::Sha256Stream() {
  BCRYPT_ALG_HANDLE alg = nullptr;
  if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) {
    throw std::runtime_error("BCryptOpenAlgorithmProvider failed");
  }
  alg_ = alg;

  DWORD objLen=0, cb=0;
  if (BCryptGetProperty((BCRYPT_ALG_HANDLE)alg_, BCRYPT_OBJECT_LENGTH, (PUCHAR)&objLen, sizeof(objLen), &cb, 0) != 0) {
    throw std::runtime_error("BCryptGetProperty(OBJECT_LENGTH) failed");
  }
  obj_.resize(objLen);

  BCRYPT_HASH_HANDLE h = nullptr;
  if (BCryptCreateHash((BCRYPT_ALG_HANDLE)alg_, &h, obj_.data(), (ULONG)obj_.size(), nullptr, 0, 0) != 0) {
    throw std::runtime_error("BCryptCreateHash failed");
  }
  hash_ = h;
}

Sha256Stream::~Sha256Stream() {
  if (hash_) { BCryptDestroyHash((BCRYPT_HASH_HANDLE)hash_); hash_ = nullptr; }
  if (alg_)  { BCryptCloseAlgorithmProvider((BCRYPT_ALG_HANDLE)alg_, 0); alg_ = nullptr; }
}

void Sha256Stream::Update(const uint8_t* data, size_t len) {
  if (!hash_) throw std::runtime_error("Sha256Stream used after Final()");
  if (len == 0) return;
  if (len > 0xFFFFFFFFu) throw std::runtime_error("Sha256Stream::Update length exceeds 4 GiB");
  if (BCryptHashData((BCRYPT_HASH_HANDLE)hash_, (PUCHAR)data, (ULONG)len, 0) != 0) {
    throw std::runtime_error("BCryptHashData failed");
  }
}

std::array<uint8_t,32> Sha256Stream::Final() {
  if (!hash_) throw std::runtime_error("Sha256Stream Final() called twice");
  DWORD hashLen=0, cb=0;
  if (BCryptGetProperty((BCRYPT_ALG_HANDLE)alg_, BCRYPT_HASH_LENGTH, (PUCHAR)&hashLen, sizeof(hashLen), &cb, 0) != 0) {
    throw std::runtime_error("BCryptGetProperty(HASH_LENGTH) failed");
  }
  if (hashLen != 32) throw std::runtime_error("Unexpected SHA256 hash length");
  std::array<uint8_t,32> out{};
  if (BCryptFinishHash((BCRYPT_HASH_HANDLE)hash_, out.data(), hashLen, 0) != 0) {
    throw std::runtime_error("BCryptFinishHash failed");
  }
  BCryptDestroyHash((BCRYPT_HASH_HANDLE)hash_);
  hash_ = nullptr;
  return out;
}

void Sha256Stream::Reset() {
  if (hash_) {
    BCryptDestroyHash((BCRYPT_HASH_HANDLE)hash_);
    hash_ = nullptr;
  }
  BCRYPT_HASH_HANDLE h = nullptr;
  if (BCryptCreateHash((BCRYPT_ALG_HANDLE)alg_, &h, obj_.data(), (ULONG)obj_.size(), nullptr, 0, 0) != 0) {
    throw std::runtime_error("BCryptCreateHash failed in Reset");
  }
  hash_ = h;
}

// --- HMAC-SHA256 and PBKDF2 (for key derivation) ---
static constexpr size_t kSha256BlockSize = 64;

static std::array<uint8_t, 32> hmac_sha256(const uint8_t* key, size_t keyLen, const uint8_t* msg, size_t msgLen) {
  uint8_t keyBuf[kSha256BlockSize] = {};
  if (keyLen <= kSha256BlockSize) {
    for (size_t i = 0; i < keyLen; ++i) keyBuf[i] = key[i];
  } else {
    std::array<uint8_t, 32> h = sha256_bytes(key, keyLen);
    memcpy(keyBuf, h.data(), 32);
    keyLen = 32;
  }
  uint8_t ipad[kSha256BlockSize], opad[kSha256BlockSize];
  for (size_t i = 0; i < kSha256BlockSize; ++i) {
    ipad[i] = keyBuf[i] ^ 0x36u;
    opad[i] = keyBuf[i] ^ 0x5Cu;
  }
  std::vector<uint8_t> innerInput(kSha256BlockSize + msgLen);
  memcpy(innerInput.data(), ipad, kSha256BlockSize);
  memcpy(innerInput.data() + kSha256BlockSize, msg, msgLen);
  std::array<uint8_t, 32> inner = sha256_bytes(innerInput.data(), innerInput.size());
  std::vector<uint8_t> outerInput(kSha256BlockSize + 32);
  memcpy(outerInput.data(), opad, kSha256BlockSize);
  memcpy(outerInput.data() + kSha256BlockSize, inner.data(), 32);
  return sha256_bytes(outerInput.data(), outerInput.size());
}

static std::array<uint8_t, 32> pbkdf2_block(const char* password, size_t passwordLen,
  const uint8_t* salt, size_t saltLen, uint32_t iterations, uint32_t blockIndex) {
  std::vector<uint8_t> saltAndIndex(saltLen + 4);
  memcpy(saltAndIndex.data(), salt, saltLen);
  saltAndIndex[saltLen + 0] = (blockIndex >> 24) & 0xFF;
  saltAndIndex[saltLen + 1] = (blockIndex >> 16) & 0xFF;
  saltAndIndex[saltLen + 2] = (blockIndex >> 8) & 0xFF;
  saltAndIndex[saltLen + 3] = blockIndex & 0xFF;
  std::array<uint8_t, 32> u = hmac_sha256(reinterpret_cast<const uint8_t*>(password), passwordLen, saltAndIndex.data(), saltAndIndex.size());
  std::array<uint8_t, 32> t = u;
  for (uint32_t i = 1; i < iterations; ++i) {
    u = hmac_sha256(reinterpret_cast<const uint8_t*>(password), passwordLen, u.data(), 32);
    for (size_t j = 0; j < 32; ++j) t[j] ^= u[j];
  }
  return t;
}

void fill_random(uint8_t* buf, size_t len) {
  if (len == 0) return;
  if (len > 0xFFFFFFFFu) throw std::runtime_error("fill_random length too large");
  if (BCryptGenRandom(nullptr, buf, (ULONG)len, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
    throw std::runtime_error("BCryptGenRandom failed");
}

std::array<uint8_t, 32> derive_key_pbkdf2_sha256(
    const char* password, size_t passwordLen,
    const uint8_t* salt, size_t saltLen,
    uint32_t iterations) {
  if (iterations == 0) iterations = 1;
  if (passwordLen > 0xFFFFFFFFu || saltLen > 0xFFFFFFFFu)
    throw std::runtime_error("PBKDF2 input length too large");
  return pbkdf2_block(password, passwordLen, salt, saltLen, iterations, 1);
}

// --- AES-256-GCM via BCrypt ---
bool aes256_gcm_encrypt(
    const uint8_t* key32, const uint8_t* iv12,
    const uint8_t* plain, size_t plainLen,
    uint8_t* cipherOut, uint8_t* tag16) {
  if (plainLen > 0xFFFFFFFFu) return false;
  BCRYPT_ALG_HANDLE alg = nullptr;
  if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_AES_ALGORITHM, nullptr, 0) != 0) return false;
  struct AlgGuard { BCRYPT_ALG_HANDLE h; ~AlgGuard() { if (h) BCryptCloseAlgorithmProvider(h, 0); } } ag{ alg };

  WCHAR mode[] = BCRYPT_CHAIN_MODE_GCM;
  if (BCryptSetProperty(alg, BCRYPT_CHAINING_MODE, (PUCHAR)mode, (ULONG)(sizeof(mode)), 0) != 0) return false;

  BCRYPT_KEY_HANDLE keyHandle = nullptr;
  if (BCryptGenerateSymmetricKey(alg, &keyHandle, nullptr, 0, (PUCHAR)key32, 32, 0) != 0) return false;
  struct KeyGuard { BCRYPT_KEY_HANDLE h; ~KeyGuard() { if (h) BCryptDestroyKey(h); } } kg{ keyHandle };

  BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO authInfo;
  BCRYPT_INIT_AUTH_MODE_INFO(authInfo);
  authInfo.pbNonce = (PUCHAR)iv12;
  authInfo.cbNonce = 12;
  authInfo.pbTag = tag16;
  authInfo.cbTag = 16;

  ULONG cipherBytes = 0;
  LONG st = (LONG)BCryptEncrypt(keyHandle, (PUCHAR)plain, (ULONG)plainLen, &authInfo, nullptr, 0, cipherOut, (ULONG)plainLen, &cipherBytes, 0);
  return (st == 0 && cipherBytes == plainLen);
}

bool aes256_gcm_decrypt(
    const uint8_t* key32, const uint8_t* iv12,
    const uint8_t* cipher, size_t cipherLen, const uint8_t* tag16,
    uint8_t* plainOut) {
  if (cipherLen > 0xFFFFFFFFu) return false;
  BCRYPT_ALG_HANDLE alg = nullptr;
  if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_AES_ALGORITHM, nullptr, 0) != 0) return false;
  struct AlgGuard { BCRYPT_ALG_HANDLE h; ~AlgGuard() { if (h) BCryptCloseAlgorithmProvider(h, 0); } } ag{ alg };

  WCHAR mode[] = BCRYPT_CHAIN_MODE_GCM;
  if (BCryptSetProperty(alg, BCRYPT_CHAINING_MODE, (PUCHAR)mode, (ULONG)(sizeof(mode)), 0) != 0) return false;

  BCRYPT_KEY_HANDLE keyHandle = nullptr;
  if (BCryptGenerateSymmetricKey(alg, &keyHandle, nullptr, 0, (PUCHAR)key32, 32, 0) != 0) return false;
  struct KeyGuard { BCRYPT_KEY_HANDLE h; ~KeyGuard() { if (h) BCryptDestroyKey(h); } } kg{ keyHandle };

  BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO authInfo;
  BCRYPT_INIT_AUTH_MODE_INFO(authInfo);
  authInfo.pbNonce = (PUCHAR)iv12;
  authInfo.cbNonce = 12;
  authInfo.pbTag = (PUCHAR)tag16;
  authInfo.cbTag = 16;

  ULONG plainBytes = 0;
  LONG st = (LONG)BCryptDecrypt(keyHandle, (PUCHAR)cipher, (ULONG)cipherLen, &authInfo, nullptr, 0, plainOut, (ULONG)cipherLen, &plainBytes, 0);
  return (st == 0 && plainBytes == cipherLen);
}
