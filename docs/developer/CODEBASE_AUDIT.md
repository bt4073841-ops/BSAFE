# BSAFE codebase audit: production readiness

Deep analysis of the codebase for errors, bad patterns, broken functionality, and interface issues. Use alongside [RELEASE_READINESS.md](RELEASE_READINESS.md).

---

## 1. Summary

| Area | Status | Notes |
|------|--------|--------|
| C++ core (BSAFE) | Good | Applied fixes for widen() safety and report exception logging. A handful of optional Log::Warn improvements remain (see §2). |
| GUI (bsafe_ui) | Good | Split into four partial-class files; error reporting complete; single-instance enforced. |
| Installer (MSI) | Good | Upgrade/remove UI; remove launches standard `msiexec /x` for the installed product after the bootstrap wizard exits. |
| Cross-cutting | Good | Path normalization consistent; docs in sync. |

**Fixes applied during this audit**

- `bsafe_common.cpp`: `widen()` now guards against `n <= 0` and second call failure (avoids undefined behaviour / overflow).
- `bsafe_report.cpp`: `PruneReports` failure in `Report::Submit` now logs with `Log::Warn` instead of empty catch.

---

## 2. C++ core (BSAFE)

### 2.1 Silent or low-visibility catches (optional improvements)

These are non-blocking but adding `Log::Warn` would improve diagnostics and support. None affect correctness.

| Location | What | Recommendation |
|----------|------|----------------|
| **bsafe_repo.cpp** | Pack ID parse in directory iteration: `catch (...) { continue; }` | Log::Warn with filename if stoul fails. |
| **bsafe_recovery.cpp** | Plan parsing `stoul`/`stoi` in loop | Log::Warn for malformed plan fields. |
| **bsafe_report.cpp** ~765, 990 | Report parsing / load empty catches | Add Log::Warn for consistency. |
| **engine_verify.cpp** | Pack ID parse in `list_all_pack_ids` | Log::Debug for malformed pack filename. |
| **cmd_diag.cpp** | Pack scan / manifest read loop | Log::Warn with path on exception. |

No change is strictly required; adding `Log::Warn` in these places improves support diagnostics.

### 2.2 String and encoding safety

- **`bsafe_common.cpp` `widen()`**: Checks `n <= 0` and second `MultiByteToWideChar` return; no large buffer / uninitialized data. **Fixed.**
- **`args.cpp`**: Invalid UTF-8 from CLI now yields empty string; commands that require a non-empty path fail with a clear "required" error. Acceptable.

### 2.3 Resource and handle usage

- **UniqueHandle** and **ComPtr** patterns used consistently; no obvious handle or COM leaks found.

### 2.4 Path normalization

- **`cmd_browse.cpp`**: Directory path normalized (trailing slash, consecutive slashes) before catalog lookup.
- **`cmd_get.cpp`**, **`ntfs_reader.cpp`**: `outPath` and `ntPath` normalized; trailing slash stripped so we do not create a directory instead of a file.
- **GUI**: `SnapshotBrowserWindow` uses `NormalizePath` and `EscapePathForProcess` for `--path` and `--out`; consistent with CLI.

---

## 3. GUI (bsafe_ui)

### 3.1 Structure

**MainWindow** is split into partial classes (non-exhaustive):

- `MainWindow.xaml.cs` – startup, layout, shared helpers, output pane, timers.
- `MainWindow.Backup.cs` – backup plans, destinations, scheduler, backup progress.
- `MainWindow.Manage.cs` – Manager join (URL, connection key, TLS), licensing, email reports, scheduler catch-up settings.
- `MainWindow.Recover.cs` – recovery wizard, restore progress with cancel, bare metal restore.
- `MainWindow.Helpers.cs` – UI helpers, section navigation, formatting utilities.
- `MainWindow.WizardFlows.cs`, `MainWindow.WizardOperations.cs` – guided flows.
- `MainWindow.RecoveryMediaUi.cs`, `MainWindow.RecoveryDriversUi.cs`, `MainWindow.RecoveryNetworkUi.cs` – recovery media and PE-related UI.
- `MainWindow.LocalGuiNotify.cs` – local GUI notification wiring.

Backup and restore progress bars are isolated: each only tracks its own operation type. Restore has a dedicated cancel button (`cli_cancel` IPC verb). On startup, the GUI auto-navigates to the tab of any in-progress operation.

### 3.2 Error handling and UX

- **Service unreachable**: When the pipe/connection fails, the GUI shows a dedicated "BSAFE Service is not running..." message. All IPC failures are appended to the Logs tab with timestamp and context.
- **SnapshotBrowserWindow**: Save-to-folder and double-click extract capture stderr from `bsafe get` and show the first error line on failure.
- **Path escaping**: `EscapePathForProcess` used for `--path` and `--out`.
- **LocalIpcClient**: Per-verb timeouts (45s default, 6.5h for run_cli, 25 min for update_apply); timeout path shows "Operation timed out".
- **Single-instance (`App.xaml.cs`)**: Mutex + message to user; no deadlock.

See [ERROR_HANDLING.md](ERROR_HANDLING.md) for the full per-flow error reporting table.

### 3.3 Known limitations / pending improvements

- **Repo browser + encrypted repos**: The browser does not pass `--password` to `bsafe get`. If the repo is encrypted, every extract fails; user sees the CLI error ("no decryption key supplied"). Improvement: add optional password prompt or use stored destination credentials.

---

## 4. Installer

- **`Product.wxs`**: MajorUpgrade, existing-install detection, and remove path (`CA_StartUninstallExisting`: `cmd /c start ... msiexec /x [BSAFE_INSTALLED_PRODUCT_CODE]`) align with standard Windows uninstall.
- **`ManagerJoinDlg`**: BsafeChoiceDlg and ConfirmRemoveDlg offer Upgrade vs Remove; Remove triggers the uninstall launcher then exits the bootstrap UI.

---

## 5. Cross-cutting

### 5.1 Security

- No passwords or tokens in logs (only "literal --password" warning).
- Credentials: Credential Manager and `--destination`; no plaintext in config files.

### 5.2 Documentation

- Primary references: CONFIG_REFERENCE.md, IPC_LOCAL_PROTOCOL.html, ERROR_HANDLING.md, USER_LOCAL_APP_PLANS.html, HTTP_REMOTE_PROTOCOL.html. Validate links and CLI flags when changing behaviour; some planning docs (for example MANAGER_REFRESH_PLAN.md) can lag the shipped UI.

### 5.3 Tests and automation

- **Build integrity:** `tests/BSAFE.BuildIntegrity.Tests` (file contracts, script parity, optional CLI golden tests). **Agent UI wizard:** `tests/BSAFE.BsafeUi.Wizard.Tests` exercises backup breadcrumb step mapping (`BackupWizardNavigation`). Full product and CLI coverage is still mostly manual per RELEASE_READINESS; expanding CLI integration tests (backup, list, get, restore) remains a good follow-up.

---

## 6. Recommended next steps (priority order)

1. **Medium**: Repo browser – support encrypted repos (password prompt or stored credential lookup for `bsafe get`).
2. **Low**: Add optional `Log::Warn` in the remaining silent catch blocks that affect backup/restore/repo (bsafe_repo pack ID parse, bsafe_recovery plan parse, cmd_diag manifest scan, bsafe_report empty catches).
3. **Low**: Add a few CLI integration tests (e.g. backup to temp dir, list, get one file).
4. **Low**: Unify path normalization in GUI (single helper for path + escape for process) if more call sites appear.

---

## 7. Quick reference: files touched in audit

| File | Change |
|------|--------|
| BSAFE/src/bsafe_common.cpp | `widen()`: guard n<=0 and second MultiByteToWideChar |
| BSAFE/src/bsafe_report.cpp | `Report::Submit`: log on PruneReports exception |
| bsafe_service/src/service_main.cpp | `g_cliCancelRequested` + `cli_cancel` IPC verb; `get_due_schedule_slot` (scheduler catch-up); `get_scheduler_catchup_minutes`; `scheduler_catchup_get` / `scheduler_catchup_set` IPC verbs; `ensure_update_registry_defaults` seeds SchedulerCatchupMinutes |
| bsafe_ui/MainWindow.xaml.cs | Split into partials; `AutoNavigateToActiveOperationAsync` for startup auto-navigation |
| bsafe_ui/MainWindow.Backup.cs | Backup progress filtered by operation type |
| bsafe_ui/MainWindow.Recover.cs | Restore progress filtered by operation type; cancel button (`cli_cancel`); terminal state detection for app-reopen |
| bsafe_ui/MainWindow.Manage.cs | Scheduler catch-up UI; `LoadSchedulerCatchupMinutesAsync` / `SaveSchedulerCatchupMinutesAsync` |
| bsafe_ui/MainWindow.Helpers.cs | Shared UI helpers and section navigation; triggers `LoadSchedulerCatchupMinutesAsync` when Reports section opens |
| BSAFE/src/args.h | `schedulerCatchupMinutes` / `schedulerCatchupMinutesSet` fields |
| BSAFE/src/args.cpp | `--scheduler-catchup-minutes` argument; help text for new commands |
| BSAFE/src/cmd_report.cpp | `cmd_scheduler_catchup_get` / `cmd_scheduler_catchup_set` handlers |
| BSAFE/src/cmd_report.h | Declarations for above |
| BSAFE/src/main.cpp | `scheduler-catchup-get` / `scheduler-catchup-set` in dispatch table; license exemption |

*Audit date: 2026-03-20.*
