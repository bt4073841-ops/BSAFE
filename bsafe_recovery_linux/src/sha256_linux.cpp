#include "sha256_linux.hpp"

#include <cstring>
#include <stdexcept>

#if defined(BSAFE_HAVE_OPENSSL)
#include <openssl/evp.h>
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
  EVP_MD_CTX* ctx = EVP_MD_CTX_new();
  if (!ctx) throw std::runtime_error("EVP_MD_CTX_new failed");
  unsigned int olen = 0;
  const int ok =
      EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr) == 1
      && (len == 0 || EVP_DigestUpdate(ctx, data, len) == 1) && EVP_DigestFinal_ex(ctx, out.data(), &olen) == 1;
  EVP_MD_CTX_free(ctx);
  if (!ok || olen != 32) throw std::runtime_error("SHA256 digest failed");
  return out;
}

struct Stream::Impl {
  EVP_MD_CTX* ctx = nullptr;

  Impl() {
    ctx = EVP_MD_CTX_new();
    if (!ctx) throw std::runtime_error("EVP_MD_CTX_new failed");
    if (EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr) != 1) {
      EVP_MD_CTX_free(ctx);
      ctx = nullptr;
      throw std::runtime_error("EVP_DigestInit_ex failed");
    }
  }

  ~Impl() { EVP_MD_CTX_free(ctx); }

  Impl(const Impl&) = delete;
  Impl& operator=(const Impl&) = delete;
  Impl(Impl&&) = delete;
  Impl& operator=(Impl&&) = delete;

  void update(const uint8_t* data, size_t len) {
    if (len > 0 && EVP_DigestUpdate(ctx, data, len) != 1) throw std::runtime_error("EVP_DigestUpdate failed");
  }

  std::array<uint8_t, 32> final() {
    std::array<uint8_t, 32> out{};
    unsigned int olen = 0;
    if (EVP_DigestFinal_ex(ctx, out.data(), &olen) != 1) throw std::runtime_error("EVP_DigestFinal_ex failed");
    if (olen != 32) throw std::runtime_error("SHA256 unexpected digest length");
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
