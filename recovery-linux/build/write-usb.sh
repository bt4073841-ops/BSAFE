#!/bin/bash
# Write a hybrid live ISO to a USB stick (whole disk). Run on Linux or WSL2 (USB access is awkward in WSL; prefer this on native Linux or use Rufus on Windows).
set -euo pipefail

usage() {
  echo "Usage: sudo $0 <path-to.iso> <whole-disk-device>" >&2
  echo "Example: sudo $0 ../work/live-build/live-image-amd64.hybrid.iso /dev/sdb" >&2
  echo "Use lsblk to find the USB disk (whole disk /dev/sdX, not /dev/sdX1)." >&2
}

if [ "$(id -u)" -ne 0 ]; then
  echo "Run as root: sudo $0 ..." >&2
  exit 1
fi

if [ "${1:-}" = "-h" ] || [ "${1:-}" = "--help" ] || [ $# -ne 2 ]; then
  usage
  exit 1
fi

ISO=$(readlink -f "$1")
DEV=$2

if [ ! -f "$ISO" ] || [[ "$ISO" != *.iso ]]; then
  echo "Not an .iso file: $1" >&2
  exit 1
fi

if [ ! -b "$DEV" ]; then
  echo "Not a block device: $DEV" >&2
  exit 1
fi

# Refuse common USB partition nodes (sdb1); hybrid ISO is written to the whole disk (sdb).
if [[ "$DEV" =~ /dev/sd[a-z]+[0-9]+$ ]]; then
  echo "Refusing SCSI partition device. Use whole disk e.g. /dev/sdb not /dev/sdb1." >&2
  exit 1
fi

echo "=== Target ==="
lsblk -o NAME,MODEL,TRAN,SIZE,TYPE,MOUNTPOINTS "$DEV" || true
echo ""
echo "ISO: $ISO ($(du -h "$ISO" | cut -f1))"
echo ""
echo "This will OVERWRITE $DEV completely."
read -r -p "Type the disk path again to confirm ($DEV): " confirm
if [ "$confirm" != "$DEV" ]; then
  echo "Aborted." >&2
  exit 1
fi

if command -v wipefs >/dev/null 2>&1; then
  wipefs -a "$DEV" 2>/dev/null || true
fi

dd if="$ISO" of="$DEV" bs=4M status=progress conv=fsync
sync
echo "Done. Safe to remove the USB after ejecting/unmounting any automounted volumes."
