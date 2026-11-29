#pragma once
// BENDOC smaller things: binary copy of the manager's /static/images/
// assets. They live as RT_RCDATA in bsafe_manager.rc and we load them
// on demand via the Win32 resource API; the lookup is identical in
// shape to get_embedded_static() in embedded_static.h so callers do
// not care whether the asset came from a raw-string literal or an
// embedded resource.
//
// Why this exists:
//   * embedded_static.h used to inline binaries as hex byte arrays.
//     That generator output was ~8 MB because each byte cost five
//     characters ("0xNN,") so the build kept rewriting an 8 MB
//     header any time anyone touched the static/ tree. Moving binary
//     content to RT_RCDATA keeps the on-disk and on-wire sizes
//     identical and stops the recompile cascade.
//   * Text assets stay in embedded_static.h because they are small,
//     they compile fast as raw-string literals, and serving them via
//     LoadResource would add a runtime copy + string construction for
//     no win.
//
// To add a new binary asset:
//   1. #define a new IDR_* in bsafe_manager.rc and add a RCDATA line.
//   2. Add a matching #define here (must match the rc value).
//   3. Add a "<url-key>" -> id row in id_for_key() below.
//   4. The HTTP static dispatcher in src/main.cpp (search for
//      "get_embedded_static(key)") already calls
//      load_embedded_binary() after the text lookup misses; no
//      changes there needed.

#include <string>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace bsafe::manager {

// Keep this list in sync with the #defines at the top of
// bsafe_manager.rc. The function returns 0 for "not a binary asset
// we know about" so the caller can cleanly fall through to the
// 404 path.
inline int embedded_binary_id_for_key(const std::string& key) {
  if (key == "images/banner-main.png") return 201;
  if (key == "images/hero-bg-tile.jpg") return 202;
  return 0;
}

// Returns the resource bytes copied into a std::string, or an empty
// string if the resource is missing / unmapped. The Win32 resource
// API gives us a pointer into the mapped image; we copy into a
// std::string so the lifetime stays simple for callers that already
// own a std::string buffer for the file body.
inline std::string load_embedded_binary(const std::string& key) {
  const int id = embedded_binary_id_for_key(key);
  if (id == 0) return {};

  const HMODULE mod = ::GetModuleHandleW(nullptr);
  const HRSRC res = ::FindResourceW(mod, MAKEINTRESOURCEW(id), RT_RCDATA);
  if (res == nullptr) return {};

  const HGLOBAL mem = ::LoadResource(mod, res);
  if (mem == nullptr) return {};

  const DWORD size = ::SizeofResource(mod, res);
  if (size == 0) return {};

  const LPVOID p = ::LockResource(mem);
  if (p == nullptr) return {};

  return std::string(static_cast<const char*>(p), static_cast<size_t>(size));
}

}  // namespace bsafe::manager
