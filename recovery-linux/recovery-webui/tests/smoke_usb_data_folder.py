#!/usr/bin/env python3
"""Smoke: boot USB has a writable BSAFE operator folder (Linux + PE scripts)."""
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1]
LIVE = ROOT.parent
server = (ROOT / "server.py").read_text(encoding="utf-8")
setup = (LIVE / "build/includes/usr/local/sbin/bsafe-usb-data-setup").read_text(encoding="utf-8")
automount = (LIVE / "build/includes/usr/local/sbin/bsafe-usb-automount").read_text(encoding="utf-8")
enable = (LIVE / "build/includes/usr/local/sbin/bsafe-usb-automount-enable").read_text(encoding="utf-8")
write_usb = (LIVE / "build/write-usb.sh").read_text(encoding="utf-8")
pe_build = (LIVE.parent / "tools/Build-RecoveryIso.ps1").read_text(encoding="utf-8")
ensure_ps = (LIVE.parent / "tools/Ensure-RecoveryUsbDataFolder.ps1").read_text(encoding="utf-8")
readme_pe = (LIVE.parent / "tools/recovery-pe/BSAFE-DATA-README.txt").read_text(encoding="utf-8")
readme_live = (LIVE / "build/includes/usr/share/bsafe-recovery/BSAFE-DATA-README.txt").read_text(encoding="utf-8")
errors = []


def check(cond, msg):
    if not cond:
        errors.append(msg)


check("def _ensure_usb_bsafe_data_folder(" in server, "server must create BSAFE on data volumes")
check('os.path.join(mount, "BSAFE", "screens")' in server, "screenshots must land in BSAFE/screens")
check("mkpart BSAFE fat32" in setup, "live setup must create a FAT data partition")
check("refusing" in setup and "not USB/removable" in setup, "live setup must refuse internal disks")
check("systemctl restart" not in setup, "data setup must not restart services")
check('"$LABEL" = "BSAFE"' in automount, "automount must seed BSAFE folder on labelled volume")
check("bsafe-usb-data-setup" in enable, "automount-enable must run data setup after udev")
check("bsafe-usb-data-setup" in write_usb, "write-usb.sh must create the data folder after dd")
check("function Install-BsafeUsbDataFolder" in pe_build, "PE build must create BSAFE on media/USB")
check("BSAFE-DATA-README.txt" in pe_build, "PE build must ship the operator README")
check("New-Partition" in ensure_ps, "Windows helper must be able to add leftover space")
check(
    readme_pe.replace("\r\n", "\n").strip() == readme_live.replace("\r\n", "\n").strip(),
    "PE and Linux operator README text must match",
)
check("BSAFE-PE-Drivers" in readme_pe, "README must point drivers at BSAFE-PE-Drivers")
check("persistence overlay" in readme_pe, "README must not be confused with live-boot persistence")

if errors:
    print("FAIL")
    for e in errors:
        print(" -", e)
    sys.exit(1)
print("OK")
