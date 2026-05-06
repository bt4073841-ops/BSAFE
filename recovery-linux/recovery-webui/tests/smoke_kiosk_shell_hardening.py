#!/usr/bin/env python3
"""Smoke test: kiosk shell blocks non-local navigation and popups."""
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[2]
shell_py = (ROOT / "build/includes/usr/local/sbin/bsafe-kiosk-shell").read_text(encoding="utf-8")

errors: list[str] = []


def must_contain(haystack: str, needle: str, label: str) -> None:
    if needle not in haystack:
        errors.append(f"missing in {label}: {needle!r}")


must_contain(shell_py, "ALLOWED_KIOSK_HOSTS", "bsafe-kiosk-shell")
must_contain(shell_py, "webview.connect(\"decide-policy\", _decide_policy)", "bsafe-kiosk-shell")
must_contain(shell_py, "PolicyDecisionType.NEW_WINDOW_ACTION", "bsafe-kiosk-shell")
must_contain(shell_py, "blocked non-local navigation", "bsafe-kiosk-shell")
must_contain(shell_py, "window.connect(\"window-state-event\", _enforce_window_state)", "bsafe-kiosk-shell")

if errors:
    print("FAIL")
    for e in errors:
        print(" -", e)
    sys.exit(1)

print("OK")
