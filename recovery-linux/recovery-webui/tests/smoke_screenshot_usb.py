#!/usr/bin/env python3
"""Smoke: USB screenshot API and header control."""
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1]
server = (ROOT / "server.py").read_text(encoding="utf-8")
app = (ROOT / "static" / "app.js").read_text(encoding="utf-8")
html = (ROOT / "static" / "index.html").read_text(encoding="utf-8")
errors = []


def check(cond, msg):
    if not cond:
        errors.append(msg)


check('"/api/v1/system/screenshot"' in server, "screenshot API path missing")
check("def save_screenshot_to_usb(" in server, "save_screenshot_to_usb missing")
check("screens" in server and "_USB_MOUNT_ROOT" in server, "screenshot should use USB mount root")
check("btn-screenshot-usb" in html, "screenshot button missing in index.html")
check('"/api/v1/system/screenshot"' in app, "app.js must POST screenshot API")
check("function escapeHtml(" in app, "escapeHtml required for screenshot message body")
check("def _flush_capture_path(" in server, "flush after screenshot missing")
check("def _live_boot_base_disk(" in server, "live boot disk detection missing")
check('"flushed": bool(flush.get("flush_ok"))' in server, "save_screenshot_to_usb should expose flushed")
check("def _clean_release_usb_volume(" in server, "clean USB release after screenshot missing")
check('"released_clean": bool(release.get("release_ok"))' in server, "save_screenshot_to_usb should expose released_clean")

if errors:
    print("FAIL")
    for e in errors:
        print(" -", e)
    sys.exit(1)

print("OK")
