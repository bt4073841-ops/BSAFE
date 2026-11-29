User-doc screenshots (Agent, Manager, Portal, CLI)
===================================================

Save all captures here as PNG. Use production or staging with **redacted** secrets.

**Automation:** run `tools/capture_bsafe_agent_screenshots.py` (pywinauto) for each main nav tab landing plus sub-menus (Backup locations/plan/list, Reports sub-views, Logs events/raw). **Manual:** `agent-backup-tab.png` (open **Backup** > **Plan** or **List** for Create or Edit Plan / Backup Plans, then capture). Portal and Manager browser pages use `tools/capture_portal_screenshots.py` and `tools/capture_manager_screenshots.py` with Playwright (see `tools/README_DOC_SCREENSHOTS.md`). Copy outputs also land in `licensing-php/public/images/docs/` when using those scripts.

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
| `agent-manage-tab.png` | **Manage**: Manager URL, connection key, TLS, Save, Test Connection. |
| `agent-license-tab.png` | **License**: licensing server URL, license key, Activate, Refresh, Status, Clear Cache. |
| `agent-logs-tab.png` | **Logs**: default view (events or raw). |
| `agent-logs-events.png` | **Logs > Events**: event timeline cards, Status/Successes/Errors/Log folder buttons. |
| `agent-logs-raw.png` | **Logs > Raw**: detailed text output. |
| `agent-about-tab.png` | **About**: version, Check for updates, Update now, support links, Open Portal. |

fleet manager (removed) (browser, `bsafe_manager`)
-----------------------------------------

| Filename | What to capture |
|----------|-----------------|
| `manager-login.png` | Sign-in page |
| `manager-dashboard-overview.png` | Dashboard: summary cards, fleet alerts, live activity, agent list |
| `manager-agents-list.png` | **Agents** panel: agent cards, bulk bar, filter |
| `manager-reports-tab.png` | **Reports** panel: recent reports table, Export CSV |
| `manager-commands-tab.png` | **Commands** panel: scheduled/queued commands, filters |
| `manager-sites-tab.png` | **Sites** panel: site management and machine assignment |
| `manager-settings-portal-link.png` | **Settings**: connection key, display, server info |
| `manager-licensing-portal.png` | **Licensing portal**: portal connection form and overview |
| `manager-audit-log.png` | **Audit Log**: sign-in and admin action history |
| `manager-users-tab.png` | **Users**: operator accounts, roles, password management |
| `manager-machine-overview.png` | Machine detail **Overview**: metric cards, recent reports |
| `manager-machine-backup-home.png` | Machine detail **Backup**: locations, plan, list cards, scheduler status |
| `manager-machine-recover-tab.png` | Machine detail **Recover**: repo path, action cards, snapshot browser |
| `manager-machine-reports-tab.png` | Machine detail **Reports**: email notification settings |
| `manager-machine-licensing-card.png` | Machine detail **License**: status, activate, refresh, clear cache |
| `manager-machine-commands-tab.png` | Machine detail **Commands**: queue command, command table |
| `manager-machine-logs-tab.png` | Machine detail **Logs**: event timeline |
| `manager-remote-fs-modal.png` | **Browse agent computer** modal: drive/folder list |
| `manager-manifest-browse.png` | Recover: snapshot file catalog table (manual capture) |

Portal (`licensing-php` pages)
------------------------------

| Filename | What to capture |
|----------|-----------------|
| `portal-store.png` | Store / plans page |
| `portal-login.png` | Sign in page |
| `portal-signup.png` | Sign up page |
| `portal-reset-password.png` | Forgot password / reset request |
| `portal-docs-overview.png` | `/docs/overview` (documentation landing) |
| `portal-docs-agent.png` | `/docs/agent` (Agent documentation) |
| `portal-docs-manager.png` | `/docs/manager` (Manager documentation) |
| `portal-docs-licensing.png` | `/docs/licensing` (Licensing documentation) |
| `portal-docs-recovery.png` | `/docs/recovery` (Recovery USB documentation) |
| `portal-docs-faq.png` | `/docs/faq` (FAQ page) |
| `portal-account-overview.png` | Account dashboard |
| `portal-manager-connection.png` | Account: **fleet manager (removed) connection** section (blur `bsapp_` / `bsm_`) |
| `portal-downloads.png` | Downloads page |
| `portal-alerts.png` | Alerts page |
| `portal-support.png` | Support form |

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
