#!/usr/bin/env python3
"""Smoke test: Openbox autostart keeps a fullscreen kiosk fallback policy."""
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[2]
sh = (ROOT / "build/includes/usr/local/sbin/bsafe-openbox-autostart").read_text(encoding="utf-8")
rc = (ROOT / "build/includes/etc/xdg/openbox/rc.xml").read_text(encoding="utf-8")

errors: list[str] = []


def must_contain(haystack: str, needle: str, label: str) -> None:
    if needle not in haystack:
        errors.append(f"missing in {label}: {needle!r}")


def must_not_contain(haystack: str, needle: str, label: str) -> None:
    if needle in haystack:
        errors.append(f"unexpected in {label}: {needle!r}")


must_contain(sh, "set -u", "bsafe-openbox-autostart")
must_contain(sh, "browser_window_visible()", "bsafe-openbox-autostart")
must_contain(sh, "BSAFE_ALLOW_GENERIC_BROWSER_FALLBACK", "bsafe-openbox-autostart")
must_contain(
    sh,
    "generic browser fallback disabled (set BSAFE_ALLOW_GENERIC_BROWSER_FALLBACK=1 to enable).",
    "bsafe-openbox-autostart",
)
must_contain(sh, "--start-fullscreen", "bsafe-openbox-autostart")
must_contain(sh, "--kiosk", "bsafe-openbox-autostart")
must_contain(sh, "xsetroot -solid '#101224'", "bsafe-openbox-autostart")
must_contain(sh, "-b add,maximized_vert,maximized_horz,fullscreen", "bsafe-openbox-autostart")
must_contain(sh, "grep -viE 'capture'", "bsafe-openbox-autostart")
must_contain(sh, "Do not keep sending", "bsafe-openbox-autostart")
must_not_contain(sh, "remove,fullscreen", "bsafe-openbox-autostart")
must_not_contain(sh, "BSAFE_KIOSK_WIDTH_FLOOR", "bsafe-openbox-autostart")
must_not_contain(sh, "--window-size=", "bsafe-openbox-autostart")

must_contain(rc, "<decor>no</decor>", "openbox rc.xml")
must_contain(rc, "<fullscreen>yes</fullscreen>", "openbox rc.xml")
must_contain(rc, "class=\"bsafe-capture-float\"", "openbox rc.xml")
# Capture float must stay a small decorated window.
capture = rc.split('class="bsafe-capture-float"', 1)[1].split("</application>", 1)[0]
must_contain(capture, "<decor>yes</decor>", "capture-float")
must_contain(capture, "<fullscreen>no</fullscreen>", "capture-float")
must_contain(capture, "<maximized>no</maximized>", "capture-float")

kiosk = rc.split('class="bsafe-kiosk"', 1)[1].split("</application>", 1)[0]
must_contain(kiosk, "<fullscreen>yes</fullscreen>", "bsafe-kiosk")
must_contain(kiosk, "<maximized>yes</maximized>", "bsafe-kiosk")

if errors:
    print("FAIL")
    for e in errors:
        print(" -", e)
    sys.exit(1)

print("OK")
