#pragma once

#include "bsafe_common.h"

#include <array>
#include <cstdint>
#include <string>

namespace bsafe::recovery_escrow {

// File magic: BSFRKE1 + NUL (8 bytes total)
constexpr uint32_t kFormatVersion = 1u;
constexpr uint32_t kDefaultEscrowIterations = 600000u;

/**
 * Binds escrow to encrypted repo markers and normalized repo path.
 *
 * The CredMan-style path normalization (lowercase, trailing separators
 * stripped, `\` preferred) is mixed into the hash so a .bsescrow cannot be
 * mistaken for one created against a different repo at the same UNC.
 *
 * `bindingPathOverrideUtf16` (default empty) replaces the repo-root-derived
 * suffix when the operator restores from a different mount point than the
 * one the agent used at escrow-create time. Pass the
 * "Credential-normalized repo key" line from the agent's recovery_kit.txt.
 */
std::array<uint8_t, 32> RepoBindingHash(const fs::path& repoRoot,
                                        const std::wstring& bindingPathOverrideUtf16 = {});

/** Encrypt repo chunk/BSE PBKDF key (32 bytes) with recovery passphrase-derived key + AES-GCM. */
void CreateEscrowFile(const fs::path& repoRoot, const std::array<uint8_t, 32>& repoKey,
                      const std::string& recoverySecretUtf8, const fs::path& outFilePath,
                      uint32_t escrowIterations = kDefaultEscrowIterations);

/**
 * Unwrap a .bsescrow file. The binding check (path suffix mixed into the
 * stored hash) can be overridden with `bindingPathOverrideUtf16` when the
 * repo path on the recovery machine differs from the one used at create
 * time.
 */
std::array<uint8_t, 32> UnwrapEscrowFile(const fs::path& repoRoot, const fs::path& escrowFilePath,
                                         const std::string& recoverySecretUtf8,
                                         const std::wstring& bindingPathOverrideUtf16 = {});

/**
 * Applies UnwrapEscrowFile and installs the repo decryption key for this thread's process-wide override.
 * Clearing happens in the destructor or when moved-from.
 *
 * `bindingPathOverrideUtf16` is forwarded to UnwrapEscrowFile (see notes
 * there).
 */
class UnlockScope {
public:
  UnlockScope(const fs::path& repoRoot, const fs::path& escrowFilePath, const std::string& recoverySecretUtf8,
              const std::wstring& bindingPathOverrideUtf16 = {});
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
