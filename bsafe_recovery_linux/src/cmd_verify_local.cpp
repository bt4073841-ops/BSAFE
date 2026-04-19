#include "cmd_verify_local.h"

#include "index_map_linux.hpp"
#include "manifest_resolve.h"
#include "parse_args.h"
#include "repo_crypto_linux.hpp"
#include "repo_paths.hpp"
#include "verify_engine_linux.hpp"

#include <array>
#include <functional>
#include <filesystem>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;

int CmdVerifyLocal(const LinuxRecoveryArgs& args) {
  try {
    if (args.repo.empty()) throw std::runtime_error("verify requires --repo <path>");
    if (args.manifestArg.empty() && args.atPrefix.empty() && !args.useLatest)
      throw std::runtime_error("verify requires one of --manifest, --at, or --latest");

    fs::path repoRoot(args.repo);
    bsafe::repo::ValidateExistingRepoDirectory(repoRoot);

    const bool markerEncrypted = bsafe::repo_crypto::IsRepoEncrypted(repoRoot);
    const bool encryptedChunks = bsafe::index_map::RepoHasEncryptedChunksBestEffort(repoRoot);
    if (encryptedChunks && !markerEncrypted) {
      throw std::runtime_error(
          "Repo appears to contain encrypted chunks but repo.encrypted marker is missing or invalid. Repo is inconsistent "
          "and cannot be safely verified.");
    }
    if (markerEncrypted && args.passwordSource.empty()) {
      throw std::runtime_error(
          "Repo is encrypted but no decryption key supplied (missing --password). "
          "Use --password env:VAR, file:path, stdin, or a literal after --password.");
    }

    struct KeyHolder {
      std::array<uint8_t, 32> key{};
      bool loaded = false;
      ~KeyHolder() {
        if (loaded) bsafe::repo_crypto::SecureZero(key.data(), key.size());
      }
    } keyHolder;
    const uint8_t* decKey = nullptr;
    if (markerEncrypted) {
      bsafe::repo_crypto::RepoEncryptionParams ep{};
      if (!bsafe::repo_crypto::ReadRepoEncryptionParams(repoRoot, ep))
        throw std::runtime_error("Repo encryption marker missing or invalid");
      std::string pw = bsafe::repo_crypto::PasswordFromSource(args.passwordSource);
      if (pw.empty()) throw std::runtime_error("Empty password from --password source");
      keyHolder.key = bsafe::repo_crypto::DeriveKeyPbkdf2Sha256(pw.data(), pw.size(), ep.salt.data(), ep.salt.size(),
                                                                ep.iterations);
      keyHolder.loaded = true;
      bsafe::repo_crypto::SecureZero(pw.data(), pw.size());
      decKey = keyHolder.key.data();
    }

    fs::path manifestPath =
        *bsafe::manifest::ResolveManifestSelection(repoRoot, args.manifestArg, args.atPrefix, args.useLatest);
    bsafe::manifest::EnsureVolumeManifestSupported(manifestPath, "verify");

    bsafe::verify_eng::VerifyOptions vo{};
    vo.repoRoot = repoRoot;
    vo.manifestPath = manifestPath;
    vo.checkSeal = args.verifyCheckSeal;
    vo.quick = args.verifyQuick;
    vo.progressEvery = args.telemetry ? 0u : 4096u;
    vo.decryptionKey = decKey;

    std::function<void(uint64_t, uint64_t)> onProgress;
    if (!args.telemetry) {
      uint64_t lastPrinted = 0;
      onProgress = [&lastPrinted](uint64_t cur, uint64_t tot) {
        if (tot == 0) return;
        const uint64_t curMiB = cur / (1024ull * 1024ull);
        const uint64_t totMiB = tot / (1024ull * 1024ull);
        if (curMiB != lastPrinted) {
          lastPrinted = curMiB;
          std::cout << "Verified: " << curMiB << " MiB / " << totMiB << " MiB\n";
        }
      };
    }

    bsafe::verify_eng::VerifyResult r = bsafe::verify_eng::VerifyManifest(
        vo, onProgress ? onProgress : std::function<void(uint64_t, uint64_t)>());
    if (r.failed_count != 0) {
      std::cerr << "Verify failed: verified=" << r.verified_count << " failed=" << r.failed_count << "\n";
      return 2;
    }
    std::cout << "Verify complete: verified=" << r.verified_count << "\n";
    return 0;
  } catch (const std::exception& ex) {
    std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}
