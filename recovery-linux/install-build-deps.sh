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
  libssl-dev
echo "OK. Next: export BSAFE_COPY_ISO_TO_WINDOWS=/mnt/d/BSAFE/dist && mkdir -p \"\$BSAFE_COPY_ISO_TO_WINDOWS\""
echo "Then:  bash /path/to/BSAFE/recovery-linux/build/run-wsl-or-native-build.sh"
