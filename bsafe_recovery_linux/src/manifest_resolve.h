#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace bsafe::manifest {

// If all arguments are empty/false, returns std::nullopt (no filter: list all .bsm).
// Otherwise resolves exactly one manifest path under repo/manifests/, same rules as
// bsafe Windows ResolveManifestPath (at prefix > explicit manifest > bsafe.bst latest).
std::optional<std::filesystem::path> ResolveManifestSelection(const std::filesystem::path& repoRoot,
                                                              const std::string& manifestArg,
                                                              const std::string& atPrefix,
                                                              bool useLatest);

} // namespace bsafe::manifest
