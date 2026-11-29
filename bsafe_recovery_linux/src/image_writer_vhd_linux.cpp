// VHD fixed and dynamic image writers for the Linux recovery binary.
//
// Format reference: Microsoft "Virtual Hard Disk Image Format Specification"
// (Connectix / VHD spec, October 2006). This is the same byte layout the
// Windows build produces in image_writer_vhd.cpp; the only Win32-specific
// pieces (CreateFile, SetFilePointerEx, SetFileValidData, CoCreateGuid) are
// replaced with std::fstream + bsafe::guid::Generate. Layout summary:
//
// VHD fixed:
//   [0 .. sizeBytes)        raw payload
//   [sizeBytes .. +512)     footer (big-endian fields, "conectix" cookie)
//
// VHD dynamic ("sparse"):
//   [0 .. 512)              footer copy
//   [512 .. 1536)           dynamic disk header ("cxsparse")
//   [1536 .. 1536+BAT)      block allocation table (1 entry per 2 MiB block)
//   [aligned .. growing)    on-demand 2 MiB blocks each prefixed by a 512-byte
//                           sector bitmap (all-ones for fully present blocks)
//   [end .. +512)           footer
//
// All multi-byte integer fields are big-endian on disk per the VHD spec.

#include "guid_random_linux.hpp"
#include "image_writer_linux.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <vector>

namespace bsafe::image_writer {

namespace {

namespace fs = std::filesystem;

constexpr uint64_t kVhdSectorSize = 512;
constexpr uint64_t kVhdBlockSize = 2ull * 1024ull * 1024ull;     // 2 MiB
constexpr uint32_t kVhdDynBitmapBytes = 512;                     // ceil(4096 / 8)
constexpr uint64_t kVhdDynHeaderOff = 512;
constexpr uint64_t kVhdDynBatOff = 1536;                         // 512 + 1024

inline uint16_t bswap16(uint16_t v) {
  return static_cast<uint16_t>((v << 8) | (v >> 8));
}
inline uint32_t bswap32(uint32_t v) {
  return ((v & 0x000000FFu) << 24) | ((v & 0x0000FF00u) << 8) |
         ((v & 0x00FF0000u) >> 8)  | ((v & 0xFF000000u) >> 24);
}
inline uint64_t bswap64(uint64_t v) {
  return ((v & 0x00000000000000FFull) << 56) |
         ((v & 0x000000000000FF00ull) << 40) |
         ((v & 0x0000000000FF0000ull) << 24) |
         ((v & 0x00000000FF000000ull) << 8)  |
         ((v & 0x000000FF00000000ull) >> 8)  |
         ((v & 0x0000FF0000000000ull) >> 24) |
         ((v & 0x00FF000000000000ull) >> 40) |
         ((v & 0xFF00000000000000ull) >> 56);
}

void write_be16(uint8_t* p, uint16_t v) {
  p[0] = static_cast<uint8_t>(v >> 8);
  p[1] = static_cast<uint8_t>(v & 0xFFu);
}
void write_be32(uint8_t* p, uint32_t v) {
  p[0] = static_cast<uint8_t>((v >> 24) & 0xFFu);
  p[1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
  p[2] = static_cast<uint8_t>((v >>  8) & 0xFFu);
  p[3] = static_cast<uint8_t>( v        & 0xFFu);
}
void write_be64(uint8_t* p, uint64_t v) {
  for (int i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>((v >> (56 - i * 8)) & 0xFFu);
}

// Microsoft VHD CHS algorithm (matches image_writer_vhd.cpp on Windows).
void calc_chs(uint64_t sizeBytes, uint16_t& cyl, uint8_t& heads, uint8_t& spt) {
  uint64_t totalSectors = sizeBytes / 512;
  if (totalSectors > 65535ull * 16ull * 255ull) totalSectors = 65535ull * 16ull * 255ull;

  uint32_t c, h, s;
  if (totalSectors >= 65535ull * 16ull * 63ull) {
    s = 255;
    h = 16;
    c = static_cast<uint32_t>(totalSectors / static_cast<uint64_t>(h * s));
  } else {
    s = 17;
    uint64_t cylTimesHeads = totalSectors / s;
    h = static_cast<uint32_t>((cylTimesHeads + 1023) / 1024);
    if (h < 4) h = 4;
    if (cylTimesHeads >= static_cast<uint64_t>(h) * 1024) {
      s = 31;
      cylTimesHeads = totalSectors / s;
      h = static_cast<uint32_t>((cylTimesHeads + 1023) / 1024);
    }
    if (cylTimesHeads >= static_cast<uint64_t>(h) * 1024) {
      s = 63;
      cylTimesHeads = totalSectors / s;
      h = 16;
    }
    c = static_cast<uint32_t>(cylTimesHeads / h);
  }
  if (c > 65535) c = 65535;
  cyl = static_cast<uint16_t>(c);
  heads = static_cast<uint8_t>(h);
  spt = static_cast<uint8_t>(s);
}

uint32_t vhd_footer_checksum(const uint8_t* buf512) {
  uint32_t sum = 0;
  for (size_t i = 0; i < 512; ++i) sum += buf512[i];
  return ~sum;
}

uint32_t vhd_seconds_since_2000() {
  using namespace std::chrono;
  auto now = system_clock::now();
  // 946684800 = seconds between Unix epoch (1970-01-01) and VHD epoch (2000-01-01).
  auto epoch = system_clock::from_time_t(946684800);
  return static_cast<uint32_t>(duration_cast<seconds>(now - epoch).count());
}

// Build the 512-byte VHD footer in big-endian on-disk form.
//   diskType: 2 = fixed, 3 = dynamic.
//   dataOffset: 0xFFFFFFFFFFFFFFFF for fixed, 512 (offset of dynamic header) for dynamic.
std::array<uint8_t, 512> build_vhd_footer(uint64_t logicalSize, uint32_t diskType, uint64_t dataOffset) {
  std::array<uint8_t, 512> raw{};
  uint8_t* p = raw.data();
  std::memcpy(p + 0, "conectix", 8);
  write_be32(p + 8, 0x00000002u);           // features (Reserved bit)
  write_be32(p + 12, 0x00010000u);          // file format version 1.0
  write_be64(p + 16, dataOffset);
  write_be32(p + 24, vhd_seconds_since_2000());
  std::memcpy(p + 28, "BSAF", 4);
  write_be32(p + 32, 0x00010000u);          // creator version
  std::memcpy(p + 36, "Wi2k", 4);           // creator host OS (matches Windows; dvd reader-friendly)
  write_be64(p + 40, logicalSize);          // original size
  write_be64(p + 48, logicalSize);          // current size

  uint16_t cyl = 0; uint8_t heads = 0, spt = 0;
  calc_chs(logicalSize, cyl, heads, spt);
  write_be16(p + 56, cyl);
  p[58] = heads;
  p[59] = spt;

  write_be32(p + 60, diskType);
  // checksum at p+64 starts as zero.
  std::array<uint8_t, 16> uid = bsafe::guid::Generate();
  std::memcpy(p + 68, uid.data(), 16);
  p[84] = 0; // saved state
  // p[85..511] reserved zero.

  uint32_t csum = vhd_footer_checksum(p);
  write_be32(p + 64, csum);
  return raw;
}

// ------------------------------------------------------------------------
// VHD fixed
// ------------------------------------------------------------------------
class VhdFixedWriter final : public IImageWriter {
 public:
  void create(const ImageWriterConfig& cfg) override {
    if (cfg.blockDevice) throw std::runtime_error("VHD fixed cannot be written to a block device; use raw");
    if (cfg.sizeBytes == 0) throw std::runtime_error("VHD fixed: sizeBytes is 0");
    cfg_ = cfg;

    if (f_.is_open()) f_.close();
    f_.clear();
    f_.open(cfg.outPath, std::ios::binary | std::ios::in | std::ios::out | std::ios::trunc);
    if (!f_) throw std::runtime_error("Cannot create VHD output: " + cfg.outPath.string());

    // Reserve the full disk image plus 512-byte footer at the end.
    const uint64_t fileSize = cfg_.sizeBytes + 512;
    const uint64_t lastOffset = fileSize - 1;
    f_.seekp(static_cast<std::streamoff>(lastOffset), std::ios::beg);
    if (!f_) throw std::runtime_error("VHD fixed: seek to size failed: " + cfg.outPath.string());
    f_.write("\0", 1);
    if (!f_) throw std::runtime_error("VHD fixed: pre-allocate failed: " + cfg.outPath.string());
  }

  void write_at(uint64_t off, const uint8_t* data, uint32_t len) override {
    if (!data || len == 0) return;
    if (off > cfg_.sizeBytes || len > cfg_.sizeBytes - off)
      throw std::runtime_error("VHD fixed: write past end of disk");
    std::lock_guard<std::mutex> lk(mu_);
    f_.seekp(static_cast<std::streamoff>(off), std::ios::beg);
    if (!f_) throw std::runtime_error("VHD fixed: seek failed at " + std::to_string(off));
    f_.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(len));
    if (!f_) throw std::runtime_error("VHD fixed: write failed at " + std::to_string(off));
  }

  void read_at(uint64_t off, uint8_t* buf, uint32_t len) override {
    if (!buf || len == 0) return;
    if (off > cfg_.sizeBytes || len > cfg_.sizeBytes - off)
      throw std::runtime_error("VHD fixed: read past end of disk");
    std::lock_guard<std::mutex> lk(mu_);
    f_.seekg(static_cast<std::streamoff>(off), std::ios::beg);
    if (!f_) throw std::runtime_error("VHD fixed: seek read failed at " + std::to_string(off));
    f_.read(reinterpret_cast<char*>(buf), static_cast<std::streamsize>(len));
    if (f_.gcount() != static_cast<std::streamsize>(len))
      throw std::runtime_error("VHD fixed: short read at " + std::to_string(off));
  }

  void finalize() override {
    auto footer = build_vhd_footer(cfg_.sizeBytes, /*diskType=*/2u, /*dataOffset=*/0xFFFFFFFFFFFFFFFFull);
    std::lock_guard<std::mutex> lk(mu_);
    f_.seekp(static_cast<std::streamoff>(cfg_.sizeBytes), std::ios::beg);
    if (!f_) throw std::runtime_error("VHD fixed: seek footer failed");
    f_.write(reinterpret_cast<const char*>(footer.data()), static_cast<std::streamsize>(footer.size()));
    if (!f_) throw std::runtime_error("VHD fixed: write footer failed");
    f_.flush();
  }

 private:
  ImageWriterConfig cfg_{};
  std::fstream f_;
  std::mutex mu_;
};

// ------------------------------------------------------------------------
// VHD dynamic
// ------------------------------------------------------------------------
class VhdDynamicWriter final : public IImageWriter {
 public:
  void create(const ImageWriterConfig& cfg) override {
    if (cfg.blockDevice) throw std::runtime_error("VHD dynamic cannot be written to a block device; use raw");
    if (cfg.sizeBytes == 0) throw std::runtime_error("VHD dynamic: sizeBytes is 0");
    cfg_ = cfg;

    numBlocks_ = (cfg.sizeBytes + kVhdBlockSize - 1) / kVhdBlockSize;
    if (numBlocks_ == 0) numBlocks_ = 1;
    bat_.assign(numBlocks_, 0xFFFFFFFFu);

    if (f_.is_open()) f_.close();
    f_.clear();
    f_.open(cfg.outPath, std::ios::binary | std::ios::in | std::ios::out | std::ios::trunc);
    if (!f_) throw std::runtime_error("Cannot create VHD dynamic output: " + cfg.outPath.string());

    // Reserve [0..512) for the footer copy (filled in finalize()).
    std::array<uint8_t, 512> footerReserve{};
    f_.write(reinterpret_cast<const char*>(footerReserve.data()), static_cast<std::streamsize>(footerReserve.size()));
    if (!f_) throw std::runtime_error("VHD dynamic: reserve footer copy failed");

    // Dynamic disk header at offset 512 (1024 bytes).
    std::vector<uint8_t> header(1024, 0);
    std::memcpy(header.data(), "cxsparse", 8);
    write_be64(header.data() + 8, 0xFFFFFFFFFFFFFFFFull);   // data offset (unused)
    write_be64(header.data() + 16, kVhdDynBatOff);          // table offset (BAT)
    write_be32(header.data() + 24, 0x00010000u);            // header version 1.0
    write_be32(header.data() + 28, static_cast<uint32_t>(numBlocks_));
    write_be32(header.data() + 32, static_cast<uint32_t>(kVhdBlockSize));

    uint32_t hdrCsum = 0;
    for (size_t i = 0; i < header.size(); ++i) hdrCsum += header[i];
    write_be32(header.data() + 36, ~hdrCsum);
    f_.write(reinterpret_cast<const char*>(header.data()), static_cast<std::streamsize>(header.size()));
    if (!f_) throw std::runtime_error("VHD dynamic: write header failed");

    // BAT entries, all 0xFFFFFFFF (block not allocated).
    std::vector<uint8_t> bat(numBlocks_ * 4, 0xFFu);
    f_.write(reinterpret_cast<const char*>(bat.data()), static_cast<std::streamsize>(bat.size()));
    if (!f_) throw std::runtime_error("VHD dynamic: write BAT failed");

    nextBlockFileOffset_ = kVhdDynBatOff + static_cast<uint64_t>(numBlocks_) * 4;
    if (nextBlockFileOffset_ % kVhdSectorSize != 0)
      nextBlockFileOffset_ = (nextBlockFileOffset_ + kVhdSectorSize - 1) & ~(kVhdSectorSize - 1);
  }

  void write_at(uint64_t off, const uint8_t* data, uint32_t len) override {
    if (!data || len == 0) return;
    if (off > cfg_.sizeBytes || len > cfg_.sizeBytes - off)
      throw std::runtime_error("VHD dynamic: write past end of disk");
    std::lock_guard<std::mutex> lk(mu_);
    while (len > 0) {
      uint64_t blockIndex = off / kVhdBlockSize;
      uint64_t inner = off - blockIndex * kVhdBlockSize;
      uint32_t chunk = static_cast<uint32_t>(std::min<uint64_t>(len, kVhdBlockSize - inner));

      if (bat_[blockIndex] == 0xFFFFFFFFu) allocate_block_locked_(blockIndex);

      uint64_t fileOff = static_cast<uint64_t>(bat_[blockIndex]) * kVhdSectorSize + kVhdDynBitmapBytes + inner;
      f_.seekp(static_cast<std::streamoff>(fileOff), std::ios::beg);
      if (!f_) throw std::runtime_error("VHD dynamic: seek failed");
      f_.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(chunk));
      if (!f_) throw std::runtime_error("VHD dynamic: write failed");

      off += chunk;
      data += chunk;
      len -= chunk;
    }
  }

  void read_at(uint64_t off, uint8_t* buf, uint32_t len) override {
    if (!buf || len == 0) return;
    if (off > cfg_.sizeBytes || len > cfg_.sizeBytes - off)
      throw std::runtime_error("VHD dynamic: read past end of disk");
    std::lock_guard<std::mutex> lk(mu_);
    while (len > 0) {
      uint64_t blockIndex = off / kVhdBlockSize;
      uint64_t inner = off - blockIndex * kVhdBlockSize;
      uint32_t chunk = static_cast<uint32_t>(std::min<uint64_t>(len, kVhdBlockSize - inner));

      if (bat_[blockIndex] == 0xFFFFFFFFu) {
        std::memset(buf, 0, chunk);
      } else {
        uint64_t fileOff = static_cast<uint64_t>(bat_[blockIndex]) * kVhdSectorSize + kVhdDynBitmapBytes + inner;
        f_.seekg(static_cast<std::streamoff>(fileOff), std::ios::beg);
        if (!f_) throw std::runtime_error("VHD dynamic: seek read failed");
        f_.read(reinterpret_cast<char*>(buf), static_cast<std::streamsize>(chunk));
        if (f_.gcount() != static_cast<std::streamsize>(chunk))
          throw std::runtime_error("VHD dynamic: short read");
      }

      off += chunk;
      buf += chunk;
      len -= chunk;
    }
  }

  void finalize() override {
    std::lock_guard<std::mutex> lk(mu_);
    if (batDirty_) flush_bat_locked_();

    auto footer = build_vhd_footer(cfg_.sizeBytes, /*diskType=*/3u, /*dataOffset=*/kVhdDynHeaderOff);

    // Footer at end of data.
    f_.seekp(static_cast<std::streamoff>(nextBlockFileOffset_), std::ios::beg);
    if (!f_) throw std::runtime_error("VHD dynamic: seek footer failed");
    f_.write(reinterpret_cast<const char*>(footer.data()), static_cast<std::streamsize>(footer.size()));
    if (!f_) throw std::runtime_error("VHD dynamic: write footer failed");

    // Footer copy at offset 0.
    f_.seekp(0, std::ios::beg);
    if (!f_) throw std::runtime_error("VHD dynamic: seek footer copy failed");
    f_.write(reinterpret_cast<const char*>(footer.data()), static_cast<std::streamsize>(footer.size()));
    if (!f_) throw std::runtime_error("VHD dynamic: write footer copy failed");
    f_.flush();
  }

 private:
  void allocate_block_locked_(uint64_t blockIndex) {
    bat_[blockIndex] = static_cast<uint32_t>(nextBlockFileOffset_ / kVhdSectorSize);
    batDirty_ = true;

    // Block bitmap = all-ones (sector-aligned, kVhdDynBitmapBytes = 512).
    std::array<uint8_t, kVhdDynBitmapBytes> bitmap;
    bitmap.fill(0xFFu);
    f_.seekp(static_cast<std::streamoff>(nextBlockFileOffset_), std::ios::beg);
    if (!f_) throw std::runtime_error("VHD dynamic: seek block bitmap failed");
    f_.write(reinterpret_cast<const char*>(bitmap.data()), static_cast<std::streamsize>(bitmap.size()));
    if (!f_) throw std::runtime_error("VHD dynamic: write block bitmap failed");

    // Reserve the 2 MiB payload area by writing a single null byte at the new end.
    const uint64_t newEnd = nextBlockFileOffset_ + kVhdDynBitmapBytes + kVhdBlockSize;
    f_.seekp(static_cast<std::streamoff>(newEnd - 1), std::ios::beg);
    if (!f_) throw std::runtime_error("VHD dynamic: seek block end failed");
    f_.write("\0", 1);
    if (!f_) throw std::runtime_error("VHD dynamic: pre-allocate block failed");
    nextBlockFileOffset_ = newEnd;
  }

  void flush_bat_locked_() {
    std::vector<uint8_t> batBuf(numBlocks_ * 4);
    for (uint64_t i = 0; i < numBlocks_; ++i) {
      write_be32(batBuf.data() + i * 4, bat_[i]);
    }
    f_.seekp(static_cast<std::streamoff>(kVhdDynBatOff), std::ios::beg);
    if (!f_) throw std::runtime_error("VHD dynamic: seek BAT failed");
    f_.write(reinterpret_cast<const char*>(batBuf.data()), static_cast<std::streamsize>(batBuf.size()));
    if (!f_) throw std::runtime_error("VHD dynamic: write BAT failed");
    batDirty_ = false;
  }

  ImageWriterConfig cfg_{};
  std::fstream f_;
  std::mutex mu_;
  uint64_t numBlocks_ = 0;
  std::vector<uint32_t> bat_;
  uint64_t nextBlockFileOffset_ = 0;
  bool batDirty_ = false;
};

} // namespace

std::unique_ptr<IImageWriter> CreateVhdFixedWriterLinux() {
  return std::make_unique<VhdFixedWriter>();
}
std::unique_ptr<IImageWriter> CreateVhdDynamicWriterLinux() {
  return std::make_unique<VhdDynamicWriter>();
}

} // namespace bsafe::image_writer
