#!/usr/bin/env python3
"""Smoke test: recovery live boot policy invariants (NetworkManager Wi-Fi, no networkd at boot)."""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
LIVE = ROOT.parent
CHROOT = LIVE / "build/hooks/normal/9999-bsafe.chroot"
WEB = LIVE / "build/includes/etc/systemd/system/bsafe-recovery-web.service"
LDM = LIVE / "build/includes/etc/systemd/system/lightdm.service.d/bsafe-after-web.conf"
DEF = LIVE / "build/includes/etc/systemd/system/bsafe-deferred-storage.service"
WIFI_STACK = LIVE / "build/includes/etc/systemd/system/bsafe-wifi-stack.service"
NM_CONF = LIVE / "build/includes/etc/NetworkManager/conf.d/99-bsafe-recovery.conf"
MILE = LIVE / "build/includes/etc/systemd/system/bsafe-boot-milestones.service"
DEAD_UNITS = (
    LIVE / "build/includes/etc/systemd/system/bsafe-iwd-bootstrap.service",
    LIVE / "build/includes/etc/systemd/system/bsafe-wifi-ready.service",
    LIVE / "build/includes/etc/systemd/system/bsafe-wifi-driver-probe.service",
    LIVE / "build/includes/usr/local/sbin/bsafe-iwd-bootstrap",
    LIVE / "build/includes/usr/local/sbin/bsafe-wifi-driver-probe",
)

errors = []


def check(cond, msg):
    if not cond:
        errors.append(msg)


chroot = CHROOT.read_text(encoding="utf-8")
check("systemctl enable bsafe-wifi-stack.service" in chroot, "chroot must enable unified wifi stack")
check("systemctl enable NetworkManager.service" in chroot, "chroot must enable NetworkManager")
check("mask NetworkManager.service" not in chroot or "unmask NetworkManager" in chroot, "chroot must not leave NetworkManager masked")
check("bsafe-iwd-bootstrap" not in chroot, "chroot must not mention deleted iwd bootstrap")
for dead in DEAD_UNITS:
    check(not dead.exists(), f"dead wifi unit/script must be gone: {dead.name}")
PLY_STUB = LIVE / "build/includes/etc/systemd/system/plymouth-quit.service"
PLY_WAIT = LIVE / "build/includes/etc/systemd/system/plymouth-quit-wait.service"
check(PLY_STUB.is_file() and "ExecStart=/bin/true" in PLY_STUB.read_text(encoding="utf-8"), "must ship plymouth-quit stub")
check(PLY_WAIT.is_file(), "must ship plymouth-quit-wait stub")
check("ln -sf /dev/null" not in chroot, "must not mask plymouth-quit to /dev/null")
check("mask systemd-networkd.service" in chroot, "chroot must mask systemd-networkd")
check("systemctl enable systemd-networkd" not in chroot, "chroot must not enable systemd-networkd")
build_sh = (LIVE / "build/build-debian-live.sh").read_text(encoding="utf-8")
check("linux-modules-extra-generic" not in build_sh, "must not use invalid linux-modules-extra-generic package")
check("network-manager" in build_sh, "package list must include network-manager")
check(
    all(ln.strip() != "iwd" for ln in build_sh.splitlines()),
    "package list must not install iwd as a package line",
)
check("linux-modules-extra-" in chroot, "chroot must install versioned linux-modules-extra")
check(NM_CONF.is_file(), "must ship NetworkManager recovery conf")
nm_txt = NM_CONF.read_text(encoding="utf-8")
check("wifi.scan-rand-mac-address=no" in nm_txt, "NM conf must disable random MAC on scan")
check("mask ufw.service" in chroot, "chroot must mask ufw")
check("mask nftables.service" in chroot, "chroot must mask nftables")
check("mask systemd-resolved.service" in chroot, "chroot must mask systemd-resolved")
check("mask iwd.service" in chroot, "chroot must mask iwd")

web = WEB.read_text(encoding="utf-8")
ldm = LDM.read_text(encoding="utf-8")
check("bsafe-deferred-storage.service" not in web, "web unit must not wait on deferred-storage")
check("bsafe-iwd-bootstrap.service" not in web, "web unit must not wait on deleted iwd bootstrap")
check("bsafe-wifi-stack" in web, "web unit comment should name the wifi stack")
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

stack = WIFI_STACK.read_text(encoding="utf-8")
stack_sh = (LIVE / "build/includes/usr/local/sbin/bsafe-wifi-stack-start").read_text(encoding="utf-8")
web_py = (LIVE / "recovery-webui/server.py").read_text(encoding="utf-8")
menu = (LIVE / "build/includes/usr/local/sbin/bsafe-recovery-menu").read_text(encoding="utf-8")
profile = (LIVE / "build/includes/etc/profile.d/z99-bsafe-recovery-menu.sh").read_text(encoding="utf-8")
check("bsafe-wifi-driver-probe-once" in stack_sh, "wifi stack must run driver probe")
check("systemctl start NetworkManager" in stack_sh, "wifi stack must start NetworkManager")
check("do not wait for wl* first" in stack_sh, "wifi stack must start NM before waiting for wl*")
check("systemctl start iwd" not in stack_sh, "wifi stack must not start iwd")
check("Before=bsafe-recovery-web" not in stack, "wifi stack must not block recovery-web")
check("systemctl restart iwd" not in web_py, "web UI must not restart iwd")
check("def _wifi_readiness()" in web_py, "web UI must use readiness, not a second wifi stack")
check("def _wifi_start_nm_if_inactive()" in web_py, "web UI may start NetworkManager if the stack left it down")
check("Do not wait for a wlan netdev first" in web_py, "web UI must start NM even before a radio appears")
check("nmcli" in web_py and '"wifi", "connect"' in web_py, "web UI must connect via nmcli")
check("Wi-Fi: Scan and connect" in menu, "console menu must offer real Wi-Fi connect")
check("nmcli" in menu, "console menu must use nmcli")
check("bsafe-recovery-menu" in profile and "BSAFE_NO_MENU=1" in profile, "tty must auto-start recovery menu")

mile = MILE.read_text(encoding="utf-8")
check("Before=lightdm.service" not in mile, "boot milestones must not block lightdm (deadlock)")

probe_sh = (LIVE / "build/includes/usr/local/sbin/bsafe-wifi-driver-probe-once").read_text(encoding="utf-8")
check("systemctl restart iwd" not in probe_sh, "driver probe must not restart iwd")
check("restarting iwd" not in probe_sh, "driver probe must not start or restart iwd")
check("rtw89_8852ce" in probe_sh, "driver probe must load rtw89_8852ce for RTL8852CE")
check("timeout 25 udevadm settle" not in probe_sh, "driver probe must not use a 25s udevadm settle")
check("BSAFE_WIFI_PROBE_QUICK" in probe_sh, "driver probe must support a short settle for retries")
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
check("ERROR: rtw89_8852ce not found" in chroot, "chroot must fail build when rtw89_8852ce missing")
check("_wait_for_wlan" not in stack_sh, "wifi stack must not block on wl* before starting NetworkManager")
check("starting NetworkManager (do not wait for wl* first)" in stack_sh, "wifi stack must start NM immediately after prep")
check((LIVE / "build/includes/usr/local/sbin/bsafe-usb-automount-enable").is_file(), "must ship bsafe-usb-automount-enable")
check((LIVE / "build/includes/usr/local/sbin/bsafe-usb-data-setup").is_file(), "must ship bsafe-usb-data-setup")
check("bsafe-usb-data-setup" in (LIVE / "build/includes/usr/local/sbin/bsafe-usb-automount-enable").read_text(encoding="utf-8"), "automount-enable must run usb data setup")
DEF_AFTER = [ln for ln in def_txt.splitlines() if ln.startswith("After=")]
check(not any("bsafe-usb-automount-ready" in ln for ln in DEF_AFTER), "deferred storage must not wait on USB automount")
BUILD_SH = (LIVE / "build/build-debian-live.sh").read_text(encoding="utf-8")
check("bsafe-bootappend-graphics.txt" in BUILD_SH, "build must write graphics bootappend artefact")
check("rtw89_8852ce" in BUILD_SH, "post-build squashfs verify must check rtw89_8852ce")
check("systemctl disable bsafe-touchpad-enable.service" in chroot, "touchpad must load from x-session-setup only")
grub = (LIVE / "build/hooks/binary/0810-bsafe-grub-menu.binary").read_text(encoding="utf-8")
check("timeout_style=menu" in grub, "GRUB must show a visible menu for failsafe boot choice")

if errors:
    print("FAIL")
    for e in errors:
        print(" -", e)
    raise SystemExit(1)
print("OK")
