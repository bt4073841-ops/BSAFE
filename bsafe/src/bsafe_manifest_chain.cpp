#include "bsafe_manifest_chain.h"

#include <map>
#include <unordered_set>

namespace ManifestChain {

Chain Resolve(const fs::path& repoRoot, const fs::path& leafManifestPath, const Options& opt) {
  if (repoRoot.empty()) throw std::runtime_error("ManifestChain::Resolve: repoRoot is required");
  if (leafManifestPath.empty()) throw std::runtime_error("ManifestChain::Resolve: leafManifestPath is required");
  if (opt.maxDepth == 0) throw std::runtime_error("ManifestChain::Resolve: maxDepth must be > 0");

  Chain out{};
  out.complete = true;

  fs::path cur = leafManifestPath;
  std::unordered_set<std::wstring> seen;
  seen.reserve(64);

  for (uint32_t depth = 0; depth < opt.maxDepth; ++depth) {
    const std::wstring key = cur.wstring();
    if (!seen.insert(key).second) {
      throw std::runtime_error("ManifestChain: parent loop detected at: " + narrow(cur.wstring()));
    }
    out.chainLeafToBase.push_back(cur);

    ManifestMeta meta = ReadManifestMeta(cur);
    if (meta.parent.empty()) break;

    fs::path parentPath = RepoManifestsDir(repoRoot) / widen(meta.parent);
    if (!file_exists(parentPath)) {
      if (opt.allowMissingParent) {
        out.complete = false;
        break;
      }
      throw std::runtime_error("ManifestChain: missing parent manifest: " + narrow(parentPath.filename().wstring()));
    }
    cur = parentPath;
  }

  if (out.chainLeafToBase.size() == (size_t)opt.maxDepth) {
    ManifestMeta m = ReadManifestMeta(out.chainLeafToBase.back());
    if (!m.parent.empty()) {
      throw std::runtime_error("ManifestChain: depth limit exceeded (" + std::to_string(opt.maxDepth) + ")");
    }
  }

  if (out.chainLeafToBase.empty()) return out;

  // Apply base first, then deltas override by offset.
  std::map<uint64_t, ManifestEntry> byOff;
  for (auto it = out.chainLeafToBase.rbegin(); it != out.chainLeafToBase.rend(); ++it) {
    std::vector<ManifestEntry> ents;
    ReadManifestEntries(*it, ents);
    for (const auto& e : ents) byOff[e.off] = e;
  }

  out.resolvedEntriesByOffset.reserve(byOff.size());
  for (const auto& kv : byOff) out.resolvedEntriesByOffset.push_back(kv.second);
  return out;
}

} // namespace ManifestChain

