#pragma once

#include "bsafe_common.h"

#include <array>
#include <cstdint>
#include <string>

namespace bsafe::recovery_escrow {

// File magic: BSFRKE1 + NUL (8 bytes total)
constexpr uint32_t kFormatVersion = 1u;
constexpr uint32_t kDefaultEscrowIterations = 600000u;

/** Binds escrow to encrypted repo markers and normalized repo path (same CredMan normalization). */
std::array<uint8_t, 32> RepoBindingHash(const fs::path& repoRoot);

/** Encrypt repo chunk/BSE PBKDF key (32 bytes) with recovery passphrase-derived key + AES-GCM. */
void CreateEscrowFile(const fs::path& repoRoot, const std::array<uint8_t, 32>& repoKey,
                      const std::string& recoverySecretUtf8, const fs::path& outFilePath,
                      uint32_t escrowIterations = kDefaultEscrowIterations);

std::array<uint8_t, 32> UnwrapEscrowFile(const fs::path& repoRoot, const fs::path& escrowFilePath,
                                         const std::string& recoverySecretUtf8);

/**
 * Applies UnwrapEscrowFile and installs the repo decryption key for this thread's process-wide override.
 * Clearing happens in the destructor or when moved-from.
 */
class UnlockScope {
public:
  UnlockScope(const fs::path& repoRoot, const fs::path& escrowFilePath, const std::string& recoverySecretUtf8);
  ~UnlockScope();
  UnlockScope(const UnlockScope&) = delete;
  UnlockScope& operator=(const UnlockScope&) = delete;
  UnlockScope(UnlockScope&& o) noexcept;
  UnlockScope& operator=(UnlockScope&& o) noexcept;

private:
  bool installed_{false};
};

void ExportRecoveryKit(const fs::path& repoRoot, const fs::path& outDirectory, const std::string& operatorLabel);

} // namespace bsafe::recovery_escrow
