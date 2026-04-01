# Error reporting and handling (GUI and support)

How the BSAFE GUI reports and handles errors so users and support get useful feedback.

---

## Network and share I/O retries (backend)

Backup and repo writes/reads over UNC or network shares use `write_all` / `read_all` / `flush_handle` in `bsafe_common.cpp`. These functions retry on **transient** Windows I/O errors so that brief network glitches do not fail the whole backup.

- **Retryable errors:** e.g. ERROR_UNEXP_NET_ERR (59), ERROR_SEM_TIMEOUT (121), ERROR_NETWORK_BUSY, ERROR_CONNECTION_ABORTED, ERROR_WRITE_FAULT, ERROR_READ_FAULT, and similar transient network/device codes.
- **Policy:** Up to 6 attempts (5 retries) per chunk or flush, with exponential backoff (1s, 2s, 4s, 8s, 16s, cap 30s).
- **Non-retryable errors:** Access denied, disk full, invalid handle, etc. are not retried and surface immediately to the user.

If all retries are exhausted, the same error message is thrown so logs and GUI show the underlying Windows error.

---

## Principles

1. **Logs tab is the primary record (in-memory for this session).** In BSAFE Agent, the **Logs** section (top navigation) holds the scrollable log. All IPC failures, parse failures, and background errors are appended there with a timestamp and context (e.g. `[list_destinations]`, `[repo_status]`). Users can copy or save the log for support. **Closing the app or upgrading the agent clears this buffer**; it is not a historical archive. Long-term backup and engine diagnostics are in `<repo>\repo\logs\bsafe.log` on disk (rotated). **Backup Plans “Last Status”** after a service restart: the scheduler’s in-memory last-run map is reset, but the UI falls back to the last operation recorded in `bsafe.bst` at the repo root so successful runs still show when repo status is available.

2. **Feedback strip and status bar for user-facing actions.** When the user triggers an action (e.g. List Destinations, List Plans, Save, Run backup), failures show a short message in the feedback strip and status bar so they know something went wrong without opening Logs.

3. **Service unreachable is called out explicitly.** When the pipe/connection fails (service not running), the GUI shows a dedicated "BSAFE Service is not running..." message and optionally a Start service button, and appends the same to Logs.

4. **No silent catches.** Every catch that handles a real failure either appends to Logs, updates the status/feedback, or both. Background timers that fail only log (to avoid spamming the strip); connection errors from the activity timer are logged so support can see when the service went away.

---

## Where errors are reported

| Context | On failure | Logs tab | Feedback / status bar |
|--------|------------|----------|------------------------|
| **list_destinations** | ok=0 or exception | Yes: message or ex.Message | Yes: message or "Could not load destinations" |
| **plan_list** | ok=0 per repo, or outer exception | Yes: per-repo message; outer ex | Yes: "Could not list plans" + ex |
| **repo_status** | ok=0 or exception | Yes: path + message | No (UI shows "-"; reason in Logs) |
| **scheduler_status** | ok=0 or exception | Yes: message or ex | No (empty map; plan list still loads) |
| **ExecuteIpcAsync** (all verbs) | ok=0 or exception | Yes: verb + ERROR + message/ex | Yes: message or "verb failed. Check Logs" |
| **LoadDestinationsAsync** | exception | Yes | Yes + service-unreachable if pipe |
| **RefreshActivityStateAsync** | exception | Yes: [activity_status] | No |
| **ProbeLicenseOnStartupAsync** | exception | Yes: [startup] License/manager probe failed | No (license shows "unknown") |
| **RefreshManagerStatusAsync** | exception | Yes: [manager_status] | No (managed badge off) |
| **FetchSchedulerStatusMapAsync** | ok=0 or exception | Yes: [scheduler_status] | No |
| **Activity timer (2s)** | exception | Yes only if connection/pipe (avoid flood) | No |
| **Status refresh timer (5 min)** | exception | Yes: [status_refresh] | No |
| **License refresh timer** | exception | Yes: [license_refresh] | No |
| **Update check** | exception or parse fallback | Yes | Yes: update status text |
| **Update apply** | exception | Yes | Yes |
| **List snapshots / browse / restore** | ok=0 or exception | Yes | Yes: "Could not list...", "Search failed", "Error: restore" |
| **Save plan** | exception | Yes | Yes: status bar |
| **Manager set/clear** | exception | Yes: [manager] Connection failed | Yes: _managerStatusText |
| **Service (sc query / start / stop)** | exception | Yes: [service] | Yes: "Service command failed" or "Cancelled" |
| **Backup cancel / Pause-Resume** | exception | Yes | Yes: status bar |
| **Restore cancel** | exception | Yes | Yes: cancel button disables; progress bar shows "Restore cancelled." |

---

## IPC response handling

- **ok=1:** Success; message and output may still contain hints (e.g. "Backup started").
- **ok=0:** Failure. The service returns `message` and optionally `errorCode`. The GUI shows `message` in feedback when the user triggered the action, and always appends to Logs with the verb and message so support can see the exact error.
- **errorCode=error.auth.untrusted_client:** ExecuteIpcAsync appends a tip to Logs (install under Program Files or set LocalIpcTrustMode=permissive) and shows it in feedback.

---

## Parsing and fallbacks

- When the service returns structured `data` (JSON) and parsing fails, the GUI falls back to parsing `output` where applicable. If both fail and we have no data to show, a log line is added (e.g. "Response had data but parsing failed") so support knows the service may be a different version or the response was malformed.
