#include "catalog_bscat.h"

#include "ms_xpress_huffman.h"
#include "repo_paths.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <system_error>

namespace bsafe::catalog {

namespace {

constexpr char kCatalogMagic[16] = {'B', 'S', 'A', 'F', 'E', '_', 'C', 'A', 'T', 'A', 'L', 'O', 'G', '\0', '\0', '\0'};
constexpr uint32_t kCatalogVersion = 1;

bool read_all(std::ifstream& f, void* buf, size_t n) {
  return static_cast<bool>(f.read(static_cast<char*>(buf), static_cast<std::streamsize>(n))) && f.gcount() == static_cast<std::streamsize>(n);
}

} // namespace

fs::path CatalogPathForStem(const fs::path& repoRoot, const std::string& manifestStemUtf8) {
  return bsafe::repo::RepoCatalogsDir(repoRoot) / (manifestStemUtf8 + ".bscat");
}

bool LoadCatalogFromRepo(const fs::path& repoRoot, const std::string& manifestStemUtf8, FileCatalog& out) {
  out = FileCatalog{};
  fs::path path = CatalogPathForStem(repoRoot, manifestStemUtf8);
  std::error_code ec;
  if (!fs::exists(path, ec)) return false;

  std::ifstream f(path, std::ios::binary);
  if (!f) return false;

  uint8_t header[40] = {};
  if (!read_all(f, header, 40)) return false;
  if (memcmp(header, kCatalogMagic, 14) != 0) return false;

  uint32_t ver = 0;
  memcpy(&ver, header + 16, 4);
  if (ver != kCatalogVersion) return false;

  memcpy(&out.bytesPerCluster, header + 20, 4);
  uint64_t entryCount = 0;
  memcpy(&entryCount, header + 24, 8);
  uint64_t uncompressedSize = 0;
  memcpy(&uncompressedSize, header + 32, 8);

  uint64_t compressedSize = 0;
  if (!read_all(f, &compressedSize, 8)) return false;

  std::vector<uint8_t> compressed(static_cast<size_t>(compressedSize));
  if (compressedSize > 0) {
    if (!read_all(f, compressed.data(), static_cast<size_t>(compressedSize))) return false;
  }

  std::string jsonData;
  if (compressedSize == uncompressedSize) {
    jsonData.assign(reinterpret_cast<const char*>(compressed.data()), static_cast<size_t>(compressedSize));
  } else {
    if (uncompressedSize > SIZE_MAX) return false;
    jsonData.resize(static_cast<size_t>(uncompressedSize));
    if (!bsafe::xpress::DecompressHuffman(compressed.data(), compressed.size(),
                                         reinterpret_cast<uint8_t*>(jsonData.data()), jsonData.size()))
      return false;
  }

  out.entries.reserve(static_cast<size_t>(entryCount));
  std::istringstream iss(jsonData);
  std::string line;
  while (std::getline(iss, line)) {
    if (line.empty() || line[0] != '{') continue;
    CatalogEntry e{};

    auto find_num = [&](const char* key) -> uint64_t {
      std::string k = std::string("\"") + key + "\":";
      auto pos = line.find(k);
      if (pos == std::string::npos) return 0;
      return std::stoull(line.substr(pos + k.size()));
    };

    auto find_str = [&](const char* key) -> std::string {
      std::string k = std::string("\"") + key + "\":\"";
      auto pos = line.find(k);
      if (pos == std::string::npos) return "";
      size_t start = pos + k.size();
      size_t end = start;
      while (end < line.size()) {
        if (line[end] == '"' && (end == start || line[end - 1] != '\\')) break;
        ++end;
      }
      return line.substr(start, end - start);
    };

    e.mftRecord = find_num("r");
    e.parentRecord = find_num("p");
    e.nameUtf8 = find_str("n");
    e.fileSize = find_num("s");
    e.isDirectory = (find_num("d") != 0);
    e.modifiedTime = find_num("m");

    {
      std::string ekey = "\"e\":[";
      auto pos = line.find(ekey);
      if (pos != std::string::npos) {
        size_t p = pos + ekey.size();
        while (p < line.size() && line[p] == '[') {
          ++p;
          uint64_t off = std::stoull(line.substr(p));
          auto comma = line.find(',', p);
          if (comma == std::string::npos) break;
          uint64_t len = std::stoull(line.substr(comma + 1));
          e.extents.push_back({off, len});
          auto rb = line.find(']', comma);
          if (rb == std::string::npos) break;
          p = rb + 1;
          if (p < line.size() && line[p] == ',') ++p;
        }
      }
    }

    out.entries.push_back(std::move(e));
  }

  return !out.entries.empty();
}

void ResolveCatalogPaths(const FileCatalog& cat, std::unordered_map<uint64_t, std::string>& outPaths) {
  outPaths.clear();

  std::unordered_map<uint64_t, size_t> byMft;
  byMft.reserve(cat.entries.size());
  for (size_t i = 0; i < cat.entries.size(); ++i) byMft[cat.entries[i].mftRecord] = i;

  for (const auto& e : cat.entries) {
    uint64_t cur = e.mftRecord;
    std::vector<std::string> parts;
    int depth = 0;
    while (depth < 128) {
      auto it = byMft.find(cur);
      if (it == byMft.end()) break;
      const CatalogEntry& ce = cat.entries[it->second];
      if (cur == 5) break;
      parts.push_back(ce.nameUtf8);
      if (ce.parentRecord == cur) break;
      cur = ce.parentRecord;
      ++depth;
    }
    std::string fullPath = "\\";
    for (auto rit = parts.rbegin(); rit != parts.rend(); ++rit) {
      fullPath += *rit;
      if (rit + 1 != parts.rend()) fullPath += "\\";
    }
    outPaths[e.mftRecord] = std::move(fullPath);
  }
}

std::vector<size_t> ListDirectoryChildren(const FileCatalog& cat, uint64_t parentMftRecord) {
  std::vector<size_t> results;
  for (size_t i = 0; i < cat.entries.size(); ++i) {
    if (cat.entries[i].parentRecord == parentMftRecord) results.push_back(i);
  }
  return results;
}

std::string ComposeMissingCatalogError(const fs::path& repoRoot, const std::string& manifestStemUtf8) {
  fs::path catalogsDir = bsafe::repo::RepoCatalogsDir(repoRoot);
  fs::path expected = catalogsDir / (manifestStemUtf8 + ".bscat");

  std::ostringstream oss;
  oss << "No file catalog (.bscat) for this backup.\n"
      << "  Looked for: " << expected.string() << "\n";

  std::error_code ec;
  if (!fs::exists(catalogsDir, ec) || !fs::is_directory(catalogsDir, ec)) {
    oss << "  The catalogs/ directory is missing entirely. This repo was either "
           "created with a very old version of bsafe or copied without its "
           "manifests/catalogs subfolder.";
    return oss.str();
  }

  // Look for catalogs whose stem shares the same machine+volume prefix; an
  // exact prefix match almost always means the catalog is under a synthetic-
  // full or alternate-named manifest from the same backup chain.
  std::vector<std::string> available;
  std::vector<std::string> sameVolumePrefix;
  std::string prefixGuess;
  // Prefix = everything up to and including the second-from-last "-" segment
  // (typical layout: <machine>-<safeVol>-<timestamp>.bsm; safeVol can itself
  // contain dashes, so we approximate by taking up to the timestamp marker).
  {
    auto tsAt = manifestStemUtf8.rfind("-2");  // timestamps start with -2026-...
    if (tsAt != std::string::npos) prefixGuess = manifestStemUtf8.substr(0, tsAt + 1);
  }

  for (const auto& entry : fs::directory_iterator(catalogsDir, ec)) {
    if (!entry.is_regular_file(ec)) continue;
    if (entry.path().extension() != ".bscat") continue;
    std::string name = entry.path().filename().string();
    available.push_back(name);
    if (!prefixGuess.empty() && name.rfind(prefixGuess, 0) == 0) {
      sameVolumePrefix.push_back(name);
    }
  }
  std::sort(available.begin(), available.end());
  std::sort(sameVolumePrefix.begin(), sameVolumePrefix.end());

  if (available.empty()) {
    oss << "  The catalogs/ directory exists but is empty. The backup most "
           "likely failed catalog generation (NTFS BuildFileCatalog returned "
           "no entries) or wrote the catalog to a different repo. Check the "
           "agent's backup log for 'Could not build MFT catalog'.\n"
           "  Workaround: use 'restore' to recover the entire volume image, "
           "then mount it locally to extract files.";
    return oss.str();
  }

  if (!sameVolumePrefix.empty()) {
    oss << "  Catalogs that share the same machine+volume prefix (likely the "
           "right backup point under a different name; pass via --manifest):";
    for (const auto& n : sameVolumePrefix) oss << "\n    " << n;
    return oss.str();
  }

  oss << "  Catalogs in this repo (" << available.size()
      << " total; up to 10 shown):";
  const size_t shown = std::min<size_t>(10, available.size());
  for (size_t i = 0; i < shown; ++i) oss << "\n    " << available[i];
  oss << "\n  None match this backup's prefix - the catalog was either not "
         "generated or the .bsm/.bscat names diverged. Workaround: use "
         "'restore' to recover the whole volume image, then mount it "
         "locally to extract files.";
  return oss.str();
}

} // namespace bsafe::catalog
