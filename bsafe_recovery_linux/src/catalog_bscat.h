#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bsafe::catalog {

namespace fs = std::filesystem;

struct CatalogEntry {
  uint64_t mftRecord = 0;
  uint64_t parentRecord = 0;
  std::string nameUtf8;
  uint64_t fileSize = 0;
  bool isDirectory = false;
  uint64_t modifiedTime = 0;
  std::vector<std::pair<uint64_t, uint64_t>> extents;
};

struct FileCatalog {
  uint32_t bytesPerCluster = 0;
  std::vector<CatalogEntry> entries;
};

fs::path CatalogPathForStem(const fs::path& repoRoot, const std::string& manifestStemUtf8);

// Load .bscat (XPRESS-compressed or uncompressed payload, same as Windows bsafe).
bool LoadCatalogFromRepo(const fs::path& repoRoot, const std::string& manifestStemUtf8, FileCatalog& out);

void ResolveCatalogPaths(const FileCatalog& cat, std::unordered_map<uint64_t, std::string>& outPaths);

std::vector<size_t> ListDirectoryChildren(const FileCatalog& cat, uint64_t parentMftRecord);

} // namespace bsafe::catalog
