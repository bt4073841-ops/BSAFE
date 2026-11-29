#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace bsafe {
namespace repo_crypto {

struct RepoEncryptionParams {
  std::array<uint8_t, 16> salt{};
  uint32_t iterations = 0;
};

bool IsRepoEncrypted(const std::filesystem::path& repoRoot);
bool ReadRepoEncryptionParams(const std::filesystem::path& repoRoot, RepoEncryptionParams& out);

// Reads the repo database XML. Plain repos read bsafe.bst as-is. Encrypted repos
// (repo.encrypted present and bsafe.bse on disk) are decrypted with repoKey32 -
// the 32-byte repo key obtained from a password (DeriveKeyPbkdf2Sha256) or from
// an escrow unwrap. Pass repoKey32 = nullptr for a plain repo. Returns false if
// the database is missing, the repo is encrypted but no key was supplied, or the
// decrypt fails. Mirrors the Windows engine's ReadRepoDatabaseXml / BSE1 format.
bool ReadRepoDatabaseXml(const std::filesystem::path& repoRoot, const uint8_t* repoKey32, std::string& xmlOut);

std::string PasswordFromSource(const std::string& passwordSource);

// PBKDF2-HMAC-SHA256, 32-byte key (same as Windows bsafe). Requires OpenSSL in this build.
std::array<uint8_t, 32> DeriveKeyPbkdf2Sha256(const char* password, size_t passwordLen, const uint8_t* salt,
                                              size_t saltLen, uint32_t iterations);

// AES-256-GCM: IV 12, tag 16, ciphertext same length as plaintext chunk. Requires OpenSSL.
// AES-256-GCM: IV 12, tag 16, ciphertext same length as plaintext. Requires OpenSSL.
bool Aes256GcmEncrypt(const uint8_t* key32, const uint8_t* iv12, const uint8_t* plain, size_t plainLen,
                      uint8_t* cipherOut, uint8_t* tagOut16);

bool Aes256GcmDecrypt(const uint8_t* key32, const uint8_t* iv12, const uint8_t* cipher, size_t cipherLen,
                      const uint8_t* tag16, uint8_t* plainOut);

void SecureZero(void* p, size_t n);

// UTF-8 passphrase/password buffer; overwrites memory in the destructor (including on exceptions).
struct SecretString {
  std::string value;
  SecretString() = default;
  explicit SecretString(std::string v) : value(std::move(v)) {}
  ~SecretString() {
    if (!value.empty()) SecureZero(value.data(), value.size());
  }
  SecretString(const SecretString&) = delete;
  SecretString& operator=(const SecretString&) = delete;
};

} // namespace repo_crypto
} // namespace bsafe
