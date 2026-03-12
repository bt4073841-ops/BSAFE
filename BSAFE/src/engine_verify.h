#pragma once

#include "engine_common.h"

#include <vector>

namespace Engine {

struct VerifyOptions {
  fs::path repoRoot;
  fs::path manifestPath;
  bool checkSeal = false;
  bool quick = false; // metadata-only verify; do not read/hash chunk payloads
  uint32_t progressEvery = 4096; // 0 = every block
  const uint8_t* decryptionKey = nullptr; // when repo is encrypted
};

struct VerifyResult {
  uint64_t ok = 0;
  uint64_t bad = 0;
  bool sealChecked = false;
  bool sealOk = true;
};

VerifyResult VerifyManifest(const VerifyOptions& opt, Reporter* reporter = nullptr);

struct VerifyPackHashOptions {
  fs::path repoRoot;
  std::vector<uint32_t> packIds; // if empty, verify all packs in repo
};

struct VerifyPackHashResult {
  uint64_t ok = 0;
  uint64_t bad = 0;
  uint64_t bytesHashed = 0;
};

VerifyPackHashResult VerifyPacksByTrailerSha256(const VerifyPackHashOptions& opt, Reporter* reporter = nullptr);

} // namespace Engine

