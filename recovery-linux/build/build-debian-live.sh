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

# debootstrap verifies bookworm against Debian keys; Ubuntu images often lack this file.
if [ ! -f /usr/share/keyrings/debian-archive-keyring.gpg ]; then
  echo "Missing /usr/share/keyrings/debian-archive-keyring.gpg (debootstrap cannot verify Debian)." >&2
  echo "On Ubuntu/WSL run:  apt install debian-archive-keyring" >&2
  exit 1
fi

rm -rf "$WORK"
mkdir -p "$WORK"
cd "$WORK"

# Ubuntu 24.04+ ships live-build whose lb config dropped --bootloaders, --updates, and
# --debootstrap-options; it uses --bootloader and --bootstrap-flavour instead. Debian
# bookworm/sid may still expose the older flags. Probe --help and build a compatible argv.
LB_HELP="$(lb config --help 2>&1 || true)"
LB_ARGS=(
  --distribution bookworm
  --binary-images iso-hybrid
  --linux-packages "linux-image-amd64"
  --memtest none
  --security false
  --archive-areas "main contrib non-free non-free-firmware"
  --bootappend-live "boot=live components quiet username=user hostname=bsafe-live"
)
if printf '%s\n' "$LB_HELP" | grep -qF -- '--bootloaders'; then
  LB_ARGS+=(--bootloaders grub-efi,grub-pc)
elif printf '%s\n' "$LB_HELP" | grep -qE -- '--bootloader[[:space:]]'; then
  LB_ARGS+=(--bootloader grub)
fi
if printf '%s\n' "$LB_HELP" | grep -qF -- '--updates'; then
  LB_ARGS+=(--updates true)
fi
if printf '%s\n' "$LB_HELP" | grep -qF -- '--debootstrap-options'; then
  LB_ARGS+=(--debootstrap-options "--variant=minbase --include=ca-certificates,openssl")
elif printf '%s\n' "$LB_HELP" | grep -qF -- '--bootstrap-flavour'; then
  LB_ARGS+=(--bootstrap-flavour minimal)
fi

# On Ubuntu hosts, live-build defaults to ubuntu/ mirrors; bookworm exists only on Debian.
# Force Debian project mode and mirrors so debootstrap hits deb.debian.org, not archive.ubuntu.com.
if printf '%s\n' "$LB_HELP" | grep -qF -- '--mode'; then
  LB_ARGS+=(--mode debian)
fi
if printf '%s\n' "$LB_HELP" | grep -qF -- '--parent-mirror-bootstrap'; then
  LB_ARGS+=(
    --parent-mirror-bootstrap http://deb.debian.org/debian/
    --parent-mirror-chroot http://deb.debian.org/debian/
    --parent-mirror-chroot-security http://security.debian.org/debian-security/
    --parent-mirror-binary http://deb.debian.org/debian/
    --parent-mirror-binary-security http://security.debian.org/debian-security/
  )
fi

lb config "${LB_ARGS[@]}"

mkdir -p config/package-lists
cat > config/package-lists/bsafe.list.chroot << 'PKGS'
# Kernel + live (user account + autologin for menu)
live-boot
live-config-systemd
live-config
systemd-sysv
sudo
user-setup
# When lb has no --debootstrap-options, minimal bootstrap still needs HTTPS for mirrors
ca-certificates
openssl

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
