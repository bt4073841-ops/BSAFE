#include "cmd_get_local.h"

#include "parse_args.h"
#include "catalog_bscat.h"
#include "index_map_linux.hpp"
#include "manifest_meta.h"
#include "manifest_resolve.h"
#include "repo_crypto_linux.hpp"
#include "repo_paths.hpp"
#include "volume_reader_linux.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;

namespace {

std::string normalize_file_path_utf8(std::string p) {
  std::string s;
  s.reserve(p.size());
  for (unsigned char c : p) {
    if (c == '/') s += '\\';
    else s += static_cast<char>(c);
  }
  while (!s.empty() && (s.back() == '\\' || s.back() == '/')) s.pop_back();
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

} // namespace

int CmdGetLocal(const LinuxRecoveryArgs& args) {
  try {
    if (args.repo.empty()) throw std::runtime_error("get requires --repo <path>");
    if (args.pathArg.empty()) throw std::runtime_error("get requires --path <volume-root path>");
    if (args.outPath.empty()) throw std::runtime_error("get requires --out <local file>");
    if (args.manifestArg.empty() && args.atPrefix.empty() && !args.useLatest)
      throw std::runtime_error("get requires one of --manifest, --at, or --latest");

    fs::path repoRoot(args.repo);
    bsafe::repo::ValidateExistingRepoDirectory(repoRoot);

    const bool markerEncrypted = bsafe::repo_crypto::IsRepoEncrypted(repoRoot);
    const bool encryptedChunks = bsafe::index_map::RepoHasEncryptedChunksBestEffort(repoRoot);
    if (encryptedChunks && !markerEncrypted) {
      throw std::runtime_error(
          "Repo appears to contain encrypted chunks but repo.encrypted marker is missing or invalid. Repo is inconsistent "
          "and cannot be safely read.");
    }
    if (markerEncrypted && args.passwordSource.empty()) {
      throw std::runtime_error(
          "Repo is encrypted but no decryption key supplied (missing --password). "
          "Use --password env:VAR, file:path, stdin, or a literal after --password.");
    }

    struct KeyHolder {
      std::array<uint8_t, 32> key{};
      bool loaded = false;
      ~KeyHolder() {
        if (loaded) bsafe::repo_crypto::SecureZero(key.data(), key.size());
      }
    } keyHolder;
    const uint8_t* decKey = nullptr;
    if (markerEncrypted) {
      bsafe::repo_crypto::RepoEncryptionParams ep{};
      if (!bsafe::repo_crypto::ReadRepoEncryptionParams(repoRoot, ep))
        throw std::runtime_error("Repo encryption marker missing or invalid");
      std::string pw = bsafe::repo_crypto::PasswordFromSource(args.passwordSource);
      if (pw.empty())
        throw std::runtime_error("Empty password from --password source");
      keyHolder.key = bsafe::repo_crypto::DeriveKeyPbkdf2Sha256(pw.data(), pw.size(), ep.salt.data(), ep.salt.size(),
                                                                  ep.iterations);
      keyHolder.loaded = true;
      bsafe::repo_crypto::SecureZero(pw.data(), pw.size());
      decKey = keyHolder.key.data();
    }

    fs::path manifestPath =
        *bsafe::manifest::ResolveManifestSelection(repoRoot, args.manifestArg, args.atPrefix, args.useLatest);
    bsafe::manifest::EnsureVolumeManifestSupported(manifestPath, "get");
    bsafe::manifest::ManifestMeta meta = bsafe::manifest::ReadManifestMeta(manifestPath);
    std::string fsLower = meta.fs;
    for (auto& c : fsLower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (fsLower != "ntfs") throw std::runtime_error("get on Linux supports NTFS manifests only (fs=" + meta.fs + ")");

    std::string stem = manifestPath.stem().string();
    bsafe::catalog::FileCatalog cat;
    if (!bsafe::catalog::LoadCatalogFromRepo(repoRoot, stem, cat))
      throw std::runtime_error("No file catalog (.bscat) for this backup; get requires a catalog.");

    std::unordered_map<uint64_t, std::string> paths;
    bsafe::catalog::ResolveCatalogPaths(cat, paths);

    const std::string want = normalize_file_path_utf8(args.pathArg);
    const bsafe::catalog::CatalogEntry* hit = nullptr;
    for (const auto& e : cat.entries) {
      if (e.isDirectory) continue;
      auto it = paths.find(e.mftRecord);
      if (it == paths.end()) continue;
      if (it->second == want) {
        hit = &e;
        break;
      }
    }
    if (!hit) throw std::runtime_error("Path not found or is a directory: " + want);

    fs::path outPath(args.outPath);
    std::error_code ec;
    if (outPath.has_parent_path()) {
      fs::create_directories(outPath.parent_path(), ec);
    }

    if (hit->fileSize == 0) {
      std::ofstream out(outPath, std::ios::binary | std::ios::trunc);
      if (!out) throw std::runtime_error("Cannot create output file: " + outPath.string());
      if (!hit->extents.empty())
        throw std::runtime_error("Empty file with non-empty catalog extents (unsupported)");
      std::cout << "Extract complete: " << outPath.string() << " (0 bytes)\n";
      return 0;
    }

    if (hit->extents.empty())
      throw std::runtime_error(
          "File has no data extents in catalog (resident-only or missing catalog data); cannot extract on Linux yet.");

    bsafe::volume::VolumeImageReader vol(repoRoot, manifestPath, decKey, args.bestEffort);

    std::ofstream out(outPath, std::ios::binary | std::ios::trunc);
    if (!out) throw std::runtime_error("Cannot create output file: " + outPath.string());

    uint64_t written = 0;
    constexpr uint32_t kBuf = 4u * 1024u * 1024u;
    std::vector<uint8_t> buf(kBuf);
    for (const auto& ex : hit->extents) {
      uint64_t volOff = ex.first;
      uint64_t segLen = ex.second;
      while (segLen > 0) {
        uint32_t n = static_cast<uint32_t>(std::min<uint64_t>(segLen, kBuf));
        vol.read_at(volOff, buf.data(), n);
        out.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(n));
        if (!out) throw std::runtime_error("Write failed: " + outPath.string());
        volOff += n;
        segLen -= n;
        written += n;
      }
    }

    if (written != hit->fileSize) {
      std::cerr << "WARNING: bytes written (" << written << ") differ from catalog size (" << hit->fileSize << ")\n";
    }

    std::cout << "Extract complete: " << outPath.string() << "\n";
    return 0;
  } catch (const std::exception& ex) {
    std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}
