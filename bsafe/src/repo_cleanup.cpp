#include "repo_cleanup.h"

#include "bsafe_common.h"
#include "bsafe_format.h"

#include <chrono>
#include <sstream>

static std::string read_text_best_effort(const fs::path& p) {
  UniqueHandle h(CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!h) return "";
  std::string out;
  out.reserve(256);
  uint8_t buf[512];
  while (true) {
    DWORD got = 0;
    if (!ReadFile(h.get(), buf, (DWORD)sizeof(buf), &got, nullptr)) break;
    if (got == 0) break;
    out.append((const char*)buf, (size_t)got);
    if (out.size() > 4096) break;
  }
  return out;
}

static bool try_parse_lock_pid_ts_start_host(const std::string& s, DWORD& pidOut, std::string& tsOut,
                                             uint64_t& startOut, std::string& hostOut) {
  pidOut = 0;
  tsOut.clear();
  startOut = 0;
  hostOut.clear();
  std::istringstream iss(s);
  std::string line;
  while (std::getline(iss, line)) {
    if (line.rfind("pid=", 0) == 0) {
      try { pidOut = (DWORD)std::stoul(line.substr(4)); } catch (...) {}
    } else if (line.rfind("start=", 0) == 0) {
      try { startOut = (uint64_t)std::stoull(line.substr(6)); } catch (...) {}
    } else if (line.rfind("host=", 0) == 0) {
      hostOut = line.substr(5);
    } else if (line.rfind("ts=", 0) == 0) {
      tsOut = line.substr(3);
    }
  }
  return pidOut != 0;
}

static std::string lower_ascii(std::string s) {
  for (char& c : s) {
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
  }
  return s;
}

static bool lock_mtime_is_stale(const fs::path& lockPath) {
  std::error_code ec;
  auto t = fs::last_write_time(lockPath, ec);
  if (ec) return false;
  auto now = decltype(t)::clock::now();
  auto age = std::chrono::duration_cast<std::chrono::seconds>(now - t).count();
  return age > 5 * 60;
}

static bool is_pid_running(DWORD pid) {
  UniqueHandle ph(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
  if (!ph) return false;
  DWORD code = 0;
  if (!GetExitCodeProcess(ph.get(), &code)) return false;
  return code == STILL_ACTIVE;
}

static uint64_t process_start_time_100ns(DWORD pid) {
  UniqueHandle ph(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
  if (!ph) return 0;
  FILETIME ftCreate{}, ftExit{}, ftKernel{}, ftUser{};
  if (!GetProcessTimes(ph.get(), &ftCreate, &ftExit, &ftKernel, &ftUser)) return 0;
  ULARGE_INTEGER u{};
  u.LowPart = ftCreate.dwLowDateTime;
  u.HighPart = ftCreate.dwHighDateTime;
  return (uint64_t)u.QuadPart;
}

RepoLockInfo ReadRepoLockInfo(const fs::path& repoRoot) {
  RepoLockInfo out{};
  const fs::path lockPath = RepoLockPath(repoRoot);
  out.present = fs::exists(lockPath);
  if (!out.present) return out;
  std::string info = read_text_best_effort(lockPath);
  uint64_t recordedStart = 0;
  std::string host;
  out.parsed = try_parse_lock_pid_ts_start_host(info, out.pid, out.ts, recordedStart, host);
  if (!host.empty() && lower_ascii(host) != lower_ascii(narrow(get_machine_name()))) {
    out.running = !lock_mtime_is_stale(lockPath);
    return out;
  }
  out.running = (out.pid != 0) ? is_pid_running(out.pid) : false;
  if (out.running && recordedStart != 0) {
    const uint64_t actualStart = process_start_time_100ns(out.pid);
    if (actualStart != 0 && actualStart != recordedStart) out.running = false;
  }
  return out;
}

std::map<std::wstring, IncompleteAttempt> ScanIncompleteAttempts(const fs::path& incompleteDir) {
  std::map<std::wstring, IncompleteAttempt> inc;
  if (!fs::exists(incompleteDir)) return inc;
  for (const auto& de : fs::directory_iterator(incompleteDir)) {
    if (!de.is_regular_file()) continue;
    const auto p = de.path();
    const std::wstring fn = p.filename().wstring();
    if (fn.size() >= 10 && fn.rfind(L".bsm.state") == fn.size() - 10) {
      std::wstring base = fn.substr(0, fn.size() - std::wstring(L".state").size());
      auto& item = inc[base];
      item.baseManifest = base;
      item.statePath = p;
      item.haveState = LoadBackupState(p, item.st);
    } else if (fn.find(L".bsm.tmp.") != std::wstring::npos) {
      size_t pos = fn.find(L".bsm.tmp.");
      if (pos != std::wstring::npos) {
        std::wstring base = fn.substr(0, pos + 4); // include ".bsm"
        auto& item = inc[base];
        item.baseManifest = base;
        item.tmpPath = p;
      }
    } else if (fn.find(L".bsm.state.tmp") != std::wstring::npos) {
      // BackupStateAtomic writes "<manifest>.bsm.state.tmp" then renames; crashes can leave it behind.
      size_t pos = fn.find(L".bsm.state.tmp");
      if (pos != std::wstring::npos) {
        std::wstring base = fn.substr(0, pos + 4); // include ".bsm"
        auto& item = inc[base];
        item.baseManifest = base;
        item.orphanTemps.push_back(p);
      }
    }
  }
  return inc;
}

static bool is_missing_snapshot_error(DWORD e) {
  return e == ERROR_FILE_NOT_FOUND
      || e == ERROR_PATH_NOT_FOUND
      || e == ERROR_INVALID_NAME
      || e == ERROR_NOT_READY
      || e == ERROR_BAD_PATHNAME;
}

bool SnapshotDeviceLooksPresent(const std::wstring& snapshotDeviceNoSlash) {
  if (snapshotDeviceNoSlash.empty()) return false;
  UniqueHandle h(CreateFileW(
    snapshotDeviceNoSlash.c_str(),
    GENERIC_READ,
    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
    nullptr,
    OPEN_EXISTING,
    FILE_ATTRIBUTE_NORMAL,
    nullptr
  ));
  if (h) return true;
  DWORD e = GetLastError();
  // Conservative: access denied or other errors might mean it's present but inaccessible.
  if (!is_missing_snapshot_error(e)) return true;
  return false;
}

std::vector<CleanupAction> PlanStaleIncompleteCleanup(const fs::path& repoRoot,
                                                      const std::map<std::wstring, IncompleteAttempt>& inc) {
  std::vector<CleanupAction> plan;
  const fs::path manDir = RepoManifestsDir(repoRoot);

  for (const auto& [base, item] : inc) {
    const fs::path finalManifest = manDir / fs::path(base);

    bool shouldDelete = false;
    std::string reason;

    if (fs::exists(finalManifest)) {
      shouldDelete = true;
      reason = "final_manifest_exists";
    } else if (!item.statePath.empty() && item.haveState) {
      std::wstring dev = item.st.snapshotDevice;
      while (!dev.empty() && (dev.back() == L'\\' || dev.back() == L'/')) dev.pop_back();
      if (dev.empty()) {
        shouldDelete = true;
        reason = "missing_snapshot_device_in_state";
      } else if (!SnapshotDeviceLooksPresent(dev)) {
        shouldDelete = true;
        reason = "snapshot_device_missing";
      }
    } else if (!item.statePath.empty() && !item.haveState) {
      shouldDelete = true;
      reason = "unreadable_state";
    } else if (item.statePath.empty() && !item.tmpPath.empty()) {
      shouldDelete = true;
      reason = "tmp_without_state";
    }

    // Orphan temps are always safe to remove (best-effort), even if the attempt is resumable.
    for (const auto& tp : item.orphanTemps) plan.push_back({ tp, "orphan_tmp", false });

    if (!shouldDelete) continue;

    if (!item.statePath.empty()) plan.push_back({ item.statePath, reason, false });
    if (!item.tmpPath.empty()) plan.push_back({ item.tmpPath, reason, false });
  }

  return plan;
}

static bool remove_file_best_effort(const fs::path& p) {
  std::error_code ec;
  bool ok = fs::remove(p, ec);
  return ok && !ec;
}

RepackTmpState ScanRepackTmpState(const fs::path& repoRoot) {
  RepackTmpState st{};
  const fs::path stageRoot = RepoDataDir(repoRoot) / "repack_tmp";
  const fs::path ready = stageRoot / "READY";
  st.present = fs::exists(stageRoot);
  st.ready = st.present && fs::exists(ready);
  return st;
}

std::vector<CleanupAction> PlanStaleRepackTmpCleanup(const fs::path& repoRoot, const RepackTmpState& st) {
  std::vector<CleanupAction> plan;
  if (!st.present) return plan;
  if (st.ready) {
    // Do not delete: repack command can complete a safe swap.
    return plan;
  }
  plan.push_back({ RepoDataDir(repoRoot) / "repack_tmp", "repack_tmp_no_ready", true });
  return plan;
}

CleanupSummary ExecuteCleanupPlan(const std::vector<CleanupAction>& plan, bool dryRun) {
  CleanupSummary s{};
  for (const auto& a : plan) {
    bool removed = false;
    if (dryRun) {
      removed = true;
    } else if (a.isDir) {
      std::error_code ec;
      (void)fs::remove_all(a.path, ec);
      removed = !ec;
    } else {
      removed = remove_file_best_effort(a.path);
    }

    if (!removed) { s.skipped++; continue; }
    if (a.isDir) {
      s.deletedDirs++;
      continue;
    }
    const std::wstring fn = a.path.filename().wstring();
    bool isState = fn.size() >= 10 && fn.rfind(L".bsm.state") == fn.size() - 10;
    bool isTmp = fn.find(L".bsm.tmp.") != std::wstring::npos;
    if (isState) s.deletedState++;
    else if (isTmp) s.deletedTmp++;
    else s.skipped++;
  }
  return s;
}

