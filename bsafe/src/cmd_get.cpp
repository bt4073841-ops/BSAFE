#include "cmd_get.h"

#include "bsafe_common.h"
#include "bsafe_crypto.h"
#include "bsafe_format.h"
#include "bsafe_recovery.h"
#include "bsafe_repo.h"
#include "cmd_escrow_helpers.h"
#include "bsafe_log.h"
#include "bsafe_machine_output.h"
#include "bsafe_net.h"
#include "bsafe_virtual_volume.h"
#include "ntfs_reader.h"

#include <iostream>

static bool ieq_ascii(const std::string& a, const std::string& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    char ca = a[i], cb = b[i];
    if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
    if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
    if (ca != cb) return false;
  }
  return true;
}

int cmd_get(const Args& args) {
  try {
    ConnectIfRequested(args);
    InstallConsoleCancelHandler();

    if (args.repo.empty()) throw std::runtime_error(kRepoRequiredMsg);
    if (args.filePath.empty()) throw std::runtime_error("--path is required");
    if (args.outPath.empty()) throw std::runtime_error("--out is required");

    fs::path repoRoot(args.repo);
    auto escrowUnlock = CmdEscrow::OpenUnlockIfRequested(args, repoRoot);
    fs::path manifestPath = ResolveManifestPath(repoRoot, args.manifestPath, args.at, args.useLatest);

    const bool markerEncrypted = IsRepoEncrypted(repoRoot);
    const bool encryptedChunks = RepoHasEncryptedChunksBestEffort(repoRoot);
    if (encryptedChunks && !markerEncrypted) {
      throw std::runtime_error("Repo appears to contain encrypted chunks but repo.encrypted marker is missing or invalid. Repo is inconsistent and cannot be safely read.");
    }

    std::string passwordSource = args.passwordSource;
    bool passwordFromCredentialManager = false;
    if (markerEncrypted && passwordSource.empty() && !escrowUnlock.has_value()) {
      std::wstring storedPass;
      if (Recovery::GetRepoEncryptPassword(repoRoot.wstring(), storedPass) && !storedPass.empty()) {
        passwordSource = narrow(storedPass);
        passwordFromCredentialManager = true;
        SecureZeroMemory(storedPass.data(), storedPass.size() * sizeof(wchar_t));
        Log::Info("get", "Using encryption password from Windows Credential Manager.");
      }
    }
    if (markerEncrypted && passwordSource.empty() && !escrowUnlock.has_value()) {
      throw std::runtime_error(
        "Repo is encrypted but no decryption key supplied (missing --password). "
        "BSAFE does not prompt. Use --password env:VAR, --password file:path, --password stdin, or --password <literal>, "
        "or offline unlock with --recovery-escrow (--escrow-file) and --recovery-password, or the same passphrase via --password.");
    }

    if (!passwordFromCredentialManager && !passwordSource.empty() && PasswordSourceIsLiteral(passwordSource) && markerEncrypted) {
      Log::Warn("get", kPasswordCliWarn);
      if (!args.telemetryOutput) std::cerr << kPasswordCliWarn << "\n";
    }

    DecryptionKeyGuard keyGuard;
    const uint8_t* decryptionKey = LoadDecryptionKeyIfNeeded(repoRoot, passwordSource, keyGuard) ? keyGuard.key.data() : nullptr;

    // Normalize output path (strip trailing slashes) so we never create a directory instead of a file (CLI and logs use same path).
    std::wstring outPath = args.outPath;
    while (outPath.size() > 1 && (outPath.back() == L'\\' || outPath.back() == L'/')) outPath.pop_back();

    if (!args.telemetryOutput) {
      std::wcout << L"Extracting file from manifest: " << manifestPath.wstring() << L"\n";
      std::wcout << L"Path: " << args.filePath << L"\n";
      std::wcout << L"Out:  " << outPath << L"\n";
    }

    VirtualVolume::Options opt{};
    opt.bestEffort = args.bestEffort;
    opt.cacheChunks = 16;
    opt.decryptionKey = decryptionKey;
    VirtualVolume vv(repoRoot, manifestPath, opt);

    if (!ieq_ascii(vv.meta().fs, "NTFS")) {
      throw std::runtime_error("get currently supports NTFS manifests only (manifest fs=" + vv.meta().fs + ")");
    }

    Ntfs::Volume nt(vv);
    nt.ExtractFileByPath(args.filePath, fs::path(outPath));

    Log::Info("get", "Extract complete: " + narrow(outPath));
    if (args.telemetryOutput) {
      Machine::result_ok(true);
      Machine::key(true, "MANIFEST", narrow(manifestPath.wstring()));
      Machine::key(true, "PATH", narrow(args.filePath));
      Machine::key(true, "OUT", narrow(outPath));
    } else {
      std::cout << "Extract complete: " << narrow(outPath) << "\n";
    }
    return 0;
  } catch (const std::exception& ex) {
    Log::Error("get", ex.what());
    if (args.telemetryOutput) Machine::result_fail(true, ex.what());
    else std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}

