#include "cmd_list.h"

#include "bsafe_common.h"
#include "bsafe_log.h"
#include "bsafe_machine_output.h"
#include "bsafe_net.h"
#include "bsafe_format.h"
#include "bsafe_repo.h"

#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <regex>
#include <vector>

static std::string format_size_short(uint64_t bytes) {
  if (bytes == 0) return "0 B";
  if (bytes < 1024) return std::to_string(bytes) + " B";
  if (bytes < 1024ull * 1024) return std::to_string(bytes / 1024) + " KB";
  if (bytes < 1024ull * 1024 * 1024) {
    char buf[32];
    sprintf_s(buf, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
    return buf;
  }
  if (bytes < 1024ull * 1024 * 1024 * 1024) {
    char buf[32];
    sprintf_s(buf, "%.1f GB", (double)bytes / (1024.0 * 1024.0 * 1024.0));
    return buf;
  }
  char buf[32];
  sprintf_s(buf, "%.2f TB", (double)bytes / (1024.0 * 1024.0 * 1024.0 * 1024.0));
  return buf;
}

// Convert filename-safe timestamp "2026-02-16T22-49-32Z" to readable "2026-02-16 22:49:32"
static std::string pretty_ts(const std::string& ts) {
  if (ts.size() < 19) return ts;
  // Expected: YYYY-MM-DDThh-mm-ssZ  (positions: 0-3 year, 5-6 month, 8-9 day, 11-12 hour, 14-15 min, 17-18 sec)
  std::string out = ts.substr(0, 10); // "2026-02-16"
  out += ' ';
  // The time part starts at index 11; it's "hh-mm-ss" with dashes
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

static bool match_volume_filter(const Args& args, const ManifestMeta& m) {
  if (args.filterVolume.empty()) return true;
  if (args.filterVolume.size() != 2) return true;
  if (m.volume.size() < 2 || m.volume[1] != ':') return false;
  wchar_t volLetter = (wchar_t)(unsigned char)m.volume[0];
  return towupper(volLetter) == towupper(args.filterVolume[0]);
}

static bool stdout_is_console() {
  DWORD mode = 0;
  HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
  if (!h || h == INVALID_HANDLE_VALUE) return false;
  return GetConsoleMode(h, &mode) != 0;
}

// Audit W5.6: replaced the old regex-based scraper with the JSON-aware finder
// in bsafe_common, which correctly handles escaped quotes and backslashes in
// values such as machine names, volume labels and timestamps.
static std::string extract_json_str(const std::string& txt, const char* key) {
  return JsonStringFindFirst(txt, key);
}

int cmd_list(const Args& args) {
  try {
    ConnectIfRequested(args);

    fs::path repoRoot(args.repo);
    if (repoRoot.empty()) throw std::runtime_error(kRepoRequiredMsg);

    fs::path manDir = RepoManifestsDir(repoRoot);
    std::vector<fs::path> manifests;
    if (fs::exists(manDir)) {
      for (const auto& de : fs::directory_iterator(manDir)) {
        if (!de.is_regular_file()) continue;
        auto p = de.path();
        if (p.extension() == ".bsm") manifests.push_back(p);
      }
      std::sort(manifests.begin(), manifests.end());
    }

    struct Row {
      std::string ts;       // pretty for console display
      std::string tsRaw;    // original for piped/redirected output
      std::string machine;
      std::string volume;
      std::string mode;
      std::string fs;
      std::string sizeStr;  // human-readable for console
      uint64_t sizeRaw = 0; // raw bytes for piped output
      std::string backupStr;
      uint64_t backupRaw = 0;
      std::string file;
    };
    std::vector<Row> rows;
    rows.reserve(manifests.size());

    std::unique_ptr<IndexReader> listIdx;
    try {
      listIdx = std::make_unique<IndexReader>(repoRoot);
    } catch (...) {
    }

    for (const auto& p : manifests) {
      if (IsDiskInternalBsmFilename(p.filename().wstring())) continue;
      ManifestMeta m = ReadManifestMeta(p);
      if (!match_volume_filter(args, m)) continue;

      std::string fn = narrow(p.filename().wstring());
      uint64_t backupStored = listIdx ? ManifestUniqueStoredBytes(repoRoot, p, listIdx.get()) : 0;
      if (args.telemetryOutput) {
        Machine::list_entry(true, fn,
          m.ts.empty() ? "" : m.ts,
          m.machine.empty() ? "" : m.machine,
          m.volume.empty() ? "" : m.volume,
          m.mode.empty() ? "" : m.mode,
          m.fs.empty() ? "" : m.fs,
          m.size,
          backupStored);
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

    if (!args.telemetryOutput) {
      const bool pretty = stdout_is_console();
      std::cout << "MANIFESTS\n";

      if (!pretty) {
        // Tab-separated when output is redirected (easy to parse).
        std::cout << "ts\tmachine\tvolume\tmode\tfs\tsource_size\tbackup_stored\tfile\n";
        for (const auto& r : rows) {
          std::cout
            << r.tsRaw << "\t"
            << r.machine << "\t"
            << r.volume << "\t"
            << r.mode << "\t"
            << r.fs << "\t"
            << r.sizeRaw << "\t"
            << r.backupRaw << "\t"
            << r.file << "\n";
        }
      } else {
        // Pretty aligned columns for interactive consoles.
        auto w = [](size_t a, size_t b) { return (a > b) ? a : b; };
        size_t w_ts = std::string("date/time").size();
        size_t w_machine = std::string("machine").size();
        size_t w_volume = std::string("volume").size();
        size_t w_mode = std::string("mode").size();
        size_t w_fs = std::string("fs").size();
        size_t w_size = std::string("source").size();
        size_t w_backup = std::string("in repo").size();

        for (const auto& r : rows) {
          w_ts = w(w_ts, r.ts.size());
          w_machine = w(w_machine, r.machine.size());
          w_volume = w(w_volume, r.volume.size());
          w_mode = w(w_mode, r.mode.size());
          w_fs = w(w_fs, r.fs.size());
          w_size = w(w_size, r.sizeStr.size());
          w_backup = w(w_backup, r.backupStr.size());
        }

        // Cap some columns so a single long string does not destroy layout.
        if (w_mode > 28) w_mode = 28;
        if (w_machine > 24) w_machine = 24;

        auto trunc = [](const std::string& s, size_t maxw) -> std::string {
          if (s.size() <= maxw) return s;
          if (maxw <= 1) return s.substr(0, maxw);
          return s.substr(0, maxw - 1) + "~";
        };

        std::cout
          << std::left
          << std::setw((int)w_ts) << "date/time" << "  "
          << std::setw((int)w_machine) << "machine" << "  "
          << std::setw((int)w_volume) << "volume" << "  "
          << std::setw((int)w_mode) << "mode" << "  "
          << std::setw((int)w_fs) << "fs" << "  "
          << std::right << std::setw((int)w_size) << "source" << "  "
          << std::right << std::setw((int)w_backup) << "in repo" << "  "
          << std::left << "file"
          << "\n";

        for (const auto& r : rows) {
          std::cout
            << std::left
            << std::setw((int)w_ts) << trunc(r.ts, w_ts) << "  "
            << std::setw((int)w_machine) << trunc(r.machine, w_machine) << "  "
            << std::setw((int)w_volume) << trunc(r.volume, w_volume) << "  "
            << std::setw((int)w_mode) << trunc(r.mode, w_mode) << "  "
            << std::setw((int)w_fs) << trunc(r.fs, w_fs) << "  "
            << std::right << std::setw((int)w_size) << r.sizeStr << "  "
            << std::right << std::setw((int)w_backup) << r.backupStr << "  "
            << std::left << r.file
            << "\n";
        }
      }
    }

    if (args.listDisks) {
      fs::path disksDir = RepoDisksDir(repoRoot);
      if (fs::exists(disksDir)) {
        std::vector<fs::path> disks;
        for (const auto& de : fs::directory_iterator(disksDir)) {
          if (!de.is_regular_file()) continue;
          if (de.path().extension() == ".bdm") disks.push_back(de.path());
        }
        std::sort(disks.begin(), disks.end());
        if (!args.telemetryOutput) std::cout << "\nDISK MANIFESTS\n";
        for (const auto& p : disks) {
          std::string fn = narrow(p.filename().wstring());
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
          uint64_t diskStored = DiskManifestUniqueStoredBytes(repoRoot, p);
          if (args.telemetryOutput) {
            Machine::list_disk(true, fn, ts, machine, volCount, totalBytes, volumesCsv, diskStored);
          } else {
            std::cout << fn << "\t" << format_size_short(diskStored) << " in repo\n";
          }
        }
      }
    }

    if (args.telemetryOutput) Machine::result_ok(true);
    return 0;
  } catch (const std::exception& ex) {
    Log::Error("list", ex.what());
    if (args.telemetryOutput) Machine::result_fail(true, ex.what());
    return 2;
  }
}
