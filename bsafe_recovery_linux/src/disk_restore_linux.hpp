#pragma once

#include "parse_args.h"

#include <cstdint>
#include <filesystem>

namespace bsafe::disk_restore {

// Whole-disk restore from a .bdm under repo/disks (parity with Windows
// bsafe.exe restore --disk-manifest). Writes diskmeta first, then each
// volume .bsm at its byte offset into the output writer.
int RestoreDiskFromManifest(const LinuxRecoveryArgs& args, const std::filesystem::path& repoRoot,
                            const std::filesystem::path& diskManifestPath, const uint8_t* decryptionKey);

} // namespace bsafe::disk_restore
