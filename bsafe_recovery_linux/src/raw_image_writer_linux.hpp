#pragma once

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <fstream>

namespace bsafe::raw_writer {

// Sequential-safe WriteAt for restore: regular file (sparse-grown) or existing block device.
class RawImageWriter {
public:
  // Regular file: created/truncated to sizeBytes. Block device: opened read-write; existing size must be >= sizeBytes.
  RawImageWriter(std::filesystem::path path, uint64_t sizeBytes, bool blockDevice);
  ~RawImageWriter();

  RawImageWriter(const RawImageWriter&) = delete;
  RawImageWriter& operator=(const RawImageWriter&) = delete;

  void write_at(uint64_t offset, const uint8_t* data, uint32_t len);

  uint64_t size_bytes() const { return sizeBytes_; }

private:
  std::filesystem::path path_;
  uint64_t sizeBytes_ = 0;
  bool blockDevice_ = false;
  std::fstream f_;
  std::mutex mu_;
};

bool OutputIsBlockDevice(const std::filesystem::path& p);

} // namespace bsafe::raw_writer
