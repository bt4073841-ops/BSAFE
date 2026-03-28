# Documentation screenshots

## BSAFE Agent (`bsafe_ui.exe`)

1. Install automation deps into `tools/.venv` (if not already):

   ```powershell
   D:\BSAFE\tools\.venv\Scripts\pip.exe install -r D:\BSAFE\tools\requirements-doc-capture.txt
   ```

2. Start **BSAFE Agent** (normal title **BSAFE Agent**, not Recovery Media).

3. Run (always use `tools\.venv\Scripts\python.exe`, not plain `py`, or you will get `No module named 'pywinauto'`):

   ```powershell
   D:\BSAFE\tools\.venv\Scripts\python.exe D:\BSAFE\tools\capture_bsafe_agent_screenshots.py
   ```

   Or start the app from the script:

   ```powershell
   D:\BSAFE\tools\.venv\Scripts\python.exe D:\BSAFE\tools\capture_bsafe_agent_screenshots.py --exe "C:\Program Files\BSAFE\bsafe_ui.exe"
   ```

PNG files are written to `docs/user/images/` and copied to `licensing-php/public/images/docs/` for the website `/docs` page.

For **`agent-backup-tab.png`** (plan editor or **Backup Plans** list), open **Backup** → **Plan** or **List** in the running Agent, then capture manually; the script only saves the Backup landing view.

## Portal (browser)

1. Install Playwright and Chromium:

   ```powershell
   D:\BSAFE\tools\.venv\Scripts\pip.exe install -r D:\BSAFE\tools\requirements-doc-capture.txt
   D:\BSAFE\tools\.venv\Scripts\playwright.exe install chromium
   ```

2. Start your licensing portal locally or use staging.

3. Run (adjust URL and log in when the browser opens if pages require auth):

   ```powershell
   D:\BSAFE\tools\.venv\Scripts\python.exe D:\BSAFE\tools\capture_portal_screenshots.py --base-url https://localhost:8080
   ```

Some routes (`/account`, `/downloads`, `/alerts`, `/support`) need a signed-in session. Sign in in the opened window, then run the script again or extend the script to reuse storage state.

## BSAFE Manager (browser)

1. Install Playwright + Chromium (same as Portal above).

2. Run (use your manager URL; self-signed HTTPS is allowed by default):

   ```powershell
   D:\BSAFE\tools\.venv\Scripts\python.exe D:\BSAFE\tools\capture_manager_screenshots.py --base-url https://127.0.0.1:8443
   ```

3. The script opens **/login** (`manager-login.png`), then **/** and waits for you to sign in. After the dashboard loads it switches **Dashboard**, **Agents**, **Settings**, **Commands**, and **Audit Log** via `showTab()` (hash-only URLs like `/#agents` do not switch tabs by themselves).

4. Capture **machine detail** shots manually (Recover tab, Browse agent computer modal, manifest browse, licensing card) to the filenames in `docs/user/images/README.md`.

## Redaction

Blur or crop license keys, API keys, `bsm_` / `bsapp_` values, machine IDs, and internal hostnames before publishing. See `docs/user/images/README.md`.
