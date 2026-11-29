#include "image_writer.h"
#include "bsafe_common.h"

#include <windows.h>

#include <array>
#include <chrono>
#include <vector>

static uint32_t be32(uint32_t v) {
  return ((v & 0x000000FFu) << 24) |
         ((v & 0x0000FF00u) << 8)  |
         ((v & 0x00FF0000u) >> 8)  |
         ((v & 0xFF000000u) >> 24);
}
static uint64_t be64(uint64_t v) {
  return ((v & 0x00000000000000FFull) << 56) |
         ((v & 0x000000000000FF00ull) << 40) |
         ((v & 0x0000000000FF0000ull) << 24) |
         ((v & 0x00000000FF000000ull) << 8)  |
         ((v & 0x000000FF00000000ull) >> 8)  |
         ((v & 0x0000FF0000000000ull) >> 24) |
         ((v & 0x00FF000000000000ull) >> 40) |
         ((v & 0xFF00000000000000ull) >> 56);
}

static void calc_chs(uint64_t sizeBytes, uint16_t& cyl, uint8_t& heads, uint8_t& spt) {
  // Microsoft VHD CHS algorithm (common implementation)
  uint64_t totalSectors = sizeBytes / 512;
  if (totalSectors > 65535ull * 16ull * 255ull) totalSectors = 65535ull * 16ull * 255ull;

  uint32_t c, h, s;
  if (totalSectors >= 65535ull * 16ull * 63ull) {
    s = 255; h = 16;
    c = (uint32_t)(totalSectors / (uint64_t)(h * s));
  } else {
    s = 17;
    uint64_t cylTimesHeads = totalSectors / s;
    h = (uint32_t)((cylTimesHeads + 1023) / 1024);
    if (h < 4) h = 4;
    if (cylTimesHeads >= (uint64_t)h * 1024) {
      s = 31;
      cylTimesHeads = totalSectors / s;
      h = (uint32_t)((cylTimesHeads + 1023) / 1024);
    }
    if (cylTimesHeads >= (uint64_t)h * 1024) {
      s = 63;
      cylTimesHeads = totalSectors / s;
      h = 16;
    }
    c = (uint32_t)(cylTimesHeads / h);
  }

  if (c > 65535) c = 65535;
  cyl = (uint16_t)c;
  heads = (uint8_t)h;
  spt = (uint8_t)s;
}

#pragma pack(push, 1)
struct VhdFooter {
  char cookie[8];            // "conectix"
  uint32_t features;
  uint32_t fileFormatVersion;
  uint64_t dataOffset;
  uint32_t timestamp;
  char creatorApp[4];
  uint32_t creatorVersion;
  char creatorHostOS[4];
  uint64_t originalSize;
  uint64_t currentSize;
  uint16_t cyl;
  uint8_t heads;
  uint8_t spt;
  uint32_t diskType;
  uint32_t checksum;
  GUID uniqueId;
  uint8_t savedState;
  uint8_t reserved[427];
};
#pragma pack(pop)

static uint32_t vhd_checksum(const uint8_t* buf, size_t len) {
  uint32_t sum = 0;
  for (size_t i = 0; i < len; ++i) sum += buf[i];
  return ~sum;
}

static bool TryEnableManageVolumePrivilege_VhdFixed() {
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

class VhdFixedWriter final : public IImageWriter {
public:
  void Create(const ImageWriterConfig& cfg) override {
    cfg_ = cfg;

    h_.reset(CreateFileW(cfg.outPath.c_str(), GENERIC_READ | GENERIC_WRITE,
      FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!h_) {
      DWORD e = GetLastError();
      throw std::runtime_error("Create VHD failed: " + narrow(cfg.outPath.wstring()) + " : " + narrow(winerr(e)));
    }

    uint64_t total = cfg.sizeBytes + 512;
    LARGE_INTEGER li{};
    li.QuadPart = (LONGLONG)total;
    if (!SetFilePointerEx(h_.get(), li, nullptr, FILE_BEGIN) || !SetEndOfFile(h_.get())) {
      DWORD e = GetLastError();
      throw std::runtime_error("SetEndOfFile(VHD) failed: " + narrow(winerr(e)));
    }
    if (TryEnableManageVolumePrivilege_VhdFixed())
      SetFileValidData(h_.get(), (LONGLONG)total);
  }

  void WriteAt(uint64_t off, const uint8_t* data, uint32_t len) override {
    LARGE_INTEGER li{};
    li.QuadPart = (LONGLONG)off;
    if (!SetFilePointerEx(h_.get(), li, nullptr, FILE_BEGIN)) {
      DWORD e = GetLastError();
      throw std::runtime_error("SetFilePointerEx(VHD) failed: " + narrow(winerr(e)));
    }
    DWORD bw = 0;
    if (!WriteFile(h_.get(), data, len, &bw, nullptr) || bw != len) {
      DWORD e = GetLastError();
      throw std::runtime_error("WriteFile(VHD) failed: " + narrow(winerr(e)));
    }
  }

  void Read(uint64_t logicalOff, uint8_t* buf, uint32_t len) override {
    LARGE_INTEGER li{};
    li.QuadPart = (LONGLONG)logicalOff;
    if (!SetFilePointerEx(h_.get(), li, nullptr, FILE_BEGIN)) {
      DWORD e = GetLastError();
      throw std::runtime_error("SetFilePointerEx(VHD read) failed: " + narrow(winerr(e)));
    }
    DWORD got = 0;
    if (!ReadFile(h_.get(), buf, len, &got, nullptr) || got != len) {
      DWORD e = GetLastError();
      throw std::runtime_error("ReadFile(VHD) failed: " + narrow(winerr(e)));
    }
  }

  void Finalize() override {
    VhdFooter f{};
    memcpy(f.cookie, "conectix", 8);
    f.features = be32(0x00000002u);
    f.fileFormatVersion = be32(0x00010000u);
    f.dataOffset = be64(0xFFFFFFFFFFFFFFFFull);

    // seconds since 2000-01-01 00:00:00 UTC
    using namespace std::chrono;
    auto now = system_clock::now();
    auto epoch2000 = system_clock::from_time_t(946684800); // 2000-01-01
    uint32_t secs = (uint32_t)duration_cast<seconds>(now - epoch2000).count();
    f.timestamp = be32(secs);

    memcpy(f.creatorApp, "BSAF", 4);
    f.creatorVersion = be32(0x00010000u);
    memcpy(f.creatorHostOS, "Wi2k", 4);

    f.originalSize = be64(cfg_.sizeBytes);
    f.currentSize = be64(cfg_.sizeBytes);

    uint16_t cyl = 0; uint8_t heads = 0, spt = 0;
    calc_chs(cfg_.sizeBytes, cyl, heads, spt);
    f.cyl = (uint16_t)((cyl >> 8) | (cyl << 8)); // big endian 16-bit
    f.heads = heads;
    f.spt = spt;

    f.diskType = be32(2u); // fixed

    HRESULT hrGuid = CoCreateGuid(&f.uniqueId);
    if (FAILED(hrGuid)) throw std::runtime_error("CoCreateGuid(VHD uniqueId) failed");
    f.savedState = 0;

    f.checksum = 0;
    std::array<uint8_t,512> raw{};
    memcpy(raw.data(), &f, sizeof(f));
    uint32_t csum = vhd_checksum(raw.data(), raw.size());
    f.checksum = be32(csum);
    memcpy(raw.data(), &f, sizeof(f));

    // write footer at end
    LARGE_INTEGER li{};
    li.QuadPart = (LONGLONG)cfg_.sizeBytes;
    if (!SetFilePointerEx(h_.get(), li, nullptr, FILE_BEGIN)) {
      DWORD e = GetLastError();
      throw std::runtime_error("Seek footer failed: " + narrow(winerr(e)));
    }
    DWORD bw = 0;
    if (!WriteFile(h_.get(), raw.data(), (DWORD)raw.size(), &bw, nullptr) || bw != raw.size()) {
      DWORD e = GetLastError();
      throw std::runtime_error("Write footer failed: " + narrow(winerr(e)));
    }
    if (!FlushFileBuffers(h_.get())) {
      DWORD e = GetLastError();
      throw std::runtime_error("FlushFileBuffers(VHD) failed: " + narrow(winerr(e)));
    }
  }

private:
  ImageWriterConfig cfg_{};
  UniqueHandle h_;
};


std::unique_ptr<IImageWriter> CreateVhdFixedWriter() {
  return std::make_unique<VhdFixedWriter>();
}

// ── Dynamic (sparse) VHD ─────────────────────────────────────────────
//
// File layout per Microsoft VHD spec:
//   [0]    Footer copy          512 bytes
//   [512]  Dynamic Disk Header  1024 bytes
//   [1536] BAT                  numBlocks*4, padded to sector boundary
//   [...]  Data blocks          each = 512-byte bitmap + 2 MB payload
//   [end]  Footer               512 bytes
//
static const uint64_t kVhdDynamicBlockSize   = 2ull * 1024ull * 1024ull;
static const uint32_t kVhdDynamicBitmapBytes = 512;  // ceil(4096 sectors / 8) = 512
static const uint64_t kVhdDynHeaderOff       = 512;
static const uint64_t kVhdDynBatOff          = 1536; // 512 + 1024

class VhdDynamicWriter final : public IImageWriter {
public:
  void Create(const ImageWriterConfig& cfg) override {
    cfg_ = cfg;
    numBlocks_ = (cfg.sizeBytes + kVhdDynamicBlockSize - 1) / kVhdDynamicBlockSize;
    if (numBlocks_ == 0) numBlocks_ = 1;
    bat_.assign(numBlocks_, 0xFFFFFFFFu);

    h_.reset(CreateFileW(cfg.outPath.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ,
      nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!h_) {
      DWORD e = GetLastError();
      throw std::runtime_error("Create VHD dynamic failed: " + narrow(cfg.outPath.wstring()) + " : " + narrow(winerr(e)));
    }

    // Reserve space for footer copy at offset 0 (filled in during Finalize)
    std::array<uint8_t, 512> footerReserve{};
    DWORD bw = 0;
    if (!WriteFile(h_.get(), footerReserve.data(), 512, &bw, nullptr) || bw != 512) {
      DWORD e = GetLastError();
      throw std::runtime_error("Reserve VHD footer copy space failed: " + narrow(winerr(e)));
    }

    // Dynamic Disk Header at offset 512 (1024 bytes)
    std::vector<uint8_t> header(1024, 0);
    memcpy(header.data(), "cxsparse", 8);
    *(uint64_t*)(header.data() +  8) = be64(0xFFFFFFFFFFFFFFFFull); // data offset (unused)
    *(uint64_t*)(header.data() + 16) = be64(kVhdDynBatOff);        // table offset (BAT)
    *(uint32_t*)(header.data() + 24) = be32(0x00010000u);          // header version 1.0
    *(uint32_t*)(header.data() + 28) = be32((uint32_t)numBlocks_); // max table entries
    *(uint32_t*)(header.data() + 32) = be32(0x00200000u);          // block size (2 MB)
    uint32_t hdrCsum = 0;
    for (size_t i = 0; i < header.size(); ++i) hdrCsum += header[i];
    *(uint32_t*)(header.data() + 36) = be32(~hdrCsum);

    if (!WriteFile(h_.get(), header.data(), (DWORD)header.size(), &bw, nullptr) || bw != header.size()) {
      DWORD e = GetLastError();
      throw std::runtime_error("Write VHD dynamic header failed: " + narrow(winerr(e)));
    }

    // BAT at offset 1536
    for (uint64_t i = 0; i < numBlocks_; ++i) {
      uint32_t ent = be32(0xFFFFFFFFu);
      if (!WriteFile(h_.get(), &ent, 4, &bw, nullptr) || bw != 4) {
        DWORD e = GetLastError();
        throw std::runtime_error("Write VHD BAT failed: " + narrow(winerr(e)));
      }
    }

    nextBlockFileOffset_ = kVhdDynBatOff + (uint64_t)numBlocks_ * 4;
    if (nextBlockFileOffset_ % 512 != 0)
      nextBlockFileOffset_ = (nextBlockFileOffset_ + 511) & ~(uint64_t)511;
    hasManageVolumePriv_ = TryEnableManageVolumePrivilege();
  }

  void WriteAt(uint64_t off, const uint8_t* data, uint32_t len) override {
    while (len > 0) {
      uint64_t blockIndex = off / kVhdDynamicBlockSize;
      if (blockIndex >= numBlocks_) return;
      uint64_t inner = off - blockIndex * kVhdDynamicBlockSize;
      uint32_t chunk = (uint32_t)std::min((uint64_t)len, kVhdDynamicBlockSize - inner);

      if (bat_[blockIndex] == 0xFFFFFFFFu)
        AllocateBlock(blockIndex);

      uint64_t fileOff = (uint64_t)bat_[blockIndex] * 512 + kVhdDynamicBitmapBytes + inner;
      LARGE_INTEGER li{};
      li.QuadPart = (LONGLONG)fileOff;
      if (!SetFilePointerEx(h_.get(), li, nullptr, FILE_BEGIN)) {
        DWORD e = GetLastError();
        throw std::runtime_error("SetFilePointerEx(VHD dynamic write) failed: " + narrow(winerr(e)));
      }
      DWORD bw = 0;
      if (!WriteFile(h_.get(), data, chunk, &bw, nullptr) || bw != chunk) {
        DWORD e = GetLastError();
        throw std::runtime_error("WriteFile(VHD dynamic) failed: " + narrow(winerr(e)));
      }

      off += chunk;
      data += chunk;
      len -= chunk;
    }
  }

  void Read(uint64_t logicalOff, uint8_t* buf, uint32_t len) override {
    while (len > 0) {
      uint64_t blockIndex = logicalOff / kVhdDynamicBlockSize;
      if (blockIndex >= numBlocks_) {
        memset(buf, 0, len);
        return;
      }
      uint64_t inner = logicalOff - blockIndex * kVhdDynamicBlockSize;
      uint32_t chunk = (uint32_t)std::min((uint64_t)len, kVhdDynamicBlockSize - inner);

      if (bat_[blockIndex] == 0xFFFFFFFFu) {
        memset(buf, 0, chunk);
      } else {
        uint64_t fileOff = (uint64_t)bat_[blockIndex] * 512 + kVhdDynamicBitmapBytes + inner;
        LARGE_INTEGER li{};
        li.QuadPart = (LONGLONG)fileOff;
        if (!SetFilePointerEx(h_.get(), li, nullptr, FILE_BEGIN)) {
          DWORD e = GetLastError();
          throw std::runtime_error("SetFilePointerEx(VHD dynamic read) failed: " + narrow(winerr(e)));
        }
        DWORD got = 0;
        if (!ReadFile(h_.get(), buf, chunk, &got, nullptr) || got != chunk) {
          DWORD e = GetLastError();
          throw std::runtime_error("ReadFile(VHD dynamic) failed: " + narrow(winerr(e)));
        }
      }

      logicalOff += chunk;
      buf += chunk;
      len -= chunk;
    }
  }

  void Finalize() override {
    if (batDirty_) FlushBAT();

    VhdFooter f{};
    memcpy(f.cookie, "conectix", 8);
    f.features = be32(0x00000002u);
    f.fileFormatVersion = be32(0x00010000u);
    f.dataOffset = be64(kVhdDynHeaderOff); // points to the Dynamic Disk Header

    using namespace std::chrono;
    auto now = system_clock::now();
    auto epoch2000 = system_clock::from_time_t(946684800);
    uint32_t secs = (uint32_t)duration_cast<seconds>(now - epoch2000).count();
    f.timestamp = be32(secs);

    memcpy(f.creatorApp, "BSAF", 4);
    f.creatorVersion = be32(0x00010000u);
    memcpy(f.creatorHostOS, "Wi2k", 4);

    f.originalSize = be64(cfg_.sizeBytes);
    f.currentSize = be64(cfg_.sizeBytes);

    uint16_t cyl = 0; uint8_t heads = 0, spt = 0;
    calc_chs(cfg_.sizeBytes, cyl, heads, spt);
    f.cyl = (uint16_t)((cyl >> 8) | (cyl << 8));
    f.heads = heads;
    f.spt = spt;

    f.diskType = be32(3u); // dynamic

    HRESULT hrGuid = CoCreateGuid(&f.uniqueId);
    if (FAILED(hrGuid)) throw std::runtime_error("CoCreateGuid(VHD dynamic uniqueId) failed");
    f.savedState = 0;

    f.checksum = 0;
    std::array<uint8_t, 512> raw{};
    memcpy(raw.data(), &f, sizeof(f));
    uint32_t csum = vhd_checksum(raw.data(), raw.size());
    f.checksum = be32(csum);
    memcpy(raw.data(), &f, sizeof(f));

    // Write footer at end of data
    LARGE_INTEGER li{};
    li.QuadPart = (LONGLONG)nextBlockFileOffset_;
    if (!SetFilePointerEx(h_.get(), li, nullptr, FILE_BEGIN)) {
      DWORD e = GetLastError();
      throw std::runtime_error("Seek VHD dynamic footer failed: " + narrow(winerr(e)));
    }
    DWORD bw = 0;
    if (!WriteFile(h_.get(), raw.data(), (DWORD)raw.size(), &bw, nullptr) || bw != raw.size()) {
      DWORD e = GetLastError();
      throw std::runtime_error("Write VHD dynamic footer failed: " + narrow(winerr(e)));
    }

    // Write footer copy at offset 0
    li.QuadPart = 0;
    if (!SetFilePointerEx(h_.get(), li, nullptr, FILE_BEGIN)) {
      DWORD e = GetLastError();
      throw std::runtime_error("Seek VHD dynamic footer copy failed: " + narrow(winerr(e)));
    }
    if (!WriteFile(h_.get(), raw.data(), (DWORD)raw.size(), &bw, nullptr) || bw != raw.size()) {
      DWORD e = GetLastError();
      throw std::runtime_error("Write VHD dynamic footer copy failed: " + narrow(winerr(e)));
    }

    if (!FlushFileBuffers(h_.get())) {
      DWORD e = GetLastError();
      throw std::runtime_error("FlushFileBuffers(VHD dynamic) failed: " + narrow(winerr(e)));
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

  void AllocateBlock(uint64_t blockIndex) {
    bat_[blockIndex] = (uint32_t)(nextBlockFileOffset_ / 512);
    batDirty_ = true;

    // Write all-ones bitmap (all sectors present)
    std::array<uint8_t, kVhdDynamicBitmapBytes> bitmap;
    bitmap.fill(0xFF);
    LARGE_INTEGER li{};
    li.QuadPart = (LONGLONG)nextBlockFileOffset_;
    if (!SetFilePointerEx(h_.get(), li, nullptr, FILE_BEGIN)) {
      DWORD e = GetLastError();
      throw std::runtime_error("Seek VHD block bitmap failed: " + narrow(winerr(e)));
    }
    DWORD bw = 0;
    if (!WriteFile(h_.get(), bitmap.data(), kVhdDynamicBitmapBytes, &bw, nullptr) || bw != kVhdDynamicBitmapBytes) {
      DWORD e = GetLastError();
      throw std::runtime_error("Write VHD block bitmap failed: " + narrow(winerr(e)));
    }

    uint64_t newEnd = nextBlockFileOffset_ + kVhdDynamicBitmapBytes + kVhdDynamicBlockSize;
    li.QuadPart = (LONGLONG)newEnd;
    if (!SetFilePointerEx(h_.get(), li, nullptr, FILE_BEGIN) || !SetEndOfFile(h_.get())) {
      DWORD e = GetLastError();
      throw std::runtime_error("SetEndOfFile(VHD dynamic block) failed: " + narrow(winerr(e)));
    }
    if (hasManageVolumePriv_)
      SetFileValidData(h_.get(), (LONGLONG)newEnd);
    nextBlockFileOffset_ = newEnd;
  }

  void FlushBAT() {
    std::vector<uint8_t> batBuf(numBlocks_ * 4);
    for (uint64_t i = 0; i < numBlocks_; ++i) {
      uint32_t beEnt = be32(bat_[i]);
      memcpy(batBuf.data() + i * 4, &beEnt, 4);
    }
    LARGE_INTEGER li{};
    li.QuadPart = (LONGLONG)kVhdDynBatOff;
    if (!SetFilePointerEx(h_.get(), li, nullptr, FILE_BEGIN)) {
      DWORD e = GetLastError();
      throw std::runtime_error("SetFilePointerEx(VHD BAT) failed: " + narrow(winerr(e)));
    }
    DWORD bw = 0;
    if (!WriteFile(h_.get(), batBuf.data(), (DWORD)batBuf.size(), &bw, nullptr) || bw != batBuf.size()) {
      DWORD e = GetLastError();
      throw std::runtime_error("WriteFile(VHD BAT) failed: " + narrow(winerr(e)));
    }
    batDirty_ = false;
  }

  ImageWriterConfig cfg_{};
  UniqueHandle h_;
  uint64_t numBlocks_ = 0;
  std::vector<uint32_t> bat_;
  uint64_t nextBlockFileOffset_ = 0;
  bool batDirty_ = false;
  bool hasManageVolumePriv_ = false;
};

std::unique_ptr<IImageWriter> CreateVhdDynamicWriter() {
  return std::make_unique<VhdDynamicWriter>();
}
