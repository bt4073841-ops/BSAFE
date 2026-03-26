#include "image_writer.h"
#include "bsafe_common.h"

#include <windows.h>
#include <objbase.h>

#include <array>
#include <chrono>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <vector>

// CRC-32C (Castagnoli) for VHDX headers. Polynomial 0x1EDC6F41.
static uint32_t crc32c_table[256];
static std::once_flag crc32c_init_flag;

static void crc32c_build_table() {
  const uint32_t poly = 0x82F63B78u;  // reflected
  for (uint32_t i = 0; i < 256; ++i) {
    uint32_t c = i;
    for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (poly & ~((c & 1) - 1));
    crc32c_table[i] = c;
  }
}

static uint32_t crc32c(const uint8_t* data, size_t len) {
  std::call_once(crc32c_init_flag, crc32c_build_table);
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < len; ++i) c = (c >> 8) ^ crc32c_table[(c ^ data[i]) & 0xFF];
  // MS-VHDX and QEMU both use final XOR 0xFFFFFFFF for stored checksum
  return c ^ 0xFFFFFFFFu;
}

static const uint64_t kBlockSize = 32 * 1024 * 1024ull;   // 32 MiB
static const uint64_t kMiB = 1024 * 1024;
static const uint64_t kBATRegionSizeBytes = 1024 * 1024;  // 1 MB BAT region
static const uint64_t kBATMaxEntries = kBATRegionSizeBytes / 8;  // 131072 entries
// MS-VHDX 2.4/2.5: Chunk ratio = (2^23 * LogicalSectorSize) / BlockSize = 4294967296 / 32MiB = 128 payload blocks per sector bitmap block.
static const uint64_t kChunkRatio = (1ull << 23) * 512 / kBlockSize;  // 128
// Match Hyper-V Convert-VHD layout: Metadata at 2 MB, BAT at 3 MB, payload at 4 MB (no log at 1 MB).
static const uint64_t kPayloadStartMiB = 4;               // payload at 4 MB
static const uint64_t kBATRegionMiB = 3;                  // BAT at 3 MB
static const uint64_t kMetadataRegionMiB = 2;             // Metadata at 2 MB

static void create_guid_or_throw_vhdx(GUID* outGuid, const char* what) {
  HRESULT hr = CoCreateGuid(outGuid);
  if (FAILED(hr)) throw std::runtime_error(std::string("CoCreateGuid failed (") + what + ")");
}

// GUIDs (little-endian first 4 bytes, then 2, 2, 6)
static const uint8_t kBatRegionGuid[16] = {
  0x66, 0x77, 0xc2, 0x2d, 0x23, 0xf6, 0x00, 0x42, 0x9d, 0x64, 0x11, 0x5e, 0x9b, 0xfd, 0x4a, 0x08
};
static const uint8_t kMetadataRegionGuid[16] = {
  0x06, 0xa2, 0x7c, 0x8b, 0x90, 0x47, 0x9a, 0x4b, 0xb8, 0xfe, 0x57, 0x5f, 0x05, 0x0f, 0x88, 0x6e
};

// Metadata item GUIDs
static const uint8_t kFileParametersGuid[16] = {
  0x37, 0x67, 0xa1, 0xca, 0x36, 0xfa, 0x43, 0x4d, 0xb3, 0xb6, 0x33, 0xf0, 0xaa, 0x44, 0xe7, 0x6b
};
// Virtual Disk Size (MS-VHDX): 2fa54224-1bcd-4876-b211-5dbed83bf4b8
static const uint8_t kVirtDiskSizeGuid[16] = {
  0x24, 0x42, 0xa5, 0x2f, 0x1b, 0xcd, 0x76, 0x48, 0xb2, 0x11, 0x5d, 0xbe, 0xd8, 0x3b, 0xf4, 0xb8
};
// Logical Sector Size (MS-VHDX): 8141bf1d-a96f-4709-ba47-f233a8faab5f (LE)
static const uint8_t kLogicalSectorSizeGuid[16] = {
  0x1d, 0xbf, 0x41, 0x81, 0x6f, 0xa9, 0x09, 0x47, 0xba, 0x47, 0xf2, 0x33, 0xa8, 0xfa, 0xab, 0x5f
};
// Physical Sector Size (MS-VHDX): c7a348cd-445d-4471-9cc9-e9885251c556 (LE)
static const uint8_t kPhysSectorSizeGuid[16] = {
  0xc7, 0x48, 0xa3, 0xcd, 0x5d, 0x44, 0x71, 0x44, 0x9c, 0xc9, 0xe9, 0x88, 0x52, 0x51, 0xc5, 0x56
};
// Page 83 / Virtual Disk ID (MS-VHDX): beca12ab-b2e6-4523-93ef-c309e000c746
static const uint8_t kVirtDiskIdGuid[16] = {
  0xab, 0x12, 0xca, 0xbe, 0xe6, 0xb2, 0x23, 0x45, 0x93, 0xef, 0xc3, 0x09, 0xe0, 0x00, 0xc7, 0x46
};

static bool TryEnableManageVolumePrivilege_VhdxFixed() {
  HANDLE tok = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) return false;
  TOKEN_PRIVILEGES tp{};
  tp.PrivilegeCount = 1;
  tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
  if (!LookupPrivilegeValueW(nullptr, SE_MANAGE_VOLUME_NAME, &tp.Privileges[0].Luid)) { CloseHandle(tok); return false; }
  BOOL ok = AdjustTokenPrivileges(tok, FALSE, &tp, 0, nullptr, nullptr);
  DWORD err = GetLastError();
  CloseHandle(tok);
  return ok && err == ERROR_SUCCESS;
}

class VhdxFixedWriter final : public IImageWriter {
public:
  void Create(const ImageWriterConfig& cfg) override {
    cfg_ = cfg;
    numBlocks_ = (cfg.sizeBytes + kBlockSize - 1) / kBlockSize;
    if (numBlocks_ == 0) numBlocks_ = 1;
    uint64_t numChunks = (numBlocks_ + kChunkRatio - 1) / kChunkRatio;
    uint64_t totalBATEntries = numBlocks_ + (numChunks > 0 ? numChunks - 1 : 0);
    if (totalBATEntries > kBATMaxEntries)
      throw std::runtime_error("VHDX fixed disk size exceeds BAT capacity; use raw or split the restore");

    h_.reset(CreateFileW(cfg.outPath.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ,
      nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!h_) {
      DWORD e = GetLastError();
      throw std::runtime_error("Create VHDX failed: " + narrow(cfg.outPath.wstring()) + " : " + narrow(winerr(e)));
    }

    WriteFileIdentifier();
    WriteHeaders();
    WriteRegionTables();
    WriteBAT();
    WriteMetadata();

    if (!FlushFileBuffers(h_.get())) {
      DWORD e = GetLastError();
      throw std::runtime_error("FlushFileBuffers(VHDX header) failed: " + narrow(winerr(e)));
    }

    uint64_t fileSize = kPayloadStartMiB * kMiB + numBlocks_ * kBlockSize;
    LARGE_INTEGER li{};
    li.QuadPart = (LONGLONG)fileSize;
    if (!SetFilePointerEx(h_.get(), li, nullptr, FILE_BEGIN) || !SetEndOfFile(h_.get())) {
      DWORD e = GetLastError();
      throw std::runtime_error("SetEndOfFile(VHDX) failed: " + narrow(cfg.outPath.wstring()) + " : " + narrow(winerr(e)));
    }
    if (TryEnableManageVolumePrivilege_VhdxFixed())
      SetFileValidData(h_.get(), (LONGLONG)fileSize);
  }

  void WriteAt(uint64_t off, const uint8_t* data, uint32_t len) override {
    uint64_t payloadBase = kPayloadStartMiB * kMiB;
    uint64_t pos = payloadBase + off;
    LARGE_INTEGER li{};
    li.QuadPart = (LONGLONG)pos;
    if (!SetFilePointerEx(h_.get(), li, nullptr, FILE_BEGIN)) {
      DWORD e = GetLastError();
      throw std::runtime_error("SetFilePointerEx(VHDX) failed: " + narrow(winerr(e)));
    }
    DWORD bw = 0;
    if (!WriteFile(h_.get(), data, len, &bw, nullptr) || bw != len) {
      DWORD e = GetLastError();
      throw std::runtime_error("WriteFile(VHDX) failed: " + narrow(winerr(e)));
    }
  }

  void Read(uint64_t logicalOff, uint8_t* buf, uint32_t len) override {
    uint64_t payloadBase = kPayloadStartMiB * kMiB;
    uint64_t pos = payloadBase + logicalOff;
    LARGE_INTEGER li{};
    li.QuadPart = (LONGLONG)pos;
    if (!SetFilePointerEx(h_.get(), li, nullptr, FILE_BEGIN)) {
      DWORD e = GetLastError();
      throw std::runtime_error("SetFilePointerEx(VHDX read) failed: " + narrow(winerr(e)));
    }
    DWORD got = 0;
    if (!ReadFile(h_.get(), buf, len, &got, nullptr) || got != len) {
      DWORD e = GetLastError();
      throw std::runtime_error("ReadFile(VHDX) failed: " + narrow(winerr(e)));
    }
  }

  void Finalize() override {
    if (h_) {
      if (!FlushFileBuffers(h_.get())) {
        DWORD e = GetLastError();
        throw std::runtime_error("FlushFileBuffers(VHDX) failed: " + narrow(winerr(e)));
      }
    }
  }

private:
  static void create_guid_or_throw(GUID* outGuid, const char* what) {
    HRESULT hr = CoCreateGuid(outGuid);
    if (FAILED(hr)) throw std::runtime_error(std::string("CoCreateGuid failed (") + what + ")");
  }

  void WriteFileIdentifier() {
    std::vector<uint8_t> buf(64 * 1024, 0);
    memcpy(buf.data(), "vhdxfile", 8);
    // MS-VHDX: only 8-byte signature; rest of block must be zero for compatibility.
    WriteAtOffset(0, buf.data(), (uint32_t)buf.size());
  }

  void WriteHeaders() {
    // MS-VHDX 2.2.2: Each header is a 4-KB structure aligned to 64-KB boundary; one at 64 KB, one at 128 KB.
    // Checksum is CRC-32C over the entire 4-KB structure with Checksum field zero.
    std::array<uint8_t, 4096> header{};
    uint8_t* h = header.data();
    memcpy(h, "head", 4);
    *(uint64_t*)(h + 8) = 0;   // SequenceNumber (8 bytes per spec)
    create_guid_or_throw((GUID*)(h + 16), "VHDX FileWriteGuid");
    create_guid_or_throw((GUID*)(h + 32), "VHDX DataWriteGuid");
    memcpy(fileWriteGuid_.data(), h + 16, 16);
    memcpy(dataWriteGuid_.data(), h + 32, 16);
    std::memset(h + 48, 0, 16);      // LogGuid (48-63) zero when no log
    *(uint16_t*)(h + 64) = 0;         // LogVersion MUST be 0 (offset 64 per MS-VHDX 2.2.2)
    *(uint16_t*)(h + 66) = 1;         // Version MUST be 1 (VHDX 1.0)
    *(uint32_t*)(h + 68) = 0;         // LogLength
    *(uint64_t*)(h + 72) = 0;         // LogOffset
    // bytes 80-4095: Reserved, already zero
    *(uint32_t*)(h + 4) = 0;
    uint32_t sum = crc32c(h, header.size());
    *(uint32_t*)(h + 4) = sum;
    WriteAtOffset(64 * 1024, h, (uint32_t)header.size());
    *(uint64_t*)(h + 8) = 1;   // sequence 1 (non-current)
    memcpy(h + 16, fileWriteGuid_.data(), 16);
    memcpy(h + 32, dataWriteGuid_.data(), 16);
    std::memset(h + 48, 0, 16);
    *(uint32_t*)(h + 4) = 0;
    sum = crc32c(h, header.size());
    *(uint32_t*)(h + 4) = sum;
    WriteAtOffset(128 * 1024, h, (uint32_t)header.size());
  }

  void WriteRegionTables() {
    // MS-VHDX 2.2.3: Region table at 192 KB and 256 KB. Header: Signature(4), Checksum(4), EntryCount(4), Reserved(4).
    // Entry: Guid(16), FileOffset(8), Length(4), Required(4) = 32 bytes. Checksum over entire 64-KB table.
    std::vector<uint8_t> buf(64 * 1024, 0);
    uint8_t* reg = buf.data();

    memcpy(reg + 0, "regi", 4);
    *(uint32_t*)(reg + 4) = 0;   // checksum zero for computation
    *(uint32_t*)(reg + 8) = 2;    // EntryCount (MUST be <= 2047)
    // reg+12: Reserved (4 bytes), already zero

    // Entry 1 (BAT): offset 16. FileOffset = 3 MB, Length = 1 MB.
    memcpy(reg + 16, kBatRegionGuid, 16);
    *(uint64_t*)(reg + 32) = kBATRegionMiB * kMiB;
    *(uint32_t*)(reg + 40) = (uint32_t)(1 * kMiB);  // BAT region size 1 MB
    *(uint32_t*)(reg + 44) = 1;  // Required

    // Entry 2 (Metadata): offset 48
    memcpy(reg + 48, kMetadataRegionGuid, 16);
    *(uint64_t*)(reg + 64) = kMetadataRegionMiB * kMiB;
    *(uint32_t*)(reg + 72) = (uint32_t)(1 * kMiB);
    *(uint32_t*)(reg + 76) = 1;  // Required

    uint32_t regionSum = crc32c(reg, (uint32_t)buf.size());
    *(uint32_t*)(reg + 4) = regionSum;

    WriteAtOffset(192 * 1024, buf.data(), (uint32_t)buf.size());
    WriteAtOffset(256 * 1024, buf.data(), (uint32_t)buf.size());
  }

  void WriteBAT() {
    // MS-VHDX 2.5: Interleaved payload then sector bitmap per chunk. "The last BAT entry MUST locate the last payload block" so we do NOT add an SB entry after the last chunk.
    uint64_t batOffset = kBATRegionMiB * kMiB;
    uint64_t payloadStart = kPayloadStartMiB * kMiB;
    std::vector<uint8_t> bat(kBATRegionSizeBytes, 0);
    uint64_t batIndex = 0;
    uint64_t numChunks = (numBlocks_ + kChunkRatio - 1) / kChunkRatio;
    for (uint64_t c = 0; c < numChunks; ++c) {
      uint64_t payloadInChunk = (c + 1) * kChunkRatio <= numBlocks_ ? kChunkRatio : (numBlocks_ - c * kChunkRatio);
      for (uint64_t k = 0; k < payloadInChunk; ++k) {
        uint64_t payloadBlockIndex = c * kChunkRatio + k;
        uint64_t blockFileOffset = payloadStart + payloadBlockIndex * kBlockSize;
        uint64_t offset1MB = blockFileOffset / kMiB;
        uint64_t entry = 6u | (offset1MB << 20);  // State 6 = PAYLOAD_BLOCK_FULLY_PRESENT (MS-VHDX 2.5.1)
        *(uint64_t*)(bat.data() + batIndex * 8) = entry;
        ++batIndex;
      }
      // Sector bitmap entry after this chunk only if not the last chunk (so last BAT entry is last payload block).
      if (c + 1 < numChunks) {
        *(uint64_t*)(bat.data() + batIndex * 8) = 0;  // SB_BLOCK_NOT_PRESENT
        ++batIndex;
      }
    }
    WriteAtOffset(batOffset, bat.data(), (uint32_t)bat.size());
  }

  void WriteMetadata() {
    uint64_t metaOffset = kMetadataRegionMiB * kMiB;
    std::vector<uint8_t> buf(1024 * 1024, 0);

    // Metadata table: match Hyper-V layout - no checksum; bytes 8-9 reserved, 10-11 entry count (2 bytes LE).
    uint8_t* meta = buf.data();
    memcpy(meta + 0, "metadata", 8);
    *(uint16_t*)(meta + 8) = 0;   // reserved
    *(uint16_t*)(meta + 10) = 5;  // entry count (LE)
    size_t itemBase = 65536;
    size_t pos = 32;

    // Metadata table entry: ItemId(16), FileOffset(4), Length(4), DataBits(4), Reserved(4). Match Hyper-V: Length = data size, DataBits 4 or 6.
    auto add_entry = [&](const uint8_t* guid, uint32_t itemOffset, uint32_t itemSize, uint32_t dataBits) {
      memcpy(buf.data() + pos, guid, 16);
      *(uint32_t*)(buf.data() + pos + 16) = (uint32_t)itemOffset;
      *(uint32_t*)(buf.data() + pos + 20) = itemSize;
      *(uint32_t*)(buf.data() + pos + 24) = dataBits;
      pos += 32;
    };

    // Metadata region: Hyper-V stores only raw data at offsets 65536, 65544, 65552, 65556, 65560 (no per-item header in region).
    uint32_t offFileParams = (uint32_t)itemBase;
    *(uint32_t*)(buf.data() + itemBase) = (uint32_t)kBlockSize;
    *(uint32_t*)(buf.data() + itemBase + 4) = 1;  // LeaveBlockAllocated (fixed)
    itemBase += 8;

    uint32_t offVirtSize = (uint32_t)itemBase;
    *(uint64_t*)(buf.data() + itemBase) = cfg_.sizeBytes;
    itemBase += 8;

    uint32_t offLogSector = (uint32_t)itemBase;
    *(uint32_t*)(buf.data() + itemBase) = 512;
    itemBase += 4;

    uint32_t offPhysSector = (uint32_t)itemBase;
    *(uint32_t*)(buf.data() + itemBase) = 512;
    itemBase += 4;

    uint32_t offVirtId = (uint32_t)itemBase;
    create_guid_or_throw((GUID*)(buf.data() + itemBase), "VHDX VirtualDiskId");
    itemBase += 16;

    add_entry(kFileParametersGuid, offFileParams, 8, 4);   // match Hyper-V: data only, DataBits 4
    add_entry(kVirtDiskSizeGuid, offVirtSize, 8, 6);
    add_entry(kLogicalSectorSizeGuid, offLogSector, 4, 6);
    add_entry(kPhysSectorSizeGuid, offPhysSector, 4, 6);
    add_entry(kVirtDiskIdGuid, offVirtId, 16, 6);

    WriteAtOffset(metaOffset, buf.data(), (uint32_t)buf.size());
  }

  void WriteAtOffset(uint64_t fileOff, const uint8_t* data, uint32_t len) {
    LARGE_INTEGER li{};
    li.QuadPart = (LONGLONG)fileOff;
    if (!SetFilePointerEx(h_.get(), li, nullptr, FILE_BEGIN)) {
      DWORD e = GetLastError();
      throw std::runtime_error("SetFilePointerEx(VHDX) failed: " + narrow(winerr(e)));
    }
    DWORD bw = 0;
    if (!WriteFile(h_.get(), data, len, &bw, nullptr) || bw != len) {
      DWORD e = GetLastError();
      throw std::runtime_error("WriteFile(VHDX) failed: " + narrow(winerr(e)));
    }
  }

  ImageWriterConfig cfg_{};
  UniqueHandle h_;
  uint64_t numBlocks_ = 0;
  std::array<uint8_t, 16> fileWriteGuid_{};
  std::array<uint8_t, 16> dataWriteGuid_{};
};

std::unique_ptr<IImageWriter> CreateVhdxStubWriter() {
  return std::make_unique<VhdxFixedWriter>();
}

// VHDX dynamic (sparse): only allocated 32 MB blocks are stored; file grows with data.
class VhdxDynamicWriter final : public IImageWriter {
public:
  void Create(const ImageWriterConfig& cfg) override {
    cfg_ = cfg;
    numBlocks_ = (cfg.sizeBytes + kBlockSize - 1) / kBlockSize;
    if (numBlocks_ == 0) numBlocks_ = 1;
    uint64_t numChunks = (numBlocks_ + kChunkRatio - 1) / kChunkRatio;
    uint64_t totalBATEntries = numBlocks_ + (numChunks > 0 ? numChunks - 1 : 0);
    if (totalBATEntries > kBATMaxEntries)
      throw std::runtime_error("VHDX dynamic disk size exceeds BAT capacity; use raw or split the restore");
    bat_.assign(numBlocks_, 0);

    h_.reset(CreateFileW(cfg.outPath.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ,
      nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!h_) {
      DWORD e = GetLastError();
      throw std::runtime_error("Create VHDX dynamic failed: " + narrow(cfg.outPath.wstring()) + " : " + narrow(winerr(e)));
    }

    uint64_t fileSize = kPayloadStartMiB * kMiB;
    LARGE_INTEGER li{};
    li.QuadPart = (LONGLONG)fileSize;
    if (!SetFilePointerEx(h_.get(), li, nullptr, FILE_BEGIN) || !SetEndOfFile(h_.get())) {
      DWORD e = GetLastError();
      throw std::runtime_error("SetEndOfFile(VHDX dynamic) failed: " + narrow(winerr(e)));
    }

    WriteFileIdentifier();
    WriteHeaders();
    WriteRegionTables();
    WriteBAT();
    WriteMetadata();

    nextBlockFileOffset_ = kPayloadStartMiB * kMiB;
    hasManageVolumePriv_ = TryEnableManageVolumePrivilege();
  }

  void WriteAt(uint64_t off, const uint8_t* data, uint32_t len) override {
    while (len > 0) {
      uint64_t blockIndex = off / kBlockSize;
      if (blockIndex >= numBlocks_)
        throw std::runtime_error("VHDX dynamic: write past end of virtual disk (offset " + std::to_string(off) + ")");
      uint64_t blockStart = blockIndex * kBlockSize;
      uint64_t inner = off - blockStart;
      uint32_t chunk = (uint32_t)std::min((uint64_t)len, kBlockSize - inner);

      if (bat_[blockIndex] == 0) {
        bat_[blockIndex] = 6u | ((nextBlockFileOffset_ / kMiB) << 20);
        batDirty_ = true;
        uint64_t newEnd = nextBlockFileOffset_ + kBlockSize;
        LARGE_INTEGER li{};
        li.QuadPart = (LONGLONG)newEnd;
        if (!SetFilePointerEx(h_.get(), li, nullptr, FILE_BEGIN) || !SetEndOfFile(h_.get())) {
          DWORD e = GetLastError();
          throw std::runtime_error("SetEndOfFile(VHDX dynamic block) failed: " + narrow(winerr(e)));
        }
        if (hasManageVolumePriv_)
          SetFileValidData(h_.get(), (LONGLONG)newEnd);
        nextBlockFileOffset_ = newEnd;
      }

      uint64_t fileOff = ((bat_[blockIndex] >> 20) * kMiB) + inner;
      LARGE_INTEGER li{};
      li.QuadPart = (LONGLONG)fileOff;
      if (!SetFilePointerEx(h_.get(), li, nullptr, FILE_BEGIN)) {
        DWORD e = GetLastError();
        throw std::runtime_error("SetFilePointerEx(VHDX dynamic write) failed: " + narrow(winerr(e)));
      }
      DWORD bw = 0;
      if (!WriteFile(h_.get(), data, chunk, &bw, nullptr) || bw != chunk) {
        DWORD e = GetLastError();
        throw std::runtime_error("WriteFile(VHDX dynamic) failed: " + narrow(winerr(e)));
      }

      off += chunk;
      data += chunk;
      len -= chunk;
    }
  }

  void Read(uint64_t logicalOff, uint8_t* buf, uint32_t len) override {
    while (len > 0) {
      uint64_t blockIndex = logicalOff / kBlockSize;
      if (blockIndex >= numBlocks_) {
        memset(buf, 0, len);
        return;
      }
      uint64_t blockStart = blockIndex * kBlockSize;
      uint64_t inner = logicalOff - blockStart;
      uint32_t chunk = (uint32_t)std::min((uint64_t)len, kBlockSize - inner);

      if (bat_[blockIndex] == 0) {
        memset(buf, 0, chunk);
      } else {
        uint64_t fileOff = ((bat_[blockIndex] >> 20) * kMiB) + inner;
        LARGE_INTEGER li{};
        li.QuadPart = (LONGLONG)fileOff;
        if (!SetFilePointerEx(h_.get(), li, nullptr, FILE_BEGIN)) {
          DWORD e = GetLastError();
          throw std::runtime_error("SetFilePointerEx(VHDX dynamic read) failed: " + narrow(winerr(e)));
        }
        DWORD got = 0;
        if (!ReadFile(h_.get(), buf, chunk, &got, nullptr) || got != chunk) {
          DWORD e = GetLastError();
          throw std::runtime_error("ReadFile(VHDX dynamic) failed: " + narrow(winerr(e)));
        }
      }

      logicalOff += chunk;
      buf += chunk;
      len -= chunk;
    }
  }

  void Finalize() override {
    if (h_) {
      if (batDirty_) WriteBAT();
      if (!FlushFileBuffers(h_.get())) {
        DWORD e = GetLastError();
        throw std::runtime_error("FlushFileBuffers(VHDX dynamic) failed: " + narrow(winerr(e)));
      }
    }
  }

private:
  static bool TryEnableManageVolumePrivilege() {
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) return false;
    TOKEN_PRIVILEGES tp{};
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    if (!LookupPrivilegeValueW(nullptr, SE_MANAGE_VOLUME_NAME, &tp.Privileges[0].Luid)) { CloseHandle(tok); return false; }
    BOOL ok = AdjustTokenPrivileges(tok, FALSE, &tp, 0, nullptr, nullptr);
    DWORD err = GetLastError();
    CloseHandle(tok);
    return ok && err == ERROR_SUCCESS;
  }

  void WriteFileIdentifier() {
    std::vector<uint8_t> buf(64 * 1024, 0);
    memcpy(buf.data(), "vhdxfile", 8);
    WriteAtOffset(0, buf.data(), (uint32_t)buf.size());
  }

  void WriteHeaders() {
    std::array<uint8_t, 4096> header{};
    uint8_t* h = header.data();
    memcpy(h, "head", 4);
    *(uint64_t*)(h + 8) = 0;
    create_guid_or_throw_vhdx((GUID*)(h + 16), "VHDX(dynamic) FileWriteGuid");
    create_guid_or_throw_vhdx((GUID*)(h + 32), "VHDX(dynamic) DataWriteGuid");
    memcpy(fileWriteGuid_.data(), h + 16, 16);
    memcpy(dataWriteGuid_.data(), h + 32, 16);
    std::memset(h + 48, 0, 16);
    *(uint16_t*)(h + 64) = 0;   // LogVersion
    *(uint16_t*)(h + 66) = 1;   // Version
    *(uint32_t*)(h + 68) = 0;   // LogLength
    *(uint64_t*)(h + 72) = 0;   // LogOffset
    *(uint32_t*)(h + 4) = 0;
    uint32_t sum = crc32c(h, header.size());
    *(uint32_t*)(h + 4) = sum;
    WriteAtOffset(64 * 1024, h, (uint32_t)header.size());
    *(uint64_t*)(h + 8) = 1;
    memcpy(h + 16, fileWriteGuid_.data(), 16);
    memcpy(h + 32, dataWriteGuid_.data(), 16);
    std::memset(h + 48, 0, 16);
    *(uint32_t*)(h + 4) = 0;
    sum = crc32c(h, header.size());
    *(uint32_t*)(h + 4) = sum;
    WriteAtOffset(128 * 1024, h, (uint32_t)header.size());
  }

  void WriteRegionTables() {
    // MS-VHDX 2.2.3: Header Signature(4), Checksum(4), EntryCount(4), Reserved(4). Entry at 16: Guid(16), FileOffset(8), Length(4), Required(4).
    std::vector<uint8_t> buf(64 * 1024, 0);
    uint8_t* reg = buf.data();

    memcpy(reg + 0, "regi", 4);
    *(uint32_t*)(reg + 4) = 0;
    *(uint32_t*)(reg + 8) = 2;
    memcpy(reg + 16, kBatRegionGuid, 16);
    *(uint64_t*)(reg + 32) = kBATRegionMiB * kMiB;
    *(uint32_t*)(reg + 40) = (uint32_t)(1 * kMiB);  // BAT region size 1 MB
    *(uint32_t*)(reg + 44) = 1;
    memcpy(reg + 48, kMetadataRegionGuid, 16);
    *(uint64_t*)(reg + 64) = kMetadataRegionMiB * kMiB;
    *(uint32_t*)(reg + 72) = (uint32_t)(1 * kMiB);
    *(uint32_t*)(reg + 76) = 1;

    uint32_t regionSum = crc32c(reg, (uint32_t)buf.size());
    *(uint32_t*)(reg + 4) = regionSum;

    WriteAtOffset(192 * 1024, buf.data(), (uint32_t)buf.size());
    WriteAtOffset(256 * 1024, buf.data(), (uint32_t)buf.size());
  }

  void WriteBAT() {
    // MS-VHDX 2.5: interleaved BAT (chunk ratio payload entries, then 1 sector bitmap entry per chunk).
    uint64_t batOffset = kBATRegionMiB * kMiB;
    std::vector<uint8_t> bat(kBATRegionSizeBytes, 0);
    uint64_t batIndex = 0;
    uint64_t numChunks = (numBlocks_ + kChunkRatio - 1) / kChunkRatio;
    for (uint64_t c = 0; c < numChunks; ++c) {
      uint64_t payloadInChunk = (c + 1) * kChunkRatio <= numBlocks_ ? kChunkRatio : (numBlocks_ - c * kChunkRatio);
      for (uint64_t k = 0; k < payloadInChunk; ++k) {
        uint64_t payloadBlockIndex = c * kChunkRatio + k;
        *(uint64_t*)(bat.data() + batIndex * 8) = bat_[payloadBlockIndex];  // 0 or 6|(offsetMB<<20)
        ++batIndex;
      }
      if (c + 1 < numChunks) {
        *(uint64_t*)(bat.data() + batIndex * 8) = 0;  // SB_BLOCK_NOT_PRESENT
        ++batIndex;
      }
    }
    WriteAtOffset(batOffset, bat.data(), (uint32_t)bat.size());
  }

  void WriteMetadata() {
    uint64_t metaOffset = kMetadataRegionMiB * kMiB;
    std::vector<uint8_t> buf(1024 * 1024, 0);

    uint8_t* meta = buf.data();
    memcpy(meta + 0, "metadata", 8);
    *(uint16_t*)(meta + 8) = 0;   // reserved
    *(uint16_t*)(meta + 10) = 5;  // entry count (LE)
    size_t itemBase = 65536;
    size_t pos = 32;

    auto add_entry = [&](const uint8_t* guid, uint32_t itemOffset, uint32_t itemSize, uint32_t dataBits) {
      memcpy(buf.data() + pos, guid, 16);
      *(uint32_t*)(buf.data() + pos + 16) = (uint32_t)itemOffset;
      *(uint32_t*)(buf.data() + pos + 20) = itemSize;
      *(uint32_t*)(buf.data() + pos + 24) = dataBits;
      pos += 32;
    };

    uint32_t offFileParams = (uint32_t)itemBase;
    *(uint32_t*)(buf.data() + itemBase) = (uint32_t)kBlockSize;
    *(uint32_t*)(buf.data() + itemBase + 4) = 0;  // LeaveBlockAllocated (dynamic)
    itemBase += 8;

    uint32_t offVirtSize = (uint32_t)itemBase;
    *(uint64_t*)(buf.data() + itemBase) = cfg_.sizeBytes;
    itemBase += 8;

    uint32_t offLogSector = (uint32_t)itemBase;
    *(uint32_t*)(buf.data() + itemBase) = 512;
    itemBase += 4;

    uint32_t offPhysSector = (uint32_t)itemBase;
    *(uint32_t*)(buf.data() + itemBase) = 512;
    itemBase += 4;

    uint32_t offVirtId = (uint32_t)itemBase;
    create_guid_or_throw_vhdx((GUID*)(buf.data() + itemBase), "VHDX(dynamic) VirtualDiskId");
    itemBase += 16;

    add_entry(kFileParametersGuid, offFileParams, 8, 4);
    add_entry(kVirtDiskSizeGuid, offVirtSize, 8, 6);
    add_entry(kLogicalSectorSizeGuid, offLogSector, 4, 6);
    add_entry(kPhysSectorSizeGuid, offPhysSector, 4, 6);
    add_entry(kVirtDiskIdGuid, offVirtId, 16, 6);

    WriteAtOffset(metaOffset, buf.data(), (uint32_t)buf.size());
  }

  void WriteAtOffset(uint64_t fileOff, const uint8_t* data, uint32_t len) {
    LARGE_INTEGER li{};
    li.QuadPart = (LONGLONG)fileOff;
    if (!SetFilePointerEx(h_.get(), li, nullptr, FILE_BEGIN)) {
      DWORD e = GetLastError();
      throw std::runtime_error("SetFilePointerEx(VHDX dynamic) failed: " + narrow(winerr(e)));
    }
    DWORD bw = 0;
    if (!WriteFile(h_.get(), data, len, &bw, nullptr) || bw != len) {
      DWORD e = GetLastError();
      throw std::runtime_error("WriteFile(VHDX dynamic) failed: " + narrow(winerr(e)));
    }
  }

  ImageWriterConfig cfg_{};
  UniqueHandle h_;
  uint64_t numBlocks_ = 0;
  std::vector<uint64_t> bat_;
  uint64_t nextBlockFileOffset_ = 0;
  bool batDirty_ = false;
  bool hasManageVolumePriv_ = false;
  std::array<uint8_t, 16> fileWriteGuid_{};
  std::array<uint8_t, 16> dataWriteGuid_{};
};

std::unique_ptr<IImageWriter> CreateVhdxDynamicWriter() {
  return std::make_unique<VhdxDynamicWriter>();
}
