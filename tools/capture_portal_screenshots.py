#!/usr/bin/env python3
"""
Capture portal (licensing-php) pages with Playwright for user documentation.

Install once:
  .\\tools\\.venv\\Scripts\\pip.exe install -r tools\\requirements-doc-capture.txt
  .\\tools\\.venv\\Scripts\\playwright.exe install chromium

Usage:
  .\\tools\\.venv\\Scripts\\python.exe tools\\capture_portal_screenshots.py --base-url https://localhost:8080

Requires a running portal. Log in manually in the opened browser if pages are gated,
or use a staging site with test credentials.

Writes PNGs to docs/user/images/ and copies to licensing-php/public/images/docs/.

Public routes (no login needed): store, login, signup, reset-password, docs/overview.
Gated routes (login first): account, downloads, alerts, support, docs/* sub-sections.
When gated pages redirect to login, log in manually and re-run the script.
"""

from __future__ import annotations

import argparse
import shutil
import sys
from pathlib import Path


def _repo_root() -> Path:
    return Path(__file__).resolve().parent.parent


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--base-url", required=True, help="Portal base, e.g. https://host/ or https://host/subdir")
    parser.add_argument("--width", type=int, default=1280)
    parser.add_argument("--height", type=int, default=720)
    parser.add_argument(
        "--no-portal-copy",
        action="store_true",
        help="Do not copy to licensing-php/public/images/docs/",
    )
    parser.add_argument(
        "--skip-gated",
        action="store_true",
        help="Skip pages that require authentication (account, downloads, alerts, support).",
    )
    args = parser.parse_args()

    try:
        from playwright.sync_api import sync_playwright
    except ImportError:
        print("ERROR: playwright not installed. pip install -r tools/requirements-doc-capture.txt", file=sys.stderr)
        print("Then: playwright install chromium", file=sys.stderr)
        return 1

    base = args.base_url.rstrip("/")
    root = _repo_root()
    user_images = root / "docs" / "user" / "images"
    portal_images = root / "licensing-php" / "public" / "images" / "docs"
    user_images.mkdir(parents=True, exist_ok=True)

    # Public routes (no auth needed)
    public_routes = [
        ("portal-store.png", f"{base}/store"),
        ("portal-login.png", f"{base}/login"),
        ("portal-signup.png", f"{base}/signup"),
        ("portal-reset-password.png", f"{base}/reset-password"),
        ("portal-docs-overview.png", f"{base}/docs/overview"),
        ("portal-docs-agent.png", f"{base}/docs/agent"),
        ("portal-docs-manager.png", f"{base}/docs/manager"),
        ("portal-docs-licensing.png", f"{base}/docs/licensing"),
        ("portal-docs-recovery.png", f"{base}/docs/recovery"),
        ("portal-docs-faq.png", f"{base}/docs/faq"),
    ]

    # Gated routes (require login)
    gated_routes = [
        ("portal-account-overview.png", f"{base}/account"),
        ("portal-manager-connection.png", f"{base}/account"),
        ("portal-downloads.png", f"{base}/downloads"),
        ("portal-alerts.png", f"{base}/alerts"),
        ("portal-support.png", f"{base}/support"),
    ]

    def save_shot(filename: str) -> None:
        path = user_images / filename
        page.screenshot(path=str(path), full_page=False)
        print(f"Wrote {path}")
        if not args.no_portal_copy:
            portal_images.mkdir(parents=True, exist_ok=True)
            shutil.copy2(path, portal_images / filename)

    with sync_playwright() as p:
        browser = p.chromium.launch(headless=False)
        context = browser.new_context(viewport={"width": args.width, "height": args.height})
        page = context.new_page()

        # ---- Public routes ----
        for filename, url in public_routes:
            try:
                page.goto(url, wait_until="networkidle", timeout=60000)
                page.wait_for_timeout(500)
                save_shot(filename)
            except Exception as e:
                print(f"WARN: {filename} @ {url}: {e}", file=sys.stderr)

        # ---- Gated routes ----
        if not args.skip_gated:
            print("\nGated pages (login may be required)...", flush=True)
            print("If the browser redirects to login, sign in and the script will continue.", flush=True)

            for filename, url in gated_routes:
                try:
                    page.goto(url, wait_until="networkidle", timeout=60000)
                    page.wait_for_timeout(500)

                    # For manager-connection shot, scroll to that section
                    if filename == "portal-manager-connection.png":
                        scrolled = page.evaluate("""() => {
                            const el = document.querySelector('.manager-connection, [id*="manager-connection"], h3');
                            const headings = document.querySelectorAll('h3, h4');
                            for (const h of headings) {
                                if (h.textContent && h.textContent.includes('Manager connection')) {
                                    h.scrollIntoView({ behavior: 'instant', block: 'start' });
                                    return true;
                                }
                            }
                            if (el) { el.scrollIntoView({ behavior: 'instant', block: 'start' }); return true; }
                            return false;
                        }""")
                        if scrolled:
                            page.wait_for_timeout(300)

                    save_shot(filename)
                except Exception as e:
                    print(f"WARN: {filename} @ {url}: {e}", file=sys.stderr)

        browser.close()

    print("\nDone. Log in first if needed, then re-run for gated pages.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
