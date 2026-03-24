#pragma once
#include "args.h"
#include "bsafe_common.h"

namespace Engine { struct Reporter; }

// Backs up a single volume root (C:\ or \\?\Volume{GUID}\) into the repo.
// If runTs/runMachine are provided, they are used for manifest naming (needed for disk backup).
// If updateLatest is true, repo "latest" pointer is updated in bsafe.bst.
// If outManifest is non-null, receives the final manifest filename (relative to <repo>\manifests).
int backup_one_volume_internal(const Args& args,
                              const std::wstring& volumeRoot,
                              const std::wstring& volumeLabelForName,
                              const std::wstring* runTs,
                              const std::wstring* runMachine,
                              bool updateLatest,
                              fs::path* outManifest,
                              Engine::Reporter* reporter = nullptr);

// Checks that the repo destination has enough free space for the estimated backup size.
// Throws std::runtime_error with a descriptive message if space is insufficient.
// Skips silently (logs a warning) if the free space cannot be queried (e.g. UNC share
// that does not report quota). estimatedDataBytes is a worst-case upper bound (raw bytes
// before compression and deduplication); actual usage is typically much lower.
void CheckRepoFreeSpace(const fs::path& repoRoot, uint64_t estimatedDataBytes, bool telemetryOutput);
