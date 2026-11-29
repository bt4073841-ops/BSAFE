// Copyright (C) BSAFE Software
//
// See registry_secret.h for design notes.

#include "registry_secret.h"

#include <dpapi.h>
#include <wincrypt.h>

#include <cstring>
#include <vector>

#pragma comment(lib, "crypt32.lib")

namespace bsafe::service::secret {

namespace {

// Distinct DPAPI entropy from the existing settings credential blob
// ("BSAFE_Cred_DPAPI_v1") and the existing machine-id descriptor
// ("bsafe-machine-id"). This prevents accidental cross-decryption if
// a future maintainer copies bytes between the three stores. The
// suffix _v1 leaves headroom to rotate without breaking existing
// blobs (a future migration would chain through the v1 entropy on
// read while writing under v2).
constexpr unsigned char kEntropy[] = "BSAFE_RegistrySecret_DPAPI_v1";
constexpr DWORD kEntropyLen = sizeof(kEntropy) - 1;  // exclude NUL

constexpr wchar_t kEncSuffix[] = L"Enc";

// Securely wipe a std::string's buffer. .clear() / .resize(0) do not
// scrub the underlying allocation, and short-string-optimisation
// can leave secret bytes in the stack-resident inline buffer. We use
// SecureZeroMemory on data() so the compiler cannot elide the write,
// then shrink.
void wipe(std::string& s) {
  if (!s.empty()) {
    SecureZeroMemory(&s[0], s.size());
  }
  s.clear();
  s.shrink_to_fit();
}

std::wstring widen(const std::string& s) {
  if (s.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(),
                                    static_cast<int>(s.size()),
                                    nullptr, 0);
  if (n <= 0) return {};
  std::wstring w(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                      w.data(), n);
  return w;
}

std::string narrow(const std::wstring& w) {
  if (w.empty()) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(),
                                    static_cast<int>(w.size()),
                                    nullptr, 0, nullptr, nullptr);
  if (n <= 0) return {};
  std::string s(static_cast<size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                      s.data(), n, nullptr, nullptr);
  return s;
}

std::wstring enc_name(const wchar_t* name) {
  std::wstring s(name);
  s += kEncSuffix;
  return s;
}

// Read the legacy plaintext REG_SZ value. Returns true if a value
// was read; out is the UTF-8 decoded plaintext (also empty if value
// was empty).
bool read_legacy_plaintext(HKEY key, const wchar_t* name, std::string& out) {
  out.clear();
  DWORD type = 0;
  DWORD cb = 0;
  // First query the size so we can handle values up to ~4KB without
  // a stack-fixed buffer that would silently truncate. The historical
  // GetString cap was 1023 wide chars; we honour that bound here as a
  // sanity ceiling against pathological values planted by an attacker
  // (~8 KB raw).
  LONG r = RegQueryValueExW(key, name, nullptr, &type, nullptr, &cb);
  if (r != ERROR_SUCCESS) return false;
  if (type != REG_SZ && type != REG_EXPAND_SZ) return false;
  if (cb == 0 || cb > 16384) return false;
  std::vector<wchar_t> buf((cb / sizeof(wchar_t)) + 1, L'\0');
  DWORD cb2 = cb;
  r = RegQueryValueExW(key, name, nullptr, &type,
                       reinterpret_cast<BYTE*>(buf.data()), &cb2);
  if (r != ERROR_SUCCESS) return false;
  // Trim at NUL (REG_SZ values are NUL-terminated; some callers
  // store the value without a trailing NUL which we still accept).
  size_t len = wcsnlen(buf.data(), buf.size());
  std::wstring w(buf.data(), len);
  out = narrow(w);
  // Best-effort scrub of the scratch buffer; the registry call
  // copied secret bytes into it.
  SecureZeroMemory(buf.data(), buf.size() * sizeof(wchar_t));
  return true;
}

// Read the protected REG_BINARY value. Returns true if the value
// exists and decrypted; out is the plaintext.
bool read_protected_value(HKEY key, const wchar_t* name, std::string& out) {
  out.clear();
  DWORD type = 0;
  DWORD cb = 0;
  LONG r = RegQueryValueExW(key, name, nullptr, &type, nullptr, &cb);
  if (r != ERROR_SUCCESS) return false;
  if (type != REG_BINARY) return false;
  // DPAPI ciphertext is typically a few hundred bytes; cap at 64 KB
  // so a corrupted huge value cannot allocate gigabytes of RAM.
  if (cb == 0 || cb > 65536) return false;
  std::string ciphertext(cb, '\0');
  DWORD cb2 = cb;
  r = RegQueryValueExW(key, name, nullptr, &type,
                       reinterpret_cast<BYTE*>(&ciphertext[0]), &cb2);
  if (r != ERROR_SUCCESS) {
    wipe(ciphertext);
    return false;
  }
  std::string plaintext;
  const bool ok = UnprotectSecret(ciphertext, plaintext);
  wipe(ciphertext);
  if (!ok) {
    wipe(plaintext);
    return false;
  }
  out.swap(plaintext);
  return true;
}

// Write the protected REG_BINARY value (computed from `value`).
bool write_protected_value(HKEY key, const wchar_t* name,
                           const std::string& value) {
  std::string ciphertext;
  if (!ProtectSecret(value, ciphertext)) return false;
  // RegSetValueExW with cbData==0 is legal but Windows stores it as
  // a zero-length value; we never emit that because ProtectSecret
  // always produces at least a DPAPI header.
  const LONG r =
      RegSetValueExW(key, name, 0, REG_BINARY,
                     reinterpret_cast<const BYTE*>(ciphertext.data()),
                     static_cast<DWORD>(ciphertext.size()));
  wipe(ciphertext);
  return r == ERROR_SUCCESS;
}

bool open_existing(HKEY root, const wchar_t* path, REGSAM access, HKEY& out) {
  return RegOpenKeyExW(root, path, 0, access, &out) == ERROR_SUCCESS;
}

bool create_or_open(HKEY root, const wchar_t* path, REGSAM access, HKEY& out) {
  DWORD dispo = 0;
  return RegCreateKeyExW(root, path, 0, nullptr, REG_OPTION_NON_VOLATILE,
                         access, nullptr, &out, &dispo) == ERROR_SUCCESS;
}

}  // namespace

bool ProtectSecret(const std::string& plaintext, std::string& out_ciphertext) {
  out_ciphertext.clear();
  DATA_BLOB in{};
  in.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(plaintext.data()));
  in.cbData = static_cast<DWORD>(plaintext.size());
  DATA_BLOB entropy{};
  entropy.pbData = const_cast<BYTE*>(kEntropy);
  entropy.cbData = kEntropyLen;
  DATA_BLOB out{};
  // L"BSAFE" is the human-readable descriptor surfaced by
  // CryptUnprotectData; we keep it stable so future audits can grep
  // for "BSAFE" descriptors in protected blobs.
  if (!CryptProtectData(&in, L"BSAFE", &entropy, nullptr, nullptr,
                        CRYPTPROTECT_LOCAL_MACHINE, &out)) {
    return false;
  }
  out_ciphertext.assign(reinterpret_cast<char*>(out.pbData), out.cbData);
  SecureZeroMemory(out.pbData, out.cbData);
  LocalFree(out.pbData);
  return true;
}

bool UnprotectSecret(const std::string& ciphertext, std::string& out_plaintext) {
  out_plaintext.clear();
  if (ciphertext.empty()) return false;
  DATA_BLOB in{};
  in.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(ciphertext.data()));
  in.cbData = static_cast<DWORD>(ciphertext.size());
  DATA_BLOB entropy{};
  entropy.pbData = const_cast<BYTE*>(kEntropy);
  entropy.cbData = kEntropyLen;
  DATA_BLOB out{};
  if (!CryptUnprotectData(&in, nullptr, &entropy, nullptr, nullptr,
                          CRYPTPROTECT_LOCAL_MACHINE, &out)) {
    return false;
  }
  out_plaintext.assign(reinterpret_cast<char*>(out.pbData), out.cbData);
  SecureZeroMemory(out.pbData, out.cbData);
  LocalFree(out.pbData);
  return true;
}

std::string ReadProtectedString(HKEY root,
                                const wchar_t* path,
                                const wchar_t* name,
                                const std::string& fallback) {
  HKEY h = nullptr;
  if (!open_existing(root, path, KEY_READ | KEY_WRITE, h)) {
    // The key may simply not exist yet, or we may not have write
    // access (which is fine for an unprivileged process reading the
    // value). Try read-only as a second attempt; if even that fails
    // the value is simply absent.
    HKEY ro = nullptr;
    if (!open_existing(root, path, KEY_READ, ro)) {
      return fallback;
    }
    std::string out;
    const std::wstring enc = enc_name(name);
    if (read_protected_value(ro, enc.c_str(), out)) {
      RegCloseKey(ro);
      return out;
    }
    // Last chance: legacy plaintext, but we cannot upgrade without
    // write access. Returning the value is still correct; the upgrade
    // happens the next time a privileged caller reads.
    if (read_legacy_plaintext(ro, name, out)) {
      RegCloseKey(ro);
      return out;
    }
    RegCloseKey(ro);
    return fallback;
  }

  std::string out;
  const std::wstring enc = enc_name(name);

  // 1. Prefer the protected variant.
  if (read_protected_value(h, enc.c_str(), out)) {
    // If the legacy plaintext also exists (e.g. someone re-seeded
    // via the WiX MSI after the upgrade), wipe it. We deliberately
    // do this even on a clean read so the registry never carries
    // both variants for more than one read cycle.
    RegDeleteValueW(h, name);
    RegCloseKey(h);
    return out;
  }

  // 2. Legacy plaintext. Read it, opportunistically upgrade.
  std::string legacy;
  if (read_legacy_plaintext(h, name, legacy)) {
    // Upgrade: write the protected variant, then delete legacy.
    // We tolerate a failure in either step; the next read will
    // notice and retry. This is idempotent and crash-safe.
    if (!legacy.empty()) {
      if (write_protected_value(h, enc.c_str(), legacy)) {
        RegDeleteValueW(h, name);
      }
    } else {
      // Empty legacy value is treated as "delete" (matches the
      // documented WriteProtectedString contract for empty input).
      RegDeleteValueW(h, name);
    }
    out.swap(legacy);
    wipe(legacy);
    RegCloseKey(h);
    return out;
  }

  RegCloseKey(h);
  return fallback;
}

bool WriteProtectedString(HKEY root,
                          const wchar_t* path,
                          const wchar_t* name,
                          const std::string& value) {
  if (value.empty()) {
    return DeleteProtectedString(root, path, name);
  }

  HKEY h = nullptr;
  if (!create_or_open(root, path, KEY_READ | KEY_WRITE, h)) return false;

  const std::wstring enc = enc_name(name);
  const bool ok = write_protected_value(h, enc.c_str(), value);

  if (ok) {
    // Best-effort scrub of any legacy plaintext value left over from
    // a pre-migration install or downgrade. We tolerate the missing
    // case (ERROR_FILE_NOT_FOUND); any other failure here is rare
    // and worth surfacing to the caller because it means the legacy
    // value would otherwise leak.
    LONG dr = RegDeleteValueW(h, name);
    if (dr != ERROR_SUCCESS && dr != ERROR_FILE_NOT_FOUND) {
      RegCloseKey(h);
      return false;
    }
  }

  RegCloseKey(h);
  return ok;
}

bool DeleteProtectedString(HKEY root,
                           const wchar_t* path,
                           const wchar_t* name) {
  HKEY h = nullptr;
  // If the key does not exist there is nothing to delete; report
  // success so callers can use this as idempotent cleanup.
  if (!open_existing(root, path, KEY_SET_VALUE, h)) return true;
  const std::wstring enc = enc_name(name);
  LONG dr1 = RegDeleteValueW(h, enc.c_str());
  LONG dr2 = RegDeleteValueW(h, name);
  RegCloseKey(h);
  const bool ok1 = (dr1 == ERROR_SUCCESS || dr1 == ERROR_FILE_NOT_FOUND);
  const bool ok2 = (dr2 == ERROR_SUCCESS || dr2 == ERROR_FILE_NOT_FOUND);
  return ok1 && ok2;
}

}  // namespace bsafe::service::secret
