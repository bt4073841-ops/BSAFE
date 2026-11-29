#pragma once
#include "bsafe_common.h"

#include <cstdint>
#include <string>
#include <vector>

struct PartitionInfo {
  uint32_t number = 0;
  uint64_t startOffset = 0; // bytes
  uint64_t length = 0;      // bytes
  bool     isGpt = false;
  std::wstring gptTypeGuid;
  std::wstring gptPartGuid;
  std::wstring name;
};

struct DiskLayout {
  uint32_t diskIndex = 0;
  bool isGpt = false;
  uint32_t sectorSize = 512;
  std::vector<PartitionInfo> parts;
};

DiskLayout ReadDiskLayout(uint32_t diskIndex);

// Total size of physical disk in bytes (0 on failure).
uint64_t GetDiskSizeBytes(uint32_t diskIndex);

// Get disk index (PhysicalDriveN) that contains the given volume (e.g. C:\ or volume GUID path).
bool GetDiskIndexForVolume(const std::wstring& volumeRoot, uint32_t& diskIndex);

// Find EFI System Partition on a GPT disk. Returns true and sets startOffset/length if found.
bool FindEspPartition(uint32_t diskIndex, uint64_t& startOffset, uint64_t& length);

// Find Microsoft Reserved Partition on a GPT disk. Returns true and sets startOffset/length if found.
bool FindMsrPartition(uint32_t diskIndex, uint64_t& startOffset, uint64_t& length);

// Read a contiguous region from a physical disk. Returns false on I/O error.
bool ReadDiskRegion(uint32_t diskIndex, uint64_t offsetBytes, uint64_t sizeBytes, std::vector<uint8_t>& out);

std::vector<std::wstring> EnumerateVolumesOnDisk(uint32_t diskIndex);

bool GetVolumeInfo(const std::wstring& volumeGuidRoot, std::wstring& fsName, uint64_t& totalBytes);

bool GetVolumeDiskExtent(const std::wstring& volumeGuidRoot, uint32_t diskIndex, uint64_t& startOffset, uint64_t& length);

// Short English label from GPT type GUID: ESP, MSR, Recovery, Data, or empty (unknown / MBR).
std::string PartitionGptRoleEnglish(const PartitionInfo& part);
