#include "manifest_io_linux.hpp"

#include "repo_paths.hpp"

#include <array>
#include <fstream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>

namespace bsafe::manifest_io {

namespace {

bool extract_u64(const std::string& s, const char* key, uint64_t& out) {
  std::string k = std::string("\"") + key + "\":";
  size_t pos = s.find(k);
  if (pos == std::string::npos) return false;
  pos += k.size();
  while (pos < s.size() && s[pos] == ' ') pos++;
  size_t start = pos;
  while (pos < s.size() && (s[pos] >= '0' && s[pos] <= '9')) pos++;
  if (pos == start) return false;
  out = std::stoull(s.substr(start, pos - start));
  return true;
}

bool extract_str_sha(const std::string& line, std::string& shaHex) {
  const std::string k = "\"sha\":\"";
  size_t pos = line.find(k);
  if (pos == std::string::npos) return false;
  pos += k.size();
  if (pos + 64 > line.size()) return false;
  shaHex = line.substr(pos, 64);
  return true;
}

static int hexval(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
  if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
  return -1;
}

bool hex_decode_32(const std::string& hex, std::array<uint8_t, 32>& out) {
  if (hex.size() != 64) return false;
  for (size_t i = 0; i < 32; ++i) {
    int hi = hexval(hex[i * 2]);
    int lo = hexval(hex[i * 2 + 1]);
    if (hi < 0 || lo < 0) return false;
    out[i] = static_cast<uint8_t>((hi << 4) | lo);
  }
  return true;
}

} // namespace

void ReadManifestEntries(const std::filesystem::path& manifestPath, std::vector<packfmt::ManifestEntry>& out) {
  out.clear();
  std::ifstream f(manifestPath, std::ios::binary);
  if (!f) throw std::runtime_error("Failed to open manifest: " + manifestPath.string());

  std::string line;
  if (!std::getline(f, line)) throw std::runtime_error("Manifest empty");

  while (std::getline(f, line)) {
    if (line.empty()) continue;
    if (line.find("\"seal\"") != std::string::npos) continue;
    if (line.find("\"machine_info\"") != std::string::npos) continue;

    uint64_t off = 0, len = 0;
    std::string shaHex;
    if (!extract_u64(line, "off", off)) throw std::runtime_error("Manifest record missing off");
    if (!extract_u64(line, "len", len)) throw std::runtime_error("Manifest record missing len");
    if (len > 0xFFFFFFFFull) throw std::runtime_error("Manifest record len out of range");
    if (!extract_str_sha(line, shaHex)) throw std::runtime_error("Manifest record missing sha");

    packfmt::ManifestEntry e{};
    e.off = off;
    e.len = static_cast<uint32_t>(len);
    if (!hex_decode_32(shaHex, e.sha)) throw std::runtime_error("Bad sha hex in manifest");
    out.push_back(e);
  }
}

std::vector<packfmt::ManifestEntry> ResolveManifestChain(const std::filesystem::path& repoRoot,
                                                           const std::filesystem::path& leafManifestPath,
                                                           uint32_t maxDepth) {
  namespace fs = std::filesystem;
  if (maxDepth == 0) throw std::runtime_error("ResolveManifestChain: maxDepth must be > 0");

  std::vector<fs::path> chain;
  chain.reserve(8);
  fs::path cur = leafManifestPath;
  std::set<std::string> seen;

  for (uint32_t depth = 0; depth < maxDepth; ++depth) {
    std::string key = cur.generic_string();
    if (!seen.insert(key).second) throw std::runtime_error("ManifestChain: parent loop detected");

    chain.push_back(cur);
    bsafe::manifest::ManifestMeta meta = bsafe::manifest::ReadManifestMeta(cur);
    if (meta.parent.empty()) break;

    // SECURITY (C1): meta.parent is untrusted (it lives inside the manifest body).
    // Reject anything that is not a plain filename inside manifests/ before joining.
    {
      const std::string& s = meta.parent;
      bool bad = s.empty() || s.size() > 4096 || s == "." || s == "..";
      for (char c : s) {
        if (c == '/' || c == '\\' || c == ':') { bad = true; break; }
      }
      if (bad) throw std::runtime_error("ManifestChain: invalid parent reference: " + s);
    }
    fs::path manifestsDir = bsafe::repo::RepoManifestsDir(repoRoot);
    fs::path parentPath = manifestsDir / meta.parent;
    {
      std::error_code wec;
      fs::path canonParent = fs::weakly_canonical(parentPath, wec);
      fs::path canonDir    = fs::weakly_canonical(manifestsDir, wec);
      if (!wec) {
        const std::string p = canonParent.generic_string();
        const std::string d = canonDir.generic_string();
        if (p.size() < d.size() || p.compare(0, d.size(), d) != 0) {
          throw std::runtime_error("ManifestChain: parent reference escapes manifests directory: " + parentPath.string());
        }
      }
    }
    std::error_code ec;
    if (!fs::exists(parentPath, ec)) {
      throw std::runtime_error("ManifestChain: missing parent manifest: " + parentPath.filename().string());
    }
    cur = parentPath;
  }

  if (chain.size() == static_cast<size_t>(maxDepth)) {
    bsafe::manifest::ManifestMeta m = bsafe::manifest::ReadManifestMeta(chain.back());
    if (!m.parent.empty()) throw std::runtime_error("ManifestChain: depth limit exceeded");
  }

  std::map<uint64_t, packfmt::ManifestEntry> byOff;
  for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
    std::vector<packfmt::ManifestEntry> ents;
    ReadManifestEntries(*it, ents);
    for (const auto& e : ents) byOff[e.off] = e;
  }

  std::vector<packfmt::ManifestEntry> merged;
  merged.reserve(byOff.size());
  for (const auto& kv : byOff) merged.push_back(kv.second);
  return merged;
}

uint64_t ManifestUsedBytes(const std::filesystem::path& repoRoot, const std::filesystem::path& leafManifestPath) {
  std::vector<packfmt::ManifestEntry> entries = ResolveManifestChain(repoRoot, leafManifestPath);
  uint64_t used = 0;
  for (const auto& e : entries) {
    if (e.off > UINT64_MAX - e.len) throw std::runtime_error("Manifest entry offset overflow");
    const uint64_t end = e.off + e.len;
    if (end > used) used = end;
  }
  return used;
}

} // namespace bsafe::manifest_io
