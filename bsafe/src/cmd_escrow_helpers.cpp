#include "cmd_escrow_helpers.h"

#include "bsafe_repo.h"

#include <stdexcept>

std::optional<bsafe::recovery_escrow::UnlockScope> CmdEscrow::OpenUnlockIfRequested(const Args& args,
                                                                                    const fs::path& repoRoot) {
  if (args.recoveryEscrowPath.empty()) return std::nullopt;

  // Prefer --recovery-password when set; otherwise accept --password as the escrow
  // envelope passphrase (same env:/file:/stdin/literal rules). Repo decryption
  // then comes from the unwrapped key, not from PBKDF of --password.
  std::string rpw = GetPasswordFromSource(args.recoveryPasswordSource);
  if (rpw.empty()) rpw = GetPasswordFromSource(args.passwordSource);
  if (rpw.empty()) {
    throw std::runtime_error(
        "Missing recovery passphrase for escrow open. Use --recovery-password ... or the same "
        "sourcing style as --password (env:, file:, stdin, literal) when using --recovery-escrow or --escrow-file.");
  }
  if (rpw.size() < 8) throw std::runtime_error("Recovery passphrase must be at least 8 characters.");
  if (!IsRepoEncrypted(repoRoot))
    throw std::runtime_error("--recovery-escrow / --escrow-file is only meaningful for repos with manifests/repo.encrypted.");

  bsafe::recovery_escrow::UnlockScope unlocked(repoRoot, fs::path(args.recoveryEscrowPath), rpw,
                                                args.escrowBindingRepoPath);
  if (!rpw.empty()) SecureZeroMemory(rpw.data(), rpw.size());
  rpw.clear();
  return unlocked;
}
