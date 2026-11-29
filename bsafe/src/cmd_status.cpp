#include "cmd_status.h"

#include "backup_state.h"
#include "bsafe_common.h"
#include "bsafe_format.h"
#include "bsafe_log.h"
#include "bsafe_machine_output.h"
#include "bsafe_net.h"
#include "bsafe_recovery.h"
#include "bsafe_repo.h"
#include "bsafe_report.h"
#include "repo_cleanup.h"

#include <iostream>
#include <map>
#include <set>
#include <vector>

static uint64_t file_size_ec(const fs::path& p) {
  std::error_code ec;
  auto sz = fs::file_size(p, ec);
  return ec ? 0 : (uint64_t)sz;
}

int cmd_status(const Args& args) {
  try {
    ConnectIfRequested(args);
    if (args.repo.empty()) throw std::runtime_error(kRepoRequiredMsg);

    fs::path repoRoot(args.repo);
    if (!fs::exists(repoRoot)) throw std::runtime_error("Repo path does not exist: " + narrow(repoRoot.wstring()));

    const bool mo = args.telemetryOutput;
    if (!mo) {
      std::cout << "STATUS\n";
      std::cout << "repo\t" << narrow(repoRoot.wstring()) << "\n";
    } else {
      Machine::key(true, "REPO", narrow(repoRoot.wstring()));
    }

    const bool markerEncrypted = IsRepoEncrypted(repoRoot);
    const bool encryptedChunks = RepoHasEncryptedChunksBestEffort(repoRoot);
    const bool repoEncrypted = markerEncrypted || encryptedChunks;
    if (!mo) {
      std::cout << "encrypted\t" << (repoEncrypted ? "yes" : "no") << "\n";
    } else {
      Machine::key(true, "ENCRYPTED", repoEncrypted ? "1" : "0");
    }
    if (mo) {
      Machine::key(true, "ENCRYPTION_MARKER", markerEncrypted ? "1" : "0");
      Machine::key(true, "ENCRYPTED_CHUNKS", encryptedChunks ? "1" : "0");
    } else {
      std::cout << "encryption_marker\t" << (markerEncrypted ? "yes" : "no") << "\n";
      std::cout << "encrypted_chunks\t" << (encryptedChunks ? "yes" : "no") << "\n";
    }

    // Lock
    const fs::path lockPath = RepoLockPath(repoRoot);
    RepoLockInfo lock = ReadRepoLockInfo(repoRoot);
    if (lock.present) {

      if (!mo) {
        std::cout << "lock\tpresent\n";
        std::cout << "lock_pid\t" << lock.pid << "\n";
        if (!lock.ts.empty()) std::cout << "lock_ts\t" << lock.ts << "\n";
        std::cout << "lock_running\t" << (lock.running ? "yes" : "no") << "\n";
      } else {
        Machine::key(true, "LOCK", "present");
        Machine::key(true, "LOCK_PID", (uint64_t)lock.pid);
        Machine::key(true, "LOCK_TS", lock.ts);
        Machine::key(true, "LOCK_RUNNING", lock.running ? "1" : "0");
      }
    } else {
      if (!mo) std::cout << "lock\tnone\n";
      else Machine::key(true, "LOCK", "none");
    }

    // Repo files
    const fs::path indexPath = RepoIndexPath(repoRoot);
    const fs::path indexChkPath = RepoIndexChkPath(repoRoot);
    const fs::path packsDir = RepoPacksDir(repoRoot);
    const fs::path manDir = RepoManifestsDir(repoRoot);
    const fs::path incDir = RepoManifestsTempDir(repoRoot);

    if (mo) {
      Machine::key(true, "INDEX_BYTES", file_size_ec(indexPath));
      Machine::key(true, "INDEX_CHK_BYTES", file_size_ec(indexChkPath));
    } else {
      std::cout << "index_bytes\t" << file_size_ec(indexPath) << "\n";
      std::cout << "index_chk_bytes\t" << file_size_ec(indexChkPath) << "\n";
    }

    // Packs summary
    uint64_t packCount = 0;
    uint64_t packBytes = 0;
    uint32_t maxPackId = 0;
    if (fs::exists(packsDir)) {
      for (const auto& de : fs::directory_iterator(packsDir)) {
        if (!de.is_regular_file()) continue;
        const auto p = de.path();
        if (p.extension() != ".bspack") continue;
        packCount++;
        packBytes += file_size_ec(p);
        const std::wstring fn = p.filename().wstring();
        if (fn.size() >= 6) {
          try {
            uint32_t id = (uint32_t)std::stoul(fn.substr(0, 6));
            if (id > maxPackId) maxPackId = id;
          } catch (...) {}
        }
      }
    }
    if (!mo) {
      std::cout << "packs_count\t" << packCount << "\n";
      std::cout << "packs_bytes\t" << packBytes << "\n";
      std::cout << "packs_max_id\t" << maxPackId << "\n";
    } else {
      Machine::key(true, "PACKS_COUNT", packCount);
      Machine::key(true, "PACKS_BYTES", packBytes);
      Machine::key(true, "PACKS_MAX_ID", (uint64_t)maxPackId);
    }

    // Manifest (snapshot) count for GUI
    uint64_t manifestCount = 0;
    if (fs::exists(manDir)) {
      for (const auto& de : fs::directory_iterator(manDir)) {
        if (!de.is_regular_file()) continue;
        if (de.path().extension() == ".bsm") ++manifestCount;
      }
    }
    uint64_t diskManifestCount = 0;
    fs::path disksDir = RepoDisksDir(repoRoot);
    if (fs::exists(disksDir)) {
      for (const auto& de : fs::directory_iterator(disksDir)) {
        if (!de.is_regular_file()) continue;
        if (de.path().extension() == ".bdm") ++diskManifestCount;
      }
    }
    if (mo) {
      Machine::key(true, "MANIFEST_COUNT", manifestCount);
      Machine::key(true, "DISK_MANIFEST_COUNT", diskManifestCount);
    }

    // Incomplete attempts
    std::map<std::wstring, IncompleteAttempt> inc = ScanIncompleteAttempts(incDir);

    if (!mo) {
      std::cout << "incomplete_count\t" << inc.size() << "\n";
      for (const auto& [base, item] : inc) {
        std::cout << "incomplete\t" << narrow(base) << "\t"
                  << (item.statePath.empty() ? "-" : narrow(item.statePath.filename().wstring())) << "\t"
                  << (item.tmpPath.empty() ? "-" : narrow(item.tmpPath.filename().wstring())) << "\t"
                  << "extentIndex=" << item.st.extentIndex << "\t"
                  << "extentOffset=" << (unsigned long long)item.st.extentOffset << "\n";
      }
    } else {
      Machine::key(true, "INCOMPLETE_COUNT", (uint64_t)inc.size());
      for (const auto& [base, item] : inc) {
        std::ostringstream rest;
        rest << narrow(base) << "\t"
             << (item.statePath.empty() ? "-" : narrow(item.statePath.filename().wstring())) << "\t"
             << (item.tmpPath.empty() ? "-" : narrow(item.tmpPath.filename().wstring())) << "\t"
             << item.st.extentIndex << "\t" << (unsigned long long)item.st.extentOffset;
        Machine::line(true, "INCOMPLETE", rest.str());
      }
    }

    if (args.cleanupStale) {
      if (lock.present && !lock.parsed) {
        throw std::runtime_error("Refusing --cleanup-stale: repo.lock exists but could not be parsed safely (missing pid/ts).");
      }
      if (lock.running) {
        throw std::runtime_error("Refusing --cleanup-stale: repo.lock indicates an active process is using this repo (pid=" + std::to_string(lock.pid) + ").");
      }
      uint64_t deletedLock = 0;
      if (fs::exists(lockPath) && lock.parsed && lock.pid != 0 && !lock.running) {
        std::error_code ec;
        bool ok = fs::remove(lockPath, ec);
        if (ok && !ec) deletedLock = 1;
      }

      std::vector<CleanupAction> plan = PlanStaleIncompleteCleanup(repoRoot, inc);
      CleanupSummary s = ExecuteCleanupPlan(plan, false);

      if (!mo) {
        std::cout << "cleanup_deleted_lock\t" << deletedLock << "\n";
        std::cout << "cleanup_deleted_state\t" << s.deletedState << "\n";
        std::cout << "cleanup_deleted_tmp\t" << s.deletedTmp << "\n";
      } else {
        Machine::key(true, "CLEANUP_DELETED_LOCK", deletedLock);
        Machine::key(true, "CLEANUP_DELETED_STATE", s.deletedState);
        Machine::key(true, "CLEANUP_DELETED_TMP", s.deletedTmp);
      }
    }

    if (args.planCleanup) {
      if (lock.present && !lock.parsed) {
        throw std::runtime_error("Refusing --plan-cleanup: repo.lock exists but could not be parsed safely (missing pid/ts).");
      }
      std::vector<CleanupAction> plan = PlanStaleIncompleteCleanup(repoRoot, inc);
      RepackTmpState repack = ScanRepackTmpState(repoRoot);
      {
        std::vector<CleanupAction> rp = PlanStaleRepackTmpCleanup(repoRoot, repack);
        plan.insert(plan.end(), rp.begin(), rp.end());
      }

      if (!mo) {
        std::cout << "cleanup_plan_files\t" << plan.size() << "\n";
        for (const auto& a : plan) {
          std::cout << "cleanup_plan_delete\t" << narrow(a.path.filename().wstring()) << "\t" << a.reason << (a.isDir ? "\t(dir)" : "") << "\n";
        }
      } else {
        Machine::key(true, "CLEANUP_PLAN_FILES", (uint64_t)plan.size());
        for (const auto& a : plan) {
          Machine::line(true, "CLEANUP_PLAN_DELETE", narrow(a.path.filename().wstring()) + "\t" + a.reason + (a.isDir ? "\tdir" : "\tfile"));
        }
      }
    }

    // Repack staging status
    RepackTmpState repack = ScanRepackTmpState(repoRoot);
    if (!mo) {
      std::cout << "repack_tmp_present\t" << (repack.present ? "yes" : "no") << "\n";
      std::cout << "repack_tmp_ready\t" << (repack.ready ? "yes" : "no") << "\n";
      if (repack.present && repack.ready) {
        std::cout << "repack_note\tREADY marker present. Run: bsafe.exe repack --repo <path> to complete swap.\n";
      }
    } else {
      Machine::key(true, "REPACK_TMP_PRESENT", repack.present ? "1" : "0");
      Machine::key(true, "REPACK_TMP_READY", repack.ready ? "1" : "0");
    }

    // Unknown directories in repo/ data dir (staging detection)
    {
      const std::set<std::wstring> knownDirs = { L"packs", L"manifests", L"disks", L"gc", L"repack_tmp", L"logs", L"boot", L"reports" };
      fs::path dataDir = RepoDataDir(repoRoot);
      std::error_code ec;
      for (const auto& entry : fs::directory_iterator(dataDir, ec)) {
        if (ec) break;
        if (!entry.is_directory()) continue;
        std::wstring name = entry.path().filename().wstring();
        bool known = knownDirs.count(name) > 0 || name.find(L"repack_bak_") == 0;
        if (!known) {
          if (!mo) std::cout << "unknown_dir\t" << narrow(name) << "\tunsafe to cleanup (not a known staging directory)\n";
          else Machine::line(true, "UNKNOWN_DIR", narrow(name));
        }
      }
    }

    // Last run report from bsafe.bst
    {
      RunReport lastRun;
      if (Report::ReadLastRunFromBst(repoRoot, lastRun)) {
        if (!mo) {
          std::cout << "\nlast_run\n";
          std::cout << "  operation\t" << lastRun.operation << "\n";
          std::cout << "  result\t" << lastRun.result << "\n";
          std::cout << "  machine\t" << lastRun.machine << "\n";
          if (!lastRun.volume.empty()) std::cout << "  volume\t" << lastRun.volume << "\n";
          if (!lastRun.manifest.empty()) std::cout << "  manifest\t" << lastRun.manifest << "\n";
          std::cout << "  started\t" << lastRun.startedUtc << "\n";
          std::cout << "  finished\t" << lastRun.finishedUtc << "\n";
          std::cout << "  duration\t" << lastRun.durationSeconds << "s\n";
          if (lastRun.bytesProcessed) std::cout << "  bytes\t\t" << lastRun.bytesProcessed << "\n";
          if (!lastRun.errorMessage.empty()) std::cout << "  error\t\t" << lastRun.errorMessage << "\n";
          for (const auto& w : lastRun.warnings) std::cout << "  warning\t" << w << "\n";
        } else {
          Machine::key(true, "LAST_OP", lastRun.operation);
          Machine::key(true, "LAST_RESULT", lastRun.result);
          Machine::key(true, "LAST_STARTED", lastRun.startedUtc);
          Machine::key(true, "LAST_FINISHED", lastRun.finishedUtc);
          Machine::key(true, "LAST_DURATION", (uint64_t)lastRun.durationSeconds);
          if (!lastRun.errorMessage.empty()) Machine::key(true, "LAST_ERROR", lastRun.errorMessage);
        }
      }
    }

    // Effective retention (bst <retention> or plan keepDays; for dashboard)
    {
      uint32_t keepDays = 90;
      bool keepLatest = true;
      Recovery::ReadEffectiveRepoRetention(repoRoot, keepDays, keepLatest);
      if (!mo) {
        std::cout << "retention\tkeep-days=" << keepDays << " keep-latest=" << (keepLatest ? "yes" : "no") << "\n";
      } else {
        Machine::key(true, "RETENTION_DAYS", (uint64_t)keepDays);
        Machine::key(true, "RETENTION_KEEP_LATEST", keepLatest ? "1" : "0");
      }
    }

    if (args.telemetryOutput) Machine::result_ok(true);
    return 0;
  } catch (const std::exception& ex) {
    Log::Error("status", ex.what());
    if (args.telemetryOutput) Machine::result_fail(true, ex.what());
    else std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}

