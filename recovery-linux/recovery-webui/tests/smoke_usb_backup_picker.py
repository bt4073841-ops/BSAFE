#!/usr/bin/env python3
"""Smoke test: USB automount + backup scan + native file picker for .bst."""
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1]
server = (ROOT / "server.py").read_text(encoding="utf-8")
app = (ROOT / "static" / "app.js").read_text(encoding="utf-8")
html = (ROOT / "static" / "index.html").read_text(encoding="utf-8")
errors = []


def check(cond, msg):
    if not cond:
        errors.append(msg)


check("def automount_usb_volumes()" in server, "server automount function missing")
check('"/api/v1/system/usb/automount"' in server, "USB automount endpoint missing")
check('"/api/v1/recovery/backups"' in server, "backup scan endpoint missing")
drives_block = server.split('if path == "/api/v1/system/drives":', 1)[1].split('if path == "/api/v1/system/usb/automount":', 1)[0]
check("automount_usb_volumes()" in drives_block, "drive map endpoint should trigger USB automount")
check('_USB_MOUNT_ROOT = "/media/bsafe"' in server, "USB mount root should be /media/bsafe")
check('"ntfs"' in server and '"exfat"' in server and '"vfat"' in server, "common USB filesystems missing")
check("scan_backup_locations()" in server, "backup scan function missing")
check('".bst"' in server and '".bsm"' in server and '".bdm"' in server, "BSAFE backup extensions missing")

check('fetch("/api/v1/recovery/backups"' in app, "browse flow does not call backup scan API")
check("prepareUsbBackupsForPicker" in app, "prepareUsbBackupsForPicker missing")
check("lastBackupScanResult" in app, "lastBackupScanResult missing for file-picker matching")
check("inp.click()" in app and "recover-bst-file" in app, "file picker should open after USB prep")
check("applyBackupPathToTools" in app, "selected backup is not applied to recovery tools")
check("/media/bsafe" in html, "USB automount help text missing")

if errors:
    print("FAIL")
    for e in errors:
        print(" -", e)
    sys.exit(1)

print("OK")
