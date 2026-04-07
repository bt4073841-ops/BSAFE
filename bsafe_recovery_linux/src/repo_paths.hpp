#pragma once
// Repo layout (same as bsafe_format.cpp). Duplicated here so the Linux CLI builds
// without the Windows-centric bsafe_engine stack; converge later per RECOVERY_LINUX_PORT.md.

#include <cctype>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <string>

namespace bsafe::repo {

namespace fs = std::filesystem;

inline fs::path RepoDataDir(const fs::path& repoRoot) { return repoRoot / "repo"; }
inline fs::path RepoManifestsDir(const fs::path& repoRoot) { return RepoDataDir(repoRoot) / "manifests"; }
inline fs::path RepoDisksDir(const fs::path& repoRoot) { return RepoDataDir(repoRoot) / "disks"; }
inline fs::path RepoBstPath(const fs::path& repoRoot) { return repoRoot / "bsafe.bst"; }

inline bool PathExtensionEqualsIcase(const fs::path& p, const char* ext) {
  std::string e = p.extension().string();
  const size_t n = std::strlen(ext);
  if (e.size() != n) return false;
  for (size_t i = 0; i < n; ++i) {
    unsigned char ec = static_cast<unsigned char>(e[i]);
    unsigned char xc = static_cast<unsigned char>(ext[i]);
    if (std::tolower(ec) != std::tolower(xc)) return false;
  }
  return true;
}

inline void ValidateExistingRepoDirectory(const fs::path& repoRoot) {
  std::error_code ec;
  if (!fs::exists(repoRoot, ec) || !fs::is_directory(repoRoot, ec))
    throw std::runtime_error("repo path does not exist or is not a directory: " + repoRoot.string());
}

} // namespace bsafe::repo
