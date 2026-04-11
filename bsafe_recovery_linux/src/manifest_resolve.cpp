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
      ManifestMeta m = ReadManifestMeta(p);
      bool match = (!m.ts.empty() && m.ts.rfind(prefix, 0) == 0);
      if (!match) {
        std::string fn = p.filename().string();
        if (fn.find(prefix) != std::string::npos) match = true;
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

} // namespace bsafe::manifest
