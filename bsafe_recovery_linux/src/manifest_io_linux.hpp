#pragma once

#include "manifest_meta.h"
#include "pack_index_format.hpp"

#include <filesystem>
#include <vector>

namespace bsafe::manifest_io {

void ReadManifestEntries(const std::filesystem::path& manifestPath, std::vector<packfmt::ManifestEntry>& out);

// Walk parent chain (meta.parent) and merge chunk entries; later deltas override offsets (same as Windows).
// maxDepth 0 = unlimited (default); non-zero = hard cap for tests / constrained callers.
std::vector<packfmt::ManifestEntry> ResolveManifestChain(const std::filesystem::path& repoRoot,
                                                         const std::filesystem::path& leafManifestPath,
                                                         uint32_t maxDepth = 0);

uint64_t ManifestUsedBytes(const std::filesystem::path& repoRoot, const std::filesystem::path& leafManifestPath);

} // namespace bsafe::manifest_io
