#pragma once

#include "repo_crypto_linux.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace bsafe::recovery_escrow_linux {

// Credential-style normalization aligned with Windows Recovery::NormalizeRepoRootCredKeyUtf16:
// lexically normal path, forward slashes mapped to '\\', trim trailing separators (keeping a lone root),
// ASCII A-Z to lower.
std::string NormalizeRepoRootCredKeyUtf8(std::string_view pathUtf8);

// sha256(repo.encrypted salt || iterations_le || normalized_repo_path_utf8_bytes)
std::array<uint8_t, 32> RepoBindingHash(const std::filesystem::path& repoRoot,
                                          const std::string& bindingPathOverrideUtf8);

/** BSFRKE1 unwrap; bindingPathOverrideUtf8 may be empty to derive binding from repoRoot, or the
 *  credential-normalized path line from recovery_kit.txt when the repo moved or Linux --repo differs. */
std::array<uint8_t, 32> UnwrapEscrowFile(const std::filesystem::path& repoRoot,
                                         const std::filesystem::path& escrowFilePath,
                                         const std::string& recoverySecretUtf8,
                                         const std::string& bindingPathOverrideUtf8);

} // namespace bsafe::recovery_escrow_linux
