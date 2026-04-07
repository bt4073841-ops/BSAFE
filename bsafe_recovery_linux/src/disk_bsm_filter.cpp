#include "disk_bsm_filter.h"

#include <regex>
#include <string>

namespace bsafe::manifest {

bool IsDiskInternalBsmFilenameUtf8(const std::string& filename) {
  if (filename.size() < 12) return false;
  const size_t n = filename.size();
  if (n < 4) return false;
  if (filename.compare(n - 4, 4, ".bsm") != 0 &&
      filename.compare(n - 4, 4, ".BSM") != 0)
    return false;
  static const std::regex re(R"(-disk\d+-(?:meta-|part\d+-))", std::regex_constants::icase);
  return std::regex_search(filename, re);
}

} // namespace bsafe::manifest
