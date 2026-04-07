#pragma once

#include <string>

namespace bsafe::manifest {

// Same rule as bsafe_common.cpp IsDiskInternalBsmFilename (UTF-8 filename).
bool IsDiskInternalBsmFilenameUtf8(const std::string& filename);

} // namespace bsafe::manifest
