# Documentation screenshots

## BSAFE Agent (`bsafe_ui.exe`)

1. Install automation deps into `tools/.venv` (if not already):

   ```powershell
   F:\BSAFE\tools\.venv\Scripts\pip.exe install -r F:\BSAFE\tools\requirements-doc-capture.txt
   ```

2. Start **BSAFE Agent** (normal title **BSAFE Agent**, not Recovery Media).

3. Run (always use `tools\.venv\Scripts\python.exe`, not plain `py`, or you will get `No module named 'pywinauto'`):

   ```powershell
   F:\BSAFE\tools\.venv\Scripts\python.exe F:\BSAFE\tools\capture_bsafe_agent_screenshots.py
   ```

   Or start the app from the script:

   ```powershell
   F:\BSAFE\tools\.venv\Scripts\python.exe F:\BSAFE\tools\capture_bsafe_agent_screenshots.py --exe "C:\Program Files\BSAFE\bsafe_ui.exe"
   ```

   Main tabs only (skip sub-menus):

   ```powershell
   F:\BSAFE\tools\.venv\Scripts\python.exe F:\BSAFE\tools\capture_bsafe_agent_screenshots.py --main-tabs-only
   ```

The script captures:
- **Main tabs**: Backup landing, Recover landing, Reports landing, Manage, License, Logs, About
- **Backup sub-menus**: Locations, Plan editor (page 1 and 2), Plans list
- **Reports sub-menus**: Connection Settings, Report Selections
- **Logs sub-views**: Events view, Raw view

PNG files are written to `docs/user/images/` and copied to `licensing-php/public/images/docs/` for the website `/docs` page.

**Manual captures** still needed:
- `agent-backup-tab.png`: open **Backup**, use the wizard through **Plans** (or skip to list), show data, then capture manually.
- `agent-recover-repo-browser.png`: open **Recover** > **Browse Files** through to the Repo browser window.

## Portal (browser)

1. Install Playwright and Chromium:

   ```powershell
   F:\BSAFE\tools\.venv\Scripts\pip.exe install -r F:\BSAFE\tools\requirements-doc-capture.txt
   F:\BSAFE\tools\.venv\Scripts\playwright.exe install chromium
   ```

2. Start your licensing portal locally or use staging.

3. Run (adjust URL and log in when the browser opens if pages require auth):

   ```powershell
   F:\BSAFE\tools\.venv\Scripts\python.exe F:\BSAFE\tools\capture_portal_screenshots.py --base-url https://localhost:8080
   ```

The script captures public pages (store, login, signup, reset-password, all docs sections) and gated pages (account, downloads, alerts, support, manager connection). Sign in when the browser opens, then the script continues through gated routes.

Use `--skip-gated` to only capture public pages without logging in.

## fleet manager (removed) (browser)

1. Install Playwright + Chromium (same as Portal above).

2. Run (use your manager URL; self-signed HTTPS is allowed by default):

   ```powershell
   F:\BSAFE\tools\.venv\Scripts\python.exe F:\BSAFE\tools\capture_manager_screenshots.py --base-url https://127.0.0.1:8443
   ```

The script captures:
- **Login page**
- **All main panels**: Dashboard, Agents, Reports, Settings, Licensing portal, Commands, Sites, Audit Log, Users
- **Machine detail sub-tabs** (if agents are registered): Overview, Backup, Recover, Reports, License, Commands, Logs
- **Remote FS modal** (from machine Recover tab)

Use `--skip-machine-detail` to skip machine sub-tab captures. Use `--skip-login-capture` to skip the login page screenshot.

**Manual capture**: `manager-manifest-browse.png` (navigate into a snapshot catalog in machine Recover tab).

## Redaction

Blur or crop license keys, API keys, `bsm_` / `bsapp_` values, machine IDs, and internal hostnames before publishing. See `docs/user/images/README.md`.
