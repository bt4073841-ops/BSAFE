#!/bin/bash
# Build a Debian live hybrid ISO with strong firmware + networking.
# Run on Debian or Ubuntu with: sudo apt install live-build
set -euo pipefail

SCRIPT_DIR=$(cd "$(dirname "$0")" && pwd)
RECOVERY_LINUX=$(cd "$SCRIPT_DIR/.." && pwd)
REPO_ROOT=$(cd "$RECOVERY_LINUX/.." && pwd)
WORK="$RECOVERY_LINUX/work/live-build"

if [ "$(id -u)" -ne 0 ]; then
  echo "Run as root (live-build needs chroot): sudo $0" >&2
  exit 1
fi

if ! command -v lb >/dev/null 2>&1; then
  echo "Install live-build first, e.g.: apt install live-build xorriso isolinux" >&2
  exit 1
fi

rm -rf "$WORK"
mkdir -p "$WORK"
cd "$WORK"

lb config \
  --distribution bookworm \
  --binary-images iso-hybrid \
  --bootloaders grub-efi,grub-pc \
  --linux-packages "linux-image-amd64" \
  --memtest none \
  --security false \
  --updates true \
  --archive-areas "main contrib non-free non-free-firmware" \
  --debootstrap-options "--variant=minbase --include=ca-certificates,openssl" \
  --bootappend-live "boot=live components quiet username=user hostname=bsafe-live"

mkdir -p config/package-lists
cat > config/package-lists/bsafe.list.chroot << 'PKGS'
# Kernel + live (user account + autologin for menu)
live-boot
live-config-systemd
live-config
systemd-sysv
sudo
user-setup

# Firmware (Wi-Fi / GPU / NIC blobs; large but effective)
firmware-linux-free
firmware-linux

# Network
iwd
openssh-client
curl
wget
iproute2
isc-dhcp-client

# Storage / disks
parted
gdisk
dosfstools
exfatprogs
ntfs-3g
cryptsetup-bin
nvme-cli
smartmontools
rsync

# UI / splash
dialog
fbi
kbd

# Editors / utils
less
nano
PKGS

mkdir -p config/includes.chroot_after_packages
rsync -a "$SCRIPT_DIR/includes/" config/includes.chroot_after_packages/

mkdir -p config/hooks/normal
install -m0755 "$SCRIPT_DIR/hooks/normal/9999-bsafe.chroot" config/hooks/normal/9999-bsafe.chroot

BANNER_SRC=""
for candidate in "$RECOVERY_LINUX/assets/banner-main.png" "$REPO_ROOT/bsafe_ui/Assets/banner-main.png"; do
  if [ -f "$candidate" ]; then
    BANNER_SRC=$candidate
    break
  fi
done
if [ -n "$BANNER_SRC" ]; then
  mkdir -p config/includes.chroot_after_packages/usr/share/bsafe-recovery
  cp -f "$BANNER_SRC" config/includes.chroot_after_packages/usr/share/bsafe-recovery/banner-main.png
  echo "Using banner: $BANNER_SRC"
else
  echo "No banner-main.png found (optional). Add recovery-linux/assets/banner-main.png or bsafe_ui/Assets/banner-main.png"
fi

echo "Starting lb build (this takes a while)..."
lb build

ISO=$(find . -maxdepth 2 -name "*.iso" -type f | head -n1 || true)
if [ -n "$ISO" ]; then
  ABS_ISO=$(readlink -f "$ISO")
  echo "Done. ISO: $ABS_ISO"
  echo "Write to USB (Linux, replace /dev/sdX after lsblk): sudo \"$SCRIPT_DIR/write-usb.sh\" \"$ABS_ISO\" /dev/sdX"
  echo "From Windows: open Rufus, pick this .iso (via \\\\wsl\$\\... if built in WSL), write in DD or ISO mode per Rufus hints."
else
  echo "Build finished but no .iso found under $WORK; check lb output above."
fi
