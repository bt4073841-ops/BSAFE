#include "ntfs_usedblocks.h"

#include <windows.h>
#include <winioctl.h>

#include <stdexcept>
#include <vector>

static std::wstring strip_trailing_slash(std::wstring s) {
  while (!s.empty() && (s.back() == L'\\' || s.back() == L'/')) s.pop_back();
  return s;
}

static UniqueHandle open_volume_for_ioctls(const std::wstring& volumeRootPath) {
  // For volume ioctls (FSCTL_GET_VOLUME_BITMAP, FSCTL_GET_NTFS_VOLUME_DATA), we want a volume handle.
  // When the caller passes a root path with a trailing slash (e.g. snapshot root), opening that directory
  // can yield access denied for these ioctls. Prefer opening the device path (no trailing slash).
  const std::wstring noSlash = strip_trailing_slash(volumeRootPath);

  // First try as a device object (works for \\.\C: and \\?\GLOBALROOT\Device\HarddiskVolumeShadowCopyN).
  {
    UniqueHandle h(CreateFileW(noSlash.c_str(), GENERIC_READ,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
      FILE_ATTRIBUTE_NORMAL, nullptr));
    if (h) return h;
  }

  // Fallback: open root directory (works for some paths, but may not allow volume ioctls).
  UniqueHandle h(CreateFileW(volumeRootPath.c_str(), GENERIC_READ,
    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
    FILE_FLAG_BACKUP_SEMANTICS, nullptr));
  return h;
}

NtfsExtentInfo NtfsEnumerateAllocatedExtents(
  const std::wstring& volumeRootPath,
  const std::function<void(uint64_t offBytes, uint64_t lenBytes)>& onExtent)
{
  UniqueHandle h = open_volume_for_ioctls(volumeRootPath);
  if (!h) {
    DWORD e = GetLastError();
    throw std::runtime_error("Open NTFS volume root failed: " + narrow(winerr(e)));
  }

  NTFS_VOLUME_DATA_BUFFER ntfs{};
  DWORD br = 0;
  if (!DeviceIoControl(h.get(), FSCTL_GET_NTFS_VOLUME_DATA, nullptr, 0, &ntfs, sizeof(ntfs), &br, nullptr)) {
    DWORD e = GetLastError();
    throw std::runtime_error("FSCTL_GET_NTFS_VOLUME_DATA failed: " + narrow(winerr(e)));
  }

  uint32_t bytesPerCluster = ntfs.BytesPerCluster;
  uint64_t volumeBytes = (uint64_t)ntfs.TotalClusters.QuadPart * (uint64_t)bytesPerCluster;

  uint64_t lcn = 0;

  while (true) {
    const DWORD outSize = 4 * 1024 * 1024;
    std::vector<uint8_t> outBuf(outSize);

    STARTING_LCN_INPUT_BUFFER in{};
    in.StartingLcn.QuadPart = (LONGLONG)lcn;

    br = 0;
    BOOL ok = DeviceIoControl(h.get(), FSCTL_GET_VOLUME_BITMAP, &in, sizeof(in),
                              outBuf.data(), (DWORD)outBuf.size(), &br, nullptr);
    DWORD e = ok ? ERROR_SUCCESS : GetLastError();
    if (!ok && e != ERROR_MORE_DATA) {
      if (e == ERROR_INVALID_PARAMETER) break;
      throw std::runtime_error("FSCTL_GET_VOLUME_BITMAP failed: " + narrow(winerr(e)));
    }

    if (br < sizeof(VOLUME_BITMAP_BUFFER)) break;

    auto* vb = reinterpret_cast<VOLUME_BITMAP_BUFFER*>(outBuf.data());
    uint64_t startLcn = (uint64_t)vb->StartingLcn.QuadPart;
    uint64_t bits = (uint64_t)vb->BitmapSize.QuadPart;
    uint8_t* bitsBuf = vb->Buffer;
    if (bits == 0) break;

    // Never read past the bytes actually returned by DeviceIoControl.
    // VOLUME_BITMAP_BUFFER is variable-length; BitmapSize can be larger than the returned buffer when ERROR_MORE_DATA.
    const size_t headerBytes = offsetof(VOLUME_BITMAP_BUFFER, Buffer);
    if (br < headerBytes) break;
    const size_t bitmapBytesReturned = (size_t)br - headerBytes;
    const uint64_t maxBitsReturned = (uint64_t)bitmapBytesReturned * 8ull;
    const uint64_t bitsToProcess = (bits < maxBitsReturned) ? bits : maxBitsReturned;
    if (bitsToProcess == 0) break;

    auto bit_is_set = [&](uint64_t i) -> bool {
      uint64_t byte = i / 8;
      uint8_t mask = (uint8_t)(1u << (i % 8));
      return (bitsBuf[byte] & mask) != 0;
    };

    bool inRun = false;
    uint64_t runStart = 0, runLen = 0;

    for (uint64_t i = 0; i < bitsToProcess; ++i) {
      bool used = bit_is_set(i);
      if (used) {
        if (!inRun) { inRun = true; runStart = i; runLen = 1; }
        else { runLen++; }
      } else {
        if (inRun) {
          uint64_t off = (startLcn + runStart) * (uint64_t)bytesPerCluster;
          uint64_t len = runLen * (uint64_t)bytesPerCluster;
          onExtent(off, len);
          inRun = false;
        }
      }
    }
    if (inRun) {
      uint64_t off = (startLcn + runStart) * (uint64_t)bytesPerCluster;
      uint64_t len = runLen * (uint64_t)bytesPerCluster;
      onExtent(off, len);
    }

    lcn = startLcn + bitsToProcess;
    if (!ok && e == ERROR_MORE_DATA) continue;
  }

  NtfsExtentInfo info{};
  info.bytesPerCluster = bytesPerCluster;
  info.volumeBytes = volumeBytes;
  return info;
}
