# BSAFE codebase audit: production readiness

Deep analysis of the codebase for errors, bad patterns, broken functionality, and interface issues. Use alongside [RELEASE_READINESS.md](RELEASE_READINESS.md).

---

## 0. May 2026 audit pass: backup, encryption, manager API, JSON/IPC protocols

A multi-area code review (four subagents, four reports) ran across the
backup pipeline, crypto/secrets handling, the manager REST + WebSocket
surface, and the JSON / IPC line protocols. The "fix now" tier landed
in this session; the rest is captured here so future sessions can pick
it up without re-running the audit.

### 0.1 Fixed in this session

| Area | Severity | Fix |
|------|----------|-----|
| JSON parse | CRITICAL | `bsafe_service` `json_field_object` was a substring scanner that anchored on `"<key>"` bytes inside other string values. Replaced with `bsafe::jsonhelp::extract_object_field`, a string-aware walker (mirrors the manager's `jget_object` / Audit W6.3). 6 new regression tests in `bsafe_service_tests`. |
| Restore telemetry | CRITICAL | `cmd_restore.cpp` emitted `RESULT\tOK` even when `--allow-partial` / `--best-effort` had filled gaps with zeros. New `Machine::result_partial` helper + `emit_restore_telemetry_result` dispatch; multi-volume disk restores aggregate per-volume gap counters into one `PARTIAL` line. Protocol spec updated. |
| JSON emit | HIGH | `Report::ReportCommandResult` spliced `status` into the JSON envelope without escape. Routed through `jesc()` so a future caller can't smuggle `"` or `\` past the manager parser. |
| Manager redaction | HIGH | `kSecretFieldNames[]` now masks `pairingSecret`, `oauthClientSecret`, `clientSecret`, `refreshToken`, `idToken`, `sessionCookie`, `privateKey`, plus snake_case variants. Previously these survived the dashboard broadcast in clear text. |
| Crypto compare | HIGH | `agent_auth_state.h` token-write path replaced `operator!=` with `bsafe::ct::eq` so an attacker with timing access to the agent can't probe the stored `agent_token` byte-by-byte. |
| BCrypt NTSTATUS | HIGH | `manager::pbkdf2_hash`, `gen_request_id`, and `load_or_generate_pfx_password` now check every NTSTATUS, fail closed (throw / fallback id with prefix), and wipe derived buffers on error. Previously a failing RNG silently produced an all-zero hash, request id, or PFX password. |
| Login timing | HIGH | `/auth/login` now runs a single PBKDF2 verify against a pre-computed sentinel hash on the unknown-user path, equalising wall-clock time and closing the user-enumeration side channel. |
| Scheduler TOCTOU | HIGH | Scheduler stamped `g_lastScheduleFireMinute` BEFORE attempting `try_reserve_backup_slot`. A busy slot silently dropped the run for the rest of the minute. Stamp now happens only after the slot is actually reserved, so a busy reject re-fires on the next tick. |
| Scheduler stuck-running | HIGH | A worker exception left `lastResult == "running"` forever, permanently disabling the plan until service restart (the dispatch tick reads `lastResult` and skips). The detached worker now resets to `"fail"` with a captured error message in both `catch (...)` paths. |
| Agent log spoofing | HIGH | `POST /api/agent_log` previously persisted and broadcast `row.machine` verbatim, letting any authenticated agent forge entries against any peer. Rows whose claimed `machine` does not match the authenticated `X-Machine` are now dropped and an `agent_log_spoof_attempt` audit event is recorded. |

### 0.1.b Follow-up batch (also in this session)

| Area | Severity | Fix |
|------|----------|-----|
| Backup telemetry | MEDIUM | `cmd_backup.cpp` multi-volume orchestrator and `cmd_backup_disk.cpp` now emit exactly one consolidated `RESULT` (`OK` / `PARTIAL` / `FAIL`) at the outer level. Per-volume completion publishes an informational `VOLUME_RESULT` marker. New `suppressFinalResultLine` parameter on `backup_one_volume_internal`; protocol comment updated to mirror the restore-side fix. |
| JSON drift | MEDIUM | Deleted the duplicate `json_field` / `json_escape` static copies in `bsafe_service/src/service_main.cpp` and pulled the canonical `bsafe_service_common/json_helpers.h` versions in via `using` declarations. One implementation, no future drift. |
| JSON DoS | MEDIUM | `bsafe::jsonhelp::json_field` and `extract_object_field` now bail (`{}` / empty string) once nesting exceeds `kMaxJsonNestingDepth = 32`. Hostile peers can no longer pin a CPU by sending a megabyte of opening braces. 3 new regression tests cover the cap and a shallow-nesting positive case. |
| IPC doc | LOW | `bsafe_service_common/ipc_protocol.h` header now documents frame terminator, key/value separator, last-wins duplicate-key semantics, empty-value behaviour, and the whole-line trim quirk; `parse()` body cross-references the audit IDs so future readers know the contract. |
| State store seam (BENDOC Task 3 spike) | ARCH | New `bsafe::service::StateStore` interface + `FilePerLineStateStore` concrete in `bsafe_service_common/state_store.{h,cpp}`. `CommandDedupStore` consumes the interface; legacy path-based constructor preserved for backward compatibility. 6 new tests pin the contract. Phase 2 (drop in `SqliteStateStore` behind the same interface) is scoped in `docs/developer/SQLITE_STATE_STORE_PLAN.md`. |

### 0.1.c HIGH-severity deferred items batch (also in this session)

| Area | Severity | Fix |
|------|----------|-----|
| Manager `/static/` path traversal | HIGH | New `sanitize_static_relative_path` (URL-decode, per-component rejection of `.`/`..`/empty/drive-letters/embedded NULs, backslash normalisation) plus `resolved_path_under_root` (post-canonical check that the resolved file is a child of the search root). Percent-escaped traversal sequences (`/static/%2e%2e/...`), Windows backslash, and the third search candidate's `exeDir/../..` escape vector are all blocked. |
| Manager WS rate-limit bypass | HIGH | WebSocket upgrade frames (`/ws/agent`, `/ws/dashboard`) now pass through `g_restRateLimiter` before dispatch, returning the matching 429 + `Retry-After: 1` response shape the REST surface uses. Post-upgrade message traffic intentionally untouched (different concern, handled per-handler). Refactored to dispatch-then-rate-limit so an unknown-path upgrade does not double-count against the limiter. |
| Manager unbounded thread-per-accept | HIGH | New `kMaxConcurrentClientHandlers = 256` admission cap in the accept loop; the slot is reserved at accept time and released by the existing `done()` lambda. Excess connections get a clean close + a once-per-second `runtime_log` line so the log itself does not become the new DoS vector. Thread spawn wrapped in `try`/`catch` so a `std::system_error` from `std::thread`'s constructor releases the reserved slot + tears down the accepted socket (otherwise the cap drifts down on every OS-level spawn failure). |
| `run_cli` / remote-command backup paths lack the scheduler's progress watchdog | HIGH | Both call sites now construct a `bsafe::service::BackupProgressWatchdog` (snapshot-stall 8 min, no-progress 60 min) when `op == "backup"`, hook `on_progress` into the telemetry callback, and route `check().kill` into the existing cancel callback. Trigger surfaces as `r.timedOut = true` with a dedicated audit-log line. Unlike the scheduler, neither path silently retries with `--vss-no-writers` (operator chose the args). `wd->on_progress` is intentionally decoupled from the `trackActivity` guard so a future change to that policy cannot silently disable the watchdog. **Later extended:** the same paths now also construct the watchdog for `op == "gc"` / `"repack"` (with `enable_snapshot_stall=false`), since retention now emits `gc_*` / `repack_*` telemetry phases; `is_monitored_work_phase()` (backup data phases ∪ retention phases) is what all `on_progress` call sites pass. This closed the gap where a wedged retention run sat until the operation timeout because GC ran with no telemetry and no watchdog. |

### 0.1.d DPAPI registry-secret seam (`AgentToken` + `PairingSecret` migrated)

| Area | Severity | Fix |
|------|----------|-----|
| Plaintext `AgentToken` and `PairingSecret` in HKLM registry | HIGH | New shared module `bsafe_service_common/registry_secret.{h,cpp}` exposing `ProtectSecret` / `UnprotectSecret` primitives plus `Read`/`Write`/`DeleteProtectedString` helpers backed by classic DPAPI with `CRYPTPROTECT_LOCAL_MACHINE`. Storage layout: legacy plaintext at `<Name>` (REG_SZ) and the protected variant at `<Name>Enc` (REG_BINARY). `Read` prefers the encrypted variant; if absent it returns and upgrades the legacy plaintext in place (encrypt -> write `<Name>Enc` -> delete `<Name>`). `Write` and `Delete` always scrub the legacy plaintext as part of the same call so the registry never carries both variants for more than one read cycle. 11 new regression tests (4 primitive, 7 registry round-trip + upgrade) under HKCU sandboxes so HKLM is never touched by the test runner. |
| Wired through every `AgentToken` / `PairingSecret` read and write site | HIGH | `HklmAuthBackend` (FSM canonical), the legacy non-FSM heartbeat bypass in `service_main.cpp`, the `WsUpgradeRequest` builder, `manager_session::BuildHeaderBundle`, `bsafe_core::SetServer` (write + pre-register read), `cmd_report::read_machine_server_config` / `write_machine_server_config` / `clear_machine_server_config` / `cmd_set_server --pairing-secret`, and `bsafe_report::read_machine_server_config`. Every persistence path that used to write `RegSetValueExW(... L"AgentToken" / L"PairingSecret" ... REG_SZ ...)` now flows through `WriteProtectedString`; every read path through `ReadProtectedString`. |

**Migration semantics**: the change is strictly forward. A deployment that rolls back to a service version predating the seam will not understand `<Name>Enc` and will see the secret as unset (the upgrade also deletes the legacy plaintext variant on first read). This is acceptable because the legacy plaintext path will be removed in a subsequent release once the floor version is bumped; an operator wanting to roll back must re-run `bsafe set-server --pairing-secret <fresh>` to re-seed enrollment.

**Out of scope this session** (same pattern applies; tracked below): `ManagerApiKey`, `ReportSmtpPassword`, `ReportSmtpOAuthClientSecret`, `LicenseCache\Machine\LicenseKey`, and `LicenseCache\Machine\EntitlementToken`. Each is read/written at known sites identified by the registry audit (see commit log) and slots into the same `WriteProtectedString` / `ReadProtectedString` helpers with no new abstraction work required.

### 0.2 Deferred to future sessions (tracked, not lost)

These came out of the same audit and are real findings, but each is
either too risky to land in a single batch or needs its own design
discussion. They are listed here so they survive context resets.

#### Deferred HIGH

| Finding | Why deferred | Next-session note |
|---------|--------------|---------------------|
| Default TOFU agent enrollment (`require_http_bootstrap_enrollment` accepts first-seen machine without operator approval). | Changing the default flips a deployment policy used by every existing installer. Needs an opt-in / migration story. | Add a registry/config knob (`PairingApprovalRequired=1`) defaulted to `0` for backwards compat, and a manager UI gesture to approve pending machines. |
| Plaintext remainder: `ManagerApiKey`, `ReportSmtpPassword`, `ReportSmtpOAuthClientSecret`, `LicenseCache\Machine\LicenseKey`, `LicenseCache\Machine\EntitlementToken` in HKLM registry (`server.pfxkey` on disk). | Mechanical migration through `bsafe::service::secret::*ProtectedString` (the seam landed in 0.1.d). Deferred only because each secret has multiple read sites across CLI, service, and shared report helpers that should land per-secret with regression tests, not in one mega-commit. | One session per secret: `ManagerApiKey` first (highest blast radius), then SMTP pair, then licensing pair. `server.pfxkey` is a separate file-on-disk migration (Manager process, not agent registry). |
| `ResponseClass::kOkNoTokenChange` clears the sticky token rejection on any 2xx. | Test `AgentAuthStateTests::*` encodes this behaviour explicitly; flipping it changes the FSM contract. | Decide whether to require an explicit `kOkTokenAccepted` class before clearing, or document the current behaviour as intentional. |
| FSM bypass on license-triggered heartbeat (heartbeat with `license=stale` skips the auth FSM apply). | The bypass exists so a stale-license agent can still report status; closing it without breaking that signal needs the manager-side license cache to gain a "trust state separately" mode. | Combine with the licensing cache rework. |

#### Deferred MEDIUM / LOW

- Three incompatible hand-rolled JSON string decoders (`json_field`, `jget_str`, `JsonStringFindFirst`). Consolidate on `decode_json_string` for all wire parsing; large surgical refactor.
- IPC line `trim_copy` strips trailing whitespace from values. Behaviour is now documented (Audit LOW-13 / `ipc_protocol.h` header) but surprising; would prefer trim-key-only.
- IPC `\r` is not escaped on the wire (only `\n`, `\\`, `=`). Add a symmetric `\r` <-> `\\r` pair on all three implementations (`ipc_protocol.h`, `LocalIpcClient.cs`, `IntegrationIpcClient.cs`).
- `LocalIpcNotifyClient.cs` trims key and value after the `=` split; the canonical parser only trims the whole line once. Pick one and align.
- `data` field spliced raw into JSON envelopes (`service_main.cpp:6051`, `:6568`) without parse-validation; a future producer bug could corrupt the outer document.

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
