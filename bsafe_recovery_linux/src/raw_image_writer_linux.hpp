#pragma once

#include "image_writer_linux.hpp"

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <fstream>

namespace bsafe::raw_writer {

// Sequential-safe WriteAt for restore: regular file (sparse-grown) or existing
// block device. Implements bsafe::image_writer::IImageWriter so it can be used
// interchangeably with the VHD/VHDX writers behind the same factory.
class RawImageWriter : public bsafe::image_writer::IImageWriter {
 public:
  // Default constructor for use via the IImageWriter factory; call create()
  // before write_at(). The pre-existing two-arg constructor is kept so older
  // call sites keep compiling.
  RawImageWriter() = default;
  RawImageWriter(std::filesystem::path path, uint64_t sizeBytes, bool blockDevice);
  ~RawImageWriter() override;

  RawImageWriter(const RawImageWriter&) = delete;
  RawImageWriter& operator=(const RawImageWriter&) = delete;

  // IImageWriter
  void create(const bsafe::image_writer::ImageWriterConfig& cfg) override;
  void write_at(uint64_t offset, const uint8_t* data, uint32_t len) override;
  void read_at(uint64_t offset, uint8_t* buf, uint32_t len) override;
  void finalize() override;

  uint64_t size_bytes() const { return sizeBytes_; }

 private:
  void open_existing_(const std::filesystem::path& path, uint64_t sizeBytes, bool blockDevice);

  std::filesystem::path path_;
  uint64_t sizeBytes_ = 0;
  bool blockDevice_ = false;
  std::fstream f_;
  std::mutex mu_;
};

bool OutputIsBlockDevice(const std::filesystem::path& p);

} // namespace bsafe::raw_writer
