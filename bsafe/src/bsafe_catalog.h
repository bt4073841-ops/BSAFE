#pragma once
#include "bsafe_common.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

// File catalog: maps every file/directory to its MFT record, parent, name,
// size, timestamps, and on-disk byte extents. Built from MFT enumeration
// at backup time and stored alongside the manifest for granular recovery.

struct CatalogEntry {
  uint64_t mftRecord = 0;
  uint64_t parentRecord = 0;   // parent directory MFT record (from FILE_NAME attr)
  std::wstring name;            // long name (Win32/POSIX preferred over DOS 8.3)
  uint64_t fileSize = 0;
  bool isDirectory = false;
  uint64_t modifiedTime = 0;   // NTFS FILETIME (100-ns ticks since 1601)

  // Data extents as byte offsets on volume: [{byteOffset, byteLength}, ...]
  // Empty for directories and resident-data files.
  std::vector<std::pair<uint64_t, uint64_t>> extents;
};

struct FileCatalog {
  uint32_t bytesPerCluster = 0;
  uint64_t totalClusters = 0;
  uint32_t fileRecordSize = 0;
  uint64_t mftRecordCount = 0;
  std::vector<CatalogEntry> entries;
};

// Build a file catalog by reading MFT records directly from a snapshot device handle.
// snapshotDevicePath: volume device path (e.g. \\?\GLOBALROOT\Device\HarddiskVolumeShadowCopyN)
bool BuildFileCatalog(const std::wstring& snapshotDevicePath, FileCatalog& out);

// Resolve full paths for all catalog entries using parent chain.
// Returns map from MFT record number to full NTFS path (e.g. L"\Users\Admin\doc.txt").
void ResolveCatalogPaths(const FileCatalog& cat,
                         std::unordered_map<uint64_t, std::wstring>& outPaths);

// Repo storage.
fs::path RepoCatalogsDir(const fs::path& repoRoot);
fs::path RepoCatalogPath(const fs::path& repoRoot, const std::wstring& manifestStem);

void SaveCatalogToRepo(const fs::path& repoRoot, const std::wstring& manifestStem, const FileCatalog& cat);
bool LoadCatalogFromRepo(const fs::path& repoRoot, const std::wstring& manifestStem, FileCatalog& out);

// Find catalog entries matching a search path. Supports simple patterns:
// - Exact match: L"\Users\Admin\doc.txt"
// - Filename only: L"doc.txt" (finds all files with that name)
// - Wildcard suffix: L"\Users\*" (list directory contents)
std::vector<size_t> FindInCatalog(const FileCatalog& cat,
                                  const std::unordered_map<uint64_t, std::wstring>& paths,
                                  const std::wstring& search);

// Browse: list children of a directory given by MFT record number.
std::vector<size_t> ListDirectoryChildren(const FileCatalog& cat, uint64_t parentMftRecord);
