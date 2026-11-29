#!/bin/bash
# Install packages needed to run build-debian-live.sh (run with sudo on Ubuntu/Debian/WSL).
set -euo pipefail
if [ "$(id -u)" -ne 0 ]; then
  echo "Run: sudo $0" >&2
  exit 1
fi
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y \
  file \
  dosfstools \
  python3 \
  live-build \
  debootstrap \
  apt-utils \
  xorriso \
  isolinux \
  syslinux \
  syslinux-common \
  syslinux-utils \
  squashfs-tools \
  rsync \
  debian-archive-keyring \
  build-essential \
  cmake \
  libssl-dev \
  qemu-system-x86 \
  ovmf
echo "OK. Installed live-build stack, bsafe-recovery build tools, QEMU + OVMF."
echo "Build ISO:  bash /path/to/BSAFE/recovery-linux/build-live-iso.sh"
echo "Optional:    export BSAFE_COPY_ISO_TO_WINDOWS=/mnt/d/BSAFE/dist && mkdir -p \"\$BSAFE_COPY_ISO_TO_WINDOWS\""
echo "Boot ISO in QEMU:  bash /path/to/BSAFE/recovery-linux/tools/boot-iso-qemu.sh /path/to/file.iso"
