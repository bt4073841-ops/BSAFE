#include "bsafe_bitmap.h"
#include "bsafe_compress.h"
#include "bsafe_format.h"
#include "bsafe_log.h"

#include <windows.h>
#include <winioctl.h>

#include <fstream>
#include <stdexcept>
#include <algorithm>

// --- Read bitmap from volume ---

static std::wstring strip_trailing(std::wstring s) {
  while (!s.empty() && (s.back() == L'\\' || s.back() == L'/')) s.pop_back();
  return s;
}

bool ReadVolumeBitmap(const std::wstring& volumeDevicePath, VolumeBitmap& out) {
  out = VolumeBitmap{};
  const std::wstring dev = strip_trailing(volumeDevicePath);

  UniqueHandle h(CreateFileW(dev.c_str(), GENERIC_READ,
    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!h) return false;

  NTFS_VOLUME_DATA_BUFFER ntfs{};
  DWORD br = 0;
  if (!DeviceIoControl(h.get(), FSCTL_GET_NTFS_VOLUME_DATA, nullptr, 0, &ntfs, sizeof(ntfs), &br, nullptr))
    return false;

  out.bytesPerCluster = ntfs.BytesPerCluster;
  out.totalClusters = (uint64_t)ntfs.TotalClusters.QuadPart;
  const uint64_t bitmapBytes = (out.totalClusters + 7) / 8;
  out.bits.resize((size_t)bitmapBytes, 0);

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
    if (!ok && e != ERROR_MORE_DATA) break;
    if (br < sizeof(VOLUME_BITMAP_BUFFER)) break;

    auto* vb = reinterpret_cast<VOLUME_BITMAP_BUFFER*>(outBuf.data());
    uint64_t startLcn = (uint64_t)vb->StartingLcn.QuadPart;
    uint64_t bits = (uint64_t)vb->BitmapSize.QuadPart;
    const uint8_t* src = vb->Buffer;

    const size_t headerBytes = offsetof(VOLUME_BITMAP_BUFFER, Buffer);
    if (br < headerBytes) break;
    const size_t srcBytes = (size_t)br - headerBytes;
    const uint64_t maxBits = (uint64_t)srcBytes * 8;
    const uint64_t bitsToProcess = std::min(bits, maxBits);
    if (bitsToProcess == 0) break;

    // Copy bits into the output bitmap at the correct cluster offset.
    const uint64_t srcFullBytes = bitsToProcess / 8;
    const uint64_t destByteStart = startLcn / 8;
    const uint32_t destBitShift = (uint32_t)(startLcn % 8);

    if (destBitShift == 0 && destByteStart + srcFullBytes <= out.bits.size()) {
      // Aligned fast path: memcpy directly.
      memcpy(out.bits.data() + destByteStart, src, (size_t)srcFullBytes);
      // Handle remaining bits.
      uint64_t remaining = bitsToProcess - srcFullBytes * 8;
      if (remaining > 0 && destByteStart + srcFullBytes < out.bits.size()) {
        uint8_t mask = (uint8_t)((1u << remaining) - 1);
        out.bits[(size_t)(destByteStart + srcFullBytes)] =
          (out.bits[(size_t)(destByteStart + srcFullBytes)] & ~mask) | (src[srcFullBytes] & mask);
      }
    } else {
      // Unaligned slow path: copy bit by bit.
      for (uint64_t i = 0; i < bitsToProcess; ++i) {
        uint64_t srcByte = i / 8;
        uint8_t srcMask = (uint8_t)(1u << (i % 8));
        bool set = (src[srcByte] & srcMask) != 0;
        uint64_t dstCluster = startLcn + i;
        uint64_t dstByte = dstCluster / 8;
        uint8_t dstMask = (uint8_t)(1u << (dstCluster % 8));
        if (dstByte < out.bits.size()) {
          if (set) out.bits[(size_t)dstByte] |= dstMask;
          else     out.bits[(size_t)dstByte] &= ~dstMask;
        }
      }
    }

    lcn = startLcn + bitsToProcess;
    if (!ok && e == ERROR_MORE_DATA) continue;
    break;
  }

  return (out.totalClusters > 0);
}

// --- Repo paths ---

fs::path RepoBitmapsDir(const fs::path& repoRoot) {
  return RepoManifestsDir(repoRoot) / "bitmaps";
}

fs::path RepoBitmapPath(const fs::path& repoRoot, const std::wstring& manifestStem) {
  return RepoBitmapsDir(repoRoot) / (manifestStem + L".bsbitmap");
}

// --- File format ---
// Header (40 bytes):
//   char magic[16]   = "BSAFE_BITMAP\0\0\0\0"
//   uint32_t version = 1
//   uint32_t clusterSize
//   uint64_t totalClusters
//   uint64_t compressedSize
// Body:
//   compressed bitmap bytes (XPRESS)

static constexpr char kBitmapMagic[16] = "BSAFE_BITMAP";
static constexpr uint32_t kBitmapVersion = 1;

void SaveBitmapToRepo(const fs::path& repoRoot, const std::wstring& manifestStem, const VolumeBitmap& bm) {
  fs::path dir = RepoBitmapsDir(repoRoot);
  ensure_dir(dir);
  fs::path path = RepoBitmapPath(repoRoot, manifestStem);

  // Compress bitmap data.
  std::vector<uint8_t> compressed;
  bool didCompress = CompressChunk(bm.bits.data(), (uint32_t)bm.bits.size(), compressed);
  const uint8_t* payload = didCompress ? compressed.data() : bm.bits.data();
  uint64_t payloadSize = didCompress ? compressed.size() : bm.bits.size();

  // Write to temp then rename.
  fs::path tmp = path;
  tmp += L".tmp";

  UniqueHandle h(CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr,
    CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!h) throw std::runtime_error("SaveBitmap: create failed: " + narrow(tmp.wstring()));

  uint8_t header[40] = {};
  memcpy(header, kBitmapMagic, 16);
  memcpy(header + 16, &kBitmapVersion, 4);
  memcpy(header + 20, &bm.bytesPerCluster, 4);
  memcpy(header + 24, &bm.totalClusters, 8);
  memcpy(header + 32, &payloadSize, 8);

  write_all(h.get(), header, 40);
  if (payloadSize > 0) write_all(h.get(), payload, (uint32_t)payloadSize);
  flush_handle(h.get());
  h.reset();

  if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    throw std::runtime_error("SaveBitmap: rename failed");

  Log::Info("bitmap", "Saved bitmap (" + std::to_string(bm.totalClusters) + " clusters, " +
            std::to_string(payloadSize) + " bytes compressed) to " + narrow(path.wstring()));
}

bool LoadBitmapFromRepo(const fs::path& repoRoot, const std::wstring& manifestStem, VolumeBitmap& out) {
  out = VolumeBitmap{};
  fs::path path = RepoBitmapPath(repoRoot, manifestStem);
  if (!fs::exists(path)) return false;

  UniqueHandle h(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!h) return false;

  uint8_t header[40] = {};
  DWORD br = 0;
  if (!ReadFile(h.get(), header, 40, &br, nullptr) || br != 40) return false;
  if (memcmp(header, kBitmapMagic, 15) != 0) return false;

  uint32_t ver = 0;
  memcpy(&ver, header + 16, 4);
  if (ver != kBitmapVersion) return false;

  memcpy(&out.bytesPerCluster, header + 20, 4);
  memcpy(&out.totalClusters, header + 24, 8);
  uint64_t compressedSize = 0;
  memcpy(&compressedSize, header + 32, 8);

  if (compressedSize == 0 || out.totalClusters == 0) return false;

  std::vector<uint8_t> compressed((size_t)compressedSize);
  if (!ReadFile(h.get(), compressed.data(), (DWORD)compressedSize, &br, nullptr) || br != (DWORD)compressedSize)
    return false;

  const uint64_t bitmapBytes = (out.totalClusters + 7) / 8;
  out.bits.resize((size_t)bitmapBytes, 0);

  // Try decompression. If it fails, the stored data might be uncompressed.
  if (!DecompressChunk(compressed.data(), (uint32_t)compressedSize, out.bits.data(), (uint32_t)bitmapBytes)) {
    // Might be stored uncompressed (compressed size == uncompressed size).
    if (compressedSize == bitmapBytes) {
      memcpy(out.bits.data(), compressed.data(), (size_t)bitmapBytes);
    } else {
      return false;
    }
  }

  return true;
}

// --- Bitmap XOR ---

void BitmapXorChangedExtents(const VolumeBitmap& prev, const VolumeBitmap& cur,
                             std::vector<std::pair<uint64_t, uint64_t>>& outExtents) {
  outExtents.clear();
  if (prev.bytesPerCluster != cur.bytesPerCluster || prev.bytesPerCluster == 0) return;

  const uint32_t bpc = cur.bytesPerCluster;
  const uint64_t clusters = std::min(prev.totalClusters, cur.totalClusters);

  bool inRun = false;
  uint64_t runStart = 0;

  for (uint64_t i = 0; i < clusters; ++i) {
    uint64_t byteIdx = i / 8;
    uint8_t mask = (uint8_t)(1u << (i % 8));
    uint8_t pv = (byteIdx < prev.bits.size()) ? prev.bits[(size_t)byteIdx] : 0;
    uint8_t cv = (byteIdx < cur.bits.size()) ? cur.bits[(size_t)byteIdx] : 0;
    bool changed = ((pv ^ cv) & mask) != 0;

    if (changed) {
      if (!inRun) { inRun = true; runStart = i; }
    } else {
      if (inRun) {
        outExtents.push_back({ runStart * bpc, (i - runStart) * bpc });
        inRun = false;
      }
    }
  }

  // Handle clusters beyond the shorter bitmap (new allocations if cur is larger).
  if (cur.totalClusters > prev.totalClusters) {
    uint64_t extra = cur.totalClusters - prev.totalClusters;
    if (extra > 0) {
      // All new clusters beyond prev count are "changed".
      if (inRun) {
        // Extend existing run to end.
        outExtents.push_back({ runStart * bpc, (cur.totalClusters - runStart) * bpc });
        inRun = false;
      } else {
        outExtents.push_back({ prev.totalClusters * bpc, extra * bpc });
      }
    }
  }

  if (inRun) {
    outExtents.push_back({ runStart * bpc, (clusters - runStart) * bpc });
  }
}
