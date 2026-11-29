#include "cmd_list_local.h"

#include "disk_bsm_filter.h"
#include "manifest_meta.h"
#include "manifest_resolve.h"
#include "parse_args.h"
#include "recovery_decryption_key_linux.hpp"
#include "repo_paths.hpp"
#include "telemetry_min.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#if defined(_WIN32)
#include <io.h>
#else
#include <unistd.h>
#endif
#include <iomanip>
#include <iostream>
#include <regex>
#include <vector>

namespace fs = std::filesystem;

namespace {

std::string format_size_short(uint64_t bytes) {
  if (bytes == 0) return "0 B";
  if (bytes < 1024) return std::to_string(bytes) + " B";
  if (bytes < 1024ull * 1024) return std::to_string(bytes / 1024) + " KB";
  if (bytes < 1024ull * 1024 * 1024) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
    return buf;
  }
  if (bytes < 1024ull * 1024 * 1024 * 1024) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.1f GB", (double)bytes / (1024.0 * 1024.0 * 1024.0));
    return buf;
  }
  char buf[32];
  std::snprintf(buf, sizeof buf, "%.2f TB", (double)bytes / (1024.0 * 1024.0 * 1024.0 * 1024.0));
  return buf;
}

std::string pretty_ts(const std::string& ts) {
  if (ts.size() < 19) return ts;
  std::string out = ts.substr(0, 10);
  out += ' ';
  if (ts.size() >= 19) {
    out += ts[11];
    out += ts[12];
    out += ':';
    out += ts[14];
    out += ts[15];
    out += ':';
    out += ts[17];
    out += ts[18];
  }
  return out;
}

bool match_volume_filter(const LinuxRecoveryArgs& args, const bsafe::manifest::ManifestMeta& m) {
  if (args.filterVolume.empty()) return true;
  if (args.filterVolume.size() != 2) return true;
  if (m.volume.size() < 2 || m.volume[1] != ':') return false;
  char volLetter = (char)std::toupper((unsigned char)m.volume[0]);
  return volLetter == args.filterVolume[0];
}

bool stdout_is_tty() {
#if defined(_WIN32)
  return _isatty(_fileno(stdout)) != 0;
#else
  return isatty(STDOUT_FILENO) != 0;
#endif
}

std::string extract_json_str(const std::string& txt, const char* key) {
  std::string pat = std::string("\"") + key + "\"\\s*:\\s*\"([^\"]*)\"";
  std::regex rg(pat);
  std::smatch m;
  if (std::regex_search(txt, m, rg)) return m[1].str();
  return "";
}

struct Row {
  std::string ts;
  std::string tsRaw;
  std::string machine;
  std::string volume;
  std::string mode;
  std::string fs;
  std::string sizeStr;
  uint64_t sizeRaw = 0;
  std::string backupStr;
  uint64_t backupRaw = 0;
  std::string file;
};

} // namespace

int CmdListLocal(const LinuxRecoveryArgs& args) {
  try {
    fs::path repoRoot(args.repo);
    if (repoRoot.empty()) throw std::runtime_error("list requires --repo <path>");
    bsafe::repo::ValidateExistingRepoDirectory(repoRoot);

    fs::path manDir = bsafe::repo::RepoManifestsDir(repoRoot);
    std::vector<fs::path> manifests;
    if (fs::exists(manDir)) {
      for (const auto& de : fs::directory_iterator(manDir)) {
        if (!de.is_regular_file()) continue;
        auto p = de.path();
        if (bsafe::repo::PathExtensionEqualsIcase(p, ".bsm")) manifests.push_back(p);
      }
      std::sort(manifests.begin(), manifests.end());
    }

    // --latest reads the <latest> pointer from the repo database, which is
    // encrypted (bsafe.bse) for encrypted repos. Resolve the repo key only when
    // it's needed (useLatest); plain `list` must still work with no password.
    // ResolveEncryptedRepoKeyOrThrow returns nullptr for plain repos.
    bsafe::recovery_key_linux::KeyHolder keyHolder;
    const uint8_t* decKey =
        args.useLatest ? bsafe::recovery_key_linux::ResolveEncryptedRepoKeyOrThrow(repoRoot, args, keyHolder) : nullptr;

    if (auto single =
            bsafe::manifest::ResolveManifestSelection(repoRoot, args.manifestArg, args.atPrefix, args.useLatest, decKey)) {
      manifests.erase(std::remove_if(manifests.begin(), manifests.end(),
                                     [&](const fs::path& p) {
                                       if (p == *single) return false;
                                       std::error_code ec;
                                       if (fs::equivalent(p, *single, ec)) return false;
                                       fs::path n1 = fs::weakly_canonical(p, ec);
                                       fs::path n2 = fs::weakly_canonical(*single, ec);
                                       return n1 != n2;
                                     }),
                      manifests.end());
    }

    std::vector<Row> rows;
    rows.reserve(manifests.size());

    for (const auto& p : manifests) {
      std::string fn = p.filename().string();
      if (bsafe::manifest::IsDiskInternalBsmFilenameUtf8(fn)) continue;

      bsafe::manifest::ManifestMeta m = bsafe::manifest::ReadManifestMeta(p);
      if (!match_volume_filter(args, m)) continue;

      // Audit W8.5: index-backed "in repo" bytes are not yet linked to
      // bsafe_engine on Linux (the engine still has Windows-only entry
      // points for repo enumeration). Telemetry / machine TSV continue
      // to report 0 here so existing scripts do not break, but the
      // human-readable table no longer shows the misleading "0 B" cell.
      // The column has been removed from pretty output below; revisit
      // when the engine is portable enough to compute it on Linux.
      constexpr uint64_t backupStored = 0;

      if (args.telemetry) {
        bsafe::telemetry::list_entry(true, fn, m.ts.empty() ? "" : m.ts, m.machine.empty() ? "" : m.machine,
                                     m.volume.empty() ? "" : m.volume, m.mode.empty() ? "" : m.mode,
                                     m.fs.empty() ? "" : m.fs, m.size, backupStored);
      } else {
        Row r;
        r.ts = m.ts.empty() ? "-" : pretty_ts(m.ts);
        r.tsRaw = m.ts.empty() ? "-" : m.ts;
        r.machine = m.machine.empty() ? "-" : m.machine;
        r.volume = m.volume.empty() ? "-" : m.volume;
        r.mode = m.mode.empty() ? "-" : m.mode;
        r.fs = m.fs.empty() ? "-" : m.fs;
        r.sizeStr = format_size_short(m.size);
        r.sizeRaw = m.size;
        r.backupStr = format_size_short(backupStored);
        r.backupRaw = backupStored;
        r.file = fn;
        rows.push_back(std::move(r));
      }
    }

    if (!args.telemetry) {
      const bool pretty = stdout_is_tty();
      std::cout << "MANIFESTS\n";

      if (!pretty) {
        std::cout << "ts\tmachine\tvolume\tmode\tfs\tsource_size\tbackup_stored\tfile\n";
        for (const auto& r : rows) {
          std::cout << r.tsRaw << "\t" << r.machine << "\t" << r.volume << "\t" << r.mode << "\t" << r.fs << "\t"
                    << r.sizeRaw << "\t" << r.backupRaw << "\t" << r.file << "\n";
        }
      } else {
        // Audit W8.5: human-readable table no longer renders "in repo"
        // because the underlying figure is hard-coded to 0 on Linux
        // (the engine entry points needed to compute pack bytes are
        // not portable yet). Showing "0 B" alongside the real source
        // size made operators think their backup was empty. Machine
        // TSV above still emits the column for backward compatibility.
        auto w = [](size_t a, size_t b) { return (a > b) ? a : b; };
        size_t w_ts = std::string("date/time").size();
        size_t w_machine = std::string("machine").size();
        size_t w_volume = std::string("volume").size();
        size_t w_mode = std::string("mode").size();
        size_t w_fs = std::string("fs").size();
        size_t w_size = std::string("source").size();

        for (const auto& r : rows) {
          w_ts = w(w_ts, r.ts.size());
          w_machine = w(w_machine, r.machine.size());
          w_volume = w(w_volume, r.volume.size());
          w_mode = w(w_mode, r.mode.size());
          w_fs = w(w_fs, r.fs.size());
          w_size = w(w_size, r.sizeStr.size());
        }

        if (w_mode > 28) w_mode = 28;
        if (w_machine > 24) w_machine = 24;

        auto trunc = [](const std::string& s, size_t maxw) -> std::string {
          if (s.size() <= maxw) return s;
          if (maxw <= 1) return s.substr(0, maxw);
          return s.substr(0, maxw - 1) + "~";
        };

        std::cout << std::left << std::setw((int)w_ts) << "date/time" << "  " << std::setw((int)w_machine)
                  << "machine" << "  " << std::setw((int)w_volume) << "volume" << "  " << std::setw((int)w_mode)
                  << "mode" << "  " << std::setw((int)w_fs) << "fs" << "  " << std::right << std::setw((int)w_size)
                  << "source" << "  " << std::left << "file"
                  << "\n";

        for (const auto& r : rows) {
          std::cout << std::left << std::setw((int)w_ts) << trunc(r.ts, w_ts) << "  " << std::setw((int)w_machine)
                    << trunc(r.machine, w_machine) << "  " << std::setw((int)w_volume) << trunc(r.volume, w_volume)
                    << "  " << std::setw((int)w_mode) << trunc(r.mode, w_mode) << "  " << std::setw((int)w_fs)
                    << trunc(r.fs, w_fs) << "  " << std::right << std::setw((int)w_size) << r.sizeStr << "  "
                    << std::left << r.file << "\n";
        }
      }
    }

    if (args.listDisks) {
      fs::path disksDir = bsafe::repo::RepoDisksDir(repoRoot);
      if (fs::exists(disksDir)) {
        std::vector<fs::path> disks;
        for (const auto& de : fs::directory_iterator(disksDir)) {
          if (!de.is_regular_file()) continue;
          if (bsafe::repo::PathExtensionEqualsIcase(de.path(), ".bdm")) disks.push_back(de.path());
        }
        std::sort(disks.begin(), disks.end());
        if (!args.telemetry) std::cout << "\nDISK MANIFESTS\n";
        for (const auto& p : disks) {
          std::string fn = p.filename().string();
          std::string ts, machine, volumesCsv;
          int volCount = 0;
          uint64_t totalBytes = 0;
          try {
            std::ifstream f(p, std::ios::binary);
            std::string txt((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            ts = extract_json_str(txt, "ts");
            machine = extract_json_str(txt, "machine");
            std::regex volRg("\"volume\"\\s*:\\s*\"([^\"]*)\"");
            std::regex lenRg("\"length\"\\s*:\\s*([0-9]+)");
            auto vi = std::sregex_iterator(txt.begin(), txt.end(), volRg);
            auto ve = std::sregex_iterator();
            for (; vi != ve; ++vi) {
              if (volCount > 0) volumesCsv += ",";
              volumesCsv += (*vi)[1].str();
              ++volCount;
            }
            auto li = std::sregex_iterator(txt.begin(), txt.end(), lenRg);
            for (; li != ve; ++li) totalBytes += std::stoull((*li)[1].str());
          } catch (...) {
          }
          uint64_t diskStored = 0; // DiskManifestUniqueStoredBytes not ported yet
          if (args.telemetry) {
            bsafe::telemetry::list_disk(true, fn, ts, machine, volCount, totalBytes, volumesCsv, diskStored);
          } else {
            std::cout << fn << "\t" << format_size_short(diskStored) << " in repo\n";
          }
        }
      }
    }

    if (args.telemetry) bsafe::telemetry::result_ok(true);
    return 0;
  } catch (const std::exception& ex) {
    std::cerr << "ERROR: " << ex.what() << "\n";
    if (args.telemetry) bsafe::telemetry::result_fail(true, ex.what());
    return 2;
  }
}
