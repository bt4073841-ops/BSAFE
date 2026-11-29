// Copyright (C) BSAFE Software

#include "recover_repo_select.h"

#ifndef BSAFE_SERVICE_TESTS_NO_CORE
#include "bsafe_core.h"
#endif

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <set>
#include <sstream>

namespace bsafe::service {

namespace {

std::string TrimCopy(std::string s) {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r'))
    s.erase(s.begin());
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n'))
    s.pop_back();
  return s;
}

std::wstring TrimWide(std::wstring s) {
  while (!s.empty() && (s.front() == L' ' || s.front() == L'\t')) s.erase(s.begin());
  while (!s.empty() && (s.back() == L' ' || s.back() == L'\t' || s.back() == L'\r' || s.back() == L'\n'))
    s.pop_back();
  return s;
}

std::wstring WidenUtf8(const std::string& s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
  if (n <= 0) return {};
  std::wstring w((size_t)n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
  return w;
}

std::string NarrowUtf8(const std::wstring& w) {
  if (w.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  if (n <= 0) return {};
  std::string s((size_t)n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
  return s;
}

std::wstring NormalizeRepoPath(std::wstring path) {
  for (auto& c : path) {
    if (c == L'/') c = L'\\';
  }
  while (path.size() > 1 && (path.back() == L'\\' || path.back() == L'/')) path.pop_back();
  return path;
}

wchar_t ToUpperAsciiW(wchar_t c) {
  if (c >= L'a' && c <= L'z') return static_cast<wchar_t>(c - L'a' + L'A');
  return c;
}

char ToUpperAscii(char c) {
  if (c >= 'a' && c <= 'z') return static_cast<char>(c - 'a' + 'A');
  return c;
}

std::string LowerAscii(std::string s) {
  for (auto& c : s) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return s;
}

bool IeEquals(const std::wstring& a, const std::wstring& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    if (ToUpperAsciiW(a[i]) != ToUpperAsciiW(b[i])) return false;
  }
  return true;
}

bool LooksLikeDiskInternalBsm(const std::string& filename) {
  const std::string lower = LowerAscii(filename);
  // Same idea as IsDiskInternalBsmFilename: *-diskN-meta-* / *-diskN-part*
  if (lower.find("-disk") == std::string::npos) return false;
  if (lower.find("-meta-") != std::string::npos) return true;
  if (lower.find("-part") != std::string::npos) return true;
  return false;
}

#ifndef BSAFE_SERVICE_TESTS_NO_CORE

std::vector<std::wstring> CollectRepos(const std::vector<std::wstring>& extra_repos) {
  std::set<std::wstring> uniq;
  auto r = BsafeCore::ListDestinations();
  if (r.exitCode == 0 && !r.output.empty()) {
    std::istringstream in(r.output);
    std::string line;
    while (std::getline(in, line)) {
      line = TrimCopy(line);
      if (line.empty()) continue;
      size_t tab = line.find('\t');
      if (tab == std::string::npos || tab + 1 >= line.size()) continue;
      std::wstring path = NormalizeRepoPath(WidenUtf8(TrimCopy(line.substr(tab + 1))));
      if (!path.empty()) uniq.insert(path);
    }
  }
  std::string backup = BsafeCore::GetBackupPath();
  if (!backup.empty()) {
    std::wstring p = NormalizeRepoPath(WidenUtf8(backup));
    if (!p.empty()) uniq.insert(p);
  }
  for (const auto& e : extra_repos) {
    std::wstring p = NormalizeRepoPath(e);
    if (!p.empty()) uniq.insert(p);
  }
  return std::vector<std::wstring>(uniq.begin(), uniq.end());
}

bool ProbePathInManifest(const std::wstring& repo, const std::string& manifest,
                         const std::wstring& ntfs_path, const std::wstring& leaf) {
  const std::wstring parent = NtfsParentDir(ntfs_path);
  std::wstring uncU, uncP;
  BsafeCore::ResolveUncCredentials(repo, L"", L"", L"", uncU, uncP);
  BsafeCore::RepoCryptoUnlockParams crypto;
  // Credential Manager / vault password applied inside RunBsafe via CLI args below.
  std::vector<std::wstring> args = {L"browse",
                                    L"--repo",
                                    repo,
                                    L"--manifest",
                                    WidenUtf8(manifest),
                                    L"--path",
                                    parent,
                                    L"--list-dir"};
  if (!uncU.empty()) {
    // Mirror service append_unc_cli_args: share root from UNC repo.
    if (repo.size() >= 3 && repo[0] == L'\\' && repo[1] == L'\\') {
      size_t afterHost = repo.find(L'\\', 2);
      if (afterHost != std::wstring::npos) {
        size_t afterShare = repo.find(L'\\', afterHost + 1);
        std::wstring root =
            (afterShare == std::wstring::npos) ? repo : repo.substr(0, afterShare);
        args.push_back(L"--connect");
        args.push_back(root);
        args.push_back(L"--user");
        args.push_back(uncU);
        args.push_back(L"--pass");
        args.push_back(uncP);
      }
    }
  }
  if (BsafeCore::RepoHasEncryptionMarker(repo)) {
    std::wstring storedPw;
    if (BsafeCore::GetRepoEncryptPassword(repo, storedPw) && !storedPw.empty()) {
      args.push_back(L"--password");
      args.push_back(std::move(storedPw));
    }
  }
  auto br = BsafeCore::RunBsafe(args, 60000);
  if (br.timedOut || br.exitCode != 0) return false;
  return BrowseListContainsLeaf(br.output, leaf);
}

#endif  // !BSAFE_SERVICE_TESTS_NO_CORE

}  // namespace

std::wstring NtfsParentDir(const std::wstring& ntfs_path) {
  std::wstring p = TrimWide(ntfs_path);
  for (auto& c : p) {
    if (c == L'/') c = L'\\';
  }
  if (p.empty() || p == L"\\") return L"\\";
  while (p.size() > 1 && p.back() == L'\\') p.pop_back();
  const auto slash = p.find_last_of(L'\\');
  if (slash == std::wstring::npos) return L"\\";
  if (slash == 0) return L"\\";
  return p.substr(0, slash);
}

std::wstring NtfsLeafName(const std::wstring& ntfs_path) {
  std::wstring p = TrimWide(ntfs_path);
  for (auto& c : p) {
    if (c == L'/') c = L'\\';
  }
  while (!p.empty() && p.back() == L'\\') p.pop_back();
  if (p.empty() || p == L"\\") return {};
  const auto slash = p.find_last_of(L'\\');
  if (slash == std::wstring::npos) return p;
  return p.substr(slash + 1);
}

bool ManifestVolumeMatches(const std::string& manifest_volume,
                           const std::wstring& drive_letter,
                           const std::wstring& volume_guid_path) {
  const std::string vol = TrimCopy(manifest_volume);
  if (vol.empty()) return false;

  if (!drive_letter.empty()) {
    // "C:" or "C:\\" style
    if (vol.size() >= 2 && vol[1] == ':') {
      wchar_t letter = (wchar_t)(unsigned char)vol[0];
      if (ToUpperAsciiW(letter) == ToUpperAsciiW(drive_letter[0])) return true;
    }
    // Bare "C"
    if (vol.size() == 1) {
      wchar_t letter = (wchar_t)(unsigned char)vol[0];
      if (ToUpperAsciiW(letter) == ToUpperAsciiW(drive_letter[0])) return true;
    }
  }

  if (!volume_guid_path.empty()) {
    const std::wstring wvol = WidenUtf8(vol);
    if (IeEquals(wvol, volume_guid_path)) return true;
    // Compare GUID substring Volume{...}
    const auto brace = volume_guid_path.find(L'{');
    const auto end = volume_guid_path.find(L'}');
    if (brace != std::wstring::npos && end != std::wstring::npos && end > brace) {
      std::wstring guid = volume_guid_path.substr(brace, end - brace + 1);
      if (wvol.find(guid) != std::wstring::npos) return true;
      const std::string guidNarrow = NarrowUtf8(guid);
      if (vol.find(guidNarrow) != std::string::npos) return true;
    }
  }
  return false;
}

std::vector<RecoverListSnapshotCandidate> ParseListSnapshotsEntries(const std::string& list_output) {
  std::vector<RecoverListSnapshotCandidate> out;
  if (list_output.size() > 11 && list_output.compare(0, 11, "LIST_ERROR\t") == 0) return out;
  std::istringstream in(list_output);
  std::string line;
  while (std::getline(in, line)) {
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
    if (line.size() < 6 || line.compare(0, 6, "ENTRY\t") != 0) continue;
    std::vector<std::string> cols;
    size_t start = 0;
    while (start <= line.size()) {
      size_t tab = line.find('\t', start);
      if (tab == std::string::npos) {
        cols.push_back(line.substr(start));
        break;
      }
      cols.push_back(line.substr(start, tab - start));
      start = tab + 1;
    }
    // ENTRY fn ts machine volume mode fs size stored
    if (cols.size() < 5) continue;
    RecoverListSnapshotCandidate c;
    c.manifest = cols[1];
    if (c.manifest.empty() || LooksLikeDiskInternalBsm(c.manifest)) continue;
    if (cols.size() > 2) c.ts = cols[2];
    if (cols.size() > 3) c.machine = cols[3];
    if (cols.size() > 4) c.volume = cols[4];
    if (cols.size() > 7) {
      try {
        c.size = std::stoull(cols[7]);
      } catch (...) {
        c.size = 0;
      }
    }
    out.push_back(std::move(c));
  }
  return out;
}

bool BrowseListContainsLeaf(const std::string& browse_output, const std::wstring& leaf_name) {
  if (leaf_name.empty()) return false;
  const std::wstring want = leaf_name;
  std::istringstream in(browse_output);
  std::string line;
  while (std::getline(in, line)) {
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
    if (line.size() < 5 || line.compare(0, 4, "DIR\t") != 0) continue;
    std::vector<std::string> cols;
    size_t start = 0;
    while (start <= line.size()) {
      size_t tab = line.find('\t', start);
      if (tab == std::string::npos) {
        cols.push_back(line.substr(start));
        break;
      }
      cols.push_back(line.substr(start, tab - start));
      start = tab + 1;
    }
    // DIR name path type size mtime
    if (cols.size() < 4) continue;
    if (cols[3] == "1") continue;  // directory
    const std::wstring name = WidenUtf8(cols[1]);
    if (IeEquals(name, want)) return true;
  }
  return false;
}

void SortSnapshotsNewestFirst(std::vector<RecoverListSnapshotCandidate>& rows) {
  std::sort(rows.begin(), rows.end(),
            [](const RecoverListSnapshotCandidate& a, const RecoverListSnapshotCandidate& b) {
              if (a.ts != b.ts) return a.ts > b.ts;
              return a.manifest > b.manifest;
            });
}

#ifndef BSAFE_SERVICE_TESTS_NO_CORE

RecoverSelfListResult ListSelfServiceFileSnapshots(const RecoverMappedPath& mapped,
                                                   const std::vector<std::wstring>& extra_repos,
                                                   bool backup_busy) {
  RecoverSelfListResult result;
  if (backup_busy) {
    result.error_code = "error.repo.busy";
    result.message = "A backup or other repo writer is in progress; try again shortly";
    return result;
  }
  if (!mapped.ok) {
    result.error_code =
        mapped.error_code.empty() ? "error.recover.path_invalid" : mapped.error_code;
    result.message = mapped.message.empty() ? "path map failed" : mapped.message;
    return result;
  }
  const std::wstring leaf = NtfsLeafName(mapped.ntfs_path);
  if (leaf.empty()) {
    result.error_code = "error.recover.not_a_file";
    result.message = "path does not identify a file";
    return result;
  }

  const auto repos = CollectRepos(extra_repos);
  std::vector<RecoverSnapshotRow> matched;
  size_t scanned = 0;

  for (const auto& repo : repos) {
    if (matched.size() >= kSelfServiceMaxReturn) break;
    std::wstring uncU, uncP;
    BsafeCore::ResolveUncCredentials(repo, L"", L"", L"", uncU, uncP);
    BsafeCore::RepoCryptoUnlockParams crypto;
    std::string listOut = BsafeCore::ListSnapshots(repo, false, uncU, uncP, crypto);
    auto candidates = ParseListSnapshotsEntries(listOut);
    std::vector<RecoverListSnapshotCandidate> volumeHits;
    volumeHits.reserve(candidates.size());
    for (auto& c : candidates) {
      if (!ManifestVolumeMatches(c.volume, mapped.drive_letter, mapped.volume_guid_path)) continue;
      volumeHits.push_back(std::move(c));
    }
    SortSnapshotsNewestFirst(volumeHits);
    for (const auto& c : volumeHits) {
      if (scanned >= kSelfServiceMaxVolumeScan) break;
      if (matched.size() >= kSelfServiceMaxReturn) break;
      ++scanned;
      if (!ProbePathInManifest(repo, c.manifest, mapped.ntfs_path, leaf)) continue;
      RecoverSnapshotRow row;
      row.repo = repo;
      row.manifest = c.manifest;
      row.ts = c.ts;
      row.machine = c.machine;
      row.volume = c.volume;
      row.size = c.size;
      matched.push_back(std::move(row));
    }
    if (scanned >= kSelfServiceMaxVolumeScan) break;
  }

  // Newest across repos.
  std::sort(matched.begin(), matched.end(),
            [](const RecoverSnapshotRow& a, const RecoverSnapshotRow& b) {
              if (a.ts != b.ts) return a.ts > b.ts;
              if (a.manifest != b.manifest) return a.manifest > b.manifest;
              return NarrowUtf8(a.repo) > NarrowUtf8(b.repo);
            });
  if (matched.size() > kSelfServiceMaxReturn) matched.resize(kSelfServiceMaxReturn);

  result.ok = true;
  result.message = matched.empty() ? "no snapshots contain this path" : "ok";
  if (matched.empty()) {
    result.error_code = "error.recover.not_in_backup";
    result.ok = false;
  }
  result.rows = std::move(matched);
  return result;
}

#endif  // !BSAFE_SERVICE_TESTS_NO_CORE

}  // namespace bsafe::service
