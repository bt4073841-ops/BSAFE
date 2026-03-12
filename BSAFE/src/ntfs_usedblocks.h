#pragma once
#include "bsafe_common.h"

#include <cstdint>
#include <functional>

struct NtfsExtentInfo {
  uint32_t bytesPerCluster = 0;
  uint64_t volumeBytes = 0;
};

NtfsExtentInfo NtfsEnumerateAllocatedExtents(
  const std::wstring& volumeRootPath, // must end with backslash
  const std::function<void(uint64_t offBytes, uint64_t lenBytes)>& onExtent);
