#!/usr/bin/env python3
"""Smoke test: user messages use message-dialog + showMessage (not panel cards)."""
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1]
html = (ROOT / "static" / "index.html").read_text(encoding="utf-8")
js = (ROOT / "static" / "app.js").read_text(encoding="utf-8")
css = (ROOT / "static" / "style.css").read_text(encoding="utf-8")

errors = []


def check(cond, msg):
    if not cond:
        errors.append(msg)


check('id="message-dialog"' in html, "message-dialog missing from index.html")
check("message-dialog-title" in html, "message-dialog-title missing")
check("message-dialog-body" in html, "message-dialog-body missing")
check("message-dialog-foot-host" in html, "message-dialog-foot-host missing")
check("message-dialog-details" in html, "message-dialog-details missing")

check("function showMessage(" in js, "showMessage() missing from app.js")
check("function populateMessageFooter(" in js, "populateMessageFooter() missing")
check("function buildCliDetailsText(" in js, "buildCliDetailsText() missing")
check("function showSimpleResult(" in js, "showSimpleResult() missing")
# showSimpleResult should delegate to showMessage, not createResultCard
simple_fn = js.split("function showSimpleResult(")[1].split("function ")[0] if "function showSimpleResult(" in js else ""
check("showMessage({" in simple_fn and "createResultCard" not in simple_fn, "showSimpleResult must call showMessage, not createResultCard")

check("function closeMessageDialog(" in js, "closeMessageDialog missing")
check("function showWifiProgress(" in js, "showWifiProgress missing")
wifi_fn = js.split("function showWifiProgress(")[1].split("function ")[0] if "function showWifiProgress(" in js else ""
check("showMessage({" in wifi_fn, "showWifiProgress should call showMessage")
check(".message-dialog--pending" in css, ".message-dialog--pending missing from style.css")
check(".message-dialog__tech" in css, ".message-dialog__tech missing")

if errors:
    print("FAIL")
    for e in errors:
        print(" -", e)
    sys.exit(1)

print("OK")
