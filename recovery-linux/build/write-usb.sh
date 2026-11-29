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

# Refuse partition nodes; hybrid ISO must be written to the whole disk.
# Audit W4.16: previous regex only matched /dev/sd*, missing NVMe (nvme0n1p1),
# eMMC/SD (mmcblk0p1), Xen virtio (xvda1), virtio-blk (vda1), loop (loop0p1)
# and similar p<N> partition naming. A USB stick presented as
# /dev/nvme0n1p1 (e.g. an external NVMe enclosure with auto-mount) would
# previously slip through and dd would overwrite a partition rather than
# the whole disk.
#
# Strategy: refuse anything ending in a partition number, and additionally
# ask the kernel via lsblk whether $DEV is TYPE=disk. If lsblk says
# anything other than "disk" (e.g. "part", "loop", "lvm", "rom", "crypt"),
# we refuse with a pointer to the parent disk.
case "$DEV" in
  # /dev/sda1, /dev/vda1, /dev/xvda1, /dev/hda1, /dev/vd*p1
  /dev/sd[a-z]*[0-9]|/dev/vd[a-z]*[0-9]|/dev/xvd[a-z]*[0-9]|/dev/hd[a-z]*[0-9])
    echo "Refusing partition device '$DEV'. Use the whole disk (e.g. ${DEV%[0-9]*})." >&2
    exit 1
    ;;
  # /dev/nvme0n1p1, /dev/mmcblk0p1, /dev/loop0p1 - the "p<N>" suffix
  /dev/nvme[0-9]*n[0-9]*p[0-9]*|/dev/mmcblk[0-9]*p[0-9]*|/dev/loop[0-9]*p[0-9]*)
    parent=${DEV%p[0-9]*}
    echo "Refusing partition device '$DEV'. Use the whole disk (e.g. $parent)." >&2
    exit 1
    ;;
esac

# Cross-check with lsblk: TYPE must be "disk". This catches anything the
# substring patterns above miss (custom udev rules, /dev/disk/by-id/... -p
# symlinks, multipath mappings, etc.).
if command -v lsblk >/dev/null 2>&1; then
  dev_type=$(lsblk -dn -o TYPE "$DEV" 2>/dev/null | tr -d '[:space:]' || true)
  if [ -n "$dev_type" ] && [ "$dev_type" != "disk" ]; then
    pkname=$(lsblk -dn -o PKNAME "$DEV" 2>/dev/null | tr -d '[:space:]' || true)
    if [ -n "$pkname" ]; then
      echo "Refusing '$DEV' (lsblk TYPE=$dev_type). Use the whole disk /dev/$pkname." >&2
    else
      echo "Refusing '$DEV' (lsblk TYPE=$dev_type). Pass a whole disk (TYPE=disk)." >&2
    fi
    exit 1
  fi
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
if command -v partprobe >/dev/null 2>&1; then
  partprobe "$DEV" 2>/dev/null || true
fi
# Leftover space on the stick becomes a FAT32 volume labelled BSAFE with a
# BSAFE\ folder you can read and write from Windows and from the live image.
SETUP="$(cd "$(dirname "$0")" && pwd)/includes/usr/local/sbin/bsafe-usb-data-setup"
if [ -x "$SETUP" ]; then
  echo "Creating writable BSAFE data folder on leftover USB space..."
  "$SETUP" --disk "$DEV" --allow-any-bus || true
else
  echo "Note: bsafe-usb-data-setup missing; boot the stick once to create the BSAFE folder." >&2
fi
sync
echo "Done. Safe to remove the USB after ejecting/unmounting any automounted volumes."
echo "Operator files: volume label BSAFE, folder BSAFE (created when leftover space exists)."
