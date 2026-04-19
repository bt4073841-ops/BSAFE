#pragma once
#include "bsafe_common.h"

#include <cstdint>
#include <functional>
#include <vector>

struct NtfsExtentInfo {
  uint32_t bytesPerCluster = 0;
  uint64_t volumeBytes = 0;
};

NtfsExtentInfo NtfsEnumerateAllocatedExtents(
  const std::wstring& volumeRootPath, // must end with backslash
  const std::function<void(uint64_t offBytes, uint64_t lenBytes)>& onExtent);

// Audit W5.5: Query the allocated (non-sparse) byte ranges of an open file or
// volume handle via FSCTL_QUERY_ALLOCATED_RANGES. Returns true and populates
// `out` with disjoint, sorted ranges within [start, start+length) on success.
// Returns false when the handle's filesystem does not support the FSCTL (e.g.
// FAT, ReFS in some configurations, raw physical disks). Callers should fall
// back to reading [start, start+length) linearly when this returns false.
//
// This is the per-handle complement to NtfsEnumerateAllocatedExtents (which
// works at the volume bitmap level). It is the right tool for skipping holes
// in sparse files and in some sparse virtual disks (e.g. sparse VHDX) opened
// as a single sparse file/volume image.
struct AllocatedRange {
  uint64_t offset = 0;  // absolute byte offset inside the handle
  uint64_t length = 0;  // bytes
};

bool QueryAllocatedRangesOnHandle(void* handle,                // HANDLE
                                  uint64_t start,
                                  uint64_t length,
                                  std::vector<AllocatedRange>& out);
