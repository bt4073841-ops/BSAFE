#include "raw_image_writer_linux.hpp"

#include <cstring>
#include <stdexcept>
#include <system_error>

namespace bsafe::raw_writer {

namespace fs = std::filesystem;

bool OutputIsBlockDevice(const fs::path& p) {
  std::error_code ec;
  const fs::file_status st = fs::status(p, ec);
  if (ec) return false;
  if (fs::is_block_file(st)) return true;
  const std::string s = p.string();
  return s.size() >= 5 && s.compare(0, 5, "/dev/") == 0;
}

RawImageWriter::RawImageWriter(fs::path path, uint64_t sizeBytes, bool blockDevice) {
  open_existing_(std::move(path), sizeBytes, blockDevice);
}

void RawImageWriter::open_existing_(const fs::path& path, uint64_t sizeBytes, bool blockDevice) {
  // Defensive: if a caller invokes create() (or constructs + create()s) twice
  // on the same writer instance, std::fstream::open on an already-open stream
  // silently sets failbit and we'd then throw a misleading "Cannot create"
  // error. Close first so the second open is a clean retry.
  if (f_.is_open()) f_.close();
  f_.clear();

  path_ = path;
  sizeBytes_ = sizeBytes;
  blockDevice_ = blockDevice;
  if (sizeBytes_ == 0) throw std::runtime_error("RawImageWriter: output size is 0");

  std::error_code ec;
  if (blockDevice_) {
    if (!fs::exists(path_, ec)) throw std::runtime_error("Block device or output path does not exist: " + path_.string());
    f_.open(path_, std::ios::binary | std::ios::in | std::ios::out);
    if (!f_) throw std::runtime_error("Cannot open block device for write: " + path_.string());
    const uint64_t devsz = fs::file_size(path_, ec);
    if (ec) throw std::runtime_error("Cannot determine size of output device: " + path_.string());
    if (devsz < sizeBytes_)
      throw std::runtime_error("Output device is too small: need " + std::to_string(sizeBytes_) + " bytes, have " +
                               std::to_string(devsz));
  } else {
    f_.open(path_, std::ios::binary | std::ios::in | std::ios::out | std::ios::trunc);
    if (!f_) throw std::runtime_error("Cannot create output file: " + path_.string());
    if (sizeBytes_ > 0) {
      const uint64_t last = sizeBytes_ - 1;
      f_.seekp(static_cast<std::streamoff>(last), std::ios::beg);
      if (!f_) throw std::runtime_error("Seek output file failed (size too large?): " + path_.string());
      f_.write("\0", 1);
      if (!f_) throw std::runtime_error("Allocate output file failed: " + path_.string());
      f_.seekp(0, std::ios::beg);
    }
  }
}

RawImageWriter::~RawImageWriter() {
  if (f_.is_open()) f_.close();
}

void RawImageWriter::create(const bsafe::image_writer::ImageWriterConfig& cfg) {
  open_existing_(cfg.outPath, cfg.sizeBytes, cfg.blockDevice);
}

void RawImageWriter::write_at(uint64_t offset, const uint8_t* data, uint32_t len) {
  if (!data || len == 0) return;
  if (offset > sizeBytes_ || len > sizeBytes_ - offset)
    throw std::runtime_error("Write past end of output image (offset " + std::to_string(offset) + " len " +
                             std::to_string(len) + " size " + std::to_string(sizeBytes_) + ")");

  std::lock_guard<std::mutex> lock(mu_);
  f_.seekp(static_cast<std::streamoff>(offset), std::ios::beg);
  if (!f_) throw std::runtime_error("Seek failed during restore write at " + std::to_string(offset));
  f_.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(len));
  if (!f_) throw std::runtime_error("Write failed during restore at " + std::to_string(offset));
}

void RawImageWriter::read_at(uint64_t offset, uint8_t* buf, uint32_t len) {
  if (!buf || len == 0) return;
  if (offset > sizeBytes_ || len > sizeBytes_ - offset)
    throw std::runtime_error("Read past end of output image (offset " + std::to_string(offset) + " len " +
                             std::to_string(len) + " size " + std::to_string(sizeBytes_) + ")");

  std::lock_guard<std::mutex> lock(mu_);
  f_.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
  if (!f_) throw std::runtime_error("Seek failed during raw read at " + std::to_string(offset));
  f_.read(reinterpret_cast<char*>(buf), static_cast<std::streamsize>(len));
  if (f_.gcount() != static_cast<std::streamsize>(len))
    throw std::runtime_error("Short read during raw read at " + std::to_string(offset));
}

void RawImageWriter::finalize() {
  std::lock_guard<std::mutex> lock(mu_);
  if (f_.is_open()) f_.flush();
}

} // namespace bsafe::raw_writer
