// Copyright (C) BSAFE Software
//
// See registry_settings.h for design notes.

#include "registry_settings.h"

#include <algorithm>
#include <cctype>

namespace bsafe::service::registry {

namespace {

// Local UTF-8 <-> UTF-16 helpers. Inlined here (rather than reaching into
// service_main.cpp's narrow_utf8 / widen_utf8) so this module has no
// link-time dependency on the main translation unit. Future cleanup can
// promote these to a shared string_utils module.
std::string narrow_utf8_local(const std::wstring& w) {
  if (w.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                              nullptr, 0, nullptr, nullptr);
  if (n <= 0) return {};
  std::string s(static_cast<size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                      s.data(), n, nullptr, nullptr);
  return s;
}

std::wstring widen_utf8_local(const std::string& s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                              nullptr, 0);
  if (n <= 0) return {};
  std::wstring w(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                      w.data(), n);
  return w;
}

}  // namespace

std::string GetString(HKEY root,
                      const wchar_t* path,
                      const wchar_t* name,
                      const std::string& fallback) {
  HKEY h = nullptr;
  if (RegOpenKeyExW(root, path, 0, KEY_READ, &h) != ERROR_SUCCESS) return fallback;
  wchar_t buf[1024] = {};
  DWORD type = 0, cb = sizeof(buf);
  std::string out = fallback;
  if (RegQueryValueExW(h, name, nullptr, &type, reinterpret_cast<BYTE*>(buf), &cb) == ERROR_SUCCESS &&
      (type == REG_SZ || type == REG_EXPAND_SZ)) {
    out = narrow_utf8_local(std::wstring(buf));
  }
  RegCloseKey(h);
  return out;
}

int GetDword(HKEY root, const wchar_t* path, const wchar_t* name, int fallback) {
  HKEY h = nullptr;
  if (RegOpenKeyExW(root, path, 0, KEY_READ, &h) != ERROR_SUCCESS) return fallback;
  DWORD val = 0, type = 0, cb = sizeof(val);
  int out = fallback;
  if (RegQueryValueExW(h, name, nullptr, &type, reinterpret_cast<BYTE*>(&val), &cb) == ERROR_SUCCESS &&
      type == REG_DWORD) {
    out = static_cast<int>(val);
  }
  RegCloseKey(h);
  return out;
}

int GetIntFromString(HKEY root, const wchar_t* path, const wchar_t* name, int fallback) {
  std::string s = GetString(root, path, name, "");
  if (s.empty()) return fallback;
  try {
    return std::stoi(s);
  } catch (...) {
    return fallback;
  }
}

bool SetString(HKEY root,
               const wchar_t* path,
               const wchar_t* name,
               const std::string& value) {
  HKEY h = nullptr;
  if (RegCreateKeyExW(root, path, 0, nullptr, REG_OPTION_NON_VOLATILE,
                      KEY_WRITE, nullptr, &h, nullptr) != ERROR_SUCCESS) {
    return false;
  }
  std::wstring w = widen_utf8_local(value);
  const bool ok = RegSetValueExW(h, name, 0, REG_SZ,
                                 reinterpret_cast<const BYTE*>(w.c_str()),
                                 static_cast<DWORD>((w.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
  RegCloseKey(h);
  return ok;
}

bool DeleteValue(HKEY root, const wchar_t* path, const wchar_t* name) {
  HKEY h = nullptr;
  if (RegOpenKeyExW(root, path, 0, KEY_SET_VALUE, &h) != ERROR_SUCCESS) return false;
  RegDeleteValueW(h, name);
  RegCloseKey(h);
  return true;
}

bool ParseBool(const std::string& v, bool fallback) {
  if (v.empty()) return fallback;
  std::string x = v;
  std::transform(x.begin(), x.end(), x.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return !(x == "0" || x == "false" || x == "no" || x == "off");
}

}  // namespace bsafe::service::registry
