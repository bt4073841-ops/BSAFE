#!/bin/bash
# Build a Debian or Ubuntu live hybrid ISO (Wi‑Fi firmware, iwd, disk tools).
# On Ubuntu hosts we build the host's release (e.g. noble): stock live-build cannot fetch
# bookworm's kernel Contents file (404; Debian #1041261) until live-build >= 1:20240810.
# Override: BSAFE_LIVE_DISTRIBUTION=bookworm on Debian, or noble/jammy on Ubuntu.
set -euo pipefail

SCRIPT_DIR=$(cd "$(dirname "$0")" && pwd)
RECOVERY_LINUX=$(cd "$SCRIPT_DIR/.." && pwd)
REPO_ROOT=$(cd "$RECOVERY_LINUX/.." && pwd)
WORK="$RECOVERY_LINUX/work/live-build"
BSAFE_CLI_SRC="$REPO_ROOT/bsafe_recovery_linux"

if [ "$(id -u)" -ne 0 ]; then
  echo "Run as root (live-build needs chroot): sudo $0" >&2
  exit 1
fi

if ! command -v lb >/dev/null 2>&1; then
  echo "Install live-build first, e.g.: apt install live-build xorriso isolinux" >&2
  exit 1
fi

if [ ! -f "$BSAFE_CLI_SRC/CMakeLists.txt" ]; then
  echo "ERROR: Linux recovery CLI not found at $BSAFE_CLI_SRC (need full BSAFE repo with bsafe_recovery_linux/)." >&2
  exit 1
fi

if ! command -v cmake >/dev/null 2>&1 || ! command -v g++ >/dev/null 2>&1; then
  echo "ERROR: This ISO embeds bsafe-recovery; install a C++17 toolchain on the build host:" >&2
  echo "  apt install -y build-essential cmake" >&2
  exit 1
fi

# shellcheck source=/dev/null
[ -f /etc/os-release ] && . /etc/os-release

if [ -n "${BSAFE_LIVE_DISTRIBUTION:-}" ]; then
  LIVE_DIST="$BSAFE_LIVE_DISTRIBUTION"
elif [ "${ID:-}" = "ubuntu" ]; then
  LIVE_DIST="${VERSION_CODENAME:-noble}"
else
  LIVE_DIST="bookworm"
fi

if [ "${ID:-}" = "ubuntu" ] && [ "$LIVE_DIST" = "bookworm" ]; then
  echo "Building Debian bookworm on Ubuntu often hits live-build bug #1041261 (Contents-amd64.gz 404)." >&2
  echo "Unset BSAFE_LIVE_DISTRIBUTION to build Ubuntu ${VERSION_CODENAME:-noble} instead, or install newer live-build from Debian (>= 1:20240810)." >&2
fi

LIVE_FAMILY=debian
if [ "$LIVE_DIST" = "bookworm" ] || [ "$LIVE_DIST" = "trixie" ] || [ "$LIVE_DIST" = "sid" ]; then
  LIVE_FAMILY=debian
else
  # Assume Ubuntu-style codename (noble, jammy, …)
  LIVE_FAMILY=ubuntu
fi

if [ "$LIVE_FAMILY" = "debian" ]; then
  if [ ! -f /usr/share/keyrings/debian-archive-keyring.gpg ]; then
    echo "Missing /usr/share/keyrings/debian-archive-keyring.gpg (debootstrap cannot verify Debian)." >&2
    echo "On Ubuntu/WSL when forcing Debian live:  apt install debian-archive-keyring" >&2
    exit 1
  fi
fi

rm -rf "$WORK"
mkdir -p "$WORK"
cd "$WORK"

LB_HELP="$(lb config --help 2>&1 || true)"

if [ "$LIVE_FAMILY" = "ubuntu" ]; then
  echo "== BSAFE live target: Ubuntu $LIVE_DIST (matches host live-build; avoids bookworm Contents 404) =="
  LB_ARGS=(
    --distribution "$LIVE_DIST"
    --binary-images iso-hybrid
    # Ubuntu live-build appends -generic; "linux-generic" becomes linux-generic-generic.
    --linux-packages "linux"
    --memtest none
    --security false
    --archive-areas "main restricted universe multiverse"
    --bootappend-live "boot=live components quiet username=user hostname=bsafe-live"
  )
else
  echo "== BSAFE live target: Debian $LIVE_DIST =="
  LB_ARGS=(
    --distribution "$LIVE_DIST"
    --binary-images iso-hybrid
    --linux-packages "linux-image-amd64"
    --memtest none
    --security false
    --archive-areas "main contrib non-free non-free-firmware"
    --bootappend-live "boot=live components quiet username=user hostname=bsafe-live"
  )
fi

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

if [ "$LIVE_FAMILY" = "debian" ]; then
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
else
  if printf '%s\n' "$LB_HELP" | grep -qF -- '--mode'; then
    LB_ARGS+=(--mode ubuntu)
  fi
fi

lb config "${LB_ARGS[@]}"

mkdir -p config/package-lists
if [ "$LIVE_FAMILY" = "ubuntu" ]; then
  cat > config/package-lists/bsafe.list.chroot << 'PKGS'
# Kernel + live (user account + autologin for menu)
live-boot
live-config-systemd
live-config
systemd-sysv
sudo
user-setup
ca-certificates
openssl

# Firmware (Ubuntu metapackage)
linux-firmware

# Network
iwd
openssh-client
curl
wget
iproute2
isc-dhcp-client
cifs-utils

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

less
nano
PKGS
else
  cat > config/package-lists/bsafe.list.chroot << 'PKGS'
# Kernel + live (user account + autologin for menu)
live-boot
live-config-systemd
live-config
systemd-sysv
sudo
user-setup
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
cifs-utils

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

less
nano
PKGS
fi

mkdir -p config/includes.chroot_after_packages
rsync -a "$SCRIPT_DIR/includes/" config/includes.chroot_after_packages/

echo "== Building bsafe-recovery (Release) for live image =="
BSAFE_CMAKE_BUILD="$WORK/bsafe-recovery-cmake-build"
rm -rf "$BSAFE_CMAKE_BUILD"
cmake -S "$BSAFE_CLI_SRC" -B "$BSAFE_CMAKE_BUILD" -DCMAKE_BUILD_TYPE=Release
cmake --build "$BSAFE_CMAKE_BUILD" --parallel "$(nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)"
mkdir -p config/includes.chroot_after_packages/usr/bin
install -m0755 "$BSAFE_CMAKE_BUILD/bsafe-recovery" config/includes.chroot_after_packages/usr/bin/bsafe-recovery
strip config/includes.chroot_after_packages/usr/bin/bsafe-recovery 2>/dev/null || true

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
