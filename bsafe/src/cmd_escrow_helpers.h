#pragma once

#include "args.h"
#include "repo_recovery_escrow.h"

#include <optional>

namespace CmdEscrow {

/** Opens escrow unlock when Args carry --recovery-escrow or --escrow-file (and recovery passphrase via --recovery-password or --password). */
std::optional<bsafe::recovery_escrow::UnlockScope> OpenUnlockIfRequested(const Args& args, const fs::path& repoRoot);

} // namespace CmdEscrow
