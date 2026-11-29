#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace bsafe::bdm_parse {

struct VolumeExtent {
  std::string manifestBasename;
  std::string volume;
  std::string fs;
  uint64_t start = 0;
  uint64_t length = 0;
  std::string role;
};

// Reads a .bdm file with a 4 MiB cap (same bound as disk restore).
std::string SlurpBdmText(const std::filesystem::path& p);

// Parses volume objects from the on-disk .bdm text (regex aligned with WinPE
// cmd_pe_recovery_gui / bsafe_core::ListDiskVolumes). Skips rows with invalid
// numbers or non-.bsm manifest basenames.
std::vector<VolumeExtent> ParseBdmVolumeExtents(const std::string& txt);

} // namespace bsafe::bdm_parse
