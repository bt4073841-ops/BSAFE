#!/usr/bin/env python3
"""Smoke test: native confirm() replaced with custom dialog."""
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1]
html = (ROOT / "static" / "index.html").read_text(encoding="utf-8")
js   = (ROOT / "static" / "app.js").read_text(encoding="utf-8")
css  = (ROOT / "static" / "style.css").read_text(encoding="utf-8")

errors = []

def check(cond, msg):
    if not cond:
        errors.append(msg)

check("confirm-dialog" in html, "confirm-dialog missing from html")
check("confirm-dialog-ok" in html, "confirm-dialog-ok btn missing from html")
check("confirm-dialog-cancel" in html, "confirm-dialog-cancel btn missing from html")
check("confirm-dialog-msg" in html, "confirm-dialog-msg para missing from html")
check("btn danger" in html, "btn danger class missing on confirm ok button")

# Native confirm() must be gone from event handlers (comments are fine).
import re
code_lines = [l for l in js.splitlines() if not l.lstrip().startswith("*") and not l.lstrip().startswith("//")]
code_only = "\n".join(code_lines)
check("!confirm(" not in code_only, "native confirm() still present in app.js code")
check("window.confirm(" not in code_only, "window.confirm() still present in app.js code")

# Our replacement must exist.
check("function showConfirm(" in js, "showConfirm helper missing from app.js")
check("await showConfirm(" in js, "showConfirm not awaited in app.js")

# Danger button style must exist.
check(".btn.danger" in css, ".btn.danger missing from style.css")

if errors:
    print("FAIL")
    for e in errors:
        print(" -", e)
    sys.exit(1)

print("OK")
