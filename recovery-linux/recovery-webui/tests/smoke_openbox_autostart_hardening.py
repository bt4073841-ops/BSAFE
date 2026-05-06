#!/usr/bin/env python3
"""Smoke test: Openbox autostart keeps strict kiosk fallback policy."""
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[2]
sh = (ROOT / "build/includes/usr/local/sbin/bsafe-openbox-autostart").read_text(encoding="utf-8")

errors: list[str] = []


def must_contain(haystack: str, needle: str, label: str) -> None:
    if needle not in haystack:
        errors.append(f"missing in {label}: {needle!r}")


must_contain(sh, "set -u", "bsafe-openbox-autostart")
must_contain(sh, "browser_window_visible()", "bsafe-openbox-autostart")
must_contain(sh, "BSAFE_ALLOW_GENERIC_BROWSER_FALLBACK", "bsafe-openbox-autostart")
must_contain(
    sh,
    "generic browser fallback disabled (set BSAFE_ALLOW_GENERIC_BROWSER_FALLBACK=1 to enable).",
    "bsafe-openbox-autostart",
)

if errors:
    print("FAIL")
    for e in errors:
        print(" -", e)
    sys.exit(1)

print("OK")
