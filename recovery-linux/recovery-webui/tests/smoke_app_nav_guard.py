#!/usr/bin/env python3
"""Smoke test: app.js contains kiosk navigation guards."""
from pathlib import Path
import sys

js = (Path(__file__).resolve().parents[1] / "static" / "app.js").read_text(encoding="utf-8")
errors = []


def must_contain(needle: str) -> None:
    if needle not in js:
        errors.append(f"missing: {needle!r}")


must_contain("const KIOSK_ALLOWED_HOSTS = new Set([\"127.0.0.1\", \"localhost\", \"::1\"])")
must_contain("function kioskUrlAllowed(raw)")
must_contain("function installKioskNavigationGuards()")
must_contain("window.open = function guardedOpen")
must_contain("window.location.assign = function guardedAssign")
must_contain("window.location.replace = function guardedReplace")
must_contain("document.addEventListener(")
must_contain("anchor-click")
must_contain("installKioskNavigationGuards();")

if errors:
    print("FAIL")
    for e in errors:
        print(" -", e)
    sys.exit(1)

print("OK")
