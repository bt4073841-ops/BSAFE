#include "args.h"
#include "bsafe_common.h"
#include "bsafe_corr.h"  // BENDOC Task 8e: CLI-side correlation id seam.
#include "bsafe_format.h"
#include "bsafe_log.h"
#include "bsafe_machine_output.h"
#include "bsafe_net.h"
#include "bsafe_recovery.h"
#include "cmd_backup.h"
#include "cmd_get.h"
#include "cmd_restore.h"
#include "cmd_verify.h"
#include "cmd_list.h"
#include "cmd_gc.h"
#include "cmd_repack.h"
#include "cmd_recovery.h"
#include "cmd_status.h"
#include "cmd_diag.h"
#include "cmd_get_boot_data.h"
#include "cmd_cleanup.h"
#include "cmd_show_machine_info.h"
#include "cmd_browse.h"
#include "cmd_export_wim.h"
#include "cmd_mount.h"
#include "cmd_recovery_kit.h"
#include "cmd_report.h"
#include "cmd_license.h"
#include "bsafe_license.h"
#ifdef BSAFE_RECOVERY_PE
#include "cmd_pe_recovery_gui.h"
#endif

#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <cstdio>
#include <cstring>

#include <windows.h>

static void write_stderr_best_effort(const char* s) {
  HANDLE h = GetStdHandle(STD_ERROR_HANDLE);
  if (!h || h == INVALID_HANDLE_VALUE) return;
  DWORD bw = 0;
  (void)WriteFile(h, s, (DWORD)strlen(s), &bw, nullptr);
}

static LONG WINAPI bsafe_unhandled_exception_filter(EXCEPTION_POINTERS* ep) {
  DWORD code = ep && ep->ExceptionRecord ? (DWORD)ep->ExceptionRecord->ExceptionCode : 0;
  void* addr = ep && ep->ExceptionRecord ? ep->ExceptionRecord->ExceptionAddress : nullptr;

  char buf[256];
  if (addr) {
    sprintf_s(buf, "FATAL: unhandled SEH 0x%08lX at %p\r\n", (unsigned long)code, addr);
  } else {
    sprintf_s(buf, "FATAL: unhandled SEH 0x%08lX\r\n", (unsigned long)code);
  }

  // Avoid heap use and mutex acquisition here; the crash may have happened
  // while the log mutex was held, which would deadlock. stderr is safe.
  write_stderr_best_effort(buf);
  return EXCEPTION_EXECUTE_HANDLER;
}

static LONG CALLBACK bsafe_vectored_exception_handler(EXCEPTION_POINTERS* ep) {
  if (!ep || !ep->ExceptionRecord) return EXCEPTION_CONTINUE_SEARCH;
  const DWORD code = (DWORD)ep->ExceptionRecord->ExceptionCode;
  if (code == 0xC0000374 /* STATUS_HEAP_CORRUPTION */ || code == EXCEPTION_ACCESS_VIOLATION) {
    // Make sure we emit something even if the process is about to die.
    bsafe_unhandled_exception_filter(ep);
  }
  return EXCEPTION_CONTINUE_SEARCH;
}

using CmdHandler = int (*)(const Args&);

struct CmdEntry {
  const char* cmd;
  CmdHandler handler;
  bool skip_repo_resolve;  // true = do not call ResolveRepoAndConnect before this command
};

#ifndef BSAFE_VERSION_STR
#define BSAFE_VERSION_STR "0.1.0.0"
#endif
static constexpr const char* kBsafeVersion = BSAFE_VERSION_STR;

static int cmd_version(const Args& args) {
  if (args.telemetryOutput) {
    Machine::key(true, "VERSION", kBsafeVersion);
    Machine::key(true, "BUILD_DATE", __DATE__);
    Machine::key(true, "BUILD_TIME", __TIME__);
#ifdef BSAFE_GIT_COMMIT
    Machine::key(true, "GIT_COMMIT", BSAFE_GIT_COMMIT);
#else
    Machine::key(true, "GIT_COMMIT", "unknown");
#endif
    Machine::result_ok(true);
  } else {
    std::cout << "BSAFE v" << kBsafeVersion << "  build: " << __DATE__ << " " << __TIME__ << "\n";
#ifdef BSAFE_GIT_COMMIT
    std::cout << "Git: " << BSAFE_GIT_COMMIT << "\n";
#endif
  }
  return 0;
}

#ifdef BSAFE_RECOVERY_PE
static const CmdEntry g_dispatch[] = {
  { "get", cmd_get, false },
  { "restore", cmd_restore, false },
  { "verify", cmd_verify, false },
  { "list", cmd_list, false },
  { "browse", cmd_browse, false },
  { "export-wim", cmd_export_wim, false },
  // Handlers call ConnectIfRequested; skip ResolveRepoAndConnect to avoid double WNet and duplicate failures.
  { "repo-preview", cmd_repo_preview, true },
  { "list-disk-volumes", cmd_list_disk_volumes, true },
  { "recovery-kit", cmd_recovery_kit, false },
  { "version", cmd_version, true },
  { "help", nullptr, true },
};
#else
static const CmdEntry g_dispatch[] = {
  { "backup", cmd_backup, false },
  { "get", cmd_get, false },
  { "restore", cmd_restore, false },
  { "verify", cmd_verify, false },
  { "list", cmd_list, false },
  { "gc", cmd_gc, false },
  { "repack", cmd_repack, false },
  { "status", cmd_status, false },
  { "diag", cmd_diag, false },
  { "cleanup", cmd_cleanup, false },
  { "version", cmd_version, true },
  { "put-details", cmd_put_details, false },
  { "get-details", cmd_get_details, false },
  { "store-bitlocker", cmd_store_bitlocker, false },
  { "set-retention", cmd_set_retention, true },
  { "set-backup-path", cmd_set_backup_path, true },
  { "set-backup-credentials", cmd_set_backup_credentials, true },
  { "set-repo-encrypt-password", cmd_set_repo_encrypt_password, true },
  { "delete-repo-encrypt-password", cmd_delete_repo_encrypt_password, true },
  { "add-destination", cmd_add_destination, true },
  { "delete-destination", cmd_delete_destination, true },
  { "list-destinations", cmd_list_destinations, true },
  { "add-user", cmd_add_user, true },
  { "uninstall-cleanup", cmd_uninstall_cleanup, true },
  { "plan-add", cmd_plan_add, false },
  { "plan-update", cmd_plan_update, false },
  { "plan-delete", cmd_plan_delete, false },
  { "plan-list", cmd_plan_list, false },
  { "plan-run", cmd_plan_run, false },
  { "save-efi", cmd_get_boot_data, true },
  { "show-machine-info", cmd_show_machine_info, false },
  { "browse", cmd_browse, false },
  { "export-wim", cmd_export_wim, false },
  { "mount", cmd_mount, false },
  { "report", cmd_report, false },
  { "report-email-get", cmd_report_email_get, true },
  { "report-email-set", cmd_report_email_set, true },
  { "report-email-clear", cmd_report_email_clear, true },
  { "report-email-test", cmd_report_email_test, true },
  { "scheduler-catchup-get", cmd_scheduler_catchup_get, true },
  { "scheduler-catchup-set", cmd_scheduler_catchup_set, true },
  { "set-server", cmd_set_server, true },
  { "unset-server", cmd_unset_server, true },
  { "poll-server", cmd_poll_server, false },
  { "recovery-kit", cmd_recovery_kit, false },
  { "license-activate", cmd_license_activate, true },
  { "license-refresh", cmd_license_refresh, true },
  { "license-status", cmd_license_status, true },
  { "license-clear-cache", cmd_license_clear_cache, true },
  { "help", nullptr, true },
};
#endif

static bool is_known_command(const std::string& c) {
  for (const auto& e : g_dispatch)
    if (c == e.cmd) return true;
  return false;
}

static bool command_needs_repo_resolve(const std::string& c) {
  for (const auto& e : g_dispatch)
    if (c == e.cmd) return !e.skip_repo_resolve;
  return false;
}

static bool command_has_help(const std::string& c) {
  return is_known_command(c) && c != "help";
}

static bool is_recovery_readonly_command(const std::string& c) {
  return c == "restore" || c == "list" || c == "verify" || c == "get" || c == "browse" || c == "export-wim" ||
         c == "repo-preview" || c == "list-disk-volumes" || c == "recovery-kit";
}

int main(int argc, char** argv) {
  Log::Init();  // stderr only until we have a repo
  (void)AddVectoredExceptionHandler(1, bsafe_vectored_exception_handler);
  (void)SetUnhandledExceptionFilter(bsafe_unhandled_exception_filter);

  // When stdout/stderr are piped (PowerShell Tee-Object), iostream output can be heavily buffered.
  // Make progress and status lines show up immediately.
  std::cout.setf(std::ios::unitbuf);
  std::cerr.setf(std::ios::unitbuf);

  Args a;
  // Defer Scope construction until after ParseArgs so we can adopt the
  // caller-supplied --op-id / BSAFE_OP_ID env var when present. unique_ptr
  // gives the Scope process-lifetime tied to the try-block boundary; we do
  // NOT want it constructed before ParseArgs because that would force every
  // invocation to start with a generated id even when the caller already
  // has one.
  std::unique_ptr<bsafe::corr::Scope> opScope;
  try {
    a = ParseArgs(argc, argv);
    Recovery::SetRepoPasswordSourceForBst(a.passwordSource);

    // Install the correlation-id scope as early as possible so every log
    // line (including the ones emitted while resolving the repo, license,
    // and plan below) carries it. Three cases:
    //   * Caller passed --op-id or set BSAFE_OP_ID: adopt it. This is the
    //     primary BENDOC Task 8 path; the service IPC scope, the GUI
    //     button-click handler, or the manager remote command supplies a
    //     stable id and we pin it for the whole process.
    //   * Neither was supplied: generate one. Even a one-off `bsafe.exe
    //     diag` from a developer's shell ends up with a coherent id in
    //     its own logs and on any --telemetry KEY OP_ID line we emit
    //     below, which makes after-the-fact triage easier.
    if (!a.opId.empty()) {
      opScope = std::make_unique<bsafe::corr::Scope>(a.opId);
    } else {
      opScope = std::make_unique<bsafe::corr::Scope>();
    }
    // Emit the id over the telemetry channel so the parent (service or
    // GUI) can record what id this child actually ran with even when the
    // parent did not supply one. Cheap: a single KEY line at startup.
    if (a.telemetryOutput) Machine::key(true, "OP_ID", bsafe::corr::Current());

#ifdef BSAFE_RECOVERY_PE
    // Dedicated PE recovery build: always run in recovery policy mode.
    a.recoveryMode = true;
#endif

    if (!a.planName.empty() && !a.repo.empty() &&
        a.cmd != "plan-add" && a.cmd != "plan-update" && a.cmd != "plan-delete" &&
        a.cmd != "plan-list" && a.cmd != "plan-run" &&
        a.cmd != "set-server" && a.cmd != "unset-server" && a.cmd != "poll-server") {
      Recovery::BackupPlan p;
      if (!Recovery::GetPlanFromRepo(fs::path(a.repo), a.planName, p)) {
        if (a.planName == "default" || a.planName.empty()) {
          (void)Recovery::EnsureDefaultPlanInRepo(fs::path(a.repo), &p);
        }
      }
      if (p.name.empty()) {
        throw std::runtime_error("Unknown plan: " + a.planName + ". Use plan-list --repo <path>.");
      }
      if (!p.repoPath.empty()) a.repo = p.repoPath;
      if (a.volume.empty() && !p.volume.empty()) a.volume = p.volume;
      a.planType = p.type;
      a.encrypt = p.encrypt;
      // Audit W5.4: Saving a plan with encrypt=false IS an explicit operator choice in the
      // Agent/Manager wizard and is the moral equivalent of CLI --allow-plaintext. Propagate it
      // here so the W5.4 "refuse new plaintext repo" guard in cmd_backup / cmd_backup_disk does
      // not fire on the very first run of a plaintext plan against a fresh repo. cmd_backup
      // performs the same propagation when it re-resolves the plan, but doing it here covers any
      // future callers that rely on main.cpp's pre-dispatch plan resolution.
      if (!p.encrypt) a.allowPlaintextRepo = true;
      a.noVss = p.noVss;
      if (!a.keepDaysExplicit) {
        a.keepDays = p.keepDays;
        a.keepLatest = p.keepLatest;
      }
    }

    if (a.telemetryOutput) {
      Machine::line(true, "PROTO", "2");
      // When stdout is redirected (e.g. gate script), the CRT may full-buffer. Force unbuffered so
      // PHASE/PROGRESS lines are visible to the reader immediately.
      (void)setvbuf(stdout, nullptr, _IONBF, 0);
    }

    if (command_needs_repo_resolve(a.cmd))
      ResolveRepoAndConnect(a);

    if (!a.repo.empty()) {
      a.repo = NormalizeUncPath(a.repo);  // \\\\server -> \\server so paths are valid
      fs::path repo(a.repo);
      // Commands that only read or use repo for identity: do not create the repo (avoids recreating a deleted
      // destination folder on plan-list or on the periodic license-status refresh from the GUI).
      static const char* const kNoCreateRepo[] = {
        "plan-list", "license-status", "license-refresh", "license-clear-cache", "license-activate",
      };
      bool skipCreate = is_recovery_readonly_command(a.cmd);
      if (!skipCreate) {
        for (const char* c : kNoCreateRepo) {
          if (a.cmd == c) {
            skipCreate = true;
            break;
          }
        }
      }
      if (!skipCreate) {
        ensure_dir(repo);
        ensure_dir(RepoLogDir(repo));
      }
      Log::SetLogFile(RepoLogPath(repo));
    }

    if (!a.noReg)
      Recovery::EnsureRecoveryRegistryKeys();

    // Explicit help is documentation, not an error, so route it to stdout.
    // PrintHelp/PrintCommandHelp historically write to std::cerr (used for
    // both intentional --help and the "fall through on bad args" path); the
    // rdbuf swap below keeps that behavior for error paths but lets
    // `bsafe.exe help` and `bsafe.exe <cmd> --help` pipe to stdout, which is
    // what build-integrity tests and ordinary `bsafe help foo | less` expect.
    auto print_help_stdout = [](){
      auto* old_cerr_buf = std::cerr.rdbuf(std::cout.rdbuf());
      PrintHelp();
      std::cerr.rdbuf(old_cerr_buf);
    };
    auto print_command_help_stdout = [](const std::string& cmd){
      auto* old_cerr_buf = std::cerr.rdbuf(std::cout.rdbuf());
      PrintCommandHelp(cmd);
      std::cerr.rdbuf(old_cerr_buf);
    };

    // Global help: "bsafe.exe help"
    // "bsafe.exe help <topic>" - args parser captures the topic in a.subcmd.
    if (a.cmd == "help" && !a.help) {
      if (!a.subcmd.empty()) {
        if (command_has_help(a.subcmd) ||
            a.subcmd == "restore-vhdx" || a.subcmd == "restore-vhd" ||
            a.subcmd == "restore-iso"  || a.subcmd == "restore-img" ||
            a.subcmd == "restore-raw")
          print_command_help_stdout(a.subcmd);
        else
          print_help_stdout();
        return 0;
      }
      print_help_stdout();
      return 0;
    }

    // Command-specific help
    if (a.help) {
      if (command_has_help(a.cmd))
        print_command_help_stdout(a.cmd);
      else
        print_help_stdout();
      return 0;
    }

    if (!is_known_command(a.cmd)) {
      PrintHelp();
      return 1;
    }

    if (a.recoveryMode) {
      // Recovery mode: no license re-check. Restore (and related) use a repo that was already backed up under a license.
      if (!is_recovery_readonly_command(a.cmd) && a.cmd != "help" && a.cmd != "version" &&
          a.cmd != "uninstall-cleanup" && a.cmd != "backup") {
        throw std::runtime_error(
            "Command not allowed in recovery mode. Allowed: restore, list, verify, get, browse, export-wim, recovery-kit, "
            "repo-preview, list-disk-volumes, backup, uninstall-cleanup, help, version.");
      }
      if (a.cmd == "backup" && a.repo.empty())
        throw std::runtime_error("backup in recovery mode requires --repo.");
    } else if (a.cmd != "help" && a.cmd != "version" &&
               a.cmd != "license-activate" && a.cmd != "license-refresh" &&
               a.cmd != "license-status" && a.cmd != "license-clear-cache" &&
               a.cmd != "scheduler-catchup-get" && a.cmd != "scheduler-catchup-set" &&
               a.cmd != "set-server" && a.cmd != "unset-server" &&
               a.cmd != "get-details" && a.cmd != "put-details" &&
               a.cmd != "uninstall-cleanup" &&
               !is_recovery_readonly_command(a.cmd)) {
      std::string licErr;
      if (!License::EnforceCommandPolicy(a, licErr, nullptr)) {
        if (licErr.find("Run:") == std::string::npos) {
          licErr += " Run: bsafe.exe license-activate --license-server <url> --license-key <key>";
        }
        throw std::runtime_error(licErr);
      }
    }

    for (const auto& e : g_dispatch) {
      if (a.cmd != e.cmd) continue;
      if (e.handler)
        return e.handler(a);
      PrintHelp();
      return 1;
    }

    PrintHelp();
    return 1;

  } catch (const std::exception& ex) {
    Log::Error("app", ex.what());
    if (a.telemetryOutput) Machine::result_fail(true, ex.what());
    // Log::Error already writes to stderr with timestamp; avoid duplicating the same message for GUI parsers.
    return 2;
  }
}
