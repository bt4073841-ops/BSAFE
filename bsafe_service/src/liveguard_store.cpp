// Copyright (C) BSAFE Software

#include "liveguard_store.h"
#include "liveguard_io.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <aclapi.h>
#include <bcrypt.h>
#include <sddl.h>
#include <shlobj.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <vector>

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")

namespace bsafe::service {

namespace fs = std::filesystem;

namespace {

std::wstring WidenUtf8(const std::string& s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
  if (n <= 0) return {};
  std::wstring w(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
  return w;
}

std::string NarrowUtf8(const std::wstring& w) {
  if (w.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  if (n <= 0) return {};
  std::string s(n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
  return s;
}

std::wstring DefaultProgramDataLiveGuard() {
  wchar_t buf[MAX_PATH] = {};
  if (FAILED(SHGetFolderPathW(nullptr, CSIDL_COMMON_APPDATA, nullptr, SHGFP_TYPE_CURRENT, buf))) {
    return L"C:\\ProgramData\\BSAFE\\LiveGuard";
  }
  return fs::path(buf) / L"BSAFE" / L"LiveGuard";
}

std::string HexLower(const unsigned char* data, size_t n) {
  static const char* kHex = "0123456789abcdef";
  std::string out;
  out.resize(n * 2);
  for (size_t i = 0; i < n; ++i) {
    out[i * 2] = kHex[(data[i] >> 4) & 0xf];
    out[i * 2 + 1] = kHex[data[i] & 0xf];
  }
  return out;
}

bool WriteTextFile(const fs::path& p, const std::string& body, std::string& err) {
  std::error_code ec;
  fs::create_directories(p.parent_path(), ec);
  std::ofstream out(p, std::ios::binary | std::ios::trunc);
  if (!out) {
    err = "cannot write meta";
    return false;
  }
  out.write(body.data(), (std::streamsize)body.size());
  return true;
}

bool ReadTextFile(const fs::path& p, std::string& body, std::string& err) {
  std::ifstream in(p, std::ios::binary);
  if (!in) {
    err = "meta missing";
    return false;
  }
  body.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  return true;
}

std::string JsonEscape(const std::string& s) {
  std::string o;
  o.reserve(s.size() + 8);
  for (unsigned char c : s) {
    if (c == '\\' || c == '"') {
      o.push_back('\\');
      o.push_back((char)c);
    } else if (c < 0x20) {
      char buf[8];
      snprintf(buf, sizeof(buf), "\\u%04x", c);
      o += buf;
    } else {
      o.push_back((char)c);
    }
  }
  return o;
}

bool JsonGetString(const std::string& json, const char* key, std::string& out) {
  const std::string needle = std::string("\"") + key + "\":\"";
  auto pos = json.find(needle);
  if (pos == std::string::npos) return false;
  pos += needle.size();
  std::string val;
  for (size_t i = pos; i < json.size(); ++i) {
    if (json[i] == '\\' && i + 1 < json.size()) {
      val.push_back(json[i + 1]);
      ++i;
      continue;
    }
    if (json[i] == '"') break;
    val.push_back(json[i]);
  }
  out = val;
  return true;
}

bool JsonGetU64(const std::string& json, const char* key, std::uint64_t& out) {
  const std::string needle = std::string("\"") + key + "\":";
  auto pos = json.find(needle);
  if (pos == std::string::npos) return false;
  pos += needle.size();
  while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t')) ++pos;
  char* end = nullptr;
  unsigned long long v = strtoull(json.c_str() + pos, &end, 10);
  if (end == json.c_str() + pos) return false;
  out = (std::uint64_t)v;
  return true;
}

bool JsonGetInt(const std::string& json, const char* key, int& out) {
  const std::string needle = std::string("\"") + key + "\":";
  auto pos = json.find(needle);
  if (pos == std::string::npos) return false;
  pos += needle.size();
  while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t')) ++pos;
  bool neg = false;
  if (pos < json.size() && json[pos] == '-') {
    neg = true;
    ++pos;
  }
  if (pos >= json.size() || json[pos] < '0' || json[pos] > '9') return false;
  long long v = 0;
  for (; pos < json.size() && json[pos] >= '0' && json[pos] <= '9'; ++pos) {
    v = v * 10 + (json[pos] - '0');
  }
  out = (int)(neg ? -v : v);
  return true;
}

// Reads a flat array of unsigned integers, e.g. "ads_mtimes":[131,132].
bool JsonGetU64Array(const std::string& json, const char* key, std::vector<std::uint64_t>& out) {
  out.clear();
  const std::string needle = std::string("\"") + key + "\":";
  auto pos = json.find(needle);
  if (pos == std::string::npos) return false;
  pos += needle.size();
  while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t')) ++pos;
  if (pos >= json.size() || json[pos] != '[') return false;
  ++pos;
  while (pos < json.size() && json[pos] != ']') {
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == ',')) ++pos;
    if (pos >= json.size() || json[pos] == ']') break;
    if (json[pos] < '0' || json[pos] > '9') return false;
    char* end = nullptr;
    unsigned long long v = strtoull(json.c_str() + pos, &end, 10);
    if (end == json.c_str() + pos) return false;
    out.push_back((std::uint64_t)v);
    pos = (size_t)(end - json.c_str());
  }
  return true;
}

bool JsonGetBool(const std::string& json, const char* key, bool& out) {
  const std::string needle = std::string("\"") + key + "\":";
  auto pos = json.find(needle);
  if (pos == std::string::npos) return false;
  pos += needle.size();
  while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t')) ++pos;
  if (json.compare(pos, 4, "true") == 0) {
    out = true;
    return true;
  }
  if (json.compare(pos, 5, "false") == 0) {
    out = false;
    return true;
  }
  return false;
}

bool IsLegacyVersionFileName(const std::wstring& name) {
  const fs::path p(name);
  const std::wstring stem = p.stem().wstring();
  const std::wstring ext = p.extension().wstring();
  if (stem.size() != 4 || stem[0] != L'v') return false;
  if (ext != L".bsb" && ext != L".bin") return false;
  for (int i = 1; i < 4; ++i) {
    if (stem[i] < L'0' || stem[i] > L'9') return false;
  }
  return true;
}

std::uint64_t FileSizeOrZero(const fs::path& p) {
  std::error_code ec;
  if (!fs::exists(p, ec) || ec) return 0;
  auto sz = fs::file_size(p, ec);
  return ec ? 0 : (std::uint64_t)sz;
}

void ApplyProtectedDacl(const std::wstring& path, EXPLICIT_ACCESSW* ea, ULONG n) {
  PACL acl = nullptr;
  if (SetEntriesInAclW(n, ea, nullptr, &acl) != ERROR_SUCCESS || !acl) return;
  SetNamedSecurityInfoW(const_cast<wchar_t*>(path.c_str()), SE_FILE_OBJECT,
                        DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr,
                        nullptr, acl, nullptr);
  LocalFree(acl);
}

void InitFullAccess(EXPLICIT_ACCESSW& ea, PSID sid) {
  ea = {};
  ea.grfAccessPermissions = GENERIC_ALL;
  ea.grfAccessMode = SET_ACCESS;
  ea.grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
  ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
  ea.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
  ea.Trustee.ptstrName = (LPWSTR)sid;
}

}  // namespace

LiveGuardStore::LiveGuardStore(LiveGuardPolicy policy) : policy_(std::move(policy)) {}

void LiveGuardStore::SetPolicy(LiveGuardPolicy policy) { policy_ = std::move(policy); }

std::wstring LiveGuardStore::Root() const {
  if (!policy_.store_root_override.empty()) return policy_.store_root_override;
  return DefaultProgramDataLiveGuard();
}

std::wstring LiveGuardStore::SidDir(const std::string& owner_sid) const {
  return (fs::path(Root()) / WidenUtf8(owner_sid)).wstring();
}

std::wstring LiveGuardStore::EntryDir(const std::string& owner_sid,
                                      const std::string& path_hash) const {
  return (fs::path(SidDir(owner_sid)) / WidenUtf8(path_hash)).wstring();
}

std::string LiveGuardStore::HashLivePath(const std::wstring& live_path) {
  std::string utf8 = NarrowUtf8(live_path);
  BCRYPT_ALG_HANDLE alg = nullptr;
  BCRYPT_HASH_HANDLE hash = nullptr;
  std::string hex;
  DWORD objLen = 0, dataLen = 0, hashLen = 0;
  if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return {};
  if (BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, (PUCHAR)&objLen, sizeof(objLen), &dataLen, 0) !=
      0) {
    BCryptCloseAlgorithmProvider(alg, 0);
    return {};
  }
  if (BCryptGetProperty(alg, BCRYPT_HASH_LENGTH, (PUCHAR)&hashLen, sizeof(hashLen), &dataLen, 0) !=
      0) {
    BCryptCloseAlgorithmProvider(alg, 0);
    return {};
  }
  std::vector<unsigned char> obj(objLen), digest(hashLen);
  if (BCryptCreateHash(alg, &hash, obj.data(), objLen, nullptr, 0, 0) != 0) {
    BCryptCloseAlgorithmProvider(alg, 0);
    return {};
  }
  if (BCryptHashData(hash, (PUCHAR)utf8.data(), (ULONG)utf8.size(), 0) != 0 ||
      BCryptFinishHash(hash, digest.data(), hashLen, 0) != 0) {
    BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(alg, 0);
    return {};
  }
  BCryptDestroyHash(hash);
  BCryptCloseAlgorithmProvider(alg, 0);
  hex = HexLower(digest.data(), digest.size());
  if (hex.size() > 32) hex.resize(32);
  return hex;
}

bool LiveGuardStore::IsSafeOwnerSid(const std::string& owner_sid) {
  if (owner_sid.empty() || owner_sid.size() > 256) return false;
  if (owner_sid.find("..") != std::string::npos) return false;
  if (owner_sid[0] != 'S' && owner_sid[0] != 's') return false;
  for (unsigned char c : owner_sid) {
    if (c == '/' || c == '\\' || c == ':' || c < 32) return false;
    const bool ok = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                    c == '-' || c == '_';
    if (!ok) return false;
  }
  return true;
}

bool LiveGuardStore::IsSafePathHash(const std::string& path_hash) {
  if (path_hash.empty() || path_hash.size() > 64) return false;
  for (unsigned char c : path_hash) {
    const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    if (!ok) return false;
  }
  return true;
}

const wchar_t* LiveGuardStore::AdsStreamName() { return L"BSAFE.LiveGuard"; }

std::wstring LiveGuardStore::AdsStreamPath(const std::wstring& live_path, int index_1based) {
  if (live_path.empty() || index_1based < 1) return {};
  if (index_1based == 1) return live_path + L":" + AdsStreamName();
  return live_path + L":" + AdsStreamName() + L"." + std::to_wstring(index_1based);
}

bool LiveGuardStore::VolumeSupportsNamedStreams(const std::wstring& live_path) {
  if (live_path.empty()) return false;
  wchar_t root[MAX_PATH] = {};
  if (!GetVolumePathNameW(live_path.c_str(), root, MAX_PATH)) return false;
  DWORD flags = 0;
  if (!GetVolumeInformationW(root, nullptr, 0, nullptr, nullptr, &flags, nullptr, 0)) return false;
  return (flags & FILE_NAMED_STREAMS) != 0;
}

std::wstring LiveGuardStore::ScratchPath(const std::string& owner_sid,
                                         const std::string& path_hash) const {
  return (fs::path(EntryDir(owner_sid, path_hash)) / L"scratch.bsb").wstring();
}

std::wstring LiveGuardStore::PendingPath(const std::string& owner_sid,
                                         const std::string& path_hash) const {
  return (fs::path(EntryDir(owner_sid, path_hash)) / L"pending.bsb").wstring();
}

bool LiveGuardStore::ScratchExists(const std::string& owner_sid,
                                   const std::string& path_hash) const {
  return LiveGuardPathIsFile(ScratchPath(owner_sid, path_hash));
}

bool LiveGuardStore::PendingExists(const std::string& owner_sid,
                                   const std::string& path_hash) const {
  return LiveGuardPathIsFile(PendingPath(owner_sid, path_hash));
}

bool LiveGuardStore::CopyAdsStreams(const std::wstring& from_live, const std::wstring& to_live) {
  if (from_live.empty() || to_live.empty() || from_live == to_live) return true;
  if (!VolumeSupportsNamedStreams(from_live) || !VolumeSupportsNamedStreams(to_live)) return true;

  std::uint64_t toSize = 0, toMtime = 0;
  const bool restoreMtime = LiveGuardReadStats(to_live, toSize, toMtime) && toMtime != 0;

  bool ok = true;
  for (int i = 1; i <= kMaxAdsCopies; ++i) {
    const std::wstring src = AdsStreamPath(from_live, i);
    const std::wstring dst = AdsStreamPath(to_live, i);
    if (!LiveGuardPathIsFile(src)) {
      DeleteFileW(dst.c_str());
      continue;
    }
    std::string err;
    std::uint64_t bytes = 0;
    if (!LiveGuardCopyFile(src, dst, bytes, err)) {
      ok = false;
      DeleteFileW(dst.c_str());
    }
  }
  DeleteFileW((to_live + L":" + AdsStreamName() + L".tmp").c_str());
  if (restoreMtime) LiveGuardSetWriteTime(to_live, toMtime);
  return ok;
}

bool LiveGuardStore::EnsureEntryDir(const std::string& owner_sid, const std::string& path_hash,
                                    std::string& err) const {
  if (!EnsureSidTree(owner_sid, err)) return false;
  std::error_code ec;
  fs::create_directories(EntryDir(owner_sid, path_hash), ec);
  if (ec) {
    err = "create entry dir failed";
    return false;
  }
  return true;
}

bool LiveGuardStore::CopyLiveToEntryFile(const std::string& owner_sid, const std::string& path_hash,
                                         const wchar_t* file_name, const std::wstring& live_path,
                                         std::uint64_t& bytes, std::string& err) const {
  if (!EnsureEntryDir(owner_sid, path_hash, err)) return false;
  RemoveLegacyCaptures(owner_sid, path_hash);
  const std::wstring dest = (fs::path(EntryDir(owner_sid, path_hash)) / file_name).wstring();
  if (!LiveGuardCopyFile(live_path, dest, bytes, err)) return false;
  std::uint64_t sz = 0, mt = 0;
  if (LiveGuardReadStats(live_path, sz, mt)) LiveGuardSetWriteTime(dest, mt);
  return true;
}

bool LiveGuardStore::WriteScratchFromLive(const std::string& owner_sid, const std::string& path_hash,
                                          const std::wstring& live_path, std::uint64_t& bytes,
                                          std::string& err) const {
  return CopyLiveToEntryFile(owner_sid, path_hash, L"scratch.bsb", live_path, bytes, err);
}

bool LiveGuardStore::WritePendingFromLive(const std::string& owner_sid, const std::string& path_hash,
                                          const std::wstring& live_path, std::uint64_t& bytes,
                                          std::string& err) const {
  return CopyLiveToEntryFile(owner_sid, path_hash, L"pending.bsb", live_path, bytes, err);
}

bool LiveGuardStore::DeletePending(const std::string& owner_sid,
                                   const std::string& path_hash) const {
  const std::wstring p = PendingPath(owner_sid, path_hash);
  if (p.empty()) return true;
  DeleteFileW(p.c_str());
  return true;
}

bool LiveGuardStore::PendingMatchesLive(const std::string& owner_sid, const std::string& path_hash,
                                        std::uint64_t live_size,
                                        std::uint64_t live_mtime_ft) const {
  std::uint64_t sz = 0, mt = 0;
  if (!LiveGuardReadStats(PendingPath(owner_sid, path_hash), sz, mt)) return false;
  return sz == live_size && mt == live_mtime_ft;
}

void LiveGuardStore::RemoveLegacyCaptures(const std::string& owner_sid,
                                          const std::string& path_hash) const {
  const fs::path dir = EntryDir(owner_sid, path_hash);
  std::error_code ec;
  if (!fs::exists(dir, ec)) return;
  for (auto it = fs::directory_iterator(dir, ec); it != fs::directory_iterator(); it.increment(ec)) {
    if (ec) break;
    if (IsLegacyVersionFileName(it->path().filename().wstring())) {
      fs::remove(it->path(), ec);
    }
  }
  for (int i = 1; i <= kMaxAdsCopies; ++i) {
    fs::remove(dir / (L"prev" + std::to_wstring(i) + L".bsb"), ec);
  }
}

bool LiveGuardStore::PromotePreviousToAds(const std::wstring& live_path,
                                          const std::wstring& previous_content_path,
                                          int ads_keep) const {
  if (ads_keep <= 0 || previous_content_path.empty()) return true;
  if (!VolumeSupportsNamedStreams(live_path)) return true;

  // NTFS keeps timestamps on the file, not on individual streams, so every
  // write below moves the live file's write time to now. Left alone that both
  // rewrites the document's modified date behind the user's back and looks to
  // the watcher like a fresh edit, which schedules another capture, which
  // writes another stream. Put the original time back when the shuffle is done.
  std::uint64_t liveSize = 0, liveMtime = 0;
  const bool restoreMtime = LiveGuardReadStats(live_path, liveSize, liveMtime) && liveMtime != 0;

  for (int i = ads_keep; i >= 2; --i) {
    const std::wstring src = AdsStreamPath(live_path, i - 1);
    const std::wstring dst = AdsStreamPath(live_path, i);
    if (!LiveGuardPathIsFile(src)) {
      DeleteFileW(dst.c_str());
      continue;
    }
    std::string err;
    std::uint64_t bytes = 0;
    if (!LiveGuardCopyFile(src, dst, bytes, err)) {
      DeleteFileW(dst.c_str());
    }
  }
  for (int i = ads_keep + 1; i <= kMaxAdsCopies; ++i) {
    DeleteFileW(AdsStreamPath(live_path, i).c_str());
  }

  const std::wstring ads1 = AdsStreamPath(live_path, 1);
  const std::wstring tmp = live_path + L":" + AdsStreamName() + L".tmp";
  std::string err;
  std::uint64_t bytes = 0;
  if (!LiveGuardCopyFile(previous_content_path, tmp, bytes, err)) {
    DeleteFileW(tmp.c_str());
    if (restoreMtime) LiveGuardSetWriteTime(live_path, liveMtime);
    return false;
  }
  if (!LiveGuardCopyFile(previous_content_path, ads1, bytes, err)) {
    DeleteFileW(tmp.c_str());
    if (restoreMtime) LiveGuardSetWriteTime(live_path, liveMtime);
    return false;
  }
  DeleteFileW(tmp.c_str());
  // The copy's own save time cannot be stamped here (it would land on the file,
  // not the stream); the engine records it in meta.ads_mtimes instead.
  if (restoreMtime) LiveGuardSetWriteTime(live_path, liveMtime);
  return true;
}

void LiveGuardStore::CountAdsCopies(const std::wstring& live_path, int ads_keep, int& count,
                                    std::uint64_t& bytes) const {
  count = 0;
  bytes = 0;
  if (ads_keep <= 0 || !VolumeSupportsNamedStreams(live_path)) return;
  for (int i = 1; i <= ads_keep && i <= kMaxAdsCopies; ++i) {
    const std::wstring ads = AdsStreamPath(live_path, i);
    std::uint64_t sz = 0, mt = 0;
    if (!LiveGuardReadStats(ads, sz, mt)) continue;
    ++count;
    bytes += sz;
  }
}

bool LiveGuardStore::DeleteAds(const std::wstring& live_path, int max_index) const {
  if (live_path.empty()) return true;
  if (max_index < 1) max_index = 1;
  bool ok = true;
  for (int i = 1; i <= max_index; ++i) {
    const std::wstring ads = AdsStreamPath(live_path, i);
    if (ads.empty()) continue;
    if (DeleteFileW(ads.c_str())) continue;
    const DWORD e = GetLastError();
    if (e != ERROR_FILE_NOT_FOUND && e != ERROR_PATH_NOT_FOUND) ok = false;
  }
  // Legacy temp stream from atomic write.
  const std::wstring tmp = live_path + L":" + AdsStreamName() + L".tmp";
  DeleteFileW(tmp.c_str());
  return ok;
}

bool LiveGuardStore::EnsureSidTree(const std::string& owner_sid, std::string& err) const {
  if (!IsSafeOwnerSid(owner_sid)) {
    err = "owner_sid required";
    return false;
  }
  std::error_code ec;
  const std::wstring root = Root();
  const std::wstring sidDir = SidDir(owner_sid);
  fs::create_directories(sidDir, ec);
  if (ec) {
    err = "create sid dir failed";
    return false;
  }
  if (policy_.store_root_override.empty()) {
    PSID systemSid = nullptr;
    PSID adminSid = nullptr;
    if (ConvertStringSidToSidW(L"S-1-5-18", &systemSid) &&
        ConvertStringSidToSidW(L"S-1-5-32-544", &adminSid)) {
      EXPLICIT_ACCESSW rootEa[2] = {};
      InitFullAccess(rootEa[0], systemSid);
      InitFullAccess(rootEa[1], adminSid);
      ApplyProtectedDacl(root, rootEa, 2);

      PSID userSid = nullptr;
      if (ConvertStringSidToSidA(owner_sid.c_str(), &userSid)) {
        EXPLICIT_ACCESSW sidEa[3] = {};
        InitFullAccess(sidEa[0], systemSid);
        InitFullAccess(sidEa[1], adminSid);
        InitFullAccess(sidEa[2], userSid);
        sidEa[2].Trustee.TrusteeType = TRUSTEE_IS_USER;
        ApplyProtectedDacl(sidDir, sidEa, 3);
        LocalFree(userSid);
      }
    }
    if (systemSid) LocalFree(systemSid);
    if (adminSid) LocalFree(adminSid);
  }
  return true;
}

bool LiveGuardStore::ReadMeta(const std::string& owner_sid, const std::string& path_hash,
                              LiveGuardEntryMeta& out, std::string& err) const {
  const fs::path meta = fs::path(EntryDir(owner_sid, path_hash)) / L"meta.json";
  std::string body;
  if (!ReadTextFile(meta, body, err)) return false;
  out = {};
  out.owner_sid = owner_sid;
  out.path_hash = path_hash;
  std::string live;
  if (JsonGetString(body, "live_path", live)) out.live_path = WidenUtf8(live);
  JsonGetInt(body, "version_count", out.version_count);
  JsonGetU64(body, "total_bytes", out.total_bytes);
  JsonGetU64(body, "last_capture_tick_ms", out.last_capture_tick_ms);
  JsonGetBool(body, "tracked", out.tracked);
  out.autosave = true;
  JsonGetBool(body, "autosave", out.autosave);
  JsonGetInt(body, "interval_sec", out.interval_sec);
  JsonGetInt(body, "max_versions", out.max_versions);
  JsonGetInt(body, "ads_keep", out.ads_keep);
  JsonGetU64(body, "last_seen_size", out.last_seen_size);
  JsonGetU64(body, "last_seen_mtime_ft", out.last_seen_mtime_ft);
  JsonGetU64(body, "create_time_ft", out.create_time_ft);
  JsonGetU64(body, "missing_since_ft", out.missing_since_ft);
  JsonGetU64(body, "scratch_mtime_ft", out.scratch_mtime_ft);
  JsonGetU64(body, "pending_mtime_ft", out.pending_mtime_ft);
  JsonGetU64Array(body, "ads_mtimes", out.ads_mtimes);
  return true;
}

bool LiveGuardStore::WriteMeta(const LiveGuardEntryMeta& meta, std::string& err) const {
  if (!EnsureSidTree(meta.owner_sid, err)) return false;
  std::ostringstream oss;
  oss << "{"
      << "\"live_path\":\"" << JsonEscape(NarrowUtf8(meta.live_path)) << "\","
      << "\"owner_sid\":\"" << JsonEscape(meta.owner_sid) << "\","
      << "\"path_hash\":\"" << JsonEscape(meta.path_hash) << "\","
      << "\"version_count\":" << meta.version_count << ","
      << "\"total_bytes\":" << meta.total_bytes << ","
      << "\"last_capture_tick_ms\":" << meta.last_capture_tick_ms << ","
      << "\"tracked\":" << (meta.tracked ? "true" : "false") << ","
      << "\"autosave\":" << (meta.autosave ? "true" : "false") << ","
      << "\"interval_sec\":" << meta.interval_sec << ","
      << "\"max_versions\":" << meta.max_versions << ","
      << "\"ads_keep\":" << meta.ads_keep << ","
      << "\"last_seen_size\":" << meta.last_seen_size << ","
      << "\"last_seen_mtime_ft\":" << meta.last_seen_mtime_ft << ","
      << "\"create_time_ft\":" << meta.create_time_ft << ","
      << "\"scratch_mtime_ft\":" << meta.scratch_mtime_ft << ","
      << "\"pending_mtime_ft\":" << meta.pending_mtime_ft << ","
      << "\"ads_mtimes\":[";
  for (size_t i = 0; i < meta.ads_mtimes.size(); ++i) {
    if (i) oss << ",";
    oss << meta.ads_mtimes[i];
  }
  oss << "],"
      << "\"missing_since_ft\":" << meta.missing_since_ft << "}";
  const fs::path metaPath = fs::path(EntryDir(meta.owner_sid, meta.path_hash)) / L"meta.json";
  return WriteTextFile(metaPath, oss.str(), err);
}

bool LiveGuardStore::ListEntries(const std::string& owner_sid, std::vector<LiveGuardEntryMeta>& out,
                                 std::string& err) const {
  out.clear();
  if (!IsSafeOwnerSid(owner_sid)) {
    err = "owner_sid required";
    return false;
  }
  const fs::path sid = SidDir(owner_sid);
  std::error_code ec;
  if (!fs::exists(sid, ec)) return true;
  for (auto it = fs::directory_iterator(sid, ec); it != fs::directory_iterator(); it.increment(ec)) {
    if (ec) break;
    if (!it->is_directory(ec)) continue;
    LiveGuardEntryMeta m;
    std::string e2;
    if (ReadMeta(owner_sid, NarrowUtf8(it->path().filename().wstring()), m, e2)) {
      out.push_back(std::move(m));
    }
  }
  return true;
}

bool LiveGuardStore::ListAllTrackedEntries(std::vector<LiveGuardEntryMeta>& out,
                                           std::string& err) const {
  out.clear();
  const fs::path root = Root();
  std::error_code ec;
  if (!fs::exists(root, ec)) return true;
  for (auto sit = fs::directory_iterator(root, ec); sit != fs::directory_iterator();
       sit.increment(ec)) {
    if (ec) break;
    if (!sit->is_directory(ec)) continue;
    const std::string sid = NarrowUtf8(sit->path().filename().wstring());
    if (!IsSafeOwnerSid(sid)) continue;
    std::vector<LiveGuardEntryMeta> one;
    std::string e2;
    if (!ListEntries(sid, one, e2)) continue;
    for (auto& m : one) {
      if (m.tracked) out.push_back(std::move(m));
    }
  }
  return true;
}

bool LiveGuardStore::PurgeEntry(const std::string& owner_sid, const std::string& path_hash,
                                std::string& err) const {
  if (!IsSafeOwnerSid(owner_sid) || !IsSafePathHash(path_hash)) {
    err = "sid or hash invalid";
    return false;
  }
  std::error_code ec;
  fs::remove_all(EntryDir(owner_sid, path_hash), ec);
  if (ec) {
    err = "purge failed";
    return false;
  }
  return true;
}

bool LiveGuardStore::RelocateEntry(const std::string& owner_sid, const std::string& old_hash,
                                   const std::wstring& new_live_path, LiveGuardEntryMeta& meta,
                                   std::string& err) const {
  if (!IsSafeOwnerSid(owner_sid) || !IsSafePathHash(old_hash) || new_live_path.empty()) {
    err = "sid, hash, and path required";
    return false;
  }
  if (!ReadMeta(owner_sid, old_hash, meta, err)) return false;
  const std::string new_hash = HashLivePath(new_live_path);
  if (new_hash.empty() || !IsSafePathHash(new_hash)) {
    err = "hash failed";
    return false;
  }
  meta.live_path = new_live_path;
  meta.path_hash = new_hash;
  if (new_hash == old_hash) return WriteMeta(meta, err);
  if (!EnsureSidTree(owner_sid, err)) return false;
  const fs::path src = EntryDir(owner_sid, old_hash);
  const fs::path dst = EntryDir(owner_sid, new_hash);
  std::error_code ec;
  if (fs::exists(dst, ec)) fs::remove_all(dst, ec);
  fs::create_directories(dst.parent_path(), ec);
  fs::rename(src, dst, ec);
  if (ec) {
    err = "relocate failed";
    return false;
  }
  return WriteMeta(meta, err);
}

std::uint64_t LiveGuardStore::StagingBytes(const std::string& owner_sid,
                                           const std::string& path_hash) const {
  if (!IsSafeOwnerSid(owner_sid) || !IsSafePathHash(path_hash)) return 0;
  const fs::path dir = EntryDir(owner_sid, path_hash);
  std::uint64_t sum = FileSizeOrZero(dir / L"scratch.bsb") + FileSizeOrZero(dir / L"pending.bsb");
  std::error_code ec;
  if (!fs::exists(dir, ec)) return sum;
  for (auto it = fs::directory_iterator(dir, ec); it != fs::directory_iterator(); it.increment(ec)) {
    if (ec) break;
    if (IsLegacyVersionFileName(it->path().filename().wstring())) sum += FileSizeOrZero(it->path());
  }
  return sum;
}

std::uint64_t LiveGuardStore::BytesUsedBySid(const std::string& owner_sid) const {
  if (!IsSafeOwnerSid(owner_sid)) return 0;
  std::uint64_t sum = 0;
  std::error_code ec;
  const fs::path sid = SidDir(owner_sid);
  if (!fs::exists(sid, ec)) return 0;
  for (auto it = fs::directory_iterator(sid, ec); it != fs::directory_iterator(); it.increment(ec)) {
    if (ec) break;
    if (!it->is_directory(ec)) continue;
    const std::string hash = NarrowUtf8(it->path().filename().wstring());
    if (!IsSafePathHash(hash)) continue;
    sum += StagingBytes(owner_sid, hash);
  }
  return sum;
}

int LiveGuardStore::EffectiveIntervalSec(const LiveGuardEntryMeta& meta) const {
  if (meta.interval_sec > 0) return meta.interval_sec;
  if (policy_.interval_sec > 0) return policy_.interval_sec;
  return 0;
}

int LiveGuardStore::EffectiveMaxVersions(const LiveGuardEntryMeta& meta) const {
  if (meta.max_versions > 0) {
    int v = meta.max_versions;
    if (v > 32) v = 32;
    return v;
  }
  return policy_.max_versions;
}

int LiveGuardStore::EffectiveAdsKeep(const LiveGuardEntryMeta& meta) const {
  if (meta.ads_keep < 0) return 0;  // force off
  if (!policy_.ads_enabled) return 0;
  if (meta.ads_keep > 0) {
    int k = meta.ads_keep;
    if (k > kMaxAdsCopies) k = kMaxAdsCopies;
    return k;
  }
  return policy_.ads_keep_default;
}

}  // namespace bsafe::service
