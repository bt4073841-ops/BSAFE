#!/usr/bin/env python3
"""
Capture BSAFE Manager dashboard panels with Playwright.

Install once:
  .\\.venv\\Scripts\\pip.exe install -r requirements-doc-capture.txt
  .\\.venv\\Scripts\\playwright.exe install chromium

Usage:
  .\\.venv\\Scripts\\python.exe capture_manager_screenshots.py --base-url https://127.0.0.1:8443

Flow:
  1) Opens /login -- save manager-login.png (unless --skip-login-capture).
  2) Sign in in the browser when prompted.
  3) Script waits for the dashboard, then switches tabs via showTab() and saves each PNG.
  4) If a machine card is visible, opens machine detail and captures sub-tabs.

Hash-only URLs like /#agents do not run showTab(); this script calls showTab in the page.

Machine-specific shots require at least one registered agent. If none, those shots are
skipped with a warning. For machine detail you can also capture manually to the filenames
in docs/user/images/README.md.
"""

from __future__ import annotations

import argparse
import shutil
import sys
from pathlib import Path


def _repo_root() -> Path:
    return Path(__file__).resolve().parent.parent


def _panel_selector(tab: str) -> str:
    """Match dashboard.html ids: panelDashboard, panelAgents, ..."""
    if not tab:
        return ""
    pid = "panel" + tab[0].upper() + tab[1:]
    return f"#{pid}.active"


def _goto_tab(page, tab: str, settle_ms: int) -> None:
    page.evaluate(f"showTab({tab!r})")
    page.wait_for_selector(_panel_selector(tab), timeout=60000)
    page.wait_for_timeout(settle_ms)


def main() -> int:
    parser = argparse.ArgumentParser(description="Capture BSAFE Manager UI for documentation.")
    parser.add_argument("--base-url", required=True, help="Manager root URL, e.g. https://host:8443")
    parser.add_argument("--width", type=int, default=1280)
    parser.add_argument("--height", type=int, default=720)
    parser.add_argument(
        "--post-login-wait",
        type=int,
        default=180,
        metavar="SEC",
        help="Max seconds to wait for dashboard after opening / (default 180).",
    )
    parser.add_argument(
        "--settle-ms",
        type=int,
        default=1500,
        help="Milliseconds to wait after each tab switch (settings/audit load async).",
    )
    parser.add_argument(
        "--skip-login-capture",
        action="store_true",
        help="Do not write manager-login.png (e.g. you only need dashboard tabs).",
    )
    parser.add_argument(
        "--strict-ssl",
        action="store_true",
        help="Verify HTTPS certificates (default ignores errors for local self-signed manager).",
    )
    parser.add_argument("--no-portal-copy", action="store_true")
    parser.add_argument("--user", default="", help="Auto-fill login username.")
    parser.add_argument("--password", default="", help="Auto-fill login password.")
    parser.add_argument(
        "--skip-machine-detail",
        action="store_true",
        help="Skip machine detail sub-tab captures (requires at least one registered agent).",
    )
    args = parser.parse_args()

    try:
        from playwright.sync_api import sync_playwright
    except ImportError:
        print(
            "ERROR: pip install -r tools/requirements-doc-capture.txt && playwright install chromium",
            file=sys.stderr,
        )
        return 1

    base = args.base_url.rstrip("/")
    root = _repo_root()
    user_images = root / "docs" / "user" / "images"
    portal_images = root / "licensing-php" / "public" / "images" / "docs"
    user_images.mkdir(parents=True, exist_ok=True)

    ignore_https = not args.strict_ssl
    login_wait_ms = max(5000, args.post_login_wait * 1000)

    # Main panel tab shots (aligned with docs/user/images/README.md)
    tab_shots = [
        ("manager-dashboard-overview.png", "dashboard"),
        ("manager-agents-list.png", "agents"),
        ("manager-reports-tab.png", "reports"),
        ("manager-settings-portal-link.png", "settings"),
        ("manager-licensing-portal.png", "portal"),
        ("manager-commands-tab.png", "commands"),
        ("manager-sites-tab.png", "groups"),
        ("manager-audit-log.png", "audit"),
        ("manager-users-tab.png", "users"),
    ]

    # Machine detail sub-tabs (requires clicking into a machine first)
    machine_subtabs = [
        ("manager-machine-overview.png", "overview"),
        ("manager-machine-backup-home.png", "backup"),
        ("manager-machine-recover-tab.png", "recover"),
        ("manager-machine-reports-tab.png", "reports"),
        ("manager-machine-licensing-card.png", "license"),
        ("manager-machine-commands-tab.png", "commands"),
        ("manager-machine-logs-tab.png", "logs"),
    ]

    def save_shot(page, filename: str) -> None:
        path = user_images / filename
        page.screenshot(path=str(path), full_page=False)
        print(f"Wrote {path}")
        if not args.no_portal_copy:
            portal_images.mkdir(parents=True, exist_ok=True)
            shutil.copy2(path, portal_images / filename)
            print(f"Copied to {portal_images / filename}")

    with sync_playwright() as p:
        browser = p.chromium.launch(headless=False)
        context = browser.new_context(
            viewport={"width": args.width, "height": args.height},
            ignore_https_errors=ignore_https,
        )
        page = context.new_page()

        # ---- Login page ----
        if not args.skip_login_capture:
            try:
                page.goto(f"{base}/login", wait_until="domcontentloaded", timeout=90000)
                page.wait_for_selector(".login-page, #user", timeout=30000)
                page.wait_for_timeout(500)
                save_shot(page, "manager-login.png")
            except Exception as e:
                print(f"WARN: manager-login.png: {e}", file=sys.stderr)

        # ---- Auto-login if credentials provided ----
        if args.user and args.password:
            print(f"Auto-login as {args.user}...", flush=True)
            try:
                page.goto(f"{base}/login", wait_until="domcontentloaded", timeout=90000)
                page.wait_for_selector("#user", timeout=10000)
                page.fill("#user", args.user)
                page.fill("#pass", args.password)
                page.click("#btnLoginSignIn")
                page.wait_for_timeout(2000)
            except Exception as e:
                print(f"WARN: Auto-login failed: {e}", file=sys.stderr)

        # ---- Wait for dashboard ----
        print(
            f"Waiting up to {args.post_login_wait}s for dashboard...",
            flush=True,
        )
        try:
            page.goto(f"{base}/", wait_until="domcontentloaded", timeout=90000)
            page.wait_for_selector("#panelDashboard.active", timeout=login_wait_ms)
            page.wait_for_timeout(800)
        except Exception as e:
            print(f"ERROR: Dashboard did not appear: {e}", file=sys.stderr)
            print("Tip: Sign in at /login, ensure the manager is reachable; omit --strict-ssl for self-signed HTTPS.", file=sys.stderr)
            browser.close()
            return 1

        # ---- Main panel tabs ----
        for filename, tab in tab_shots:
            try:
                print(f"  -> {tab} ...", flush=True)
                _goto_tab(page, tab, args.settle_ms)
                save_shot(page, filename)
            except Exception as e:
                print(f"WARN: {filename}: {e}", file=sys.stderr)

        # ---- Machine detail sub-tabs ----
        if not args.skip_machine_detail:
            print("\n=== Machine detail sub-tabs ===", flush=True)
            try:
                _goto_tab(page, "agents", args.settle_ms)
                has_machine = page.evaluate("""() => {
                    const cards = document.querySelectorAll('#agentGrid .agent-card, #machineGrid .machine-card');
                    if (cards.length > 0) { cards[0].click(); return true; }
                    return false;
                }""")
                if has_machine:
                    page.wait_for_selector("#panelMachine.active", timeout=10000)
                    page.wait_for_timeout(args.settle_ms)

                    for filename, subtab in machine_subtabs:
                        try:
                            print(f"  -> Machine > {subtab} ...", flush=True)
                            page.evaluate(f"showMachineTab({subtab!r})")
                            page.wait_for_timeout(args.settle_ms)
                            save_shot(page, filename)
                        except Exception as e:
                            print(f"WARN: {filename}: {e}", file=sys.stderr)

                    # Try to open remote FS modal from recover tab
                    try:
                        print("  -> Machine > Recover > Remote FS modal ...", flush=True)
                        page.evaluate("showMachineTab('recover')")
                        page.wait_for_timeout(args.settle_ms)
                        opened = page.evaluate("""() => {
                            const btn = document.querySelector('#rcvHome button[onclick*="openRemoteFsBrowser"], #rcvHome .btn-browse, [data-action="browse-remote"]');
                            if (btn) { btn.click(); return true; }
                            if (typeof openRemoteFsBrowser === 'function') { openRemoteFsBrowser('recoverRepoInput'); return true; }
                            return false;
                        }""")
                        if opened:
                            page.wait_for_timeout(args.settle_ms + 500)
                            save_shot(page, "manager-remote-fs-modal.png")
                            page.evaluate("""() => {
                                const modal = document.getElementById('remoteFsModal');
                                if (modal) modal.style.display = 'none';
                            }""")
                    except Exception as e:
                        print(f"WARN: manager-remote-fs-modal.png: {e}", file=sys.stderr)
                else:
                    print("WARN: No agent/machine cards found. Machine detail screenshots skipped.", file=sys.stderr)
                    print("  Register at least one agent to capture machine detail shots.", file=sys.stderr)
            except Exception as e:
                print(f"WARN: Machine detail capture failed: {e}", file=sys.stderr)

        browser.close()

    print("\nDone.")
    print("Manual captures (if needed): manager-manifest-browse.png")
    print("  (requires navigating into a snapshot catalog in machine Recover tab)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
