# BSAFE GUI (BSAFE_GUI_WPF) – Issues List

Audit of the WPF configurator for display, parsing, and integration with the service/CLI. The CLI now supports `--telemetry` (and plan-list/list-destinations machine output) so the GUI can rely on parseable data; below are the issues to fix or improve.

---

## 1. Service / connection

| Issue | Severity | Description |
|-------|----------|-------------|
| **No user-visible error when service is down** | Medium | `LoadDestinationsAsync()` catches exceptions and only `Debug.WriteLine`s. If the pipe fails (service not running), the user sees empty Destinations and no message. Same for other IPC that only log. |
| **Startup when service unavailable** | Low | `ProbeServiceOnStartupAsync` catches all exceptions and sets status to "Ready" either way. User is not told that the service could not be reached. |

**Recommendation:** On first IPC failure (e.g. pipe/connection), show a one-time or dismissible message: "BSAFE Service is not running. Start the service to use destinations, plans, and backups." and optionally a link/button to start the service.

---

## 2. Plan list parsing

| Issue | Severity | Description |
|-------|----------|-------------|
| **Parser only matches Core format** | Medium | `ParsePlanListOutput()` expects one line per plan: `name\tkey=value\tkey=value...` (Core’s `PlanList` output). If the service ever returns CLI `plan-list --telemetry` output (PROTO, REPO, PLAN_COUNT, `PLAN\tname=...\trepo=...`, RESULT), the first token would be "PLAN" and plans would be misparsed or skipped. |
| **Key name differences** | Low | Core uses `schedule` and `time`; CLI telemetry uses `schedule_mode` and `schedule_time_utc`. `RenderPlanList` already uses `time` or `scheduleTimeUtc` for display. If you add PLAN-line support, normalize `schedule_time_utc` → `time` / `scheduleTimeUtc` and `schedule_mode` → `schedule` for the existing UI. |
| **Empty plan list** | Low | When a repo has no plans, Core returns empty output; parser returns an empty list and the UI shows "No plans. Add one or run List Plans from a destination." Behavior is correct. |

**Recommendation:** Either (a) keep using the `plan_list` IPC with Core-only output and document that, or (b) add support for both formats in `ParsePlanListOutput`: ignore PROTO/REPO/PLAN_COUNT/RESULT lines, and for lines starting with `PLAN\t` parse the rest as `key=value` and map `schedule_time_utc` → `time`, `schedule_mode` → `schedule`, `keep_days` → `keepDays`, `enabled` (0/1) for display if needed.

---

## 3. Destinations list

| Issue | Severity | Description |
|-------|----------|-------------|
| **Parser assumes tab-separated name/path** | Low | `LoadDestinationsAsync` splits each line on `\t` and uses `parts[0]` = name, `parts[1]` = path. This matches BSAFE_Core’s current output. If you ever switch to CLI `list-destinations --telemetry` (PROTO, DESTINATION_COUNT, DESTINATION name=... path=...), these lines would be misparsed (e.g. "DESTINATION_COUNT" as name). |
| **Path containing tab** | Edge | If a destination path contained a tab, parsing would be wrong. Unlikely; could reject or escape tabs in add-destination. |

**Recommendation:** If you introduce telemetry format for list_destinations, add a parser branch: detect `DESTINATION\t` lines and parse `name=...\tpath=...`, or keep using Core for this verb so the GUI keeps the current simple split.

---

## 4. List / browse / recover

| Issue | Severity | Description |
|-------|----------|-------------|
| **List snapshots** | OK | Uses `run_cli` with `list --repo "..." --telemetry`, parses `ENTRY\t` lines (file, ts, machine, volume, mode, fs, size). Format matches CLI; no change needed. |
| **Browse (search in snapshot)** | OK | Uses `run_cli` with `browse ... --telemetry`, parses `FILE\t` lines. `line[5..]` is the path; matches CLI `KEY FILE <path>`. |
| **Recover repo path** | Low | Recover tab uses a repo text box; it does not pre-fill from destinations. User must type or paste. Optional improvement: dropdown or "Use destination" that fills from `_destinationsList`. |

---

## 5. Per-repo dashboard / status

| Issue | Severity | Description |
|-------|----------|-------------|
| **No per-repo status in UI** | Medium | The GUI does not call `status --repo "<path>" --telemetry` for any destination. So it never shows per-repo: last run (LAST_OP, LAST_RESULT, LAST_STARTED, LAST_FINISHED, LAST_ERROR), snapshot count (or MANIFEST_COUNT if you add it to status), or PACKS_COUNT / RETENTION_DAYS. |
| **No snapshot count on Plans view** | Medium | Plan list shows plan name, type, last result, schedule; it does not show "X snapshots" or "Last run: ..." per repo or per plan. |

**Recommendation:** For each destination (or when the user selects a repo), optionally call `run_cli` with `status --repo "<path>" --telemetry`, parse KEY lines (LAST_OP, LAST_RESULT, LAST_STARTED, LAST_FINISHED, MANIFEST_COUNT if present, etc.), and show a small "Repo status" or "Last run" line. For snapshot count you can use status (if MANIFEST_COUNT is added) or `list --repo "..." --telemetry` and count ENTRY lines.

---

## 6. Scheduler status

| Issue | Severity | Description |
|-------|----------|-------------|
| **Merge with plan list** | OK | `FetchSchedulerStatusMapAsync()` parses `scheduler_status` (plan\trepo=...\tname=...\tlast_result=...). Plan list is merged with this so "Last result" shows success/failure/never. Works. |
| **Key case** | Low | Parsing uses `k.Equals("last_result", ...)`. Service sends `last_result=...`; no issue. |

---

## 7. License / IPC verbs

| Issue | Severity | Description |
|-------|----------|-------------|
| **license_clear** | OK | GUI sends verb `license_clear`; service handles it and runs license-clear-cache. Correct. |
| **UpdateLicensePlanDisplay** | Low | Depends on `license_status` response fields; if the service adds or renames fields, the UI may need to be updated. |

---

## 8. Error handling and UX

| Issue | Severity | Description |
|-------|----------|-------------|
| **Untrusted client message** | OK | When `errorCode == error.auth.untrusted_client`, the GUI appends a tip to the Logs and suggests LocalIpcTrustMode=permissive. Good. |
| **Operation in progress** | OK | `_operationRunning` blocks overlapping IPC; user sees "Another operation is in progress." |
| **Timeouts** | OK | `LocalIpcClient` has per-verb timeouts (e.g. 45s default, 6.5h for run_cli, 25 min for update_apply). Timeout path shows "Operation timed out" and "service may be busy or unresponsive." |

---

## 9. Telemetry / run_cli

| Issue | Severity | Description |
|-------|----------|-------------|
| **run_cli uses --telemetry** | OK | List, browse, and get already use `--telemetry` in the args string. Good. |
| **Escaping** | OK | `EscapeCliArg` doubles backslashes and escapes quotes for paths; appropriate for the service’s run_cli handling. |

---

## 10. Summary – what to do next

1. **Service unavailable:** Show a clear, user-visible message when the first IPC fails (e.g. pipe connection), and optionally on startup if the service is not reachable.
2. **Plan list:** Support both Core output and CLI telemetry (PLAN lines) in `ParsePlanListOutput` so the GUI works regardless of which backend is used, and normalize key names for display.
3. **Per-repo status:** Add a way to show last run and (optionally) snapshot count per repo/plan, using `run_cli` with `status --repo "..." --telemetry` (and optionally `list ... --telemetry` for count), and parse KEY/ENTRY lines.
4. **Optional:** Add MANIFEST_COUNT to `status --telemetry` in the CLI so the GUI can show snapshot count without calling list.
5. **Optional:** If list_destinations ever uses CLI telemetry, add parsing for DESTINATION lines; otherwise keep using Core and document it.

Once these are done, the GUI will reliably show repos, plans, scheduler last result, and (with 3 and optionally 4) per-repo last run and snapshot info, with clear feedback when the service is not running.
