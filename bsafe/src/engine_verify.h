#pragma once

#include "engine_common.h"

#include <vector>

namespace Engine {

struct VerifyOptions {
  fs::path repoRoot;
  fs::path manifestPath;
  bool checkSeal = false;
  // Audit W5.3: --quick now means "metadata + sampled payload SHA". Set
  // indexOnly=true for the legacy "metadata-only, no pack reads" behaviour.
  // quickSamplePct only applies when quick=true && indexOnly=false. Default
  // 1% gives roughly an 80% chance of catching a single-pack corruption in a
  // repo with 100 packs while still completing in seconds. Set to 0 to opt
  // out of payload sampling without switching to --index-only (rarely useful;
  // mostly for tests and benchmarks).
  bool quick = false;
  bool indexOnly = false;
  uint32_t quickSamplePct = 1;
  uint32_t progressEvery = 4096; // 0 = every block
  const uint8_t* decryptionKey = nullptr; // when repo is encrypted
};

struct VerifyResult {
  uint64_t ok = 0;
  uint64_t bad = 0;
  bool sealChecked = false;
  bool sealOk = true;
  // Audit W5.3: how many chunks were actually payload-hashed under --quick
  // sampling, so the operator can verify their sample size matches expectation.
  uint64_t sampled = 0;
  uint64_t sampledBad = 0;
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

