# BSAFE incremental redesign roadmap

Goal: move toward single version source, structured API for the GUI, and one output format without a full rewrite. Each phase is independently useful and low risk.

---

## Phase 1: Single source of truth for version (done)

**What:** One place defines the product version; all projects consume it.

**How (implemented):**
- `Directory.Build.props` at repo root defines `<BsafeVersion>0.0.0.1</BsafeVersion>`.
- BSAFE_GUI_WPF.csproj: `<Version>$(BsafeVersion)</Version>`.
- BSAFE_Installer: `DefineConstants` includes `BSAFE_VERSION=$(BsafeVersion)`; `Product.wxs` uses `$(var.BSAFE_VERSION)` for Package Version and InstalledVersion registry.
- BSAFE.vcxproj, BSAFE_Manager.vcxproj, BSAFE_Service.vcxproj: preprocessor defines `BSAFE_VERSION_STR="$(BsafeVersion)"` (or `BSAFE_VERSION_DEFAULT` for Service). C++ code uses the macro so the binary gets the version from the same source.
- BSAFE report payload and Service defaults use the same macro/define.

**Result:** To bump version, edit `Directory.Build.props` only (one line). Rebuild; all components get the new version.

**Effort:** Small. Mostly MSBuild and a generated header or two.

---

## Phase 2: Structured IPC responses for read-only operations (done)

**What:** Service returns JSON (or a single structured format) for destinations, plans, and repo status instead of raw CLI stdout.

**How (implemented):**
- `list_destinations`: service still returns `output` (backward compatible) and now also `data` = JSON array of `{name, path}`. GUI uses `data` when present, else parses `output`.
- `plan_list`: service returns `data` = JSON array of plan objects (name, type, repo, schedule, time, encrypt, keepDays, volume, etc.). GUI uses `data` when present, else parses `output`.
- New verb `repo_status` (field `repo`): service returns repo status as `data` (JSON object with keys such as MANIFEST_COUNT, LAST_OP, LAST_RESULT, LAST_FINISHED). GUI uses `repo_status` for per-repo status and parses `data` when present. (As of Phase 4 the service uses `GetRepoStatus` in-process; no CLI spawn.)

**Result:** GUI prefers JSON `data` for destinations, plans, and repo status; one format, one parser path. Legacy `output` still supported for older service or fallback.

**Effort:** Medium. Extend service request handlers and GUI to use the new response shape; keep backward compatibility during transition if desired.

---

## Phase 3: One telemetry format everywhere (done)

**What:** Only one machine-readable format (e.g. the current --telemetry KEY/PLAN/DESTINATION lines, or JSON). No dual parsing in the GUI.

**How (current state):**
- Phase 2 done: GUI uses structured `data` (JSON) for list_destinations, plan_list, and repo_status. Fallback to parsing `output` remains for backward compatibility with older services.
- All GUI `run_cli` calls that consume parseable output (list, browse, get) already use `--telemetry`. plan_run uses the `plan_run` IPC verb (no CLI stdout parsing).
- Canonical format for structured read-only data is JSON in the `data` response field; for run_cli streaming (list/browse/get), the format is the existing telemetry lines (ENTRY, FILE, etc.).

**Result:** One format per channel (JSON for IPC structured responses; telemetry lines for run_cli). Dual parsing in the GUI is only for backward compatibility and can be removed in a future release when all deployed services send `data`.

**Error reporting (app-wide):** See [ERROR_HANDLING.md](ERROR_HANDLING.md) for where the GUI logs and surfaces errors (Logs tab, feedback strip, status bar) across all flows, not just Phase 3.

**Error reporting and user feedback (Phase 3):**
- **list_destinations:** When `ok=0`, the GUI shows the service `message` in the feedback strip and status bar, and appends the error to the Logs tab. On exception, shows "Could not load destinations: " + message and appends to Logs; service-unreachable still triggers the dedicated message.
- **plan_list:** Per-repo `ok=0` is appended to Logs with the service message. When response has `data` but parsing yields no plans, a log line is added so support can see "response had data but no plans parsed." Outer catch already shows "Could not list plans: " + ex.Message in feedback and Logs.
- **repo_status:** When the verb fails (`ok=0`) or throws, the failure is appended to the Logs tab (e.g. "[repo_status] <path>: <message>"). The UI continues to show "-" for that repo's status/snapshots; the Logs tab gives the reason.
- All of the above use the same feedback strip and Logs tab so users and support get useful feedback when something goes wrong.

---

## Phase 4: Service does more work in-process (done)

**What:** For operations that today spawn BSAFE.exe (e.g. status, list, plan_list), the service calls Core (or a shared lib) in-process and returns results. Spawning the CLI is reserved for backup/restore and anything that truly needs a separate process.

**Implemented:**
- **list_destinations** and **plan_list** already used Core in-process. No change.
- **repo_status** now uses **in-process** `BsafeCore::GetRepoStatus(repo)` instead of spawning the CLI:
  - **BSAFE_Core:** New `RepoStatusResult` struct and `GetRepoStatus(const std::wstring& repo)` API. Reads repo on disk: counts `.bsm` files in `repo/repo/manifests`, and loads last run from bsafe.bst via `Report::ReadLastRunFromBst`. Returns manifest count and last op/result/started/finished/duration/error.
  - **Service:** `repo_status` handler calls `GetRepoStatus(repo)`, builds JSON from the result with `build_status_json_from_result()` (same keys as before: MANIFEST_COUNT, LAST_OP, LAST_RESULT, LAST_FINISHED, etc.), and returns `data` without spawning BSAFE.exe.
- run_cli remains for backup, restore, list snapshots, get, browse, and all other verbs.

**Result:** No CLI spawn for repo status; fewer processes, no stdout parsing for status, faster and more reliable. GUI receives the same JSON shape and needs no changes.

**Error handling (Phase 4):**
- **Core:** `GetRepoStatus` returns `ok=false` and `errorMessage` when repo is empty, when `EnsureRepoConnected` fails (e.g. UNC without credentials), or when the path does not exist or is not a directory. Manifest counting uses `std::error_code` (no throw); `Report::ReadLastRunFromBst` returns false on parse failure and does not throw. No exceptions from normal failure paths.
- **Service:** Validates `repo` is non-empty; on `!status.ok` returns `make_result(false, status.errorMessage, ..., 2)`. Wraps `GetRepoStatus` and JSON build in try/catch so any unexpected exception returns `"repo status failed: <message>"` or `"unknown error"` instead of propagating; client always gets a structured failure response.
- **GUI:** Unchanged: already treats `ok=0` as failure (shows message in feedback/status, logs to Logs tab) and parses `data` when `ok=1`. See ERROR_HANDLING.md.

**Headless / Server Core:** The service and BSAFE.exe have no GUI dependencies (no user32/gdi32). GetRepoStatus uses only filesystem and bsafe.bst reads; it works when the install has no desktop experience. See Architecture baseline "Headless and Server Core" for the full picture.

---

## Phase 5: Config and docs (done)

**What:** One config schema and a single doc tree.

**Done:**
- **CONFIG_REFERENCE.md** – registry keys and env vars for agent/service; version source (Directory.Build.props). In docs/developer/.
- **ERROR_HANDLING.md** – where the GUI logs and surfaces errors; linked from developer index and docs home.
- **docs/README.html** – doc entry point with user vs developer split. Developer column now includes direct links to Config reference and Error handling.
- **Repo-root README.md** – short project intro, link to docs/README.html (documentation home), links to user/developer indexes and to Config reference and Error handling; build and license pointers.

**Result:** Single entry point (docs/README.html) and repo README; config and error-handling are easy to find. Extend CONFIG_REFERENCE as new keys or env vars are added.


**Effort:** Low.

---

## Suggested order

1. **Phase 1** (version) – do first; quick and no behavioral change.
2. **Phase 2** (structured IPC) – then Phase 3 (one format) follows naturally for the GUI.
3. **Phase 4** (service in-process) – when you want to reduce spawning and parsing further.
4. **Phase 5** (config/docs) – can start anytime and iterate.

**Next steps:** Phases 1–5 are complete. Extend CONFIG_REFERENCE.md when new registry keys or env vars are added; add or reorganize docs under docs/user/ and docs/developer/ as needed.
