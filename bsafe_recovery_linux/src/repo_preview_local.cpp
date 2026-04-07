#include "repo_preview_local.h"

#include "manifest_meta.h"
#include "parse_args.h"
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

std::string xml_unescape(const std::string& s) {
  std::string out;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '&' && i + 1 < s.size()) {
      if (s.compare(i, 5, "&amp;") == 0) {
        out += '&';
        i += 4;
      } else if (s.compare(i, 4, "&lt;") == 0) {
        out += '<';
        i += 3;
      } else if (s.compare(i, 4, "&gt;") == 0) {
        out += '>';
        i += 3;
      } else if (s.compare(i, 6, "&quot;") == 0) {
        out += '"';
        i += 5;
      } else if (s.compare(i, 6, "&apos;") == 0) {
        out += '\'';
        i += 5;
      } else {
        out += s[i];
      }
    } else {
      out += s[i];
    }
  }
  return out;
}

std::string extract_xml_content(const std::string& xml, const char* tag) {
  const std::string open = std::string("<") + tag + ">";
  const std::string close = std::string("</") + tag + ">";
  size_t a = xml.find(open);
  if (a == std::string::npos) return "";
  a += open.size();
  size_t b = xml.find(close, a);
  if (b == std::string::npos) return "";
  return xml.substr(a, b - a);
}

bool read_file_utf8(const fs::path& p, std::string& out) {
  std::ifstream f(p, std::ios::binary);
  if (!f) return false;
  out.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  return true;
}

} // namespace

int CmdRepoPreviewLocal(const LinuxRecoveryArgs& args) {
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

    std::string bstXml;
    if (read_file_utf8(bsafe::repo::RepoBstPath(repoRoot), bstXml) && bstXml.find("<bsafe>") != std::string::npos) {
      std::string latestRaw = xml_unescape(extract_xml_content(bstXml, "latest"));
      while (!latestRaw.empty() && (latestRaw.back() == '\r' || latestRaw.back() == '\n' || latestRaw.back() == ' ' ||
                                    latestRaw.back() == '\t'))
        latestRaw.pop_back();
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

      add("computerName", xml_unescape(extract_xml_content(bstXml, "computerName")));
      add("dnsHostName", xml_unescape(extract_xml_content(bstXml, "dnsHostName")));
      add("systemVolume", xml_unescape(extract_xml_content(bstXml, "systemVolume")));
      std::string vols = xml_unescape(extract_xml_content(bstXml, "volumes"));
      if (!vols.empty()) add("volumes", trunc_utf8(vols, 500));
      add("captureTimeIso", xml_unescape(extract_xml_content(bstXml, "captureTimeIso")));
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

    std::string lastBlock = extract_xml_content(bstXml, "last_run");
    if (!lastBlock.empty()) {
      auto ex = [&](const char* tag) {
        std::string v = extract_xml_content(lastBlock, tag);
        while (!v.empty() && (v.back() == '\r' || v.back() == '\n' || v.back() == ' ' || v.back() == '\t')) v.pop_back();
        return xml_unescape(v);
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
