#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>

namespace bsafe::verify_eng {

struct VerifyOptions {
  std::filesystem::path repoRoot;
  std::filesystem::path manifestPath;
  bool checkSeal = false;
  bool quick = false;
  uint32_t progressEvery = 4096;
  const uint8_t* decryptionKey = nullptr;
};

struct VerifyResult {
  uint64_t verified_count = 0;
  uint64_t failed_count = 0;
  bool sealChecked = false;
  bool sealOk = true;
};

VerifyResult VerifyManifest(const VerifyOptions& opt, const std::function<void(uint64_t, uint64_t)>& onProgress);

} // namespace bsafe::verify_eng
