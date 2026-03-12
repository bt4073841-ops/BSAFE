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
