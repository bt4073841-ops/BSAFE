User-doc screenshots (Agent, Manager, Portal, CLI)
===================================================

Save captures here as PNG. Use local or self-hosted environments with **redacted** secrets. Do not include commercial website URLs in any published screenshot.

**Automation:** run `tools/capture_bsafe_agent_screenshots.py` (pywinauto) for Backup / Recover / Reports / Logs landings and sub-menus. **Manual:** `agent-backup-tab.png` (open **Backup** > **Plan** or **List**, then capture). Manager browser pages use `tools/capture_manager_screenshots.py` with Playwright (see `tools/README_DOC_SCREENSHOTS.md`).

BSAFE Agent (`bsafe_ui.exe`)
----------------------------

| Filename | What to capture |
|----------|-----------------|
| `agent-backup-landing.png` | **Backup**: landing with three action cards (Locations, Plan, List). Default first screen. |
| `agent-backup-locations.png` | **Backup > Locations**: Manage Locations view (list of destinations, add/edit form). |
| `agent-backup-plan-editor.png` | **Backup > Plan**: Create or Edit Plan page 1 (location, name, type, retention). |
| `agent-backup-plan-advanced.png` | **Backup > Plan**: page 2 (encryption, volumes, transient files, schedule). |
| `agent-backup-plans-list.png` | **Backup > List**: Backup Plans table (name, type, status, snapshots, retention, schedule). |
| `agent-backup-tab.png` | **Backup** deeper view (manual): Create or Edit Plan with data, or Plans list with entries. |
| `agent-recover-landing.png` | **Recover**: landing with three action cards (Browse Files, Restore to Image, Bare Metal). |
| `agent-recover-repo-browser.png` | (Optional) **Recover > Browse Files**: Repo browser window with path, filter, file list. |
| `agent-reports-tab.png` | **Reports**: landing with Connection Settings and Report Selections cards. |
| `agent-reports-connection.png` | **Reports > Connection Settings**: SMTP, TLS, auth, scheduler catch-up. |
| `agent-reports-selections.png` | **Reports > Report Selections**: notification event checkboxes. |
| `agent-logs-tab.png` | **Logs**: default view (events or raw). |
| `agent-logs-events.png` | **Logs > Events**: event timeline cards, Status/Successes/Errors/Log folder buttons. |

Do **not** publish Manage / License / About agent screenshots in the community tree (they often show private server URLs or commercial site links). Capture those only in the private working tree if needed.

**Removed from community tree:** `agent-logs-raw.png` — prior capture showed a commercial license-server URL and a real machine ID. Recapture only with synthetic `https://license.example.com` / machine labels before republishing.

fleet manager (removed) (browser, `bsafe_manager`)
-----------------------------------------

| Filename | What to capture |
|----------|-----------------|
| `manager-login.png` | Sign-in page |
| `manager-reports-tab.png` | **Reports** panel: recent reports table, Export CSV |
| `manager-commands-tab.png` | **Commands** panel: scheduled/queued commands, filters |
| `manager-users-tab.png` | **Users**: operator accounts, roles, password management |

**Removed from community tree (recapture with synthetic names only):** dashboard overview, agents list, sites, audit log, all machine-detail tabs, remote FS modal, and manifest browse. Prior captures showed real customer hostnames.

Do **not** publish Manager Settings / licensing-portal / machine License card shots or Portal (`licensing-php`) page shots in the community tree. Never publish screenshots that show real customer, school, or organization hostnames, SSIDs, or site names.

CLI (`bsafe.exe`, PowerShell or cmd)
------------------------------------

| Filename | What to capture |
|----------|-----------------|
| `cli-set-server-success.png` | After `set-server` success |
| `cli-license-activate-success.png` | After `license-activate` success |
| `cli-backup-run.png` | `backup` progress or completion |
| `cli-restore-example.png` | `restore` or `get` example |
| `cli-mount-example.png` | `mount` interactive session (top of window) |
| `cli-plan-list-example.png` | `plan-list` output |
| `cli-help-example.png` | `bsafe.exe backup --help` or `bsafe.exe --help` |

Redaction (every image)
-----------------------

Blur or crop: API keys, join keys, license keys, manager keys (`bsm_...`), app IDs (`bsapp_...`), machine IDs, repo paths if sensitive, emails, internal hostnames/IPs.

Recommended: PNG, window ~1280px wide readable, 100% zoom, no DevTools in frame.
