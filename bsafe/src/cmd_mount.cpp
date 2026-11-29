#include "cmd_mount.h"

#include "bsafe_catalog.h"
#include "bsafe_common.h"
#include "bsafe_format.h"
#include "bsafe_log.h"
#include "bsafe_machine_output.h"
#include "bsafe_repo.h"
#include "bsafe_net.h"
#include "bsafe_virtual_volume.h"
#include "cmd_escrow_helpers.h"
#include "ntfs_reader.h"

#include <windows.h>
#include <cstdio>

#include <algorithm>
#include <conio.h>
#include <fstream>
#include <iostream>
#include <iomanip>
#include <mutex>
#include <sstream>
#include <unordered_map>

// (ProjFS and WinFsp drive mount removed; use Repo browser or CLI browse instead.)

// ---------------------------------------------------------------------------
// Utility helpers
// ---------------------------------------------------------------------------

static std::wstring tolower_w(std::wstring s) {
  for (auto& c : s) c = (wchar_t)towlower(c);
  return s;
}

static std::string format_filetime(uint64_t ft) {
  if (ft == 0) return "-";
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
  if (bytes < 1024ull * 1024 * 1024) {
    char buf[32];
    sprintf_s(buf, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
    return buf;
  }
  char buf[32];
  sprintf_s(buf, "%.2f GB", (double)bytes / (1024.0 * 1024.0 * 1024.0));
  return buf;
}

static std::wstring manifest_stem(const fs::path& manifestPath) {
  return manifestPath.stem().wstring();
}

// ---------------------------------------------------------------------------
// Interactive shell
// ---------------------------------------------------------------------------

static void print_entry_line(const CatalogEntry& e) {
  std::cout << std::left
            << std::setw(12) << (e.isDirectory ? "<DIR>" : format_size(e.fileSize))
            << std::setw(22) << format_filetime(e.modifiedTime)
            << narrow(e.name) << "\n";
}

static void print_help() {
  std::cout << "\nCommands:\n"
            << "  ls                 List current directory\n"
            << "  cd <dir>           Change directory (cd .. to go up)\n"
            << "  find <pattern>     Search for files by name (case-insensitive)\n"
            << "  get <file> <out>   Extract file to local path\n"
            << "  info <file>        Show file details (size, extents, MFT record)\n"
            << "  pwd                Print current path\n"
            << "  tree               Show directory tree (first 2 levels)\n"
            << "  help               Show this help\n"
            << "  quit               Exit\n\n";
}

static int run_interactive_shell(const Args& args,
                                 const fs::path& repoRoot,
                                 const fs::path& manifestPath,
                                 FileCatalog& cat,
                                 bool haveCatalog,
                                 std::unordered_map<uint64_t, std::wstring>& paths,
                                 std::unordered_map<uint64_t, std::vector<size_t>>& childrenOf,
                                 std::unordered_map<uint64_t, size_t>& byMft,
                                 VirtualVolume& vv,
                                 Ntfs::Volume* ntfs) {
  (void)repoRoot;
  (void)vv;
  if (!args.telemetryOutput) {
    ManifestMeta meta = ReadManifestMeta(manifestPath);
    std::cout << "\n  BSAFE Backup Browser\n"
              << "  Manifest: " << narrow(manifestPath.filename().wstring()) << "\n"
              << "  Volume:   " << meta.volume << "\n"
              << "  Date:     " << meta.ts << "\n";
    if (haveCatalog) {
      std::cout << "  Catalog:  " << cat.entries.size() << " files/directories\n";
    } else {
      std::cout << "  Catalog:  not available (file extraction still works via 'get')\n";
    }
    print_help();
  }

  uint64_t cwd = 5;
  std::string prompt_path = "\\";

  while (true) {
    if (g_cancel.load()) break;
    std::cout << narrow(L"BSAFE:" + widen(prompt_path)) << "> " << std::flush;

    std::string line;
    if (!std::getline(std::cin, line)) break;
    if (line.empty()) continue;

    std::istringstream iss(line);
    std::string cmd;
    iss >> cmd;
    for (auto& c : cmd) c = (char)tolower((unsigned char)c);

    if (cmd == "quit" || cmd == "exit" || cmd == "q") break;

    if (cmd == "help" || cmd == "?") { print_help(); continue; }

    if (cmd == "pwd") {
      auto pit = paths.find(cwd);
      std::cout << "  " << (pit != paths.end() ? narrow(pit->second) : "\\") << "\n";
      continue;
    }

    if (cmd == "ls" || cmd == "dir") {
      if (!haveCatalog) {
        std::cout << "  No catalog available. Use 'get <ntfs_path> <output>' for direct extraction.\n";
        continue;
      }
      auto it = childrenOf.find(cwd);
      if (it == childrenOf.end() || it->second.empty()) {
        std::cout << "  (empty directory)\n";
        continue;
      }

      std::vector<size_t> sorted = it->second;
      std::sort(sorted.begin(), sorted.end(), [&](size_t a, size_t b) {
        const auto& ea = cat.entries[a];
        const auto& eb = cat.entries[b];
        if (ea.isDirectory != eb.isDirectory) return ea.isDirectory > eb.isDirectory;
        return tolower_w(ea.name) < tolower_w(eb.name);
      });

      std::cout << "\n"
                << std::left << std::setw(12) << "Size"
                << std::setw(22) << "Modified"
                << "Name\n"
                << std::string(11, '-') << " " << std::string(21, '-') << " " << std::string(40, '-') << "\n";

      uint64_t totalSize = 0;
      uint32_t fileCount = 0, dirCount = 0;
      for (size_t idx : sorted) {
        const auto& e = cat.entries[idx];
        print_entry_line(e);
        if (e.isDirectory) ++dirCount;
        else { ++fileCount; totalSize += e.fileSize; }
      }
      std::cout << "\n  " << dirCount << " dir(s), " << fileCount << " file(s), "
                << format_size(totalSize) << " total\n";
      continue;
    }

    if (cmd == "cd") {
      if (!haveCatalog) { std::cout << "  No catalog available.\n"; continue; }
      std::string rest;
      std::getline(iss >> std::ws, rest);
      if (rest.empty()) { cwd = 5; prompt_path = "\\"; continue; }
      if (rest == "..") {
        auto mit = byMft.find(cwd);
        if (mit != byMft.end()) {
          cwd = cat.entries[mit->second].parentRecord;
          auto pit = paths.find(cwd);
          prompt_path = (pit != paths.end()) ? narrow(pit->second) : "\\";
        }
        continue;
      }
      if (rest == "\\" || rest == "/") { cwd = 5; prompt_path = "\\"; continue; }

      std::wstring wName = widen(rest);
      bool found = false;
      auto cit = childrenOf.find(cwd);
      if (cit != childrenOf.end()) {
        for (size_t idx : cit->second) {
          if (tolower_w(cat.entries[idx].name) == tolower_w(wName) && cat.entries[idx].isDirectory) {
            cwd = cat.entries[idx].mftRecord;
            auto pit = paths.find(cwd);
            prompt_path = (pit != paths.end()) ? narrow(pit->second) : "\\";
            found = true;
            break;
          }
        }
      }
      if (!found) std::cout << "  Not found or not a directory: " << rest << "\n";
      continue;
    }

    if (cmd == "find" || cmd == "search") {
      if (!haveCatalog) { std::cout << "  No catalog available.\n"; continue; }
      std::string pattern;
      std::getline(iss >> std::ws, pattern);
      if (pattern.empty()) { std::cout << "  Usage: find <pattern>\n"; continue; }
      std::wstring wp = tolower_w(widen(pattern));
      uint32_t count = 0;
      const uint32_t maxResults = 200;

      std::cout << "\n"
                << std::left << std::setw(12) << "Size"
                << std::setw(22) << "Modified"
                << "Path\n"
                << std::string(11, '-') << " " << std::string(21, '-') << " " << std::string(60, '-') << "\n";

      for (size_t i = 0; i < cat.entries.size() && count < maxResults; ++i) {
        const auto& e = cat.entries[i];
        std::wstring ln = tolower_w(e.name);
        if (ln.find(wp) != std::wstring::npos) {
          auto pit = paths.find(e.mftRecord);
          std::wstring fp = (pit != paths.end()) ? pit->second : e.name;
          std::cout << std::left
                    << std::setw(12) << (e.isDirectory ? "<DIR>" : format_size(e.fileSize))
                    << std::setw(22) << format_filetime(e.modifiedTime)
                    << narrow(fp) << "\n";
          ++count;
        }
      }
      if (count == 0) std::cout << "  No matches.\n";
      else if (count >= maxResults) std::cout << "  ... (showing first " << maxResults << " results)\n";
      std::cout << "\n  " << count << " result(s)\n";
      continue;
    }

    if (cmd == "get" || cmd == "extract") {
      std::string ntfsPath, outPath;
      iss >> std::ws;
      if (iss.peek() == '"') {
        iss.get();
        std::getline(iss, ntfsPath, '"');
        iss >> std::ws;
      } else {
        iss >> ntfsPath;
      }
      if (iss.peek() == '"') {
        iss.get();
        std::getline(iss, outPath, '"');
      } else {
        iss >> outPath;
      }

      if (ntfsPath.empty() || outPath.empty()) {
        std::cout << "  Usage: get <ntfs_path> <local_output_path>\n"
                  << "  Example: get \\Users\\Admin\\report.pdf C:\\Recovery\\report.pdf\n";
        continue;
      }

      if (ntfsPath[0] != '\\' && ntfsPath[0] != '/') {
        if (prompt_path == "\\")
          ntfsPath = "\\" + ntfsPath;
        else
          ntfsPath = prompt_path + "\\" + ntfsPath;
      }

      // Normalize output path (strip trailing slashes) so we create a file, not a directory named like the file.
      while (outPath.size() > 1 && (outPath.back() == '\\' || outPath.back() == '/')) outPath.pop_back();

      if (!ntfs) {
        std::cout << "  NTFS reader not available. Cannot extract files.\n";
        continue;
      }

      try {
        std::wcout << L"  Extracting: " << widen(ntfsPath) << L"\n";
        ntfs->ExtractFileByPath(widen(ntfsPath), fs::path(outPath));
        std::cout << "  Saved to: " << outPath << "\n";
      } catch (const std::exception& ex) {
        std::cout << "  Extract failed: " << ex.what() << "\n";
      }
      continue;
    }

    if (cmd == "info") {
      if (!haveCatalog) { std::cout << "  No catalog available.\n"; continue; }
      std::string name;
      std::getline(iss >> std::ws, name);
      if (name.empty()) { std::cout << "  Usage: info <filename>\n"; continue; }
      std::wstring wName = widen(name);
      const CatalogEntry* found = nullptr;
      auto cit = childrenOf.find(cwd);
      if (cit != childrenOf.end()) {
        for (size_t idx : cit->second) {
          if (tolower_w(cat.entries[idx].name) == tolower_w(wName)) {
            found = &cat.entries[idx];
            break;
          }
        }
      }
      if (!found) {
        for (const auto& e : cat.entries) {
          if (tolower_w(e.name) == tolower_w(wName)) { found = &e; break; }
        }
      }
      if (!found) { std::cout << "  Not found: " << name << "\n"; continue; }
      auto pit = paths.find(found->mftRecord);
      std::cout << "  Name:     " << narrow(found->name) << "\n"
                << "  Path:     " << (pit != paths.end() ? narrow(pit->second) : "?") << "\n"
                << "  Size:     " << format_size(found->fileSize) << " (" << found->fileSize << " bytes)\n"
                << "  Type:     " << (found->isDirectory ? "Directory" : "File") << "\n"
                << "  Modified: " << format_filetime(found->modifiedTime) << "\n"
                << "  MFT#:     " << found->mftRecord << "\n"
                << "  Parent#:  " << found->parentRecord << "\n"
                << "  Extents:  " << found->extents.size() << "\n";
      for (size_t i = 0; i < found->extents.size(); ++i) {
        std::cout << "    [" << i << "] offset=" << found->extents[i].first
                  << " length=" << found->extents[i].second
                  << " (" << format_size(found->extents[i].second) << ")\n";
      }
      continue;
    }

    if (cmd == "tree") {
      if (!haveCatalog) { std::cout << "  No catalog available.\n"; continue; }
      auto cit = childrenOf.find(cwd);
      if (cit == childrenOf.end()) { std::cout << "  (empty)\n"; continue; }
      std::vector<size_t> dirs;
      for (size_t idx : cit->second) {
        if (cat.entries[idx].isDirectory) dirs.push_back(idx);
      }
      std::sort(dirs.begin(), dirs.end(), [&](size_t a, size_t b) {
        return tolower_w(cat.entries[a].name) < tolower_w(cat.entries[b].name);
      });
      for (size_t idx : dirs) {
        const auto& e = cat.entries[idx];
        std::cout << "  " << narrow(e.name) << "/\n";
        auto sub = childrenOf.find(e.mftRecord);
        if (sub != childrenOf.end()) {
          uint32_t shown = 0;
          for (size_t si : sub->second) {
            if (shown >= 10) {
              std::cout << "    ... and " << (sub->second.size() - shown) << " more\n";
              break;
            }
            const auto& se = cat.entries[si];
            std::cout << "    " << (se.isDirectory ? "[DIR] " : "      ") << narrow(se.name) << "\n";
            ++shown;
          }
        }
      }
      continue;
    }

    std::cout << "  Unknown command: " << cmd << ". Type 'help' for commands.\n";
  }

  if (!args.telemetryOutput) std::cout << "Bye.\n";
  return 0;
}

// ---------------------------------------------------------------------------
// cmd_mount: entry point (interactive shell only)
// ---------------------------------------------------------------------------

int cmd_mount(const Args& args) {
  try {
    ConnectIfRequested(args);
    InstallConsoleCancelHandler();

    if (args.repo.empty()) throw std::runtime_error(kRepoRequiredMsg);

    std::wstring repoNormalizedW = NormalizeUncPath(args.repo);
    fs::path repoRoot(repoNormalizedW);
    auto escrowUnlock = CmdEscrow::OpenUnlockIfRequested(args, repoRoot);
    fs::path manifestPath = ResolveManifestPath(repoRoot, args.manifestPath, args.at, args.useLatest);
    std::wstring stem = manifest_stem(manifestPath);

    // Decrypt if needed.
    DecryptionKeyGuard keyGuard;
    const uint8_t* decKey = LoadDecryptionKeyIfNeeded(repoRoot, args.passwordSource, keyGuard)
                              ? keyGuard.key.data() : nullptr;

    // Load catalog for fast browsing.
    FileCatalog cat;
    bool haveCatalog = LoadCatalogFromRepo(repoRoot, stem, cat);

    // Resolve paths.
    std::unordered_map<uint64_t, std::wstring> paths;
    if (haveCatalog) ResolveCatalogPaths(cat, paths);

    // Build parent -> children index for fast directory listing.
    std::unordered_map<uint64_t, std::vector<size_t>> childrenOf;
    if (haveCatalog) {
      for (size_t i = 0; i < cat.entries.size(); ++i)
        childrenOf[cat.entries[i].parentRecord].push_back(i);
    }

    // Build mft -> entry index.
    std::unordered_map<uint64_t, size_t> byMft;
    if (haveCatalog) {
      for (size_t i = 0; i < cat.entries.size(); ++i)
        byMft[cat.entries[i].mftRecord] = i;
    }

    // Open VirtualVolume for file extraction (reads directly from packs).
    VirtualVolume::Options vvOpt{};
    vvOpt.bestEffort = args.bestEffort;
    vvOpt.cacheChunks = 128;
    vvOpt.decryptionKey = decKey;
    VirtualVolume vv(repoRoot, manifestPath, vvOpt);

    // NTFS reader on top of virtual volume for file extraction.
    std::unique_ptr<Ntfs::Volume> ntfs;
    try {
      ntfs = std::make_unique<Ntfs::Volume>(vv);
    } catch (const std::exception& ex) {
      Log::Warn("mount", std::string("NTFS reader init failed (file extraction may not work): ") + ex.what());
    }

    if (args.noConsole) {
      if (AllocConsole()) {
        FILE* fp = nullptr;
        if (freopen_s(&fp, "CONOUT$", "w", stdout) == 0) (void)fp;
        if (freopen_s(&fp, "CONOUT$", "w", stderr) == 0) (void)fp;
        if (freopen_s(&fp, "CONIN$", "r", stdin) == 0) (void)fp;
        std::cout.clear();
        std::cerr.clear();
        std::cin.clear();
      }
    }

    return run_interactive_shell(args, repoRoot, manifestPath, cat, haveCatalog, paths, childrenOf, byMft, vv, ntfs.get());

  } catch (const std::exception& ex) {
    Log::Error("mount", ex.what());
    if (args.telemetryOutput) Machine::result_fail(true, ex.what());
    else std::cerr << "ERROR: " << ex.what() << "\n" << std::flush;
    return 2;
  }
}
