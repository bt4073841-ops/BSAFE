#pragma once
#include "bsafe_common.h"
#include "bsafe_format.h"

#include <vector>

// Manifest chain resolver for delta-chain manifests:
// - Builds leaf -> base chain following meta.parent
// - Detects missing parents and loops
// - Optional maxDepth hard cap (0 = unlimited; default) so deep historical
//   chains remain restorable; synthetic-full on backup still caps growth for speed
// - Produces resolved entry list by applying base then overrides by offset
namespace ManifestChain {

struct Options {
  // 0 = unlimited (loop / missing-parent only). Non-zero = refuse chains longer than N.
  uint32_t maxDepth = 0;
  bool allowMissingParent = false; // if true, stops at missing parent and returns partial chain
};

struct Chain {
  std::vector<fs::path> chainLeafToBase;
  std::vector<ManifestEntry> resolvedEntriesByOffset; // sorted by increasing off
  bool complete = true; // false if stopped early due to missing parent and allowMissingParent=true
};

Chain Resolve(const fs::path& repoRoot, const fs::path& leafManifestPath, const Options& opt = {});

} // namespace ManifestChain

