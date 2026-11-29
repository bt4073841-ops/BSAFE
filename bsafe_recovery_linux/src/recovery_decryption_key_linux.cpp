#include "recovery_decryption_key_linux.hpp"

#include "repo_crypto_linux.hpp"
#include "repo_escrow_linux.hpp"

#include <stdexcept>
#include <string>

namespace bsafe::recovery_key_linux {

KeyHolder::~KeyHolder() {
  if (loaded) bsafe::repo_crypto::SecureZero(key.data(), key.size());
}

const uint8_t* ResolveEncryptedRepoKeyOrThrow(const std::filesystem::path& repoRoot, const LinuxRecoveryArgs& args,
                                              KeyHolder& holder) {
  if (holder.loaded) {
    bsafe::repo_crypto::SecureZero(holder.key.data(), holder.key.size());
    holder.loaded = false;
  }
  if (!bsafe::repo_crypto::IsRepoEncrypted(repoRoot)) {
    if (!args.recoveryEscrowPath.empty()) {
      throw std::runtime_error(
          "--recovery-escrow / --escrow-file is only meaningful for encrypted repos (repo.encrypted is missing).");
    }
    return nullptr;
  }

  if (!args.recoveryEscrowPath.empty()) {
    const std::string& envelopeSrc =
        !args.recoveryPasswordSource.empty() ? args.recoveryPasswordSource : args.passwordSource;
    if (envelopeSrc.empty()) {
      throw std::runtime_error(
          "Missing recovery passphrase for escrow open. Use --recovery-password ... or the same sourcing style as "
          "--password (env:, file:, stdin, literal) when using --recovery-escrow or --escrow-file.");
    }
    bsafe::repo_crypto::SecretString rpw(bsafe::repo_crypto::PasswordFromSource(envelopeSrc));
    if (rpw.value.empty()) throw std::runtime_error("Empty recovery/envelope passphrase from configured source.");
    if (rpw.value.size() < 8) throw std::runtime_error("Recovery passphrase must be at least 8 characters.");
    holder.key =
        bsafe::recovery_escrow_linux::UnwrapEscrowFile(repoRoot, std::filesystem::path(args.recoveryEscrowPath),
                                                       rpw.value, args.escrowBindingRepoPath);
    holder.loaded = true;
    return holder.key.data();
  }

  if (args.passwordSource.empty()) {
    throw std::runtime_error(
        "Repo is encrypted but no decryption key supplied (missing --password). "
        "Use --password env:VAR, file:path, stdin, or a literal; or offline escrow: --recovery-escrow / --escrow-file "
        "with --recovery-password or --password as the envelope passphrase.");
  }

  bsafe::repo_crypto::RepoEncryptionParams ep{};
  if (!bsafe::repo_crypto::ReadRepoEncryptionParams(repoRoot, ep))
    throw std::runtime_error("Repo encryption marker missing or invalid");
  bsafe::repo_crypto::SecretString pw(bsafe::repo_crypto::PasswordFromSource(args.passwordSource));
  if (pw.value.empty()) throw std::runtime_error("Empty password from --password source");
  holder.key = bsafe::repo_crypto::DeriveKeyPbkdf2Sha256(pw.value.data(), pw.value.size(), ep.salt.data(), ep.salt.size(),
                                                         ep.iterations);
  holder.loaded = true;
  return holder.key.data();
}

} // namespace bsafe::recovery_key_linux
