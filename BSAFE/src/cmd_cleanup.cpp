#include "cmd_cleanup.h"

#include "bsafe_common.h"
#include "bsafe_format.h"
#include "bsafe_log.h"
#include "bsafe_machine_output.h"
#include "bsafe_net.h"
#include "repo_cleanup.h"

#include <iostream>

int cmd_cleanup(const Args& args) {
  try {
    ConnectIfRequested(args);
    if (args.repo.empty()) throw std::runtime_error(kRepoRequiredMsg);

    fs::path repoRoot(args.repo);
    if (!fs::exists(repoRoot)) throw std::runtime_error("Repo path does not exist: " + narrow(repoRoot.wstring()));

    const bool mo = args.telemetryOutput;
    if (!mo) {
      std::cout << "CLEANUP\n";
      std::cout << "repo\t" << narrow(repoRoot.wstring()) << "\n";
      if (args.dryRun) std::cout << "dry_run\tyes\n";
    } else {
      Machine::key(true, "REPO", narrow(repoRoot.wstring()));
      Machine::key(true, "DRY_RUN", args.dryRun ? "1" : "0");
    }

    RepoLockInfo lock = ReadRepoLockInfo(repoRoot);
    if (lock.present && !lock.parsed) {
      throw std::runtime_error("Refusing cleanup: repo.lock exists but could not be parsed safely (missing pid/ts).");
    }
    if (lock.present && lock.running) {
      throw std::runtime_error("Refusing cleanup: repo.lock indicates an active process is using this repo (pid=" + std::to_string(lock.pid) + ").");
    }

    // Delete stale lock if safe.
    uint64_t deletedLock = 0;
    const fs::path lockPath = RepoLockPath(repoRoot);
    if (lock.present && lock.parsed && lock.pid != 0 && !lock.running) {
      if (!args.dryRun) {
        std::error_code ec;
        bool ok = fs::remove(lockPath, ec);
        if (ok && !ec) deletedLock = 1;
      } else {
        deletedLock = 1;
      }
    }

    const fs::path incDir = RepoManifestsTempDir(repoRoot);
    std::map<std::wstring, IncompleteAttempt> inc = ScanIncompleteAttempts(incDir);
    std::vector<CleanupAction> plan = PlanStaleIncompleteCleanup(repoRoot, inc);

    RepackTmpState repack = ScanRepackTmpState(repoRoot);
    if (!mo) {
      std::cout << "repack_tmp_present\t" << (repack.present ? "yes" : "no") << "\n";
      std::cout << "repack_tmp_ready\t" << (repack.ready ? "yes" : "no") << "\n";
      if (repack.present && repack.ready) {
        std::cout << "repack_note\tREADY marker present. Run: BSAFE.exe repack --repo <path> to complete swap.\n";
      }
    } else {
      Machine::key(true, "REPACK_TMP_PRESENT", repack.present ? "1" : "0");
      Machine::key(true, "REPACK_TMP_READY", repack.ready ? "1" : "0");
    }

    {
      std::vector<CleanupAction> rp = PlanStaleRepackTmpCleanup(repoRoot, repack);
      plan.insert(plan.end(), rp.begin(), rp.end());
    }

    if (!mo) {
      std::cout << "planned_files\t" << plan.size() << "\n";
      for (const auto& a : plan) {
        std::cout << "delete\t" << narrow(a.path.filename().wstring()) << "\t" << a.reason << (a.isDir ? "\t(dir)" : "") << "\n";
      }
    } else {
      Machine::key(true, "PLANNED_FILES", (uint64_t)plan.size());
      for (const auto& a : plan) {
        Machine::line(true, "CLEANUP_DELETE", narrow(a.path.filename().wstring()) + "\t" + a.reason + (a.isDir ? "\tdir" : "\tfile"));
      }
    }

    CleanupSummary s = ExecuteCleanupPlan(plan, args.dryRun);
    if (!mo) {
      std::cout << "deleted_lock\t" << deletedLock << "\n";
      std::cout << "deleted_state\t" << s.deletedState << "\n";
      std::cout << "deleted_tmp\t" << s.deletedTmp << "\n";
      std::cout << "deleted_dirs\t" << s.deletedDirs << "\n";
      std::cout << "result\tOK\n";
    } else {
      Machine::key(true, "DELETED_LOCK", deletedLock);
      Machine::key(true, "DELETED_STATE", s.deletedState);
      Machine::key(true, "DELETED_TMP", s.deletedTmp);
      Machine::key(true, "DELETED_DIRS", s.deletedDirs);
      Machine::result_ok(true);
    }

    return 0;
  } catch (const std::exception& ex) {
    Log::Error("cleanup", ex.what());
    if (args.telemetryOutput) Machine::result_fail(true, ex.what());
    else std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}

