#include "cmd_browse.h"

#include "bsafe_catalog.h"
#include "bsafe_common.h"
#include "bsafe_format.h"
#include "bsafe_log.h"
#include "bsafe_machine_output.h"
#include "bsafe_repo.h"
#include "bsafe_net.h"

#include <iostream>
#include <iomanip>
#include <algorithm>

static std::wstring tolower_w(std::wstring s) {
  for (auto& c : s) c = (wchar_t)towlower(c);
  return s;
}

static std::wstring manifest_stem(const fs::path& manifestPath) {
  return manifestPath.stem().wstring();
}

static std::string format_filetime(uint64_t ft) {
  if (ft == 0) return "-";
  // Convert NTFS FILETIME (100-ns ticks since 1601-01-01) to readable string.
  FILETIME f;
  f.dwLowDateTime = (DWORD)(ft & 0xFFFFFFFF);
  f.dwHighDateTime = (DWORD)(ft >> 32);
  SYSTEMTIME st;
  if (!FileTimeToSystemTime(&f, &st)) return "-";
  char buf[32];
  sprintf_s(buf, "%04d-%02d-%02d %02d:%02d:%02d",
            st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
  return buf;
}

static std::string format_size(uint64_t bytes) {
  if (bytes < 1024) return std::to_string(bytes) + " B";
  if (bytes < 1024 * 1024) return std::to_string(bytes / 1024) + " KB";
  if (bytes < 1024ull * 1024 * 1024) return std::to_string(bytes / (1024 * 1024)) + " MB";
  return std::to_string(bytes / (1024ull * 1024 * 1024)) + " GB";
}

int cmd_browse(const Args& args) {
  try {
    ConnectIfRequested(args);
    InstallConsoleCancelHandler();

    if (args.repo.empty()) throw std::runtime_error(kRepoRequiredMsg);

    fs::path repoRoot(args.repo);
    fs::path manifestPath = ResolveManifestPath(repoRoot, args.manifestPath, args.at, args.useLatest);
    std::wstring stem = manifest_stem(manifestPath);

    // Load catalog.
    FileCatalog cat;
    if (!LoadCatalogFromRepo(repoRoot, stem, cat)) {
      throw std::runtime_error("No file catalog (.bscat) found for this backup. "
                               "Re-run the backup to generate a catalog, or use 'bsafe get --path' for file extraction.");
    }

    // Resolve full paths.
    std::unordered_map<uint64_t, std::wstring> paths;
    ResolveCatalogPaths(cat, paths);

    if (!args.filePath.empty()) {
      // Search mode: find files matching the pattern.
      auto results = FindInCatalog(cat, paths, args.filePath);
      if (results.empty()) {
        std::wcerr << L"No files matching: " << args.filePath << L"\n";
        return 1;
      }

      if (args.telemetryOutput) {
        Machine::key(true, "MATCHES", (uint64_t)results.size());
        for (size_t idx : results) {
          const auto& e = cat.entries[idx];
          auto pit = paths.find(e.mftRecord);
          std::string p = (pit != paths.end()) ? narrow(pit->second) : narrow(e.name);
          Machine::key(true, "FILE", p);
        }
        Machine::result_ok(true);
      } else {
        std::cout << results.size() << " match(es):\n\n";
        // Table header.
        std::cout << std::left << std::setw(12) << "Size"
                  << std::setw(22) << "Modified"
                  << "Path\n";
        std::cout << std::string(11, '-') << " " << std::string(21, '-') << " " << std::string(40, '-') << "\n";

        for (size_t idx : results) {
          const auto& e = cat.entries[idx];
          auto pit = paths.find(e.mftRecord);
          std::wstring fp = (pit != paths.end()) ? pit->second : e.name;

          std::cout << std::left << std::setw(12) << (e.isDirectory ? "<DIR>" : format_size(e.fileSize))
                    << std::setw(22) << format_filetime(e.modifiedTime)
                    << narrow(fp) << "\n";
        }
      }
    } else {
      // Interactive directory listing from root.
      uint64_t currentDir = 5; // MFT record 5 = root directory

      while (true) {
        auto pit = paths.find(currentDir);
        std::wstring curPath = (pit != paths.end()) ? pit->second : L"\\";
        std::wcout << L"\n  " << curPath << L"\n\n";

        auto children = ListDirectoryChildren(cat, currentDir);

        // Sort: directories first, then alphabetically.
        std::sort(children.begin(), children.end(), [&](size_t a, size_t b) {
          const auto& ea = cat.entries[a];
          const auto& eb = cat.entries[b];
          if (ea.isDirectory != eb.isDirectory) return ea.isDirectory > eb.isDirectory;
          return tolower_w(ea.name) < tolower_w(eb.name);
        });

        std::cout << std::left << std::setw(12) << "Size"
                  << std::setw(22) << "Modified"
                  << "Name\n";
        std::cout << std::string(11, '-') << " " << std::string(21, '-') << " " << std::string(40, '-') << "\n";

        for (size_t idx : children) {
          const auto& e = cat.entries[idx];
          std::cout << std::left << std::setw(12) << (e.isDirectory ? "<DIR>" : format_size(e.fileSize))
                    << std::setw(22) << format_filetime(e.modifiedTime)
                    << narrow(e.name) << "\n";
        }

        std::cout << "\n" << children.size() << " items. Enter path to cd, or 'q' to quit: ";
        std::string input;
        if (!std::getline(std::cin, input)) break;
        if (input == "q" || input == "Q" || input == "quit") break;
        if (input == "..") {
          // Go to parent.
          for (const auto& e : cat.entries) {
            if (e.mftRecord == currentDir) {
              currentDir = e.parentRecord;
              break;
            }
          }
          continue;
        }

        // Find child by name.
        std::wstring wInput = widen(input);
        bool found = false;
        for (size_t idx : children) {
          if (tolower_w(cat.entries[idx].name) == tolower_w(wInput) && cat.entries[idx].isDirectory) {
            currentDir = cat.entries[idx].mftRecord;
            found = true;
            break;
          }
        }
        if (!found) {
          std::cout << "  Not found or not a directory: " << input << "\n";
        }
      }
    }

    return 0;
  } catch (const std::exception& ex) {
    Log::Error("browse", ex.what());
    if (args.telemetryOutput) Machine::result_fail(true, ex.what());
    else std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}
