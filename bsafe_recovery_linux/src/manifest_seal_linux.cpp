#include "manifest_seal_linux.hpp"

#include <fstream>
#include <stdexcept>
#include <string>

namespace bsafe::manifest_seal {

namespace {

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

bool ReadManifestSeal(const std::filesystem::path& manifestPath, ManifestSeal& out) {
  out = ManifestSeal{};
  std::ifstream f(manifestPath, std::ios::binary);
  if (!f) throw std::runtime_error("Failed to open manifest: " + manifestPath.string());

  std::string line;
  if (!std::getline(f, line)) return false;

  while (std::getline(f, line)) {
    if (line.find("\"seal\"") == std::string::npos) continue;

    const std::string key = "\"stream_sha256\":\"";
    size_t p = line.find(key);
    if (p == std::string::npos) continue;
    p += key.size();
    if (p + 64 > line.size()) continue;
    std::string hex = line.substr(p, 64);

    uint64_t bytes = 0;
    const std::string bkey = "\"bytes\":";
    size_t bp = line.find(bkey);
    if (bp != std::string::npos) {
      bp += bkey.size();
      while (bp < line.size() && line[bp] == ' ') ++bp;
      uint64_t v = 0;
      bool any = false;
      while (bp < line.size() && line[bp] >= '0' && line[bp] <= '9') {
        any = true;
        v = v * 10 + static_cast<uint64_t>(line[bp] - '0');
        ++bp;
      }
      if (any) bytes = v;
    }

    std::array<uint8_t, 32> sha{};
    if (!hex_decode_32(hex, sha)) continue;
    out.streamSha = sha;
    out.bytes = bytes;
    out.present = true;
    return true;
  }
  return false;
}

} // namespace bsafe::manifest_seal
