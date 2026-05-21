// Copyright (C) BSAFE Software
//
// bsafe::ct: vetted constant-time and secret-handling primitives shared
// across the agent service, the manager, and (via #include) any C++ TU
// that needs them.
//
// Why this exists (BENDOC Task 7). Today the agent's
// service_main.cpp::ct_str_equal and the manager's
// main.cpp::constant_time_eq are two copies of the same algorithm.
// They've been independently audited to fix a "length-modulo-256" bug
// (a stale `unsigned char diff |= ...` that wrapped on long
// hex-encoded tokens), but a fresh call site that doesn't know to
// avoid `a == b` or `memcmp(a, b, n)` for secrets will re-introduce
// the timing oracle. Putting the helpers in one header behind the
// `bsafe::ct` namespace makes the safe path the default and makes
// audit easier ("grep for std::memcmp on a secret, replace with
// bsafe::ct::eq").
//
// All routines are header-only and inline so this file can be pulled
// into any project (manager, service, future tools) without changing
// link configuration. The primitives are written in plain C++ with a
// `volatile` accumulator; no compiler can legally elide the work, and
// every byte is examined regardless of the location of the first
// differing byte.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

namespace bsafe::ct {

// Compare two byte ranges in time proportional to `n`, never to the
// position of the first differing byte. Returns true iff every byte
// pair matches.
inline bool eq(const void* a, const void* b, std::size_t n) noexcept {
  const auto* pa = static_cast<const unsigned char*>(a);
  const auto* pb = static_cast<const unsigned char*>(b);
  // `volatile` blocks the compiler from short-circuiting once a non-
  // zero bit appears. `unsigned int` (not `unsigned char`) is the
  // accumulator width so XOR results never modulo-wrap when many
  // pairs differ; the historical bug in service_main was a 1-byte
  // accumulator that returned `true` for token pairs whose XOR sums
  // happened to be a multiple of 256.
  volatile unsigned int diff = 0;
  for (std::size_t i = 0; i < n; ++i) {
    diff |= static_cast<unsigned int>(pa[i] ^ pb[i]);
  }
  return diff == 0;
}

// String overload. Length is NOT a secret in our callers (API keys,
// SHA-256 hex, agent tokens, pairing-secret hashes, session IDs) so
// the length compare runs first and short-circuits. If you ever need
// to defend against a length-as-secret attacker you must pad the
// shorter string yourself before calling eq().
inline bool eq(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) return false;
  return eq(a.data(), b.data(), a.size());
}

inline bool eq(const std::string& a, const std::string& b) noexcept {
  return eq(std::string_view{a}, std::string_view{b});
}

// Zero `n` bytes at `p` in a way the optimizer cannot elide. Use
// before std::string / std::vector destructors run on plaintext
// secrets, on key material in stack buffers, and in Secret<N>'s
// destructor (below). Returns void; on failure to access the memory
// the behaviour is the same as memset (undefined; the caller must
// supply valid storage).
inline void secure_zero(void* p, std::size_t n) noexcept {
#if defined(_WIN32)
  // RtlSecureZeroMemory is the canonical Windows non-elidable zero,
  // but pulling in <windows.h> from a low-level header is heavy. The
  // inline implementation below is what the Microsoft CRT uses under
  // the hood: a volatile pointer write loop, which is the documented
  // technique for defeating both compiler elision and link-time
  // dead-store elimination.
  if (!p || n == 0) return;
  volatile unsigned char* vp = reinterpret_cast<volatile unsigned char*>(p);
  while (n--) *vp++ = 0;
#else
  if (!p || n == 0) return;
  volatile unsigned char* vp = reinterpret_cast<volatile unsigned char*>(p);
  while (n--) *vp++ = 0;
#endif
}

// Fixed-size RAII wrapper for sensitive byte material (encryption
// keys, derived hashes, raw IVs). Zeroes on destruction. Move is
// allowed (transfers ownership and zeros the source); copy is
// forbidden so two copies can't outlive the operation that needed
// them.
//
// Intentionally NOT a substitute for std::string/std::vector for
// secret text whose length is dynamic. For those, call secure_zero
// on the underlying buffer before letting the container destruct;
// reaching into a std::string's internals from a header that can't
// see the implementation is brittle. A future refactor may add a
// dynamic SecretBytes class for that case.
template <std::size_t N>
class Secret {
 public:
  Secret() noexcept { secure_zero(buf_, N); }
  ~Secret() { secure_zero(buf_, N); }

  Secret(const Secret&) = delete;
  Secret& operator=(const Secret&) = delete;

  Secret(Secret&& other) noexcept {
    std::memcpy(buf_, other.buf_, N);
    secure_zero(other.buf_, N);
  }
  Secret& operator=(Secret&& other) noexcept {
    if (this != &other) {
      std::memcpy(buf_, other.buf_, N);
      secure_zero(other.buf_, N);
    }
    return *this;
  }

  // Raw mutable access for filling (e.g. from a KDF). The pointer is
  // only valid for the lifetime of *this; do NOT store it.
  unsigned char* data() noexcept { return buf_; }
  const unsigned char* data() const noexcept { return buf_; }
  static constexpr std::size_t size() noexcept { return N; }

  bool operator==(const Secret& other) const noexcept {
    return eq(buf_, other.buf_, N);
  }
  bool operator!=(const Secret& other) const noexcept { return !(*this == other); }

 private:
  unsigned char buf_[N];
};

}  // namespace bsafe::ct
