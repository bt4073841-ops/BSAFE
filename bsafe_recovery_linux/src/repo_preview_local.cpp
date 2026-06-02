#include "repo_preview_local.h"

#include "manifest_meta.h"
#include "parse_args.h"
#include "recovery_decryption_key_linux.hpp"
#include "repo_bst_xml.hpp"
#include "repo_crypto_linux.hpp"
#include "repo_paths.hpp"

#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;

namespace {

std::string json_escape_str(const std::string& s) {
  std::string o;
  o.reserve(s.size() + 8);
  for (unsigned char c : s) {
    switch (c) {
      case '"':
        o += "\\\"";
        break;
      case '\\':
        o += "\\\\";
        break;
      case '\b':
        o += "\\b";
        break;
      case '\f':
        o += "\\f";
        break;
      case '\n':
        o += "\\n";
        break;
      case '\r':
        o += "\\r";
        break;
      case '\t':
        o += "\\t";
        break;
      default:
        if (c < 0x20) {
          static const char* hx = "0123456789abcdef";
          o += "\\u00";
          o.push_back(hx[c >> 4]);
          o.push_back(hx[c & 0xf]);
        } else {
          o.push_back(static_cast<char>(c));
        }
        break;
    }
  }
  return o;
}

std::string trunc_utf8(const std::string& s, size_t maxBytes) {
  if (s.size() <= maxBytes) return s;
  return s.substr(0, maxBytes) + "...";
}

} // namespace

int CmdRepoPreviewLocal(const LinuxRecoveryArgs& args) {
  namespace rx = bsafe::repo_xml;
  try {
    if (args.repo.empty()) throw std::runtime_error("repo-preview requires --repo <path>");

    fs::path repoRoot(args.repo);
    std::error_code ec;
    if (!fs::exists(repoRoot, ec) || !fs::is_directory(repoRoot, ec)) {
      std::cout << "{\"ok\":false,\"error\":\"" << json_escape_str(
                       "cannot reach repo path (for UNC, use --connect, --user, and --pass)") << "\"}\n";
      return 2;
    }

    std::ostringstream j;
    auto add = [&j](const char* key, const std::string& val) {
      if (val.empty()) return;
      j << ",\"" << key << "\":\"" << json_escape_str(val) << '"';
    };

    j << "{\"ok\":true";

    const bool encrypted = bsafe::repo_crypto::IsRepoEncrypted(repoRoot);
    add("encrypted", encrypted ? "true" : "false");

    // For an encrypted repo the database (bsafe.bse) needs the repo key to read.
    // Resolve it best-effort: if no --password/escrow was supplied we still emit
    // the manifest counts below (a useful preview) instead of failing outright.
    bsafe::recovery_key_linux::KeyHolder keyHolder;
    const uint8_t* decKey = nullptr;
    if (encrypted) {
      try {
        decKey = bsafe::recovery_key_linux::ResolveEncryptedRepoKeyOrThrow(repoRoot, args, keyHolder);
      } catch (...) {
        decKey = nullptr;  // locked: report counts only
      }
      if (!decKey) add("dbLocked", "true");
    }

    std::string bstXml;
    if (bsafe::repo_crypto::ReadRepoDatabaseXml(repoRoot, decKey, bstXml) &&
        bstXml.find("<bsafe>") != std::string::npos) {
      std::string latestRaw = rx::UnescapeBasic(rx::ExtractTagInner(bstXml, "latest"));
      rx::TrimAsciiWs(latestRaw);
      if (!latestRaw.empty()) {
        fs::path latestPath(latestRaw);
        std::string latestFile = latestPath.filename().string();
        add("latestManifestFile", latestFile);
        if (!latestFile.empty()) {
          try {
            fs::path manPath = bsafe::repo::RepoManifestsDir(repoRoot) / latestFile;
            bsafe::manifest::ManifestMeta m = bsafe::manifest::ReadManifestMeta(manPath);
            add("latestVolume", m.volume);
            add("latestFs", m.fs);
            add("latestTs", m.ts);
            add("latestMachine", m.machine);
          } catch (...) {
          }
        }
      }

      add("computerName", rx::UnescapeBasic(rx::ExtractTagInner(bstXml, "computerName")));
      add("dnsHostName", rx::UnescapeBasic(rx::ExtractTagInner(bstXml, "dnsHostName")));
      add("systemVolume", rx::UnescapeBasic(rx::ExtractTagInner(bstXml, "systemVolume")));
      std::string vols = rx::UnescapeBasic(rx::ExtractTagInner(bstXml, "volumes"));
      if (!vols.empty()) add("volumes", trunc_utf8(vols, 500));
      add("captureTimeIso", rx::UnescapeBasic(rx::ExtractTagInner(bstXml, "captureTimeIso")));
    }

    uint32_t manifestCount = 0;
    uint32_t diskManifestCount = 0;
    fs::path manDir = bsafe::repo::RepoManifestsDir(repoRoot);
    if (fs::exists(manDir, ec)) {
      for (const auto& de : fs::directory_iterator(manDir, ec)) {
        if (ec) break;
        if (de.is_regular_file(ec) && bsafe::repo::PathExtensionEqualsIcase(de.path(), ".bsm")) ++manifestCount;
      }
    }
    fs::path disksDir = bsafe::repo::RepoDisksDir(repoRoot);
    if (fs::exists(disksDir, ec)) {
      for (const auto& de : fs::directory_iterator(disksDir, ec)) {
        if (ec) break;
        if (de.is_regular_file(ec) && bsafe::repo::PathExtensionEqualsIcase(de.path(), ".bdm")) ++diskManifestCount;
      }
    }
    add("manifestCount", std::to_string(manifestCount));
    add("diskManifestCount", std::to_string(diskManifestCount));

    std::string lastBlock = rx::ExtractTagInner(bstXml, "last_run");
    if (!lastBlock.empty()) {
      auto ex = [&](const char* tag) {
        std::string v = rx::ExtractTagInner(lastBlock, tag);
        rx::TrimAsciiWs(v);
        return rx::UnescapeBasic(v);
      };
      add("lastOp", ex("operation"));
      add("lastResult", ex("result"));
      add("lastStarted", ex("started"));
      add("lastFinished", ex("finished"));
      std::string dur = ex("duration");
      if (!dur.empty()) add("lastDuration", dur);
      std::string err = ex("error");
      if (!err.empty()) add("lastError", err);
    }

    j << "}\n";
    std::cout << j.str();
    return 0;
  } catch (const std::exception& ex) {
    std::cout << "{\"ok\":false,\"error\":\"" << json_escape_str(ex.what()) << "\"}\n";
    return 2;
  }
}
