#include "cmd_recovery_kit.h"

#include "bsafe_common.h"
#include "bsafe_crypto.h"
#include "bsafe_log.h"
#include "bsafe_net.h"
#include "bsafe_recovery.h"
#include "bsafe_repo.h"
#include "cmd_escrow_helpers.h"
#include "repo_recovery_escrow.h"

#include <iostream>
#include <optional>
#include <stdexcept>

int cmd_recovery_kit(const Args& args) {
  try {
    ConnectIfRequested(args);
    if (args.repo.empty()) throw std::runtime_error(kRepoRequiredMsg);

    fs::path repoRoot(args.repo);
    if (args.subcmd.empty())
      throw std::runtime_error("recovery-kit requires a subcommand: export | escrow-create (see: bsafe.exe help recovery-kit).");

    if (args.subcmd == "export") {
      if (args.recoveryPasswordGenerate)
        throw std::runtime_error("--recovery-password-generate is only for escrow-create.");
      if (args.outPath.empty()) throw std::runtime_error("recovery-kit export requires --out <directory>");

      std::optional<bsafe::recovery_escrow::UnlockScope> escrowUnlock = CmdEscrow::OpenUnlockIfRequested(args, repoRoot);

      std::string bstPwSource = args.passwordSource;
      if (IsRepoEncrypted(repoRoot) && bstPwSource.empty() && !escrowUnlock.has_value()) {
        std::wstring storedPass;
        if (Recovery::GetRepoEncryptPassword(repoRoot.wstring(), storedPass) && !storedPass.empty()) {
          bstPwSource = narrow(storedPass);
          SecureZeroMemory(storedPass.data(), storedPass.size() * sizeof(wchar_t));
          Log::Info("recovery-kit", "Using repo encryption passphrase from Credential Manager for bsafe.bst export.");
        }
      }
      if (IsRepoEncrypted(repoRoot))
        Recovery::SetRepoPasswordSourceForBst(bstPwSource);

      std::string label = args.recoveryKitLabel.empty() ? "-" : args.recoveryKitLabel;
      bsafe::recovery_escrow::ExportRecoveryKit(repoRoot, fs::path(args.outPath), label);

      Log::Info("recovery-kit", "Wrote kit to directory: " + narrow(args.outPath));
      std::cout << "Recovery kit exported: " << narrow(args.outPath) << "\\recovery_kit.txt\n";
      return 0;
    }

    if (args.subcmd == "escrow-create") {
      if (!args.recoveryEscrowPath.empty())
        throw std::runtime_error("--recovery-escrow is for runtime unlock/export only; omit it for escrow-create.");
      if (!IsRepoEncrypted(repoRoot))
        throw std::runtime_error("escrow-create is only meaningful for repos with manifests/repo.encrypted.");
      if (args.outPath.empty()) throw std::runtime_error("escrow-create requires --out <path.bsescrow>");

      std::string passwordSource = args.passwordSource;
      bool passwordFromCredentialManager = false;
      if (passwordSource.empty()) {
        std::wstring storedPass;
        if (Recovery::GetRepoEncryptPassword(repoRoot.wstring(), storedPass) && !storedPass.empty()) {
          passwordSource = narrow(storedPass);
          passwordFromCredentialManager = true;
          SecureZeroMemory(storedPass.data(), storedPass.size() * sizeof(wchar_t));
          Log::Info("recovery-kit", "Using encryption password from Windows Credential Manager.");
        }
      }

      if (passwordSource.empty()) {
        throw std::runtime_error(
            "Repo is encrypted but no repo passphrase (--password env:, file:, stdin, literal) was supplied.");
      }

      if (!passwordFromCredentialManager && PasswordSourceIsLiteral(passwordSource)) {
        Log::Warn("recovery-kit", kPasswordCliWarn);
        if (!args.telemetryOutput) std::cerr << kPasswordCliWarn << "\n";
      }

      DecryptionKeyGuard keyGuard{};
      LoadDecryptionKeyIfNeeded(repoRoot, passwordSource, keyGuard);
      if (!keyGuard.loaded)
        throw std::runtime_error(
            "Could not load repo encryption key (unexpected: repo.encrypted missing after checks?). "
            "Confirm manifests/repo.encrypted is valid.");

      std::string recoverySecret;
      if (args.recoveryPasswordGenerate && !args.recoveryPasswordSource.empty())
        throw std::runtime_error("Use either --recovery-password-generate or an explicit --recovery-password, not both.");

      if (args.recoveryPasswordGenerate) {
        std::array<uint8_t, 16> r{};
        fill_random(r.data(), r.size());
        recoverySecret = hex_encode(r.data(), r.size());
        // SECURITY (audit): the generated passphrase is the ONLY thing that
        // can decrypt the escrow file -- losing it bricks recovery, but
        // leaking it bypasses the whole encryption scheme. Writing it to
        // stdout means it lands in terminal history, RDP capture buffers,
        // service log scrapes, and BuildKite-style CI artifact captures.
        // Write to a sibling sidecar file next to the escrow with a clear
        // banner so the operator must consciously move/destroy it. The file
        // has the same NTFS ACL as the escrow (which the caller chooses), so
        // existing repo ACL controls apply. If the operator truly needs the
        // value piped (e.g. wrapping in their own secrets manager), they can
        // pass --recovery-password literal:... or stdin and bypass the
        // generator entirely.
        fs::path passphraseFile = fs::path(args.outPath);
        passphraseFile += L".passphrase.txt";
        {
          std::ofstream pf(passphraseFile, std::ios::binary | std::ios::trunc);
          if (!pf.good()) {
            SecureZeroMemory(recoverySecret.data(), recoverySecret.size());
            recoverySecret.clear();
            throw std::runtime_error(
                "Failed to write generated passphrase to '" + narrow(passphraseFile.wstring()) +
                "'. Refusing to emit to stdout.");
          }
          pf << "# BSAFE generated recovery passphrase. KEEP OFFLINE.\n"
             << "# Move this file to secure storage (HSM, password manager, vault) and\n"
             << "# delete the local copy. Anyone with this value can decrypt the escrow.\n"
             << "PASSPHRASE=" << recoverySecret << "\n";
          pf.flush();
          if (!pf.good()) {
            SecureZeroMemory(recoverySecret.data(), recoverySecret.size());
            recoverySecret.clear();
            throw std::runtime_error(
                "Disk error while writing generated passphrase to '" +
                narrow(passphraseFile.wstring()) + "'.");
          }
        }
        Log::Warn("recovery-kit",
                  "Generated recovery passphrase written to '" + narrow(passphraseFile.wstring()) +
                      "'. Move this file to secure offline storage immediately and delete the local copy.");
        // Print only the location (NOT the value) on stdout so scripts can
        // collect it without leaking the secret into the same stream.
        if (!args.telemetryOutput)
          std::cout << "GENERATED_RECOVERY_PASSPHRASE_FILE\t" << narrow(passphraseFile.wstring()) << "\n";
      } else {
        recoverySecret = GetPasswordFromSource(args.recoveryPasswordSource);
      }

      if (recoverySecret.empty())
        throw std::runtime_error("escrow-create requires --recovery-password ... or --recovery-password-generate.");
      if (recoverySecret.size() < 8) throw std::runtime_error("Recovery passphrase must be at least 8 characters.");

      fs::path outFile(args.outPath);
      std::wstring ext = outFile.extension().wstring();
      for (auto& c : ext) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c + (L'a' - L'A'));
      }
      if (ext.empty() || ext != L".bsescrow")
        Log::Warn("recovery-kit", "Recommended file extension .bsescrow for the escrow artifact.");

      bsafe::recovery_escrow::CreateEscrowFile(repoRoot, keyGuard.key, recoverySecret, outFile);
      if (!recoverySecret.empty()) SecureZeroMemory(recoverySecret.data(), recoverySecret.size());
      recoverySecret.clear();

      std::cout << "Escrow written: " << narrow(outFile.wstring()) << "\n";
      return 0;
    }

    throw std::runtime_error("Unknown recovery-kit subcommand: " + args.subcmd);
  } catch (const std::exception& ex) {
    Log::Error("recovery-kit", ex.what());
    std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}
