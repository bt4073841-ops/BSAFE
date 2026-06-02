#include "repo_crypto_linux.hpp"

#include "repo_paths.hpp"

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>

#ifdef BSAFE_HAVE_OPENSSL
#include <openssl/evp.h>
#endif

namespace bsafe {
namespace repo_crypto {

namespace {
constexpr uint8_t kRepoEncryptedVersion = 2;

// bsafe.bse layout (matches Windows encrypt_bse_payload): "BSE1" magic (4 bytes)
// + IV (12) + GCM tag (16) + AES-256-GCM ciphertext (rest).
constexpr size_t kBseIvBytes = 12;
constexpr size_t kBseTagBytes = 16;

bool read_file_bytes(const std::filesystem::path& p, std::string& out) {
  std::ifstream f(p, std::ios::binary);
  if (!f) return false;
  out.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  return true;
}
} // namespace

bool IsRepoEncrypted(const std::filesystem::path& repoRoot) {
  std::error_code ec;
  return std::filesystem::is_regular_file(bsafe::repo::RepoEncryptedMarkerPath(repoRoot), ec) && !ec;
}

bool ReadRepoDatabaseXml(const std::filesystem::path& repoRoot, const uint8_t* repoKey32, std::string& xmlOut) {
  xmlOut.clear();
  const std::filesystem::path bse = repoRoot / "bsafe.bse";
  std::error_code ec;
  if (IsRepoEncrypted(repoRoot) && std::filesystem::is_regular_file(bse, ec)) {
    if (!repoKey32) return false;  // encrypted but caller has no key
    std::string bin;
    if (!read_file_bytes(bse, bin)) return false;
    const size_t header = 4 + kBseIvBytes + kBseTagBytes;
    if (bin.size() < header) return false;
    if (std::memcmp(bin.data(), "BSE1", 4) != 0) return false;
    const uint8_t* iv = reinterpret_cast<const uint8_t*>(bin.data() + 4);
    const uint8_t* tag = reinterpret_cast<const uint8_t*>(bin.data() + 4 + kBseIvBytes);
    const uint8_t* cipher = reinterpret_cast<const uint8_t*>(bin.data() + header);
    const size_t cipherLen = bin.size() - header;
    std::string plain;
    plain.resize(cipherLen);
    if (cipherLen > 0 &&
        !Aes256GcmDecrypt(repoKey32, iv, cipher, cipherLen, tag, reinterpret_cast<uint8_t*>(&plain[0]))) {
      return false;
    }
    xmlOut.swap(plain);
    return true;
  }
  // Plain repo (or an encrypted marker with no bse written yet): read bsafe.bst.
  return read_file_bytes(bsafe::repo::RepoBstPath(repoRoot), xmlOut);
}

bool ReadRepoEncryptionParams(const std::filesystem::path& repoRoot, RepoEncryptionParams& out) {
  std::ifstream f(bsafe::repo::RepoEncryptedMarkerPath(repoRoot), std::ios::binary);
  if (!f) return false;
  uint8_t ver = 0;
  if (!f.read(reinterpret_cast<char*>(&ver), 1) || ver != kRepoEncryptedVersion) return false;
  if (!f.read(reinterpret_cast<char*>(out.salt.data()), out.salt.size())) return false;
  uint32_t it = 0;
  if (!f.read(reinterpret_cast<char*>(&it), sizeof(it))) return false;
  if (it == 0 || it > 50'000'000u) return false;
  out.iterations = it;
  return true;
}

std::string PasswordFromSource(const std::string& passwordSource) {
  if (passwordSource.empty()) return "";
  if (passwordSource.size() >= 4 && passwordSource.compare(0, 4, "env:") == 0) {
    std::string var = passwordSource.substr(4);
    if (var.empty()) return "";
    const char* v = std::getenv(var.c_str());
    return v ? std::string(v) : std::string{};
  }
  if (passwordSource.size() >= 5 && passwordSource.compare(0, 5, "file:") == 0) {
    std::string path = passwordSource.substr(5);
    std::ifstream file(path);
    if (!file) return "";
    std::string line;
    if (!std::getline(file, line)) return "";
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
    return line;
  }
  if (passwordSource == "stdin") {
    std::string line;
    if (!std::getline(std::cin, line)) return "";
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
    return line;
  }
  return passwordSource;
}

void SecureZero(void* p, size_t n) {
  if (!p || n == 0) return;
#ifdef BSAFE_HAVE_OPENSSL
  OPENSSL_cleanse(p, n);
#else
  volatile unsigned char* q = static_cast<unsigned char*>(p);
  while (n--) *q++ = 0;
#endif
}

std::array<uint8_t, 32> DeriveKeyPbkdf2Sha256(const char* password, size_t passwordLen, const uint8_t* salt,
                                              size_t saltLen, uint32_t iterations) {
#ifndef BSAFE_HAVE_OPENSSL
  (void)password;
  (void)passwordLen;
  (void)salt;
  (void)saltLen;
  (void)iterations;
  throw std::runtime_error("Encrypted repo support requires OpenSSL; rebuild bsafe-recovery with OpenSSL enabled.");
#else
  if (iterations == 0) iterations = 1;
  std::array<uint8_t, 32> out{};
  if (PKCS5_PBKDF2_HMAC(password, static_cast<int>(passwordLen), salt, static_cast<int>(saltLen),
                       static_cast<int>(iterations), EVP_sha256(), 32, out.data()) != 1)
    throw std::runtime_error("PBKDF2 key derivation failed");
  return out;
#endif
}

bool Aes256GcmEncrypt(const uint8_t* key32, const uint8_t* iv12, const uint8_t* plain, size_t plainLen,
                      uint8_t* cipherOut, uint8_t* tagOut16) {
#ifndef BSAFE_HAVE_OPENSSL
  (void)key32;
  (void)iv12;
  (void)plain;
  (void)plainLen;
  (void)cipherOut;
  (void)tagOut16;
  return false;
#else
  if (plainLen > 0xFFFFFFFFu) return false;
  EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
  if (!ctx) return false;
  bool ok = false;
  int len = 0;
  int tot = 0;
  if (EVP_EncryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1) goto done;
  if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, 12, nullptr) != 1) goto done;
  if (EVP_EncryptInit_ex(ctx, nullptr, nullptr, key32, iv12) != 1) goto done;
  if (EVP_EncryptUpdate(ctx, cipherOut, &len, plain, static_cast<int>(plainLen)) != 1) goto done;
  tot = len;
  {
    int fin = 0;
    if (EVP_EncryptFinal_ex(ctx, cipherOut + tot, &fin) != 1) goto done;
    tot += fin;
  }
  if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, 16, tagOut16) != 1) goto done;
  ok = (static_cast<size_t>(tot) == plainLen);
done:
  EVP_CIPHER_CTX_free(ctx);
  return ok;
#endif
}

bool Aes256GcmDecrypt(const uint8_t* key32, const uint8_t* iv12, const uint8_t* cipher, size_t cipherLen,
                      const uint8_t* tag16, uint8_t* plainOut) {
#ifndef BSAFE_HAVE_OPENSSL
  (void)key32;
  (void)iv12;
  (void)cipher;
  (void)cipherLen;
  (void)tag16;
  (void)plainOut;
  return false;
#else
  if (cipherLen > 0xFFFFFFFFu) return false;
  EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
  if (!ctx) return false;
  bool ok = false;
  int len = 0;
  int plainLen = 0;
  if (EVP_DecryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1) goto done;
  if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, 12, nullptr) != 1) goto done;
  if (EVP_DecryptInit_ex(ctx, nullptr, nullptr, key32, iv12) != 1) goto done;
  if (EVP_DecryptUpdate(ctx, plainOut, &len, cipher, static_cast<int>(cipherLen)) != 1) goto done;
  plainLen = len;
  if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, 16, const_cast<uint8_t*>(tag16)) != 1) goto done;
  {
    int fin = 0;
    if (EVP_DecryptFinal_ex(ctx, plainOut + plainLen, &fin) != 1) goto done;
    plainLen += fin;
  }
  ok = (static_cast<size_t>(plainLen) == cipherLen);
done:
  EVP_CIPHER_CTX_free(ctx);
  return ok;
#endif
}

} // namespace repo_crypto
} // namespace bsafe
