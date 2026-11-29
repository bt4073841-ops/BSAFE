#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace bsafe::manifest {

// If all arguments are empty/false, returns std::nullopt (no filter: list all .bsm).
// Otherwise resolves exactly one manifest path under repo/manifests/, same rules as
// bsafe Windows ResolveManifestPath (at prefix > explicit manifest > bsafe.bst latest).
// repoKey32 (optional): the 32-byte repo key for an encrypted repo, used only to
// resolve --latest (the <latest> pointer lives in the encrypted bsafe.bse). Pass
// nullptr for plain repos or when no key is available; --latest then fails with a
// clear "repo is encrypted, unlock it" message instead of a misleading bst error.
std::optional<std::filesystem::path> ResolveManifestSelection(const std::filesystem::path& repoRoot,
                                                              const std::string& manifestArg,
                                                              const std::string& atPrefix,
                                                              bool useLatest,
                                                              const uint8_t* repoKey32 = nullptr);

// Audit W4.17: Linux recovery currently only supports per-volume .bsm
// restore/get/verify/browse. Whole-disk .bdm manifests (multi-volume,
// partition table, MBR/GPT meta, etc.) are not implemented. Calling this
// helper from a command that only takes .bsm produces a clear error
// instead of a confusing "Manifest missing meta.ver" parse failure.
//
// `op` is the user-facing verb (e.g. "restore", "get", "verify", "browse")
// embedded in the error message.
void EnsureVolumeManifestSupported(const std::filesystem::path& manifestPath, const char* op);

} // namespace bsafe::manifest
