#include "sha256_linux.hpp"

#include <cstring>
#include <stdexcept>

#if defined(BSAFE_HAVE_OPENSSL)
#include <openssl/sha.h>
#else
namespace {
[[noreturn]] void throw_no_openssl() {
  throw std::runtime_error("This build was compiled without OpenSSL; full verify and SHA256 are unavailable.");
}
} // namespace
#endif

namespace bsafe::sha256 {

#if defined(BSAFE_HAVE_OPENSSL)

std::array<uint8_t, 32> hash_bytes(const uint8_t* data, size_t len) {
  std::array<uint8_t, 32> out{};
  SHA256(data, len, out.data());
  return out;
}

struct Stream::Impl {
  SHA256_CTX ctx{};
  Impl() {
    if (SHA256_Init(&ctx) != 1) throw std::runtime_error("SHA256_Init failed");
  }
  void update(const uint8_t* data, size_t len) {
    if (len > 0 && SHA256_Update(&ctx, data, len) != 1) throw std::runtime_error("SHA256_Update failed");
  }
  std::array<uint8_t, 32> final() {
    std::array<uint8_t, 32> out{};
    if (SHA256_Final(out.data(), &ctx) != 1) throw std::runtime_error("SHA256_Final failed");
    return out;
  }
};

#else

std::array<uint8_t, 32> hash_bytes(const uint8_t*, size_t) {
  throw_no_openssl();
  return {};
}

struct Stream::Impl {
  void update(const uint8_t*, size_t) { throw_no_openssl(); }
  std::array<uint8_t, 32> final() {
    throw_no_openssl();
    return {};
  }
};

#endif

Stream::Stream() : impl_(new Impl()) {}
Stream::~Stream() { delete impl_; }

Stream::Stream(Stream&& o) noexcept : impl_(o.impl_) { o.impl_ = nullptr; }
Stream& Stream::operator=(Stream&& o) noexcept {
  if (this != &o) {
    delete impl_;
    impl_ = o.impl_;
    o.impl_ = nullptr;
  }
  return *this;
}

void Stream::update(const uint8_t* data, size_t len) {
#if defined(BSAFE_HAVE_OPENSSL)
  impl_->update(data, len);
#else
  (void)data;
  (void)len;
  throw_no_openssl();
#endif
}

std::array<uint8_t, 32> Stream::final() {
#if defined(BSAFE_HAVE_OPENSSL)
  return impl_->final();
#else
  throw_no_openssl();
#endif
}

} // namespace bsafe::sha256
