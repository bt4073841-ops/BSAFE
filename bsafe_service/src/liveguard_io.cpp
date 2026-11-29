// Copyright (C) BSAFE Software

#include "liveguard_io.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <filesystem>
#include <string>
#include <vector>

namespace bsafe::service {

namespace fs = std::filesystem;

std::wstring LiveGuardNormalizePath(std::wstring path) {
  for (auto& c : path) {
    if (c == L'/') c = L'\\';
  }
  std::error_code ec;
  if (fs::exists(path, ec)) {
    auto c = fs::canonical(path, ec);
    if (!ec) return c.wstring();
  }
  auto w = fs::weakly_canonical(path, ec);
  if (!ec) return w.wstring();
  return path;
}

bool LiveGuardLooksLikeNamedStream(const std::wstring& path) {
  size_t i = 0;
  if (path.size() >= 4 && path.compare(0, 4, L"\\\\?\\") == 0) i = 4;
  const auto colon = path.find(L':', i);
  if (colon == std::wstring::npos) return false;
  return path.find(L':', colon + 1) != std::wstring::npos;
}

bool LiveGuardPathIsUnderDir(const std::wstring& path, const std::wstring& dir) {
  std::error_code ec1, ec2;
  const fs::path p = fs::weakly_canonical(path, ec1);
  const fs::path d = fs::weakly_canonical(dir, ec2);
  if (ec1 || ec2 || d.empty()) return false;
  std::wstring ps = p.wstring();
  std::wstring ds = d.wstring();
  for (auto& c : ps)
    if (c == L'/') c = L'\\';
  for (auto& c : ds)
    if (c == L'/') c = L'\\';
  while (!ds.empty() && (ds.back() == L'\\' || ds.back() == L'/')) ds.pop_back();
  if (ps.size() < ds.size()) return false;
  if (_wcsnicmp(ps.c_str(), ds.c_str(), ds.size()) != 0) return false;
  return ps.size() == ds.size() || ps[ds.size()] == L'\\';
}

bool LiveGuardVolumeOnline(const std::wstring& path) {
  wchar_t root[MAX_PATH] = {};
  if (!GetVolumePathNameW(path.c_str(), root, MAX_PATH)) return false;
  const DWORD attrs = GetFileAttributesW(root);
  return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool LiveGuardPathIsFile(const std::wstring& path) {
  const DWORD attrs = GetFileAttributesW(path.c_str());
  if (attrs == INVALID_FILE_ATTRIBUTES) return false;
  return (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool LiveGuardReadBytes(const std::wstring& path, std::vector<char>& out, std::string& err) {
  out.clear();
  HANDLE h = CreateFileW(path.c_str(), GENERIC_READ,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
                         nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    err = "open source failed (" + std::to_string(GetLastError()) + ")";
    return false;
  }
  LARGE_INTEGER sz{};
  if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0) {
    CloseHandle(h);
    err = "GetFileSizeEx failed";
    return false;
  }
  out.resize(static_cast<size_t>(sz.QuadPart));
  size_t got = 0;
  while (got < out.size()) {
    DWORD rd = 0;
    const DWORD chunk =
        (DWORD)((out.size() - got) < (size_t)1024 * 256 ? (out.size() - got) : (size_t)1024 * 256);
    if (!ReadFile(h, out.data() + got, chunk, &rd, nullptr)) {
      CloseHandle(h);
      out.clear();
      err = "read failed (" + std::to_string(GetLastError()) + ")";
      return false;
    }
    if (rd == 0) break;
    got += rd;
  }
  CloseHandle(h);
  out.resize(got);
  return true;
}

bool LiveGuardWriteBytes(const std::wstring& path, const void* data, std::size_t n,
                         std::string& err) {
  HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                         CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    err = "create dest failed (" + std::to_string(GetLastError()) + ")";
    return false;
  }
  const char* p = static_cast<const char*>(data);
  size_t left = n;
  BOOL ok = TRUE;
  while (ok && left > 0) {
    DWORD wr = 0;
    const DWORD chunk = (DWORD)(left < (size_t)1024 * 256 ? left : (size_t)1024 * 256);
    if (!WriteFile(h, p, chunk, &wr, nullptr) || wr == 0) {
      ok = FALSE;
      break;
    }
    p += wr;
    left -= wr;
  }
  if (ok) FlushFileBuffers(h);
  const DWORD gle = ok ? 0 : GetLastError();
  CloseHandle(h);
  if (!ok) {
    DeleteFileW(path.c_str());
    err = "write failed (" + std::to_string(gle) + ")";
    return false;
  }
  return true;
}

bool LiveGuardReadStats(const std::wstring& path, std::uint64_t& size, std::uint64_t& mtime_ft,
                        std::uint64_t* create_ft) {
  WIN32_FILE_ATTRIBUTE_DATA fad{};
  if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) return false;
  if (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return false;
  ULARGE_INTEGER sz{};
  sz.LowPart = fad.nFileSizeLow;
  sz.HighPart = fad.nFileSizeHigh;
  size = sz.QuadPart;
  ULARGE_INTEGER mt{};
  mt.LowPart = fad.ftLastWriteTime.dwLowDateTime;
  mt.HighPart = fad.ftLastWriteTime.dwHighDateTime;
  mtime_ft = mt.QuadPart;
  if (create_ft) {
    ULARGE_INTEGER ct{};
    ct.LowPart = fad.ftCreationTime.dwLowDateTime;
    ct.HighPart = fad.ftCreationTime.dwHighDateTime;
    *create_ft = ct.QuadPart;
  }
  return true;
}

bool LiveGuardSetWriteTime(const std::wstring& path, std::uint64_t mtime_ft) {
  HANDLE h = CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  FILETIME ft{};
  ft.dwLowDateTime = (DWORD)(mtime_ft & 0xFFFFFFFFull);
  ft.dwHighDateTime = (DWORD)(mtime_ft >> 32);
  const BOOL ok = SetFileTime(h, nullptr, nullptr, &ft);
  CloseHandle(h);
  return ok == TRUE;
}

std::uint64_t LiveGuardNowFileTimeUtc() {
  FILETIME ft{};
  GetSystemTimeAsFileTime(&ft);
  ULARGE_INTEGER u{};
  u.LowPart = ft.dwLowDateTime;
  u.HighPart = ft.dwHighDateTime;
  return u.QuadPart;
}

bool LiveGuardCopyFile(const std::wstring& src, const std::wstring& dst, std::uint64_t& bytes,
                       std::string& err) {
  HANDLE hSrc = CreateFileW(src.c_str(), GENERIC_READ,
                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
                            nullptr);
  if (hSrc == INVALID_HANDLE_VALUE) {
    err = "open source failed (" + std::to_string(GetLastError()) + ")";
    return false;
  }
  LARGE_INTEGER sz{};
  if (!GetFileSizeEx(hSrc, &sz)) {
    CloseHandle(hSrc);
    err = "GetFileSizeEx failed";
    return false;
  }
  bytes = (std::uint64_t)sz.QuadPart;
  HANDLE hDst = CreateFileW(dst.c_str(), GENERIC_WRITE,
                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (hDst == INVALID_HANDLE_VALUE) {
    CloseHandle(hSrc);
    err = "create dest failed (" + std::to_string(GetLastError()) + ")";
    return false;
  }
  std::vector<char> buf(1024 * 256);
  DWORD rd = 0, wr = 0;
  BOOL ok = TRUE;
  while (ok) {
    ok = ReadFile(hSrc, buf.data(), (DWORD)buf.size(), &rd, nullptr);
    if (!ok) break;
    if (rd == 0) break;
    DWORD written = 0;
    while (written < rd) {
      wr = 0;
      if (!WriteFile(hDst, buf.data() + written, rd - written, &wr, nullptr) || wr == 0) {
        ok = FALSE;
        break;
      }
      written += wr;
    }
  }
  if (ok) FlushFileBuffers(hDst);
  const DWORD gle = ok ? 0 : GetLastError();
  CloseHandle(hDst);
  CloseHandle(hSrc);
  if (!ok) {
    DeleteFileW(dst.c_str());
    err = "copy failed (" + std::to_string(gle) + ")";
    return false;
  }
  return true;
}

bool LiveGuardInstallReplacement(const std::wstring& live_path, const std::wstring& tmp_path,
                                 std::string& err) {
  if (!ReplaceFileW(live_path.c_str(), tmp_path.c_str(), nullptr, 0, nullptr, nullptr)) {
    const DWORD gle = GetLastError();
    if (!MoveFileExW(tmp_path.c_str(), live_path.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
      DeleteFileW(tmp_path.c_str());
      err = "ReplaceFile failed (" + std::to_string(gle) + "/" + std::to_string(GetLastError()) +
            ")";
      return false;
    }
  }
  DeleteFileW(tmp_path.c_str());
  return true;
}

bool LiveGuardReplaceFile(const std::wstring& live_path, const std::wstring& source_path,
                          std::string& err) {
  std::uint64_t bytes = 0;
  const std::wstring tmp = live_path + L".bsafe-lg-restore.tmp";
  DeleteFileW(tmp.c_str());
  if (!LiveGuardCopyFile(source_path, tmp, bytes, err)) {
    DeleteFileW(tmp.c_str());
    return false;
  }
  return LiveGuardInstallReplacement(live_path, tmp, err);
}

}  // namespace bsafe::service
