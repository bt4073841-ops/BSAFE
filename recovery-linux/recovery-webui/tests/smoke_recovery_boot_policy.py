#!/usr/bin/env python3
"""Smoke test: recovery live boot policy invariants (iwd-only Wi-Fi, no networkd at boot)."""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
LIVE = ROOT.parent
CHROOT = LIVE / "build/hooks/normal/9999-bsafe.chroot"
MAIN = LIVE / "build/includes/etc/iwd/main.conf"
WEB = LIVE / "build/includes/etc/systemd/system/bsafe-recovery-web.service"
LDM = LIVE / "build/includes/etc/systemd/system/lightdm.service.d/bsafe-after-web.conf"
DEF = LIVE / "build/includes/etc/systemd/system/bsafe-deferred-storage.service"
IWD_BOOT = LIVE / "build/includes/etc/systemd/system/bsafe-iwd-bootstrap.service"
WIFI_PROBE = LIVE / "build/includes/etc/systemd/system/bsafe-wifi-driver-probe.service"
MILE = LIVE / "build/includes/etc/systemd/system/bsafe-boot-milestones.service"

errors = []


def check(cond, msg):
    if not cond:
        errors.append(msg)


chroot = CHROOT.read_text(encoding="utf-8")
check("systemctl enable bsafe-wifi-stack.service" in chroot, "chroot must enable unified wifi stack")
check("systemctl disable bsafe-iwd-bootstrap.service" in chroot, "chroot must not enable separate iwd bootstrap")
PLY_STUB = LIVE / "build/includes/etc/systemd/system/plymouth-quit.service"
PLY_WAIT = LIVE / "build/includes/etc/systemd/system/plymouth-quit-wait.service"
check(PLY_STUB.is_file() and "ExecStart=/bin/true" in PLY_STUB.read_text(encoding="utf-8"), "must ship plymouth-quit stub")
check(PLY_WAIT.is_file(), "must ship plymouth-quit-wait stub")
check("ln -sf /dev/null" not in chroot, "must not mask plymouth-quit to /dev/null")
check("mask systemd-networkd.service" in chroot, "chroot must mask systemd-networkd")
check("systemctl enable systemd-networkd" not in chroot, "chroot must not enable systemd-networkd")
main_txt = MAIN.read_text(encoding="utf-8")
check("NameResolvingService=resolvconf" in main_txt, "iwd must use resolvconf")
build_sh = (LIVE / "build/build-debian-live.sh").read_text(encoding="utf-8")
check("linux-modules-extra-generic" not in build_sh, "must not use invalid linux-modules-extra-generic package")
check("openresolv" not in build_sh, "must not depend on missing openresolv package")
check((LIVE / "build/includes/usr/sbin/resolvconf").is_file(), "must ship minimal resolvconf for iwd")
check((LIVE / "build/includes/usr/lib/resolvconf/libc").is_file(), "must ship resolvconf libc for iwd probe")
check((LIVE / "build/includes/etc/resolvconf.conf").is_file(), "must ship resolvconf.conf for live overlay DNS")
check("linux-modules-extra-" in chroot, "chroot must install versioned linux-modules-extra")
check("FallbackNameservers=" in main_txt, "iwd main.conf must set FallbackNameservers")
HEAD = LIVE / "build/includes/etc/resolvconf/resolv.conf.d/head"
check(HEAD.is_file() and "nameserver" in HEAD.read_text(encoding="utf-8"), "resolvconf head must ship fallback DNS")
check("mask ufw.service" in chroot, "chroot must mask ufw")
check("mask nftables.service" in chroot, "chroot must mask nftables")
check("mask systemd-resolved.service" in chroot, "chroot must mask systemd-resolved")

web = WEB.read_text(encoding="utf-8")
ldm = LDM.read_text(encoding="utf-8")
check("bsafe-deferred-storage.service" not in web, "web unit must not wait on deferred-storage")
check("bsafe-iwd-bootstrap.service" not in web, "web unit must not wait on iwd bootstrap")
check("Before=lightdm.service" not in web, "web unit must not block lightdm")
after_lines = [ln for ln in web.splitlines() if ln.startswith("After=")]
check(all("network.target" not in ln for ln in after_lines), "web After= must not include network.target")
ldm_after = [ln for ln in ldm.splitlines() if ln.startswith("After=") and ln != "After="]
check(any("systemd-user-sessions.service" in ln for ln in ldm_after), "lightdm must wait for user sessions")
check(
    not any("bsafe-recovery-web.service" in ln for ln in ldm_after),
    "lightdm must not wait on recovery-web (parallel boot)",
)
check(any("dbus.socket" in ln for ln in ldm_after), "lightdm drop-in must reset After= for dbus")

iwd_boot = IWD_BOOT.read_text(encoding="utf-8")
WIFI_STACK = LIVE / "build/includes/etc/systemd/system/bsafe-wifi-stack.service"
stack = WIFI_STACK.read_text(encoding="utf-8")
check("bsafe-wifi-driver-probe-once" in (LIVE / "build/includes/usr/local/sbin/bsafe-wifi-stack-start").read_text(encoding="utf-8"), "wifi stack must run driver probe before iwd")
check("systemctl start iwd" in (LIVE / "build/includes/usr/local/sbin/bsafe-wifi-stack-start").read_text(encoding="utf-8"), "wifi stack must start iwd blocking")
check("Before=bsafe-recovery-web" not in stack, "wifi stack must not block recovery-web")
check("ExecStartPre=-/usr/local/sbin/bsafe-wifi-ready" not in (LIVE / "build/includes/etc/systemd/system/iwd.service.d/50-bsafe-resolvconf.conf").read_text(encoding="utf-8"), "iwd drop-in must not duplicate bsafe-wifi-ready")
check("Before=bsafe-recovery-web" not in iwd_boot, "iwd bootstrap must not block recovery-web")

mile = MILE.read_text(encoding="utf-8")
check("Before=lightdm.service" not in mile, "boot milestones must not block lightdm (deadlock)")

wifi_probe = WIFI_PROBE.read_text(encoding="utf-8")
check("Before=bsafe-recovery-web" not in wifi_probe, "wifi driver probe must not block recovery-web")
check("Before=lightdm.service" not in wifi_probe, "wifi driver probe must not block lightdm")
probe_sh = (LIVE / "build/includes/usr/local/sbin/bsafe-wifi-driver-probe-once").read_text(encoding="utf-8")
check("restarting iwd" in probe_sh, "driver probe must restart iwd when wl* appears")
check("rtw89_8852ce" in probe_sh, "driver probe must load rtw89_8852ce for RTL8852CE")
check("10ec:c852" in (LIVE / "build/includes/etc/modprobe.d/bsafe-wifi-pci.conf").read_text(encoding="utf-8"), "modprobe alias for RTL8852CE PCI ID")

def_txt = DEF.read_text(encoding="utf-8")
check("bsafe-deferred-storage-start" in def_txt, "deferred storage must use background starter")
check("Before=bsafe-recovery-web" not in def_txt, "deferred storage must not block web")

MOD_TO = LIVE / "build/includes/etc/systemd/system/systemd-modules-load.service.d/bsafe-timeout.conf"
check(MOD_TO.is_file(), "must cap systemd-modules-load with TimeoutStartSec")
check(
    not (LIVE / "build/includes/etc/modules-load.d/bsafe-touchpad.conf").exists(),
    "must not early-load i2c_hid via modules-load.d",
)
check(
    not (LIVE / "build/includes/etc/modules-load.d/bsafe-wifi.conf").exists(),
    "must not early-load Wi-Fi stack via modules-load.d",
)
check("removing modules-load" in chroot, "chroot must strip heavy modules-load.d entries")
check("verified rtw89_8852ce present" in chroot, "chroot must verify Wi-Fi module after modules-extra install")
check("systemctl disable bsafe-touchpad-enable.service" in chroot, "touchpad must load from x-session-setup only")

if errors:
    print("FAIL")
    for e in errors:
        print(" -", e)
    raise SystemExit(1)
print("OK")
