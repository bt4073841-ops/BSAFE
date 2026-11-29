// Copyright (C) BSAFE Software
//
// See state_store.h for design notes (BENDOC Task 3 spike).

#include "state_store.h"

#include <windows.h>

#include <algorithm>
#include <fstream>
#include <string>
#include <system_error>

namespace bsafe::service {

namespace fs = std::filesystem;

FilePerLineStateStore::FilePerLineStateStore(fs::path root)
    : root_(std::move(root)) {}

fs::path FilePerLineStateStore::path_for_set(const std::string& setName) const {
  // setName arrives narrow (ASCII) and represents a stable, code-controlled
  // identifier (e.g. "cmd_dedup"). We do not accept operator input here, so a
  // simple narrow -> wide append is sufficient and intentional. The legacy
  // cmd_dedup persistence path was a single file (no .txt suffix); the new
  // setName-scoped layout adds the suffix so future sets get their own file.
  std::wstring wname;
  wname.reserve(setName.size());
  for (char c : setName) {
    wname.push_back(static_cast<wchar_t>(static_cast<unsigned char>(c)));
  }
  return root_ / (wname + L".txt");
}

FilePerLineStateStore::CachedSet&
FilePerLineStateStore::ensure_loaded_locked(const std::string& setName) {
  auto& set = sets_[setName];
  if (set.loaded) return set;
  set.loaded = true;
  std::ifstream f(path_for_set(setName), std::ios::binary);
  if (!f.good()) return set;
  std::string line;
  while (std::getline(f, line)) {
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
      line.pop_back();
    }
    if (line.empty()) continue;
    // Duplicate-tolerant load: legacy files written by a buggy build
    // could in principle contain repeats; we keep only the first
    // occurrence to preserve FIFO order.
    if (std::find(set.order.begin(), set.order.end(), line) == set.order.end()) {
      set.order.push_back(line);
    }
  }
  return set;
}

void FilePerLineStateStore::flush_locked(const std::string& setName,
                                         const CachedSet& set) {
  // Same atomic-rename pattern as updater_state.cpp and the legacy
  // cmd_dedup flush. We collect into <path>.tmp.<pid> first and then
  // MoveFileExW with MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH
  // so a crash mid-write never leaves a half-written file behind.
  std::error_code ec;
  const fs::path target = path_for_set(setName);
  fs::create_directories(target.parent_path(), ec);
  fs::path tmp = target;
  tmp += L".tmp." +
         std::to_wstring(static_cast<unsigned long long>(GetCurrentProcessId()));
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f.good()) return;
    for (const auto& v : set.order) f << v << '\n';
    f.flush();
    if (!f.good()) {
      fs::remove(tmp, ec);
      return;
    }
  }
  if (!MoveFileExW(tmp.c_str(), target.c_str(),
                   MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    fs::remove(tmp, ec);
  }
}

std::vector<std::string> FilePerLineStateStore::load_set(
    const std::string& setName) {
  std::lock_guard<std::mutex> lock(mtx_);
  const auto& set = ensure_loaded_locked(setName);
  return set.order;
}

bool FilePerLineStateStore::add_to_set_bounded(const std::string& setName,
                                               const std::string& value,
                                               std::size_t maxEntries) {
  if (value.empty()) return false;
  std::lock_guard<std::mutex> lock(mtx_);
  auto& set = ensure_loaded_locked(setName);
  if (std::find(set.order.begin(), set.order.end(), value) != set.order.end()) {
    return false;
  }
  set.order.push_back(value);
  while (set.order.size() > maxEntries) {
    set.order.erase(set.order.begin());
  }
  flush_locked(setName, set);
  return true;
}

}  // namespace bsafe::service
