# BSAFE GUI Fix Plan – All 9 Issues

Ordered implementation plan to address every item in [GUI_ISSUES.md](GUI_ISSUES.md). Issues 6, 7, 8, 9 need no code changes (already OK); the plan below covers 1–5 and adds one CLI enhancement so the GUI can show snapshot count without an extra list call.

---

## Phase 1: Service unavailable (Issue 1)

**Goal:** User always sees when the BSAFE Service is not running instead of silent empty lists.

| Step | Task | Where |
|------|------|--------|
| 1.1 | Add a flag or state: "service unreachable" (e.g. `_serviceUnreachableShown` or `_lastIpcSuccess`). | MainWindow.xaml.cs |
| 1.2 | In `LoadDestinationsAsync`, on catch (pipe/IOException): set state, call `ShowFeedbackOnDispatcher("BSAFE Service is not running. Start the service to use destinations, plans, and backups.", true)` and optionally append to Logs. | LoadDestinationsAsync |
| 1.3 | In `ProbeServiceOnStartupAsync`, if `QueryServiceStateAsync()` or license probe fails with pipe/connection error: set "service unreachable", show the same message once (e.g. via ShowFeedbackOnDispatcher or a small status strip). | ProbeServiceOnStartupAsync |
| 1.4 | Centralize "service not running" detection: e.g. catch `IOException` when message contains "pipe" or "connect" in `LocalIpcClient.RequestAsync`. Optionally expose a static "last failure was connection" so callers can show the banner once. | LocalIpcClient.cs or MainWindow |
| 1.5 | Optional: add a "Start service" button or link in the feedback that runs `sc start BSAFEService` (or opens Services.msc). | MainWindow (feedback strip / About) |

**Acceptance:** When the service is stopped, opening the GUI or clicking List Plans/Destinations shows a clear message; user is not left with empty lists and no explanation.

---

## Phase 2: Plan list parsing (Issue 2)

**Goal:** Parse both Core output and CLI `plan-list --telemetry` output (PROTO, REPO, PLAN_COUNT, PLAN lines, RESULT).

| Step | Task | Where |
|------|------|--------|
| 2.1 | In `ParsePlanListOutput`, first detect format: if any line starts with `PLAN\t`, treat as telemetry format. | ParsePlanListOutput |
| 2.2 | Telemetry branch: skip lines that are not `PLAN\t...`. For each line starting with `PLAN\t`, split rest on `\t` and parse `key=value` into a dictionary. | ParsePlanListOutput |
| 2.3 | Normalize keys for existing UI: `schedule_time_utc` → `time` and `scheduleTimeUtc`; `schedule_mode` → `schedule`; `keep_days` → `keepDays`; `enabled` (0/1) keep as-is or map to a display field if needed. | ParsePlanListOutput |
| 2.4 | Core branch: keep current logic (line split by `\t`, first token = name, rest key=value). Ensure no regression when only Core output is received. | ParsePlanListOutput |
| 2.5 | If telemetry output has RESULT FAIL or non-ok, plan_list IPC will have ok=0; GUI already handles that. No change. | — |

**Acceptance:** With Core output, plan list still populates correctly. If the service later returns CLI telemetry output, plans still parse and display (name, type, schedule, last result, etc.).

---

## Phase 3: Destinations list (Issue 3)

**Goal:** Support both Core output (`name\tpath`) and CLI telemetry (PROTO, DESTINATION_COUNT, DESTINATION name=... path=...); reject paths with tab on add.

| Step | Task | Where |
|------|------|--------|
| 3.1 | In `LoadDestinationsAsync`, after reading `output`, detect format: if any line starts with `DESTINATION\t`, use telemetry parser. | LoadDestinationsAsync |
| 3.2 | Telemetry branch: split lines; for each line starting with `DESTINATION\t`, parse `name=...\tpath=...` (split on `\t`, then each part on first `=`). Append (name, path) to list. Ignore PROTO, DESTINATION_COUNT, RESULT lines. | LoadDestinationsAsync |
| 3.3 | Core branch: keep current logic (each line `parts[0]=name`, `parts[1]=path`). | LoadDestinationsAsync |
| 3.4 | On Add Destination (before calling add_destination IPC): if path contains `\t` or `\n`, show validation error and do not save. | Save destination handler (e.g. where add_destination is called) |

**Acceptance:** Destinations load from both formats; adding a path with a tab is rejected with a clear message.

---

## Phase 4: Recover repo pre-fill (Issue 4)

**Goal:** Recover tab can use a known destination instead of requiring the user to type the repo path.

| Step | Task | Where |
|------|------|--------|
| 4.1 | In the Recover section, add a combo or dropdown "Repo (or choose destination):" that lists destinations (name + path, or path only with name as label). Populate from `_destinationsList` when the Recover tab is shown or when destinations are loaded. | MainWindow – Recover UI |
| 4.2 | When user selects a destination, set the repo text box (or the single repo field) to that path. | Recover UI |
| 4.3 | Keep the existing repo text box so the user can still type or paste a path not in destinations. | Recover UI |

**Acceptance:** User can pick a destination from the list on Recover and the repo path is filled; manual entry still works.

---

## Phase 5: Per-repo status and snapshot count (Issue 5)

**Goal:** Show last run (operation, result, time, error) and snapshot count per repo (or per plan) so the user sees repo health at a glance.

| Step | Task | Where |
|------|------|--------|
| 5.0 | **(CLI)** Add `MANIFEST_COUNT` to `status --telemetry` output in BSAFE (count .bsm files in repo manifests dir). | BSAFE cmd_status.cpp |
| 5.1 | Add a helper: `FetchRepoStatusAsync(string repoPath)` that runs `run_cli` with `status --repo "<path>" --telemetry`, parses KEY lines (REPO, LAST_OP, LAST_RESULT, LAST_STARTED, LAST_FINISHED, LAST_ERROR, MANIFEST_COUNT, PACKS_COUNT, RETENTION_DAYS) and returns a small DTO or dictionary. | MainWindow.xaml.cs |
| 5.2 | When displaying the plan list, optionally for each distinct repo (or on "Refresh" / when opening Plans): call `FetchRepoStatusAsync` once per repo (throttle or batch to avoid hammering). Store result keyed by repo path. | ListPlansAsync / RenderPlanList |
| 5.3 | In `RenderPlanList`, for each plan row, if we have status for that plan’s repo, show a short "Last run: <date> <result>" and "Snapshots: N" (from MANIFEST_COUNT). Use a small font or secondary line under the plan name. | RenderPlanList |
| 5.4 | Optional: "Repo status" panel or tooltip per destination in the Destinations tab showing last run and snapshot count for that repo. | Destinations view |
| 5.5 | Handle failures (e.g. status fails for one repo): show "-" or "Unknown" for that repo’s last run/snapshots; do not block the rest of the list. | FetchRepoStatusAsync / UI |

**Acceptance:** Plans view (and optionally Destinations) shows last run and snapshot count per repo; status comes from `status --telemetry`; MANIFEST_COUNT comes from CLI so we do not need an extra list call per repo.

---

## Phase 6: No code changes (Issues 6, 7, 8, 9)

| Issue | Action |
|-------|--------|
| 6 – Scheduler status | No change. Merge with plan list and key names are correct. |
| 7 – License / IPC | No change. license_clear and response handling are correct. |
| 8 – Error handling | Addressed by Phase 1 (service unreachable). Timeouts and operation-in-progress already handled. |
| 9 – Telemetry / run_cli | No change. Flags and escaping are correct. |

---

## Implementation order

1. **Phase 5.0** – CLI: add MANIFEST_COUNT to status (enables 5.1–5.5 without extra list calls).
2. **Phase 1** – Service unavailable messaging (user-facing and high impact).
3. **Phase 2** – Plan list dual-format parsing (prevents future breakage and supports telemetry).
4. **Phase 3** – Destinations dual-format parsing and path validation.
5. **Phase 4** – Recover repo pre-fill (UX improvement).
6. **Phase 5.1–5.5** – Per-repo status fetch and display in Plans (and optionally Destinations).

---

## Files to touch

| File | Phases |
|------|--------|
| BSAFE/src/cmd_status.cpp | 5.0 (MANIFEST_COUNT) |
| BSAFE_GUI_WPF/MainWindow.xaml.cs | 1 (startup, auto-navigate) |
| BSAFE_GUI_WPF/MainWindow.Backup.cs | 2, 3, 5.1-5.5 (plans, destinations, backup progress) |
| BSAFE_GUI_WPF/MainWindow.Recover.cs | 4 (recover repo pre-fill, restore progress + cancel) |
| BSAFE_GUI_WPF/MainWindow.Helpers.cs | Shared UI helpers and section navigation |
| BSAFE_GUI_WPF/LocalIpcClient.cs | 1 (optional: expose connection failure) |
| docs/developer/web/GUI_ISSUES.md | Update as each issue is closed (optional) |

---

## Testing checklist

- [ ] Service stopped: startup and List Destinations/List Plans show "Service is not running" (or equivalent).
- [ ] Service running: destinations and plans load; no spurious service-unavailable message.
- [ ] Plan list: still correct with current Core output; if possible, test with run_cli "plan-list --repo X --telemetry" and confirm plans parse.
- [ ] Destinations: still correct with current Core output; if possible, test with CLI telemetry output.
- [ ] Add destination with path containing tab: rejected with message.
- [ ] Recover: dropdown or combo lists destinations; selecting one fills repo path.
- [ ] Plans view: after refresh, each plan (or each repo) shows last run and snapshot count where status succeeds; failures show "-" or "Unknown".
