// Copyright (C) BSAFE Software

#include "recover_path_map.h"

#include "recover_authz.h"

#include <windows.h>

namespace bsafe::service {

namespace {

std::wstring StripTrailingSlash(std::wstring p) {
  while (p.size() > 1 && (p.back() == L'\\' || p.back() == L'/')) {
    if (p.size() == 3 && p[1] == L':') break;
    p.pop_back();
  }
  return p;
}

wchar_t ToUpperAscii(wchar_t c) {
  if (c >= L'a' && c <= L'z') return static_cast<wchar_t>(c - L'a' + L'A');
  return c;
}

bool StartsWithIgnoreCase(const std::wstring& s, const std::wstring& prefix) {
  if (s.size() < prefix.size()) return false;
  for (size_t i = 0; i < prefix.size(); ++i) {
    if (ToUpperAscii(s[i]) != ToUpperAscii(prefix[i])) return false;
  }
  return true;
}

}  // namespace

RecoverMappedPath MapLivePathToSnapshotAddress(const std::wstring& live_path) {
  RecoverMappedPath out;
  const auto canon = CanonicalizeLivePath(live_path);
  if (!canon.allowed) {
    out.error_code = canon.error_code;
    out.message = canon.message;
    return out;
  }
  out.canonical_live = canon.canonical_path;

  wchar_t volume_path[MAX_PATH] = {};
  if (!GetVolumePathNameW(out.canonical_live.c_str(), volume_path, MAX_PATH)) {
    out.error_code = "error.recover.path_invalid";
    out.message = "GetVolumePathNameW failed (" + std::to_string(GetLastError()) + ")";
    return out;
  }
  out.volume_root = StripTrailingSlash(volume_path);
  if (!out.volume_root.empty() && out.volume_root.back() != L'\\') {
    out.volume_root.push_back(L'\\');
  }

  wchar_t guid[MAX_PATH] = {};
  if (GetVolumeNameForVolumeMountPointW(out.volume_root.c_str(), guid, MAX_PATH)) {
    out.volume_guid_path = guid;
  }

  if (out.volume_root.size() >= 2 && out.volume_root[1] == L':') {
    wchar_t letter = out.volume_root[0];
    if (letter >= L'a' && letter <= L'z') letter = static_cast<wchar_t>(letter - L'a' + L'A');
    out.drive_letter.assign(1, letter);
  }

  // Relative path under volume root → NTFS style with leading backslash.
  std::wstring rel;
  const std::wstring& live = out.canonical_live;
  if (StartsWithIgnoreCase(live, out.volume_root)) {
    rel = live.substr(out.volume_root.size());
  } else {
    // Fallback: strip "X:"
    if (live.size() >= 2 && live[1] == L':') {
      rel = live.substr(2);
      while (!rel.empty() && (rel[0] == L'\\' || rel[0] == L'/')) rel.erase(rel.begin());
    } else {
      out.error_code = "error.recover.path_invalid";
      out.message = "path is not under its volume root";
      return out;
    }
  }
  for (auto& c : rel) {
    if (c == L'/') c = L'\\';
  }
  out.ntfs_path = L"\\" + rel;
  // Root of volume → "\"
  if (rel.empty()) out.ntfs_path = L"\\";

  out.ok = true;
  out.message = "ok";
  return out;
}

}  // namespace bsafe::service
