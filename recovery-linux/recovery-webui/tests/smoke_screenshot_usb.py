#!/usr/bin/env python3
"""Smoke: USB screenshot API and floating capture control."""
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1]
server = (ROOT / "server.py").read_text(encoding="utf-8")
html = (ROOT / "static" / "index.html").read_text(encoding="utf-8")
includes_float = (
    Path(__file__).resolve().parents[2]
    / "build"
    / "includes"
    / "usr"
    / "local"
    / "sbin"
    / "bsafe-capture-float"
).read_text(encoding="utf-8")
errors = []


def check(cond, msg):
    if not cond:
        errors.append(msg)


check('"/api/v1/system/screenshot"' in server, "screenshot API path missing")
check("def save_screenshot_to_usb(" in server, "save_screenshot_to_usb missing")
check("def _capture_include_support_bundle(" in server, "capture policy helper missing")
check("btn-screenshot-usb" not in html, "header screenshot button should be removed (use float)")
check("bsafe-capture-float" in includes_float, "capture float script missing WM class")
check("set_keep_above" in includes_float, "capture float must stay above dialogs")
check("include_support_bundle" in includes_float, "capture float must read capture.conf")
check("def _wifi_dns_triage_cmd_blocks(" in server, "screenshot support must include Wi-Fi/DNS triage")
check("journalctl -u iwd -b (tail -20)" in server, "screenshot support must include iwd journal tail")
check("systemctl is-active iwd bsafe-wifi-stack" in server, "screenshot support must include iwd unit check")
check('os.path.join(mount, "BSAFE", "screens")' in server, "screenshots must write under BSAFE/screens")

if errors:
    print("FAIL")
    for e in errors:
        print(" -", e)
    sys.exit(1)

print("OK")
