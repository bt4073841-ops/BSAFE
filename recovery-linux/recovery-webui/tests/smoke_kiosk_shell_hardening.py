#!/usr/bin/env python3
"""Smoke test: kiosk shell is fullscreen, undecorated, and locked down."""
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[2]
shell_py = (ROOT / "build/includes/usr/local/sbin/bsafe-kiosk-shell").read_text(encoding="utf-8")

errors: list[str] = []


def must_contain(haystack: str, needle: str, label: str) -> None:
    if needle not in haystack:
        errors.append(f"missing in {label}: {needle!r}")


def must_not_contain(haystack: str, needle: str, label: str) -> None:
    if needle in haystack:
        errors.append(f"unexpected in {label}: {needle!r}")


must_contain(shell_py, "ALLOWED_KIOSK_HOSTS", "bsafe-kiosk-shell")
must_contain(shell_py, "webview.connect(\"decide-policy\", _decide_policy)", "bsafe-kiosk-shell")
must_contain(shell_py, "PolicyDecisionType.NEW_WINDOW_ACTION", "bsafe-kiosk-shell")
must_contain(shell_py, "blocked non-local navigation", "bsafe-kiosk-shell")
must_contain(shell_py, "window-state-event", "bsafe-kiosk-shell")
must_contain(shell_py, "set_decorated(False)", "bsafe-kiosk-shell")
must_contain(shell_py, "window.fullscreen()", "bsafe-kiosk-shell")
must_contain(shell_py, "set_resizable(True)", "bsafe-kiosk-shell")
must_contain(shell_py, "def _fill_screen", "bsafe-kiosk-shell")
must_contain(shell_py, "webview.grab_focus()", "bsafe-kiosk-shell")
must_contain(shell_py, "def _window_covers_monitor", "bsafe-kiosk-shell")
must_not_contain(shell_py, "unfullscreen()", "bsafe-kiosk-shell")
must_not_contain(shell_py, "set_resizable(False)", "bsafe-kiosk-shell")
must_not_contain(shell_py, "unmaximize()", "bsafe-kiosk-shell")
must_not_contain(shell_py, "WIDTH_MIN", "bsafe-kiosk-shell")
must_not_contain(shell_py, "1040", "bsafe-kiosk-shell")

if errors:
    print("FAIL")
    for e in errors:
        print(" -", e)
    sys.exit(1)

print("OK")
