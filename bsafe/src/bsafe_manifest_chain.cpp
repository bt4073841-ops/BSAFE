#include "bsafe_manifest_chain.h"

#include <map>
#include <unordered_set>

namespace ManifestChain {

Chain Resolve(const fs::path& repoRoot, const fs::path& leafManifestPath, const Options& opt) {
  if (repoRoot.empty()) throw std::runtime_error("ManifestChain::Resolve: repoRoot is required");
  if (leafManifestPath.empty()) throw std::runtime_error("ManifestChain::Resolve: leafManifestPath is required");
  // maxDepth == 0: unlimited (loop detection only). Non-zero: hard cap for tests / callers.

  Chain out{};
  out.complete = true;

  fs::path cur = leafManifestPath;
  std::unordered_set<std::wstring> seen;
  seen.reserve(64);

  for (;;) {
    const std::wstring key = cur.wstring();
    if (!seen.insert(key).second) {
      throw std::runtime_error("ManifestChain: parent loop detected at: " + narrow(cur.wstring()));
    }
    out.chainLeafToBase.push_back(cur);

    ManifestMeta meta = ReadManifestMeta(cur);
    if (meta.parent.empty()) break;

    // SECURITY (C1): meta.parent comes from the manifest body and could contain
    // path-traversal segments. Reject anything that does not resolve to a plain
    // filename inside manifests/. We forbid separators, drive letters, and ".."
    // components even before joining so we never touch a file outside the repo.
    {
      const std::string& s = meta.parent;
      bool bad = s.empty() || s.size() > 4096;
      for (char c : s) {
        if (c == '/' || c == '\\' || c == ':') { bad = true; break; }
      }
      if (s == "." || s == "..") bad = true;
      if (bad) {
        throw std::runtime_error("ManifestChain: refusing parent reference with invalid characters: " + s);
      }
    }
    fs::path manifestsDir = RepoManifestsDir(repoRoot);
    fs::path parentPath = manifestsDir / widen(meta.parent);
    {
      // Defense in depth: ensure the joined path resolves under manifestsDir.
      std::error_code wec;
      fs::path canonParent = fs::weakly_canonical(parentPath, wec);
      fs::path canonDir    = fs::weakly_canonical(manifestsDir, wec);
      if (wec) {
        throw std::runtime_error("ManifestChain: failed to resolve parent manifest path: " + narrow(parentPath.wstring()));
      }
      const std::wstring p = canonParent.wstring();
      const std::wstring d = canonDir.wstring();
      if (p.size() < d.size() || p.compare(0, d.size(), d) != 0) {
        throw std::runtime_error("ManifestChain: parent reference escapes manifests directory: " + narrow(parentPath.wstring()));
      }
    }
    if (!file_exists(parentPath)) {
      if (opt.allowMissingParent) {
        out.complete = false;
        break;
      }
      throw std::runtime_error("ManifestChain: missing parent manifest: " + narrow(parentPath.filename().wstring()));
    }

    // Optional hard cap (opt.maxDepth > 0). Default 0 = unlimited, so old
    // delta chains deeper than 256 remain restorable. Loop detection above is
    // the only hard stop when unlimited.
    if (opt.maxDepth != 0 && out.chainLeafToBase.size() >= opt.maxDepth) {
      throw std::runtime_error("ManifestChain: depth limit exceeded (" + std::to_string(opt.maxDepth) + ")");
    }
    cur = parentPath;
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
