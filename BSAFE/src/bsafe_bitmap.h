#pragma once
#include "bsafe_common.h"
#include <cstdint>
#include <vector>

// NTFS allocation bitmap: read, store, load, and XOR-compare.
// Used for incremental change detection and granular recovery.

struct VolumeBitmap {
  std::vector<uint8_t> bits;       // 1 bit per cluster (LSB first within each byte)
  uint64_t totalClusters = 0;
  uint32_t bytesPerCluster = 0;
};

// Read allocation bitmap from a live or snapshot volume device path.
// volumeDevicePath: e.g. \\.\C: or \\?\GLOBALROOT\Device\HarddiskVolumeShadowCopyN
bool ReadVolumeBitmap(const std::wstring& volumeDevicePath, VolumeBitmap& out);

// Repo storage paths.
fs::path RepoBitmapsDir(const fs::path& repoRoot);
fs::path RepoBitmapPath(const fs::path& repoRoot, const std::wstring& manifestStem);

// Store bitmap (compressed) to repo.
void SaveBitmapToRepo(const fs::path& repoRoot, const std::wstring& manifestStem, const VolumeBitmap& bm);

// Load bitmap from repo.
bool LoadBitmapFromRepo(const fs::path& repoRoot, const std::wstring& manifestStem, VolumeBitmap& out);

// XOR two bitmaps. Returns byte ranges [offset, length] for clusters where allocation status changed.
// Both bitmaps must use the same bytesPerCluster.
void BitmapXorChangedExtents(const VolumeBitmap& prev, const VolumeBitmap& cur,
                             std::vector<std::pair<uint64_t, uint64_t>>& outExtents);
