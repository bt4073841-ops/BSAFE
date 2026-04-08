#pragma once

#include <array>
#include <cstdint>
#include <filesystem>

namespace bsafe::manifest_seal {

struct ManifestSeal {
  bool present = false;
  std::array<uint8_t, 32> streamSha{};
  uint64_t bytes = 0;
};

bool ReadManifestSeal(const std::filesystem::path& manifestPath, ManifestSeal& out);

} // namespace bsafe::manifest_seal
