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

std::string PasswordFromSource(const std::string& passwordSource);

// PBKDF2-HMAC-SHA256, 32-byte key (same as Windows bsafe). Requires OpenSSL in this build.
std::array<uint8_t, 32> DeriveKeyPbkdf2Sha256(const char* password, size_t passwordLen, const uint8_t* salt,
                                              size_t saltLen, uint32_t iterations);

// AES-256-GCM: IV 12, tag 16, ciphertext same length as plaintext chunk. Requires OpenSSL.
bool Aes256GcmDecrypt(const uint8_t* key32, const uint8_t* iv12, const uint8_t* cipher, size_t cipherLen,
                      const uint8_t* tag16, uint8_t* plainOut);

void SecureZero(void* p, size_t n);

} // namespace repo_crypto
} // namespace bsafe
