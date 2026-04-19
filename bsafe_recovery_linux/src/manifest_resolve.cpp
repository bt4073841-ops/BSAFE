#include "manifest_resolve.h"

#include "manifest_meta.h"
#include "repo_bst_xml.hpp"
#include "repo_paths.hpp"

#include <fstream>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;

namespace bsafe::manifest {

namespace {

std::string read_latest_from_bst(const fs::path& repoRoot) {
  namespace rx = bsafe::repo_xml;
  std::ifstream f(bsafe::repo::RepoBstPath(repoRoot), std::ios::binary);
  if (!f) return "";
  std::string xml((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  if (xml.find("<bsafe>") == std::string::npos) return "";
  std::string raw = rx::UnescapeBasic(rx::ExtractTagInner(xml, "latest"));
  rx::TrimAsciiWs(raw);
  return raw;
}

} // namespace

std::optional<fs::path> ResolveManifestSelection(const fs::path& repoRoot, const std::string& manifestArg,
                                                 const std::string& atPrefix, bool useLatest) {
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

  std::string latestRaw = read_latest_from_bst(repoRoot);
  if (latestRaw.empty()) throw std::runtime_error(
      "Latest manifest not found (no <latest> in bsafe.bst; run a backup first)");
  fs::path latestPath(latestRaw);
  std::string latestFile = latestPath.filename().string();
  if (latestFile.empty()) throw std::runtime_error("Latest manifest not found (empty <latest> in bsafe.bst)");
  fs::path manifestPath = manDir / latestFile;
  if (!fs::exists(manifestPath)) throw std::runtime_error("Manifest not found: " + latestFile);
  return manifestPath;
}

void EnsureVolumeManifestSupported(const fs::path& manifestPath, const char* op) {
  if (bsafe::repo::PathExtensionEqualsIcase(manifestPath, ".bdm")) {
    const std::string verb = op ? std::string(op) : std::string("this operation");
    throw std::runtime_error(
        "Whole-disk (.bdm) manifests are not supported by '" + verb + "' on Linux recovery yet. "
        "The Linux ISO can list .bdm entries but only restores per-volume .bsm manifests "
        "(no MBR/GPT replay, no diskmeta_manifest playback). "
        "Pick a per-volume .bsm under data/manifests for this volume, or boot the WinPE "
        "recovery image which restores .bdm whole-disk backups.\n"
        "Manifest argument resolved to: " + manifestPath.string());
  }
}

} // namespace bsafe::manifest
