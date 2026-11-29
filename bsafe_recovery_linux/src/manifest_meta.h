#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

namespace bsafe::manifest {

namespace fs = std::filesystem;

struct ManifestMeta {
  uint32_t ver = 0;
  uint64_t size = 0;
  uint32_t chunk = 0;
  std::string ts;
  std::string machine;
  std::string volume;
  std::string fs;
  std::string mode;
  std::string parent;
  uint32_t chainDepth = 0;
};

// Reads the first line of a .bsm file (JSONL); same field extraction as bsafe ReadManifestMeta.
ManifestMeta ReadManifestMeta(const fs::path& manifestPath);

} // namespace bsafe::manifest
