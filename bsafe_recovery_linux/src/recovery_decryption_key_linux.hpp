#pragma once

#include "parse_args.h"

#include <array>
#include <cstdint>
#include <filesystem>

namespace bsafe::recovery_key_linux {

// Holds a derived or unwrapped 32-byte chunk key; wipes on destruction.
struct KeyHolder {
  std::array<uint8_t, 32> key{};
  bool loaded = false;
  KeyHolder() = default;
  ~KeyHolder();
  KeyHolder(const KeyHolder&) = delete;
  KeyHolder& operator=(const KeyHolder&) = delete;
};

// Returns nullptr when the repo is not encrypted. Otherwise returns the AES-256 chunk key (via PBKDF
// or escrow unwrap). Throws on missing or invalid credentials.
const uint8_t* ResolveEncryptedRepoKeyOrThrow(const std::filesystem::path& repoRoot, const LinuxRecoveryArgs& args,
                                              KeyHolder& holder);

} // namespace bsafe::recovery_key_linux
