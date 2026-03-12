#pragma once

#include "bsafe_common.h"

#include <string>

// Canonicalize a "volume identity" string so different representations match:
// - drive letter: "C:" / "C:\" -> "\\?\Volume{GUID}"
// - volume guid root: "\\?\Volume{GUID}\" -> "\\?\Volume{GUID}"
// - otherwise: case-folded and trailing slashes trimmed
//
// Used for deciding whether two manifests refer to the same underlying volume.
std::wstring CanonicalVolumeIdForCompare(std::wstring v);

// Same as CanonicalVolumeIdForCompare(), but input is UTF-8 std::string.
std::wstring CanonicalVolumeIdForCompareU8(const std::string& u8);

