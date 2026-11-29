#include "manifest_resolve.h"

#include "manifest_meta.h"
#include "repo_bst_xml.hpp"
#include "repo_crypto_linux.hpp"
#include "repo_paths.hpp"

#include <fstream>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;

namespace bsafe::manifest {

namespace {

// Reads the <latest> manifest pointer from the repo database. For an encrypted
// repo this decrypts bsafe.bse using repoKey32; for a plain repo it reads
// bsafe.bst. Returns "" when the database is unreadable (e.g. encrypted with no
// key) so the caller can emit an actionable error.
std::string read_latest_from_db(const fs::path& repoRoot, const uint8_t* repoKey32) {
  namespace rx = bsafe::repo_xml;
  std::string xml;
  if (!bsafe::repo_crypto::ReadRepoDatabaseXml(repoRoot, repoKey32, xml)) return "";
  if (xml.find("<bsafe>") == std::string::npos) return "";
  std::string raw = rx::UnescapeBasic(rx::ExtractTagInner(xml, "latest"));
  rx::TrimAsciiWs(raw);
  return raw;
}

} // namespace

std::optional<fs::path> ResolveManifestSelection(const fs::path& repoRoot, const std::string& manifestArg,
                                                 const std::string& atPrefix, bool useLatest,
                                                 const uint8_t* repoKey32) {
  const bool haveAt = !atPrefix.empty();
  const bool haveMan = !manifestArg.empty();
  if (!haveAt && !haveMan && !useLatest) return std::nullopt;
  const int nSel = (haveAt ? 1 : 0) + (haveMan ? 1 : 0) + (useLatest ? 1 : 0);
  if (nSel > 1) throw std::runtime_error("Use only one of --at, --manifest, or --latest");

  fs::path manDir = bsafe::repo::RepoManifestsDir(repoRoot);

  if (haveAt) {
    const std::string& prefix = atPrefix;
    fs::path best;
    std::error_code ec;
    if (!fs::exists(manDir, ec)) throw std::runtime_error("No manifest matched --at " + prefix);
    for (const auto& de : fs::directory_iterator(manDir, ec)) {
      if (ec) break;
      if (!de.is_regular_file(ec)) continue;
      fs::path p = de.path();
      if (!bsafe::repo::PathExtensionEqualsIcase(p, ".bsm") && !bsafe::repo::PathExtensionEqualsIcase(p, ".bdm"))
        continue;
      // Audit W4.17: ReadManifestMeta is JSONL-first-line only and throws on
      // multi-line .bdm files. We still want --at to consider .bdm names so
      // CmdRestoreLocal/CmdGetLocal can throw the friendly EnsureVolumeManifestSupported
      // error instead of an unfriendly parse error here.
      bool match = false;
      if (bsafe::repo::PathExtensionEqualsIcase(p, ".bdm")) {
        std::string fn = p.filename().string();
        if (fn.find(prefix) != std::string::npos) match = true;
      } else {
        ManifestMeta m = ReadManifestMeta(p);
        match = (!m.ts.empty() && m.ts.rfind(prefix, 0) == 0);
        if (!match) {
          std::string fn = p.filename().string();
          if (fn.find(prefix) != std::string::npos) match = true;
        }
      }
      if (!match) continue;
      if (best.empty() || p.filename().string() > best.filename().string()) best = p;
    }
    if (best.empty()) throw std::runtime_error("No manifest matched --at " + prefix);
    return best;
  }

  if (haveMan) {
    fs::path manifestPath = manDir / manifestArg;
    if (!fs::exists(manifestPath)) manifestPath = fs::path(manifestArg);
    if (!fs::exists(manifestPath)) throw std::runtime_error("Manifest not found: " + manifestArg);
    return manifestPath;
  }

  std::string latestRaw = read_latest_from_db(repoRoot, repoKey32);
  if (latestRaw.empty()) {
    if (bsafe::repo_crypto::IsRepoEncrypted(repoRoot) && repoKey32 == nullptr)
      throw std::runtime_error(
          "Repo is encrypted: resolving --latest needs the repo unlocked. Pass --password "
          "(env:VAR, file:path, stdin, or a literal) or offline escrow (--recovery-escrow / "
          "--escrow-file with --recovery-password), or pick a snapshot explicitly with --manifest.");
    throw std::runtime_error(
        "Latest manifest not found (no <latest> in the repo database; run a backup first)");
  }
  fs::path latestPath(latestRaw);
  std::string latestFile = latestPath.filename().string();
  if (latestFile.empty()) throw std::runtime_error("Latest manifest not found (empty <latest> in the repo database)");
  fs::path manifestPath = manDir / latestFile;
  if (!fs::exists(manifestPath)) throw std::runtime_error("Manifest not found: " + latestFile);
  return manifestPath;
}

void EnsureVolumeManifestSupported(const fs::path& manifestPath, const char* op) {
  if (bsafe::repo::PathExtensionEqualsIcase(manifestPath, ".bdm")) {
    const std::string verb = op ? std::string(op) : std::string("this operation");
    throw std::runtime_error(
        "Whole-disk (.bdm) manifests are not supported by '" + verb + "' on Linux recovery. "
        "Use bsafe-recovery restore --disk-manifest <file.bdm> for whole-disk restore, or list inner volumes with "
        "bsafe-recovery list-disk-volumes --repo <path> --disk-manifest <file.bdm> and pass one of the printed "
        ".bsm basenames with --manifest for browse, get, and verify.\n"
        "Manifest argument resolved to: " + manifestPath.string());
  }
}

} // namespace bsafe::manifest
