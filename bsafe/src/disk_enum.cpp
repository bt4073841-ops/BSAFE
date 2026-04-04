#include "disk_enum.h"
#include "bsafe_common.h"

#include <windows.h>
#include <winioctl.h>

#include <stdexcept>

// EFI System Partition type GUID
static const GUID kEspTypeGuid = { 0xC12A7328, 0xF81F, 0x11D2, { 0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B } };
// Microsoft Reserved Partition type GUID
static const wchar_t* kMsrTypeGuidStr = L"{E3C9E316-0B5C-4DB8-817D-F92DF00215AE}";

static std::wstring guid_to_string(const GUID& g) {
  wchar_t b[64];
  swprintf_s(b, L"{%08lX-%04hX-%04hX-%02hhX%02hhX-%02hhX%02hhX%02hhX%02hhX%02hhX%02hhX}",
             g.Data1, g.Data2, g.Data3,
             g.Data4[0], g.Data4[1],
             g.Data4[2], g.Data4[3], g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
  return b;
}

DiskLayout ReadDiskLayout(uint32_t diskIndex) {
  DiskLayout out{};
  out.diskIndex = diskIndex;

  std::wstring path = L"\\\\.\\PhysicalDrive" + std::to_wstring(diskIndex);
  UniqueHandle h(CreateFileW(path.c_str(), GENERIC_READ,
    FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!h) {
    DWORD e = GetLastError();
    throw std::runtime_error("Open disk failed: " + narrow(path) + " : " + narrow(winerr(e)));
  }

  DISK_GEOMETRY_EX geo{};
  DWORD br = 0;
  if (DeviceIoControl(h.get(), IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, nullptr, 0, &geo, sizeof(geo), &br, nullptr)) {
    out.sectorSize = geo.Geometry.BytesPerSector ? geo.Geometry.BytesPerSector : 512;
  }

  std::vector<uint8_t> buf(1024 * 1024);
  auto* layout = reinterpret_cast<DRIVE_LAYOUT_INFORMATION_EX*>(buf.data());
  br = 0;
  if (!DeviceIoControl(h.get(), IOCTL_DISK_GET_DRIVE_LAYOUT_EX, nullptr, 0, layout, (DWORD)buf.size(), &br, nullptr)) {
    DWORD e = GetLastError();
    throw std::runtime_error("IOCTL_DISK_GET_DRIVE_LAYOUT_EX failed: " + narrow(winerr(e)));
  }

  out.isGpt = (layout->PartitionStyle == PARTITION_STYLE_GPT);

  for (DWORD i = 0; i < layout->PartitionCount; ++i) {
    const PARTITION_INFORMATION_EX& p = layout->PartitionEntry[i];
    if (p.PartitionLength.QuadPart <= 0) continue;

    PartitionInfo pi{};
    pi.number = p.PartitionNumber;
    pi.startOffset = (uint64_t)p.StartingOffset.QuadPart;
    pi.length = (uint64_t)p.PartitionLength.QuadPart;
    pi.isGpt = (p.PartitionStyle == PARTITION_STYLE_GPT);

    if (pi.isGpt) {
      pi.gptTypeGuid = guid_to_string(p.Gpt.PartitionType);
      pi.gptPartGuid = guid_to_string(p.Gpt.PartitionId);
      pi.name = p.Gpt.Name;
    }

    out.parts.push_back(std::move(pi));
  }

  return out;
}

uint64_t GetDiskSizeBytes(uint32_t diskIndex) {
  std::wstring path = L"\\\\.\\PhysicalDrive" + std::to_wstring(diskIndex);
  UniqueHandle h(CreateFileW(path.c_str(), 0, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!h) return 0;
  DISK_GEOMETRY_EX geo{};
  DWORD br = 0;
  if (!DeviceIoControl(h.get(), IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, nullptr, 0, &geo, sizeof(geo), &br, nullptr))
    return 0;
  return (uint64_t)geo.DiskSize.QuadPart;
}

bool GetDiskIndexForVolume(const std::wstring& volumeRoot, uint32_t& diskIndex) {
  std::wstring path = volumeRoot;
  while (!path.empty() && (path.back() == L'\\' || path.back() == L'/')) path.pop_back();
  if (path.size() >= 2 && path[1] == L':') path = path.substr(0, 2) + L"\\";
  else if (path.find(L"Volume{") == std::wstring::npos) return false;

  std::wstring volPath = path;
  if (volPath.size() == 3 && volPath[1] == L':') {
    wchar_t buf[MAX_PATH] = {};
    if (!GetVolumeNameForVolumeMountPointW(volPath.c_str(), buf, (DWORD)std::size(buf))) return false;
    volPath = buf;
  }
  if (!volPath.empty() && volPath.back() == L'\\') volPath.pop_back();

  UniqueHandle h(CreateFileW(volPath.c_str(), 0, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!h) return false;

  VOLUME_DISK_EXTENTS ex{};
  DWORD br = 0;
  if (!DeviceIoControl(h.get(), IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, nullptr, 0, &ex, sizeof(ex), &br, nullptr))
    return false;
  if (ex.NumberOfDiskExtents == 0) return false;
  diskIndex = ex.Extents[0].DiskNumber;
  return true;
}

bool FindEspPartition(uint32_t diskIndex, uint64_t& startOffset, uint64_t& length) {
  DiskLayout layout = ReadDiskLayout(diskIndex);
  if (!layout.isGpt) return false;
  for (const auto& p : layout.parts) {
    if (p.gptTypeGuid == L"{C12A7328-F81F-11D2-BA4B-00A0C93EC93B}") {
      startOffset = p.startOffset;
      length = p.length;
      return true;
    }
  }
  return false;
}

bool FindMsrPartition(uint32_t diskIndex, uint64_t& startOffset, uint64_t& length) {
  DiskLayout layout = ReadDiskLayout(diskIndex);
  if (!layout.isGpt) return false;
  for (const auto& p : layout.parts) {
    if (p.gptTypeGuid == kMsrTypeGuidStr) {
      startOffset = p.startOffset;
      length = p.length;
      return true;
    }
  }
  return false;
}

bool ReadDiskRegion(uint32_t diskIndex, uint64_t offsetBytes, uint64_t sizeBytes, std::vector<uint8_t>& out) {
  std::wstring path = L"\\\\.\\PhysicalDrive" + std::to_wstring(diskIndex);
  UniqueHandle h(CreateFileW(path.c_str(), GENERIC_READ,
    FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!h) return false;
  LARGE_INTEGER li;
  li.QuadPart = (LONGLONG)offsetBytes;
  if (!SetFilePointerEx(h.get(), li, nullptr, FILE_BEGIN)) return false;
  out.resize((size_t)sizeBytes);
  DWORD read = 0;
  if (!ReadFile(h.get(), out.data(), (DWORD)sizeBytes, &read, nullptr) || read != (DWORD)sizeBytes) return false;
  return true;
}

namespace {

void normalize_gpt_guid_inplace(std::wstring& g) {
  if (g.size() >= 2 && g.front() == L'{' && g.back() == L'}') g = g.substr(1, g.size() - 2);
  for (auto& c : g) {
    if (c >= L'A' && c <= L'Z') c = (wchar_t)(c - L'A' + L'a');
  }
}

} // namespace

std::string PartitionGptRoleEnglish(const PartitionInfo& part) {
  if (!part.isGpt || part.gptTypeGuid.empty()) return {};
  std::wstring g = part.gptTypeGuid;
  normalize_gpt_guid_inplace(g);
  // Well-known Windows GPT types (case-insensitive, braces optional).
  if (g.find(L"c12a7328-f81f-11d2-ba4b-00a0c93ec93b") != std::wstring::npos) return "ESP";
  if (g.find(L"e3c9e316-0b5c-4db8-817d-f92df00215ae") != std::wstring::npos) return "MSR";
  if (g.find(L"de94bba4-06d1-4d40-a16a-bfd50179d6ac") != std::wstring::npos) return "Recovery";
  if (g.find(L"ebd0a0a2-b9e5-4433-87c0-68b6b72699c7") != std::wstring::npos) return "Data";
  return {};
}

bool GetVolumeDiskExtent(const std::wstring& volumeGuidRoot, uint32_t diskIndex, uint64_t& startOffset, uint64_t& length) {
  std::wstring vol = volumeGuidRoot;
  if (!vol.empty() && vol.back() == L'\\') vol.pop_back();

  UniqueHandle h(CreateFileW(vol.c_str(), 0,
    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!h) return false;

  // Buffer for many extents (RAID, dynamic disk, etc.). First call may return ERROR_MORE_DATA.
  const DWORD kMaxExtents = 128;
  std::vector<uint8_t> buf(sizeof(DWORD) + kMaxExtents * sizeof(DISK_EXTENT), 0);
  auto* ex = reinterpret_cast<VOLUME_DISK_EXTENTS*>(buf.data());
  DWORD br = 0;
  if (!DeviceIoControl(h.get(), IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, nullptr, 0, ex, (DWORD)buf.size(), &br, nullptr)) {
    if (GetLastError() != ERROR_MORE_DATA) return false;
    // ERROR_MORE_DATA: try with exact size if we got NumberOfDiskExtents
    if (ex->NumberOfDiskExtents == 0 || ex->NumberOfDiskExtents > 65535) return false;
    size_t need = sizeof(DWORD) + ex->NumberOfDiskExtents * sizeof(DISK_EXTENT);
    if (need > buf.size()) {
      buf.resize(need);
      ex = reinterpret_cast<VOLUME_DISK_EXTENTS*>(buf.data());
      if (!DeviceIoControl(h.get(), IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, nullptr, 0, ex, (DWORD)buf.size(), &br, nullptr))
        return false;
    }
  }

  for (DWORD i = 0; i < ex->NumberOfDiskExtents; ++i) {
    const DISK_EXTENT& de = ex->Extents[i];
    if (de.DiskNumber == diskIndex) {
      startOffset = (uint64_t)de.StartingOffset.QuadPart;
      length = (uint64_t)de.ExtentLength.QuadPart;
      return true;
    }
  }
  return false;
}

bool GetVolumeInfo(const std::wstring& volumeGuidRoot, std::wstring& fsName, uint64_t& totalBytes) {
  std::wstring root = volumeGuidRoot;
  if (!root.empty() && root.back() != L'\\') root.push_back(L'\\');

  wchar_t fsBuf[64] = {};
  DWORD serial = 0, maxComp = 0, flags = 0;
  if (!GetVolumeInformationW(root.c_str(), nullptr, 0, &serial, &maxComp, &flags, fsBuf, (DWORD)std::size(fsBuf))) {
    return false;
  }
  fsName = fsBuf;

  ULARGE_INTEGER freeBytes = {}, total = {}, totalFree = {};
  if (!GetDiskFreeSpaceExW(root.c_str(), &freeBytes, &total, &totalFree)) {
    totalBytes = 0;
  } else {
    totalBytes = (uint64_t)total.QuadPart;
  }
  return true;
}

std::vector<std::wstring> EnumerateVolumesOnDisk(uint32_t diskIndex) {
  std::vector<std::wstring> out;

  wchar_t volName[MAX_PATH] = {};
  HANDLE hFind = FindFirstVolumeW(volName, (DWORD)std::size(volName));
  if (hFind == INVALID_HANDLE_VALUE) return out;

  while (true) {
    std::wstring v = volName;
    uint64_t start=0, len=0;
    if (GetVolumeDiskExtent(v, diskIndex, start, len)) out.push_back(v);

    if (!FindNextVolumeW(hFind, volName, (DWORD)std::size(volName))) break;
  }

  FindVolumeClose(hFind);
  return out;
}
