#include "manifest_meta.h"

#include <fstream>
#include <stdexcept>

namespace bsafe::manifest {

namespace {

std::string read_first_line_utf8(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  if (!f) throw std::runtime_error("Failed to open manifest: " + p.string());
  std::string line;
  std::getline(f, line);
  return line;
}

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

bool extract_u32(const std::string& s, const char* key, uint32_t& out) {
  uint64_t v = 0;
  if (!extract_u64(s, key, v)) return false;
  if (v > 0xFFFFFFFFull) return false;
  out = (uint32_t)v;
  return true;
}

bool extract_str(const std::string& s, const char* key, std::string& out) {
  std::string k = std::string("\"") + key + "\":\"";
  size_t pos = s.find(k);
  if (pos == std::string::npos) return false;
  pos += k.size();
  size_t end = s.find("\"", pos);
  if (end == std::string::npos) return false;
  out = s.substr(pos, end - pos);
  return true;
}

} // namespace

ManifestMeta ReadManifestMeta(const fs::path& manifestPath) {
  std::string line = read_first_line_utf8(manifestPath);
  ManifestMeta m{};

  uint64_t ver = 0, size = 0;
  uint32_t chunk = 0;
  if (!extract_u64(line, "ver", ver)) throw std::runtime_error("Manifest missing meta.ver");
  if (ver > 0xFFFFFFFFull) throw std::runtime_error("Manifest meta.ver out of range");
  if (!extract_u64(line, "size", size)) throw std::runtime_error("Manifest missing meta.size");
  if (!extract_u32(line, "chunk", chunk)) throw std::runtime_error("Manifest missing or invalid meta.chunk");

  m.ver = (uint32_t)ver;
  m.size = size;
  m.chunk = chunk;

  extract_str(line, "ts", m.ts);
  extract_str(line, "machine", m.machine);
  extract_str(line, "volume", m.volume);
  extract_str(line, "fs", m.fs);
  extract_str(line, "mode", m.mode);
  extract_str(line, "parent", m.parent);
  uint32_t depth = 0;
  if (extract_u32(line, "chain_depth", depth)) m.chainDepth = depth;
  return m;
}

} // namespace bsafe::manifest
