#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace bsafe::sha256 {

std::array<uint8_t, 32> hash_bytes(const uint8_t* data, size_t len);

class Stream {
public:
  Stream();
  ~Stream();
  Stream(const Stream&) = delete;
  Stream& operator=(const Stream&) = delete;
  Stream(Stream&& o) noexcept;
  Stream& operator=(Stream&& o) noexcept;

  void update(const uint8_t* data, size_t len);
  std::array<uint8_t, 32> final();

private:
  struct Impl;
  Impl* impl_ = nullptr;
};

} // namespace bsafe::sha256
