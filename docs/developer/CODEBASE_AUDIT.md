# BSAFE codebase audit: production readiness

Deep analysis of the codebase for errors, bad patterns, broken functionality, and interface issues. Use alongside [RELEASE_READINESS.md](RELEASE_READINESS.md).

---

## 1. Summary

| Area | Status | Notes |
|------|--------|--------|
| C++ core (BSAFE) | Needs targeted fixes | Silent catches, widen() safety, a few missing logs |
| GUI (BSAFE_GUI_WPF) | OK with known limits | Single 4600+ line MainWindow; error reporting improved |
| Installer / UninstallHelper | OK | Deferred uninstall flow correct; no rot found |
| Cross-cutting | Paths, docs | Path normalization consistent; docs in sync |

**Fixes applied during this audit**

- `bsafe_common.cpp`: `widen()` now guards against `n <= 0` and second call failure (avoids undefined behaviour / overflow).
- `bsafe_report.cpp`: PruneReports failure in `Report::Submit` now logs with `Log::Warn` instead of empty catch.

---

## 2. C++ core (BSAFE)

### 2.1 Error handling and catch blocks

**Intentional catch(...) (OK)**

- **engine_restore.cpp**, **cmd_backup.cpp**: Worker threads use `catch (...)` and store `std::current_exception()` in `workerEx`; main thread rethrows. Correct pattern.
- **PackStore::~PackStore**, **AtomicManifest::~AtomicManifest**: Destructors catch in best-effort cleanup. OK.
- **bsafe_repo.cpp**: `WriteIndexChecksumAtomic` returns false on any exception. OK.

**Silent or low-visibility catches (improve where practical)**

| Location | What | Recommendation |
|----------|------|----------------|
| **bsafe_repo.cpp** ~80 | `RepoHasEncryptedChunksBestEffort`: read index, catch(...) return false | Optional: Log::Debug on failure. Low impact. |
| **bsafe_repo.cpp** ~362 | `AtomicManifest::~AtomicManifest`: cleanup in catch | Keep; destructor must not throw. |
| **bsafe_repo.cpp** ~627 | Pack ID parse in directory iteration: `catch (...) { continue; }` | Optional: Log::Warn with filename if stoul fails. |
| **bsafe_recovery.cpp** ~235 | Disk layout read for firmware string | Optional: log; best-effort diag. |
| **bsafe_recovery.cpp** ~393, 441 | `ReadDiskLayout` / ESP partition in loop | Same; best-effort. |
| **bsafe_recovery.cpp** ~518 | `RepoSizeBytes` recursive walk | Returns total on success; catch returns partial. Log::Warn optional. |
| **bsafe_recovery.cpp** ~660, 663 | Plan parsing stoul/keepDays | Silent fallback for malformed plan; consider logging. |
| **bsafe_recovery.cpp** ~874, 920, 929 | stoul/stoi in plan parsing | Same; optional log. |
| **bsafe_vss.cpp** ~185 | Provider name in error message build | Swallow to build message; OK. |
| **bsafe_vss.cpp** ~296, 530, 596 | Cleanup / diag paths | Best-effort; OK. |
| **engine_verify.cpp** ~41 | Pack ID parse in list_all_pack_ids | Optional: log malformed filename. |
| **cmd_backup.cpp** ~123 | `get_onedrive_roots`: directory iteration | Optional: Log::Warn on exception. |
| **cmd_status.cpp** ~109 | Pack ID from filename | Optional: log. |
| **cmd_diag.cpp** ~486, 704 | Pack scan / manifest read loop | Optional: Log::Warn with path. |
| **bsafe_report.cpp** ~765, 836–837, 981, 990 | Report parsing / load | Some already have Log::Warn; 765 and 990 are empty. Add Log::Warn for consistency. |
| **bsafe_machine_inventory.cpp** ~115 | Catch in inventory | Optional: log. |

No change is strictly required for correctness; adding `Log::Warn` (or Debug) in these places improves diagnostics and support.

### 2.2 String and encoding safety

- **bsafe_common.cpp** `widen(const std::string& s)`: Now checks `n <= 0` and second `MultiByteToWideChar` return so we never create a huge buffer or leave data uninitialized. **Fixed.**
- **args.cpp**: All `--path`, `--repo`, `--out` etc. go through `widen(need(...))`. Invalid UTF-8 from CLI now yields empty string (widen returns L""); commands that require non-empty path will fail with "required" or "invalid" errors. Acceptable.

### 2.3 Resource and handle usage

- **UniqueHandle** and **ComPtr** patterns are used consistently; no obvious handle or COM leaks found.
- **UninstallHelper**: All handles closed (snap, process); no leaks observed.

### 2.4 Path normalization

- **cmd_browse.cpp**: Directory path normalized (trailing slash, consecutive slashes) before catalog lookup.
- **cmd_get.cpp**, **ntfs_reader.cpp**: `outPath` and `ntPath` normalized; trailing slash stripped so we do not create a directory instead of a file.
- **GUI**: SnapshotBrowserWindow uses `NormalizePath` and `EscapePathForProcess` for `--path` and `--out`; consistent with CLI.

### 2.5 APIs and interfaces

- **Args**: Large struct; many optional fields. Fine for a CLI; no need to split for now.
- **Machine:: / telemetry**: Used consistently for script/GUI consumption.
- **Log::** levels (Info, Warn, Error): Used; a few more Warns in optional paths would help.

---

## 3. GUI (BSAFE_GUI_WPF)

### 3.1 Structure

- **MainWindow** has been split into partial classes for maintainability:
  - `MainWindow.xaml.cs` (~760 lines) -- startup, layout, shared helpers.
  - `MainWindow.Backup.cs` (~1500 lines) -- backup plans, destinations, scheduler, backup progress.
  - `MainWindow.Recover.cs` (~1580 lines) -- recovery wizard, restore progress with cancel, bare metal restore.
  - `MainWindow.Helpers.cs` (~720 lines) -- UI helpers, section navigation, formatting utilities.
- Backup and restore progress bars are isolated: each only tracks its own operation type and ignores the other. Restore has a dedicated cancel button (`cli_cancel` IPC verb). On startup, the GUI auto-navigates to the tab of any in-progress operation.

### 3.2 Error handling and UX

- **SnapshotBrowserWindow**: Save-to-folder and double-click extract now capture stderr from `bsafe get` and show the first line on failure (e.g. "Repo is encrypted but no decryption key supplied"). **Good.**
- **Path escaping**: `EscapePathForProcess` used for `--path` and `--out` in both double-click and save-to-folder. Prevents backslash-eating by the process command line.
- **LocalIpcClient**: Retries and timeouts; exceptions propagated. OK.
- **Single-instance (App.xaml.cs)**: Mutex + message; no deadlock observed.

### 3.3 Consistency

- **NormalizePath** in SnapshotBrowserWindow is local; **NormalizeRepoPath** in MainWindow is local. No shared path utility DLL; acceptable.
- License key format message (BSAFE-XXXX-...) is consistent with Manager.

### 3.4 Encrypted repo and password

- Repo browser does not pass `--password` to `bsafe get`. If the repo is encrypted, every get fails and the user now sees the CLI error (e.g. "no decryption key supplied"). **Improvement**: Add optional password prompt or use stored destination credentials when opening browser / saving files.

---

## 4. Installer and UninstallHelper

- **Product.wxs**: MajorUpgrade, Remove flow, and custom action for UninstallHelper with `--launch-deferred` are consistent. No ProjFS/drive-mount references.
- **UninstallHelper**: `--launch-deferred` spawns detached `--deferred <pid>` with `CREATE_NO_WINDOW`; no black window or deadlock. Clean.
- **ManagerJoinDlg**: RemoveCompleteDlg text describes deferred uninstall. OK.

---

## 5. Cross-cutting

### 5.1 Security

- No passwords or tokens in logs (only "literal --password" warning).
- Credentials: Credential Manager and `--destination`; no plaintext in config files.

### 5.2 Documentation

- RELEASE_READINESS.md and INSTALLER_NOTES describe current behaviour.
- MOUNT_WINFSP_DESIGN.html states mount is CLI-only; ProjFS removed.
- USER_LOCAL_APP_PLANS and protocol docs updated. No stale "mount as drive" in key user docs.

### 5.3 Tests and automation

- No automated test suite found. Manual verification per RELEASE_READINESS checklist is the current approach. Adding even a small set of CLI tests (backup, list, get, restore) would help prevent regressions.

---

## 6. Recommended next steps (priority)

1. **High**: Add optional `Log::Warn` in the remaining silent catch blocks that affect backup/restore/repo (e.g. bsafe_repo pack ID parse, bsafe_recovery plan parse, cmd_diag manifest scan). Already done for Report::Submit prune.
2. ~~**Medium**: Consider splitting MainWindow into partials or view models for maintainability.~~ **Done.** MainWindow split into four partial-class files.
3. **Medium**: Repo browser: support encrypted repos (password prompt or stored credentials for get).
4. **Low**: Add a few CLI integration tests (e.g. backup to temp dir, list, get one file).
5. **Low**: Unify path normalization in GUI (single helper for path + escape for process) if more call sites appear.

---

## 7. Quick reference: files touched in audit

| File | Change |
|------|--------|
| BSAFE/src/bsafe_common.cpp | widen(): guard n<=0 and second MultiByteToWideChar |
| BSAFE/src/bsafe_report.cpp | Report::Submit: log on PruneReports exception |
| BSAFE_Service/src/service_main.cpp | Added `g_cliCancelRequested` flag and `cli_cancel` IPC verb for restore cancellation; `run_cli` cancel callback checks the flag |
| BSAFE_GUI_WPF/MainWindow.xaml.cs | Split into partials; added `AutoNavigateToActiveOperationAsync` for startup auto-navigation to active operation tab |
| BSAFE_GUI_WPF/MainWindow.Backup.cs | Backup progress filtered by operation type (ignores restore activity) |
| BSAFE_GUI_WPF/MainWindow.Recover.cs | Restore progress filtered by operation type; cancel button (`cli_cancel`); terminal state detection for app-reopen scenario |
| BSAFE_GUI_WPF/MainWindow.Helpers.cs | Extracted shared UI helpers and section navigation |
| docs/developer/CODEBASE_AUDIT.md | This document |

*Audit date: 2026-03-18.*
