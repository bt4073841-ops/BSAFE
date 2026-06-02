#include "cmd_browse_local.h"

#include "catalog_bscat.h"
#include "catalog_builder_linux.hpp"
#include "manifest_resolve.h"
#include "parse_args.h"
#include "recovery_decryption_key_linux.hpp"
#include "index_map_linux.hpp"
#include "repo_crypto_linux.hpp"
#include "repo_paths.hpp"
#include "telemetry_min.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <ctime>
#include <iostream>
#include <stdexcept>
#include <unordered_map>

namespace fs = std::filesystem;

namespace {

std::string normalize_dir_path_utf8(std::string dirPath) {
  std::string s;
  s.reserve(dirPath.size());
  for (unsigned char c : dirPath) {
    if (c == '/') s += '\\';
    else s += static_cast<char>(c);
  }
  while (!s.empty() && (s.back() == '\\' || s.back() == '/')) s.pop_back();
  if (s.empty()) s = "\\";
  if (s.size() == 1 && s[0] == '\\') return s;
  for (size_t i = 0; i < s.size();) {
    if (s[i] == '\\' || s[i] == '/') {
      size_t j = i + 1;
      while (j < s.size() && (s[j] == '\\' || s[j] == '/')) ++j;
      s.replace(i, j - i, 1, '\\');
      i = i + 1;
    } else
      ++i;
  }
  return s;
}

std::string format_filetime(uint64_t ft) {
  if (ft == 0) return "-";
  const uint64_t epoch_diff = 116444736000000000ULL;
  if (ft < epoch_diff) return "-";
  time_t sec = static_cast<time_t>((ft - epoch_diff) / 10000000ULL);
  struct tm t {};
#if defined(_WIN32)
  if (gmtime_s(&t, &sec) != 0) return "-";
#else
  if (gmtime_r(&sec, &t) == nullptr) return "-";
#endif
  char buf[64];
  if (std::strftime(buf, sizeof buf, "%Y-%m-%d %H:%M:%S", &t) == 0) return "-";
  return buf;
}

std::string escape_tabs(std::string s) {
  for (auto& c : s)
    if (c == '\t') c = ' ';
  return s;
}

} // namespace

int CmdBrowseLocal(const LinuxRecoveryArgs& args) {
  try {
    if (args.repo.empty()) throw std::runtime_error("browse requires --repo <path>");
    if (!args.listDir) throw std::runtime_error("browse on Linux supports only non-interactive mode: add --list-dir");
    if (args.manifestArg.empty() && args.atPrefix.empty() && !args.useLatest)
      throw std::runtime_error("browse requires one of --manifest, --at, or --latest");

    fs::path repoRoot(args.repo);
    bsafe::repo::ValidateExistingRepoDirectory(repoRoot);

    const bool markerEncrypted = bsafe::repo_crypto::IsRepoEncrypted(repoRoot);
    const bool encryptedChunks = bsafe::index_map::RepoHasEncryptedChunksBestEffort(repoRoot);
    if (encryptedChunks && !markerEncrypted) {
      throw std::runtime_error(
          "Repo appears to contain encrypted chunks but repo.encrypted marker is missing or invalid. Repo is inconsistent "
          "and cannot be browsed safely.");
    }

    bsafe::recovery_key_linux::KeyHolder keyHolder;
    const uint8_t* decKey = bsafe::recovery_key_linux::ResolveEncryptedRepoKeyOrThrow(repoRoot, args, keyHolder);

    fs::path manifestPath =
        *bsafe::manifest::ResolveManifestSelection(repoRoot, args.manifestArg, args.atPrefix, args.useLatest, decKey);
    bsafe::manifest::EnsureVolumeManifestSupported(manifestPath, "browse");

    bsafe::catalog::FileCatalog cat;
    bsafe::catalog::LoadOrBuildCatalog(repoRoot, manifestPath, args.passwordSource, decKey, args.bestEffort, cat);

    std::unordered_map<uint64_t, std::string> paths;
    bsafe::catalog::ResolveCatalogPaths(cat, paths);

    std::string dirPath = normalize_dir_path_utf8(args.pathArg.empty() ? std::string("\\") : args.pathArg);

    std::unordered_map<std::string, uint64_t> pathToMft;
    pathToMft["\\"] = 5;
    for (const auto& [mft, path] : paths) pathToMft[path] = mft;

    auto it = pathToMft.find(dirPath);
    if (it == pathToMft.end()) throw std::runtime_error("Path not found: " + dirPath);

    uint64_t parentMft = it->second;
    auto children = bsafe::catalog::ListDirectoryChildren(cat, parentMft);
    auto name_less_iascii = [](const std::string& a, const std::string& b) {
      return std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end(), [](char ca, char cb) {
        return std::tolower(static_cast<unsigned char>(ca)) < std::tolower(static_cast<unsigned char>(cb));
      });
    };
    std::sort(children.begin(), children.end(), [&](size_t i, size_t j) {
      const auto& ea = cat.entries[i];
      const auto& eb = cat.entries[j];
      if (ea.isDirectory != eb.isDirectory) return ea.isDirectory > eb.isDirectory;
      return name_less_iascii(ea.nameUtf8, eb.nameUtf8);
    });

    for (size_t idx : children) {
      const auto& e = cat.entries[idx];
      auto pit = paths.find(e.mftRecord);
      std::string fullPath =
          (pit != paths.end()) ? pit->second : (dirPath == "\\" ? "\\" + e.nameUtf8 : dirPath + "\\" + e.nameUtf8);
      std::cout << "DIR\t" << escape_tabs(e.nameUtf8) << "\t" << escape_tabs(fullPath) << "\t" << (e.isDirectory ? "1" : "0")
                << "\t" << e.fileSize << "\t" << format_filetime(e.modifiedTime) << "\n";
    }

    if (args.telemetry) bsafe::telemetry::result_ok(true);
    return 0;
  } catch (const std::exception& ex) {
    std::cerr << "ERROR: " << ex.what() << "\n";
    if (args.telemetry) bsafe::telemetry::result_fail(true, ex.what());
    return 2;
  }
}
