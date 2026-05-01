#include "bdm_manifest_parse_linux.hpp"

#include "repo_paths.hpp"

#include <fstream>
#include <regex>
#include <stdexcept>
#include <vector>

namespace fs = std::filesystem;

namespace bsafe::bdm_parse {

namespace {

constexpr size_t kMaxBdmSlurpBytes = 4 * 1024 * 1024;

} // namespace

std::string SlurpBdmText(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  if (!f) throw std::runtime_error("Failed to open: " + p.string());
  std::string out;
  out.reserve(65536);
  std::vector<char> buf(64 * 1024);
  while (f) {
    f.read(buf.data(), static_cast<std::streamsize>(buf.size()));
    const std::streamsize n = f.gcount();
    if (n > 0) {
      if (out.size() > kMaxBdmSlurpBytes - static_cast<size_t>(n))
        throw std::runtime_error("disk manifest file is unexpectedly large (max " +
                                 std::to_string(kMaxBdmSlurpBytes / (1024 * 1024)) + " MiB)");
      out.append(buf.data(), static_cast<size_t>(n));
    }
  }
  return out;
}

std::vector<VolumeExtent> ParseBdmVolumeExtents(const std::string& txt) {
  std::vector<VolumeExtent> out;
  std::regex volRg(
      "\\{\\s*\"volume\"\\s*:\\s*\"([^\"]*)\"\\s*,"
      "\\s*\"fs\"\\s*:\\s*\"([^\"]*)\"\\s*,"
      "\\s*\"start\"\\s*:\\s*([0-9]+)\\s*,"
      "\\s*\"length\"\\s*:\\s*([0-9]+)\\s*,"
      "\\s*(?:\"partition_role\"\\s*:\\s*\"([^\"]*)\"\\s*,)?"
      "\\s*(?:\"extent_fingerprint\"\\s*:\\s*\"([^\"]*)\"\\s*,)?"
      "\\s*\"manifest\"\\s*:\\s*\"([^\"]*)\"\\s*\\}");
  auto it = std::sregex_iterator(txt.begin(), txt.end(), volRg);
  const auto end = std::sregex_iterator();
  for (; it != end; ++it) {
    fs::path mf((*it)[7].str());
    std::string base = mf.filename().string();
    if (base.empty() || base == "." || base == "..") continue;
    if (!bsafe::repo::PathExtensionEqualsIcase(fs::path(base), ".bsm")) continue;
    VolumeExtent e{};
    e.manifestBasename = std::move(base);
    e.volume = (*it)[1].str();
    e.fs = (*it)[2].str();
    e.role = (*it)[5].str();
    try {
      e.start = std::stoull((*it)[3].str());
      e.length = std::stoull((*it)[4].str());
    } catch (...) {
      continue;
    }
    out.push_back(std::move(e));
  }
  return out;
}

} // namespace bsafe::bdm_parse
