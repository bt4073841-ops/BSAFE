// VHDX fixed and dynamic image writers for the Linux recovery binary.
//
// Format reference: Microsoft "[MS-VHDX] Virtual Hard Disk v2 (VHDX) File
// Format" specification. The byte layout matches what the Windows build
// produces in image_writer_vhdx.cpp; this file is a straight port that uses
// std::fstream + bsafe::guid::Generate instead of CreateFile + CoCreateGuid.
//
// File layout (matches Hyper-V Convert-VHD output, no log region):
//   0     File identifier   (64 KiB, "vhdxfile" cookie at byte 0)
//   64K   Header 1          (4 KiB, sequence 0)
//   128K  Header 2          (4 KiB, sequence 1, identical content otherwise)
//   192K  Region table 1    (64 KiB)
//   256K  Region table 2    (64 KiB)
//   2 MiB Metadata region   (1 MiB)
//   3 MiB BAT region        (1 MiB)
//   4 MiB Payload starts here (interleaved per MS-VHDX 2.5)

#include "guid_random_linux.hpp"
#include "image_writer_linux.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <vector>

namespace bsafe::image_writer {

namespace {

constexpr uint64_t kMiB = 1024ull * 1024ull;
constexpr uint64_t kVhdxBlockSize = 32ull * 1024ull * 1024ull;       // 32 MiB
constexpr uint64_t kVhdxBatRegionBytes = 1ull * 1024ull * 1024ull;   // 1 MiB
constexpr uint64_t kVhdxBatMaxEntries = kVhdxBatRegionBytes / 8;     // 131072
constexpr uint64_t kVhdxChunkRatio = (1ull << 23) * 512 / kVhdxBlockSize;  // 128
constexpr uint64_t kVhdxMetadataRegionMiB = 2;
constexpr uint64_t kVhdxBatRegionMiB = 3;
constexpr uint64_t kVhdxPayloadStartMiB = 4;

// Region table GUIDs (little-endian on disk; bytes match Hyper-V).
constexpr uint8_t kBatRegionGuid[16] = {
  0x66, 0x77, 0xc2, 0x2d, 0x23, 0xf6, 0x00, 0x42, 0x9d, 0x64, 0x11, 0x5e, 0x9b, 0xfd, 0x4a, 0x08
};
constexpr uint8_t kMetadataRegionGuid[16] = {
  0x06, 0xa2, 0x7c, 0x8b, 0x90, 0x47, 0x9a, 0x4b, 0xb8, 0xfe, 0x57, 0x5f, 0x05, 0x0f, 0x88, 0x6e
};
constexpr uint8_t kFileParametersGuid[16] = {
  0x37, 0x67, 0xa1, 0xca, 0x36, 0xfa, 0x43, 0x4d, 0xb3, 0xb6, 0x33, 0xf0, 0xaa, 0x44, 0xe7, 0x6b
};
constexpr uint8_t kVirtDiskSizeGuid[16] = {
  0x24, 0x42, 0xa5, 0x2f, 0x1b, 0xcd, 0x76, 0x48, 0xb2, 0x11, 0x5d, 0xbe, 0xd8, 0x3b, 0xf4, 0xb8
};
constexpr uint8_t kLogicalSectorSizeGuid[16] = {
  0x1d, 0xbf, 0x41, 0x81, 0x6f, 0xa9, 0x09, 0x47, 0xba, 0x47, 0xf2, 0x33, 0xa8, 0xfa, 0xab, 0x5f
};
constexpr uint8_t kPhysSectorSizeGuid[16] = {
  0xc7, 0x48, 0xa3, 0xcd, 0x5d, 0x44, 0x71, 0x44, 0x9c, 0xc9, 0xe9, 0x88, 0x52, 0x51, 0xc5, 0x56
};
constexpr uint8_t kVirtDiskIdGuid[16] = {
  0xab, 0x12, 0xca, 0xbe, 0xe6, 0xb2, 0x23, 0x45, 0x93, 0xef, 0xc3, 0x09, 0xe0, 0x00, 0xc7, 0x46
};

inline void write_le16(uint8_t* p, uint16_t v) {
  p[0] = static_cast<uint8_t>(v & 0xFFu);
  p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}
inline void write_le32(uint8_t* p, uint32_t v) {
  p[0] = static_cast<uint8_t>( v        & 0xFFu);
  p[1] = static_cast<uint8_t>((v >>  8) & 0xFFu);
  p[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
  p[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}
inline void write_le64(uint8_t* p, uint64_t v) {
  for (int i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>((v >> (i * 8)) & 0xFFu);
}

// CRC-32C (Castagnoli, reflected polynomial 0x1EDC6F41 -> 0x82F63B78).
class Crc32c {
 public:
  Crc32c() {
    const uint32_t poly = 0x82F63B78u;
    for (uint32_t i = 0; i < 256; ++i) {
      uint32_t c = i;
      for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (poly & ~((c & 1u) - 1u));
      table_[i] = c;
    }
  }
  uint32_t compute(const uint8_t* data, size_t len) const {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) c = (c >> 8) ^ table_[(c ^ data[i]) & 0xFFu];
    return c ^ 0xFFFFFFFFu;
  }

 private:
  uint32_t table_[256]{};
};

const Crc32c& crc32c_instance() {
  static const Crc32c kInstance;
  return kInstance;
}

// Common builder/writer base for VHDX fixed + dynamic. Both share the
// container layout (64 KiB identifier, two 4 KiB headers at 64K/128K, two
// 64 KiB region tables at 192K/256K, 1 MiB metadata, 1 MiB BAT, payload at
// 4 MiB). They differ only in the BAT entries (fully present vs. on-demand)
// and the FileParameters LeaveBlockAllocated flag.
class VhdxWriterBase : public IImageWriter {
 protected:
  explicit VhdxWriterBase(bool fixed) : fixed_(fixed) {}

  void common_create(const ImageWriterConfig& cfg) {
    if (cfg.blockDevice) throw std::runtime_error("VHDX cannot be written to a block device; use raw");
    if (cfg.sizeBytes == 0) throw std::runtime_error("VHDX: sizeBytes is 0");
    cfg_ = cfg;
    numBlocks_ = (cfg.sizeBytes + kVhdxBlockSize - 1) / kVhdxBlockSize;
    if (numBlocks_ == 0) numBlocks_ = 1;

    uint64_t numChunks = (numBlocks_ + kVhdxChunkRatio - 1) / kVhdxChunkRatio;
    uint64_t totalBatEntries = numBlocks_ + (numChunks > 0 ? numChunks - 1 : 0);
    if (totalBatEntries > kVhdxBatMaxEntries)
      throw std::runtime_error("VHDX disk size exceeds 1-MiB BAT capacity; use raw or split the restore");

    if (f_.is_open()) f_.close();
    f_.clear();
    f_.open(cfg.outPath, std::ios::binary | std::ios::in | std::ios::out | std::ios::trunc);
    if (!f_) throw std::runtime_error("Cannot create VHDX output: " + cfg.outPath.string());

    fileWriteGuid_ = bsafe::guid::Generate();
    dataWriteGuid_ = bsafe::guid::Generate();
    virtDiskIdGuid_ = bsafe::guid::Generate();

    write_file_identifier();
    write_headers();
    write_region_tables();
    write_metadata();
    // Subclasses populate BAT (fixed: full present, dynamic: zero) before write_at().
  }

  void seek_write(uint64_t fileOff, const uint8_t* data, uint32_t len) {
    f_.seekp(static_cast<std::streamoff>(fileOff), std::ios::beg);
    if (!f_) throw std::runtime_error("VHDX: seek failed at " + std::to_string(fileOff));
    f_.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(len));
    if (!f_) throw std::runtime_error("VHDX: write failed at " + std::to_string(fileOff));
  }

  void seek_read(uint64_t fileOff, uint8_t* buf, uint32_t len) {
    f_.seekg(static_cast<std::streamoff>(fileOff), std::ios::beg);
    if (!f_) throw std::runtime_error("VHDX: seek read failed at " + std::to_string(fileOff));
    f_.read(reinterpret_cast<char*>(buf), static_cast<std::streamsize>(len));
    if (f_.gcount() != static_cast<std::streamsize>(len))
      throw std::runtime_error("VHDX: short read at " + std::to_string(fileOff));
  }

  ImageWriterConfig cfg_{};
  std::fstream f_;
  std::mutex mu_;
  uint64_t numBlocks_ = 0;
  std::array<uint8_t, 16> fileWriteGuid_{};
  std::array<uint8_t, 16> dataWriteGuid_{};
  std::array<uint8_t, 16> virtDiskIdGuid_{};
  bool fixed_ = false;

 private:
  void write_file_identifier() {
    std::vector<uint8_t> buf(64 * 1024, 0);
    std::memcpy(buf.data(), "vhdxfile", 8);
    seek_write(0, buf.data(), static_cast<uint32_t>(buf.size()));
  }

  void write_one_header(uint64_t fileOff, uint64_t sequenceNumber) {
    std::array<uint8_t, 4096> header{};
    uint8_t* h = header.data();
    std::memcpy(h, "head", 4);
    write_le64(h + 8, sequenceNumber);
    std::memcpy(h + 16, fileWriteGuid_.data(), 16);
    std::memcpy(h + 32, dataWriteGuid_.data(), 16);
    // h[48..64) LogGuid stays zero (no log).
    write_le16(h + 64, 0);   // LogVersion MUST be 0
    write_le16(h + 66, 1);   // Version MUST be 1
    write_le32(h + 68, 0);   // LogLength
    write_le64(h + 72, 0);   // LogOffset
    write_le32(h + 4, 0);    // checksum field zero for computation
    uint32_t sum = crc32c_instance().compute(h, header.size());
    write_le32(h + 4, sum);
    seek_write(fileOff, h, static_cast<uint32_t>(header.size()));
  }

  void write_headers() {
    write_one_header(64 * 1024, 0);
    write_one_header(128 * 1024, 1);
  }

  void write_region_tables() {
    std::vector<uint8_t> buf(64 * 1024, 0);
    uint8_t* reg = buf.data();
    std::memcpy(reg + 0, "regi", 4);
    write_le32(reg + 4, 0);    // checksum (computed below)
    write_le32(reg + 8, 2);    // entry count
    // Entry 1: BAT
    std::memcpy(reg + 16, kBatRegionGuid, 16);
    write_le64(reg + 32, kVhdxBatRegionMiB * kMiB);
    write_le32(reg + 40, static_cast<uint32_t>(kVhdxBatRegionBytes));
    write_le32(reg + 44, 1);   // required
    // Entry 2: Metadata
    std::memcpy(reg + 48, kMetadataRegionGuid, 16);
    write_le64(reg + 64, kVhdxMetadataRegionMiB * kMiB);
    write_le32(reg + 72, static_cast<uint32_t>(1 * kMiB));
    write_le32(reg + 76, 1);
    uint32_t sum = crc32c_instance().compute(reg, static_cast<uint32_t>(buf.size()));
    write_le32(reg + 4, sum);
    seek_write(192 * 1024, buf.data(), static_cast<uint32_t>(buf.size()));
    seek_write(256 * 1024, buf.data(), static_cast<uint32_t>(buf.size()));
  }

  void write_metadata() {
    const uint64_t metaOffset = kVhdxMetadataRegionMiB * kMiB;
    std::vector<uint8_t> buf(1 * kMiB, 0);
    uint8_t* meta = buf.data();
    std::memcpy(meta + 0, "metadata", 8);
    write_le16(meta + 8, 0);       // reserved
    write_le16(meta + 10, 5);      // entry count

    size_t itemBase = 65536;
    size_t pos = 32;
    auto add_entry = [&](const uint8_t* guid, uint32_t itemOffset, uint32_t itemSize, uint32_t dataBits) {
      std::memcpy(buf.data() + pos, guid, 16);
      write_le32(buf.data() + pos + 16, itemOffset);
      write_le32(buf.data() + pos + 20, itemSize);
      write_le32(buf.data() + pos + 24, dataBits);
      pos += 32;
    };

    uint32_t offFileParams = static_cast<uint32_t>(itemBase);
    write_le32(buf.data() + itemBase, static_cast<uint32_t>(kVhdxBlockSize));
    write_le32(buf.data() + itemBase + 4, fixed_ ? 1u : 0u); // LeaveBlockAllocated
    itemBase += 8;

    uint32_t offVirtSize = static_cast<uint32_t>(itemBase);
    write_le64(buf.data() + itemBase, cfg_.sizeBytes);
    itemBase += 8;

    uint32_t offLogSector = static_cast<uint32_t>(itemBase);
    write_le32(buf.data() + itemBase, 512);
    itemBase += 4;

    uint32_t offPhysSector = static_cast<uint32_t>(itemBase);
    write_le32(buf.data() + itemBase, 512);
    itemBase += 4;

    uint32_t offVirtId = static_cast<uint32_t>(itemBase);
    std::memcpy(buf.data() + itemBase, virtDiskIdGuid_.data(), 16);
    itemBase += 16;

    add_entry(kFileParametersGuid, offFileParams, 8, 4);
    add_entry(kVirtDiskSizeGuid, offVirtSize, 8, 6);
    add_entry(kLogicalSectorSizeGuid, offLogSector, 4, 6);
    add_entry(kPhysSectorSizeGuid, offPhysSector, 4, 6);
    add_entry(kVirtDiskIdGuid, offVirtId, 16, 6);

    seek_write(metaOffset, buf.data(), static_cast<uint32_t>(buf.size()));
  }
};

// VHDX fixed: the BAT marks every block as PAYLOAD_BLOCK_FULLY_PRESENT and the
// payload is preallocated contiguously starting at 4 MiB.
class VhdxFixedWriter final : public VhdxWriterBase {
 public:
  VhdxFixedWriter() : VhdxWriterBase(/*fixed=*/true) {}

  void create(const ImageWriterConfig& cfg) override {
    common_create(cfg);
    write_bat_fully_present();
    const uint64_t fileSize = kVhdxPayloadStartMiB * kMiB + numBlocks_ * kVhdxBlockSize;
    f_.seekp(static_cast<std::streamoff>(fileSize - 1), std::ios::beg);
    if (!f_) throw std::runtime_error("VHDX fixed: seek to size failed");
    f_.write("\0", 1);
    if (!f_) throw std::runtime_error("VHDX fixed: pre-allocate failed");
    f_.flush();
  }

  void write_at(uint64_t off, const uint8_t* data, uint32_t len) override {
    if (!data || len == 0) return;
    if (off > cfg_.sizeBytes || len > cfg_.sizeBytes - off)
      throw std::runtime_error("VHDX fixed: write past end of disk");
    std::lock_guard<std::mutex> lk(mu_);
    seek_write(kVhdxPayloadStartMiB * kMiB + off, data, len);
  }

  void read_at(uint64_t off, uint8_t* buf, uint32_t len) override {
    if (!buf || len == 0) return;
    if (off > cfg_.sizeBytes || len > cfg_.sizeBytes - off)
      throw std::runtime_error("VHDX fixed: read past end of disk");
    std::lock_guard<std::mutex> lk(mu_);
    seek_read(kVhdxPayloadStartMiB * kMiB + off, buf, len);
  }

  void finalize() override {
    std::lock_guard<std::mutex> lk(mu_);
    f_.flush();
  }

 private:
  void write_bat_fully_present() {
    const uint64_t batOffset = kVhdxBatRegionMiB * kMiB;
    const uint64_t payloadStart = kVhdxPayloadStartMiB * kMiB;
    std::vector<uint8_t> bat(kVhdxBatRegionBytes, 0);
    uint64_t batIndex = 0;
    uint64_t numChunks = (numBlocks_ + kVhdxChunkRatio - 1) / kVhdxChunkRatio;
    for (uint64_t c = 0; c < numChunks; ++c) {
      uint64_t payloadInChunk = (c + 1) * kVhdxChunkRatio <= numBlocks_
                                    ? kVhdxChunkRatio
                                    : (numBlocks_ - c * kVhdxChunkRatio);
      for (uint64_t k = 0; k < payloadInChunk; ++k) {
        uint64_t payloadBlockIndex = c * kVhdxChunkRatio + k;
        uint64_t blockFileOffset = payloadStart + payloadBlockIndex * kVhdxBlockSize;
        uint64_t offset1MB = blockFileOffset / kMiB;
        uint64_t entry = 6u | (offset1MB << 20); // PAYLOAD_BLOCK_FULLY_PRESENT
        write_le64(bat.data() + batIndex * 8, entry);
        ++batIndex;
      }
      if (c + 1 < numChunks) {
        write_le64(bat.data() + batIndex * 8, 0); // SB_BLOCK_NOT_PRESENT
        ++batIndex;
      }
    }
    seek_write(batOffset, bat.data(), static_cast<uint32_t>(bat.size()));
  }
};

// VHDX dynamic: the BAT starts all-zero (PAYLOAD_BLOCK_NOT_PRESENT). When
// write_at first touches a 32 MiB block we extend the file by 32 MiB and
// patch the BAT entry to PAYLOAD_BLOCK_FULLY_PRESENT.
class VhdxDynamicWriter final : public VhdxWriterBase {
 public:
  VhdxDynamicWriter() : VhdxWriterBase(/*fixed=*/false) {}

  void create(const ImageWriterConfig& cfg) override {
    common_create(cfg);
    bat_.assign(numBlocks_, 0);
    nextBlockFileOffset_ = kVhdxPayloadStartMiB * kMiB;
    // Write the all-zero BAT first - this is a real seek+write that grows the
    // file from 3 MiB (after metadata) to 4 MiB and avoids any sparse hole at
    // the BAT region. Calling write_bat_locked_() also leaves the underlying
    // basic_filebuf in a clean "post-write" state, which is important if a
    // caller later interleaves read_at()/write_at() through the same fstream.
    write_bat_locked_();
    f_.flush();
  }

  void write_at(uint64_t off, const uint8_t* data, uint32_t len) override {
    if (!data || len == 0) return;
    if (off > cfg_.sizeBytes || len > cfg_.sizeBytes - off)
      throw std::runtime_error("VHDX dynamic: write past end of disk");
    std::lock_guard<std::mutex> lk(mu_);
    while (len > 0) {
      uint64_t blockIndex = off / kVhdxBlockSize;
      uint64_t inner = off - blockIndex * kVhdxBlockSize;
      uint32_t chunk = static_cast<uint32_t>(std::min<uint64_t>(len, kVhdxBlockSize - inner));

      if (bat_[blockIndex] == 0) allocate_block_locked_(blockIndex);

      uint64_t fileOff = ((bat_[blockIndex] >> 20) * kMiB) + inner;
      seek_write(fileOff, data, chunk);

      off += chunk;
      data += chunk;
      len -= chunk;
    }
  }

  void read_at(uint64_t off, uint8_t* buf, uint32_t len) override {
    if (!buf || len == 0) return;
    if (off > cfg_.sizeBytes || len > cfg_.sizeBytes - off)
      throw std::runtime_error("VHDX dynamic: read past end of disk");
    std::lock_guard<std::mutex> lk(mu_);
    while (len > 0) {
      uint64_t blockIndex = off / kVhdxBlockSize;
      uint64_t inner = off - blockIndex * kVhdxBlockSize;
      uint32_t chunk = static_cast<uint32_t>(std::min<uint64_t>(len, kVhdxBlockSize - inner));

      if (bat_[blockIndex] == 0) {
        std::memset(buf, 0, chunk);
      } else {
        uint64_t fileOff = ((bat_[blockIndex] >> 20) * kMiB) + inner;
        seek_read(fileOff, buf, chunk);
      }

      off += chunk;
      buf += chunk;
      len -= chunk;
    }
  }

  void finalize() override {
    std::lock_guard<std::mutex> lk(mu_);
    if (batDirty_) write_bat_locked_();
    f_.flush();
  }

 private:
  void allocate_block_locked_(uint64_t blockIndex) {
    bat_[blockIndex] = 6u | ((nextBlockFileOffset_ / kMiB) << 20);
    batDirty_ = true;
    const uint64_t newEnd = nextBlockFileOffset_ + kVhdxBlockSize;
    f_.seekp(static_cast<std::streamoff>(newEnd - 1), std::ios::beg);
    if (!f_) throw std::runtime_error("VHDX dynamic: seek block end failed");
    f_.write("\0", 1);
    if (!f_) throw std::runtime_error("VHDX dynamic: pre-allocate block failed");
    nextBlockFileOffset_ = newEnd;
  }

  void write_bat_locked_() {
    const uint64_t batOffset = kVhdxBatRegionMiB * kMiB;
    std::vector<uint8_t> bat(kVhdxBatRegionBytes, 0);
    uint64_t batIndex = 0;
    uint64_t numChunks = (numBlocks_ + kVhdxChunkRatio - 1) / kVhdxChunkRatio;
    for (uint64_t c = 0; c < numChunks; ++c) {
      uint64_t payloadInChunk = (c + 1) * kVhdxChunkRatio <= numBlocks_
                                    ? kVhdxChunkRatio
                                    : (numBlocks_ - c * kVhdxChunkRatio);
      for (uint64_t k = 0; k < payloadInChunk; ++k) {
        uint64_t payloadBlockIndex = c * kVhdxChunkRatio + k;
        write_le64(bat.data() + batIndex * 8, bat_[payloadBlockIndex]);
        ++batIndex;
      }
      if (c + 1 < numChunks) {
        write_le64(bat.data() + batIndex * 8, 0);
        ++batIndex;
      }
    }
    seek_write(batOffset, bat.data(), static_cast<uint32_t>(bat.size()));
    batDirty_ = false;
  }

  std::vector<uint64_t> bat_;
  uint64_t nextBlockFileOffset_ = 0;
  bool batDirty_ = false;
};

} // namespace

std::unique_ptr<IImageWriter> CreateVhdxFixedWriterLinux() {
  return std::make_unique<VhdxFixedWriter>();
}
std::unique_ptr<IImageWriter> CreateVhdxDynamicWriterLinux() {
  return std::make_unique<VhdxDynamicWriter>();
}

} // namespace bsafe::image_writer
