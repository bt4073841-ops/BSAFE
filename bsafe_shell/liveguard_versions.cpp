// Copyright (C) BSAFE Software

#include "liveguard_versions.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#include <sddl.h>
#include <shlobj.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shell32.lib")

namespace bsafe::shell {

namespace fs = std::filesystem;

namespace {

constexpr wchar_t kAdsStreamName[] = L"BSAFE.LiveGuard";
// Must match LiveGuardStore::kMaxAdsCopies. Every existing slot is offered
// regardless of the per-file ads_keep retention, and the service accepts any
// of them, so the menu and the restore never disagree.
constexpr int kMaxAdsIndex = 5;
// Service truncates the SHA-256 hex digest to this many characters.
constexpr size_t kPathHashChars = 32;

std::string NarrowUtf8(const std::wstring& w) {
  if (w.empty()) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  if (n <= 0) return {};
  std::string s((size_t)n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
  return s;
}

std::wstring HexLower(const unsigned char* data, size_t n) {
  static const wchar_t* kHex = L"0123456789abcdef";
  std::wstring out;
  out.resize(n * 2);
  for (size_t i = 0; i < n; ++i) {
    out[i * 2] = kHex[(data[i] >> 4) & 0xf];
    out[i * 2 + 1] = kHex[data[i] & 0xf];
  }
  return out;
}

// Mirrors LiveGuardStore::HashLivePath: SHA-256 over the UTF-8 canonical path,
// lowercase hex, truncated to 32 characters.
std::wstring HashLivePath(const std::wstring& live_path) {
  const std::string utf8 = NarrowUtf8(live_path);
  BCRYPT_ALG_HANDLE alg = nullptr;
  if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return {};
  DWORD objLen = 0, dataLen = 0, hashLen = 0;
  std::wstring hex;
  if (BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, (PUCHAR)&objLen, sizeof(objLen), &dataLen, 0) == 0 &&
      BCryptGetProperty(alg, BCRYPT_HASH_LENGTH, (PUCHAR)&hashLen, sizeof(hashLen), &dataLen, 0) == 0) {
    std::vector<unsigned char> obj(objLen), digest(hashLen);
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptCreateHash(alg, &hash, obj.data(), objLen, nullptr, 0, 0) == 0) {
      if (BCryptHashData(hash, (PUCHAR)utf8.data(), (ULONG)utf8.size(), 0) == 0 &&
          BCryptFinishHash(hash, digest.data(), hashLen, 0) == 0) {
        hex = HexLower(digest.data(), digest.size());
      }
      BCryptDestroyHash(hash);
    }
  }
  BCryptCloseAlgorithmProvider(alg, 0);
  if (hex.size() > kPathHashChars) hex.resize(kPathHashChars);
  return hex;
}

std::wstring CurrentUserSid() {
  HANDLE token = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return {};
  DWORD needed = 0;
  GetTokenInformation(token, TokenUser, nullptr, 0, &needed);
  if (needed == 0) {
    CloseHandle(token);
    return {};
  }
  std::vector<BYTE> buf(needed);
  std::wstring out;
  if (GetTokenInformation(token, TokenUser, buf.data(), needed, &needed)) {
    LPWSTR text = nullptr;
    if (ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buf.data())->User.Sid, &text) && text) {
      out.assign(text);
      LocalFree(text);
    }
  }
  CloseHandle(token);
  return out;
}

std::wstring LiveGuardStoreRoot() {
  wchar_t buf[MAX_PATH] = {};
  if (FAILED(SHGetFolderPathW(nullptr, CSIDL_COMMON_APPDATA, nullptr, SHGFP_TYPE_CURRENT, buf))) {
    return L"C:\\ProgramData\\BSAFE\\LiveGuard";
  }
  return (fs::path(buf) / L"BSAFE" / L"LiveGuard").wstring();
}

std::wstring AdsStreamPath(const std::wstring& live_path, int index_1based) {
  if (index_1based <= 1) return live_path + L":" + kAdsStreamName;
  return live_path + L":" + kAdsStreamName + L"." + std::to_wstring(index_1based);
}

bool ReadStats(const std::wstring& path, std::uint64_t& bytes, std::uint64_t& mtime_ft,
               std::uint64_t* create_ft = nullptr) {
  WIN32_FILE_ATTRIBUTE_DATA fad{};
  if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) return false;
  ULARGE_INTEGER sz{};
  sz.LowPart = fad.nFileSizeLow;
  sz.HighPart = fad.nFileSizeHigh;
  bytes = sz.QuadPart;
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

// Reads one unsigned integer field out of the entry's meta.json. The file is
// written by the service and is a flat object, so a substring scan is enough.
bool ReadMetaU64(const std::wstring& meta_path, const char* key, std::uint64_t& out) {
  HANDLE h = CreateFileW(meta_path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                         nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  char buf[8192] = {};
  DWORD read = 0;
  const BOOL ok = ReadFile(h, buf, sizeof(buf) - 1, &read, nullptr);
  CloseHandle(h);
  if (!ok || read == 0) return false;

  const std::string body(buf, read);
  const std::string needle = std::string("\"") + key + "\":";
  const size_t at = body.find(needle);
  if (at == std::string::npos) return false;
  size_t i = at + needle.size();
  while (i < body.size() && (body[i] == ' ' || body[i] == '\t')) ++i;
  std::uint64_t value = 0;
  bool any = false;
  for (; i < body.size() && body[i] >= '0' && body[i] <= '9'; ++i) {
    value = value * 10 + (std::uint64_t)(body[i] - '0');
    any = true;
  }
  if (!any) return false;
  out = value;
  return true;
}

// Reads the "ads_mtimes":[..] array the service writes, giving the save time of
// the content in each :BSAFE.LiveGuard[.N] slot. Element 0 is slot 1.
std::vector<std::uint64_t> ReadMetaAdsMtimes(const std::wstring& meta_path) {
  std::vector<std::uint64_t> out;
  HANDLE h = CreateFileW(meta_path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                         nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return out;
  char buf[8192] = {};
  DWORD read = 0;
  const BOOL ok = ReadFile(h, buf, sizeof(buf) - 1, &read, nullptr);
  CloseHandle(h);
  if (!ok || read == 0) return out;

  const std::string body(buf, read);
  const size_t at = body.find("\"ads_mtimes\":");
  if (at == std::string::npos) return out;
  size_t i = body.find('[', at);
  if (i == std::string::npos) return out;
  for (++i; i < body.size() && body[i] != ']';) {
    if (body[i] < '0' || body[i] > '9') {
      ++i;
      continue;
    }
    std::uint64_t value = 0;
    for (; i < body.size() && body[i] >= '0' && body[i] <= '9'; ++i) {
      value = value * 10 + (std::uint64_t)(body[i] - '0');
    }
    out.push_back(value);
  }
  return out;
}

// Mirrors LiveGuardIsDifferentFile in the service: a save through ReplaceFile
// keeps the original creation time, a recreated file gets a fresh one.
bool IsDifferentFile(std::uint64_t recorded_create_ft, std::uint64_t live_create_ft) {
  if (recorded_create_ft == 0 || live_create_ft == 0) return false;
  constexpr std::uint64_t kToleranceFt = 2ull * 10'000'000ull;
  return live_create_ft > recorded_create_ft + kToleranceFt;
}

std::wstring FormatSize(std::uint64_t bytes) {
  const wchar_t* units[] = {L"B", L"KB", L"MB", L"GB", L"TB"};
  double v = (double)bytes;
  size_t u = 0;
  while (v >= 1024.0 && u + 1 < ARRAYSIZE(units)) {
    v /= 1024.0;
    ++u;
  }
  wchar_t buf[64] = {};
  if (u == 0) {
    swprintf_s(buf, L"%llu %s", (unsigned long long)bytes, units[u]);
  } else {
    swprintf_s(buf, L"%.1f %s", v, units[u]);
  }
  return buf;
}

std::wstring FormatWhen(std::uint64_t mtime_ft) {
  if (mtime_ft == 0) return L"earlier save";
  FILETIME ft{};
  ft.dwLowDateTime = (DWORD)(mtime_ft & 0xFFFFFFFFull);
  ft.dwHighDateTime = (DWORD)(mtime_ft >> 32);
  FILETIME local{};
  SYSTEMTIME st{};
  if (!FileTimeToLocalFileTime(&ft, &local) || !FileTimeToSystemTime(&local, &st)) {
    return L"earlier save";
  }
  SYSTEMTIME nowLocal{};
  GetLocalTime(&nowLocal);

  // Seconds matter: several saves inside one minute are common, and without
  // them the menu shows entries that are impossible to tell apart.
  wchar_t buf[96] = {};
  if (st.wYear == nowLocal.wYear && st.wMonth == nowLocal.wMonth && st.wDay == nowLocal.wDay) {
    swprintf_s(buf, L"Today %02u:%02u:%02u", st.wHour, st.wMinute, st.wSecond);
  } else {
    swprintf_s(buf, L"%04u-%02u-%02u %02u:%02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour,
               st.wMinute, st.wSecond);
  }
  return buf;
}

}  // namespace

std::wstring NormalizeLivePath(std::wstring path) {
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

std::vector<LiveGuardVersion> ListLiveGuardVersions(const std::wstring& live_path,
                                                    size_t max_items) {
  std::vector<LiveGuardVersion> out;
  if (live_path.empty() || max_items == 0) return out;

  const std::wstring canon = NormalizeLivePath(live_path);
  const std::wstring sid = CurrentUserSid();
  const std::wstring hash = HashLivePath(canon);
  if (sid.empty() || hash.empty()) return out;

  const fs::path entryDir = fs::path(LiveGuardStoreRoot()) / sid / hash;

  // If the file at this path was deleted and a new one created with the same
  // name, the stored versions belong to its predecessor. Offering them would
  // let a restore overwrite the new file with unrelated content. The service
  // purges the entry on its next sweep; hide it until then.
  std::uint64_t recordedCreate = 0, liveSize = 0, liveMtime = 0, liveCreate = 0;
  if (ReadMetaU64((entryDir / L"meta.json").wstring(), "create_time_ft", recordedCreate) &&
      ReadStats(canon, liveSize, liveMtime, &liveCreate) &&
      IsDifferentFile(recordedCreate, liveCreate)) {
    return out;
  }

  // Every stream reports the live file's write time, so the saved-at time comes
  // from meta.json. Copies written before that was recorded have no time.
  const std::vector<std::uint64_t> adsMtimes =
      ReadMetaAdsMtimes((entryDir / L"meta.json").wstring());

  for (int i = 1; i <= kMaxAdsIndex && out.size() < max_items; ++i) {
    LiveGuardVersion v;
    v.kind = L"ads";
    v.index = i;
    std::uint64_t streamMtime = 0;
    if (!ReadStats(AdsStreamPath(canon, i), v.bytes, streamMtime)) continue;
    v.mtime_ft = (size_t)i <= adsMtimes.size() ? adsMtimes[(size_t)i - 1] : 0;
    out.push_back(std::move(v));
  }
  return out;
}

std::wstring DescribeVersion(const LiveGuardVersion& v) {
  return FormatWhen(v.mtime_ft) + L"  (" + FormatSize(v.bytes) + L")";
}

}  // namespace bsafe::shell
