#include "bsafe_volume_id.h"

#include <cwctype>

std::wstring CanonicalVolumeIdForCompare(std::wstring v) {
  // trim trailing slashes
  while (!v.empty() && (v.back() == L'\\' || v.back() == L'/')) v.pop_back();

  // drive letter -> volume GUID (best effort)
  if (v.size() >= 2 && v[1] == L':') {
    std::wstring root = v.substr(0, 2) + L"\\";
    wchar_t buf[MAX_PATH] = {};
    if (GetVolumeNameForVolumeMountPointW(root.c_str(), buf, (DWORD)std::size(buf))) {
      std::wstring guidRoot = buf;
      while (!guidRoot.empty() && (guidRoot.back() == L'\\' || guidRoot.back() == L'/')) guidRoot.pop_back();
      v = guidRoot;
    } else {
      // fallback: just normalize drive letter casing and keep "C:"
      v = v.substr(0, 2);
    }
  }

  // case-fold for compare
  for (auto& ch : v) ch = (wchar_t)std::towupper((wint_t)ch);
  return v;
}

std::wstring CanonicalVolumeIdForCompareU8(const std::string& u8) {
  return CanonicalVolumeIdForCompare(widen(u8));
}

