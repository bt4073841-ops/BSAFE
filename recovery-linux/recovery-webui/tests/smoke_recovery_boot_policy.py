#!/usr/bin/env python3
"""Smoke test: recovery live boot policy invariants (iwd-only Wi-Fi, no networkd at boot)."""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
LIVE = ROOT.parent
CHROOT = LIVE / "build/hooks/normal/9999-bsafe.chroot"
MAIN = LIVE / "build/includes/etc/iwd/main.conf"
WEB = LIVE / "build/includes/etc/systemd/system/bsafe-recovery-web.service"
DEF = LIVE / "build/includes/etc/systemd/system/bsafe-deferred-storage.service"

errors = []


def check(cond, msg):
    if not cond:
        errors.append(msg)


chroot = CHROOT.read_text(encoding="utf-8")
check("systemctl enable iwd.service" in chroot, "chroot must enable iwd")
check("mask systemd-networkd.service" in chroot, "chroot must mask systemd-networkd")
check("systemctl enable systemd-networkd" not in chroot, "chroot must not enable systemd-networkd")
check("NameResolvingService=resolvconf" in MAIN.read_text(encoding="utf-8"), "iwd must use resolvconf")

web = WEB.read_text(encoding="utf-8")
check("bsafe-deferred-storage.service" not in web, "web unit must not wait on deferred-storage")
after_lines = [ln for ln in web.splitlines() if ln.startswith("After=")]
check(all("network.target" not in ln for ln in after_lines), "web After= must not include network.target")

def_txt = DEF.read_text(encoding="utf-8")
check("bsafe-deferred-storage-start" in def_txt, "deferred storage must use background starter")
check("Before=bsafe-recovery-web" not in def_txt, "deferred storage must not block web")

if errors:
    print("FAIL")
    for e in errors:
        print(" -", e)
    raise SystemExit(1)
print("OK")
