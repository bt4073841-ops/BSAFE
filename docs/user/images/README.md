User-doc screenshots (Agent, Manager, Portal, CLI)
===================================================

Save all captures here as PNG. Use production or staging with **redacted** secrets.

**Automation:** run `tools/capture_bsafe_agent_screenshots.py` (pywinauto) for each main nav tab landing (Backup, Recover, Reports, Manage, License, Logs, About). **Manual:** `agent-backup-tab.png` (open **Backup** → **Plan** or **List** for Create or Edit Plan / Backup Plans, then capture). Portal and Manager browser pages use `tools/capture_portal_screenshots.py` and `tools/capture_manager_screenshots.py` with Playwright (see `tools/README_DOC_SCREENSHOTS.md`). Copy outputs also land in `licensing-php/public/images/docs/` when using those scripts.

BSAFE Agent (`bsafe_ui.exe`)
----------------------------

| Filename | What to capture |
|----------|-----------------|
| `agent-backup-landing.png` | **Backup**: **Choose Backup Action** (Destination / Plan / List cards). Default first screen. |
| `agent-backup-tab.png` | **Backup** deeper view: **Create or Edit Plan**, **Backup Plans** list, or **Destination** list (not the three-card landing). |
| `agent-recover-landing.png` | **Recover** first step / landing (breadcrumb visible). |
| `agent-reports-tab.png` | **Reports** → **Configure Reporting** (SMTP + scheduler catch-up). |
| `agent-manage-tab.png` | **Manage**: Manager URL, API key, Save / Test. |
| `agent-license-tab.png` | **License**: licensing server URL, license key, actions. |
| `agent-logs-tab.png` | **Logs**: log area + Status / Clear. |
| `agent-about-tab.png` | **About**: version, updates, links. |
| `agent-recover-repo-browser.png` | (Optional) **Recover** → Browse Files → <strong>Repo browser</strong> window with path / filter / list. |

BSAFE Manager (browser, `bsafe_manager`)
-----------------------------------------

| Filename | What to capture |
|----------|-----------------|
| `manager-login.png` | Sign-in page |
| `manager-dashboard-overview.png` | Dashboard: summary cards + agent list |
| `manager-agents-list.png` | **Agents** panel (optional; script baseline) |
| `manager-settings-portal-link.png` | **Settings**: portal URL, manager app ID / key fields |
| `manager-machine-licensing-card.png` | Machine detail: licensing / remote license actions |
| `manager-machine-recover-tab.png` | Machine detail → **Recover** tab: repo path + Choose Recovery Action |
| `manager-remote-fs-modal.png` | **Browse agent computer** modal open with drive list |
| `manager-manifest-browse.png` | Recover: manifest file catalog table (volume snapshot selected) |
| `manager-commands-tab.png` | **Commands** sidebar panel |
| `manager-audit-log.png` | **Audit Log** with sample rows |

Portal (`licensing-php` pages)
------------------------------

| Filename | What to capture |
|----------|-----------------|
| `portal-store.png` | Store / plans |
| `portal-login.png` | Sign in |
| `portal-signup.png` | Sign up |
| `portal-reset-password.png` | Forgot password / reset request |
| `portal-docs-overview.png` | `/docs/overview` (website documentation) |
| `portal-account-overview.png` | Account dashboard |
| `portal-manager-connection.png` | **BSAFE Manager connection** (blur `bsapp_` / `bsm_`) |
| `portal-downloads.png` | Downloads |
| `portal-alerts.png` | Alerts |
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
