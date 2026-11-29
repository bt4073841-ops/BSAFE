#!/bin/bash
# Run from recovery-linux/ as root:  sudo ./fix-iso-build-environment.sh
# Refreshes host packages, restores live-build if a BSAFE stub broke it, clears bad workdirs.
set -euo pipefail

RECOVERY_LINUX="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$RECOVERY_LINUX"

if [ "$(id -u)" -ne 0 ]; then
  echo "Run as root: sudo $0" >&2
  exit 1
fi

export DEBIAN_FRONTEND=noninteractive

echo "== [1/5] Install / refresh ISO build dependencies =="
if [ -x "$RECOVERY_LINUX/install-build-deps.sh" ]; then
  "$RECOVERY_LINUX/install-build-deps.sh"
else
  echo "WARNING: install-build-deps.sh not found or not executable; skipping." >&2
fi

echo "== [2/5] Restore /usr/lib/live/build/lb_binary_syslinux if a BSAFE no-op stub is present =="
LBBS=/usr/lib/live/build/lb_binary_syslinux
if [ -f "${LBBS}.bsafe-orig" ] && grep -qF 'BSAFE: skipping lb_binary_syslinux' "$LBBS" 2>/dev/null; then
  mv -f "${LBBS}.bsafe-orig" "$LBBS"
  echo "Restored lb_binary_syslinux from ${LBBS}.bsafe-orig"
elif [ -f "$LBBS" ] && grep -qF 'BSAFE: skipping lb_binary_syslinux' "$LBBS" 2>/dev/null; then
  echo "Stub found but no ${LBBS}.bsafe-orig; reinstalling live-build from apt..."
  apt-get install --reinstall -y live-build
else
  echo "lb_binary_syslinux looks OK (no BSAFE skip stub)."
fi

echo "== [3/5] Remove this repo's live-build workspace (partial chroots / stale config) =="
rm -rf "$RECOVERY_LINUX/work/live-build"
echo "Removed: $RECOVERY_LINUX/work/live-build"

echo "== [4/5] Remove /var/cache BSAFE rsync build workspace (if any) =="
rm -rf /var/cache/bsafe-recovery-linux-build/recovery-linux/work/live-build
rm -rf /var/cache/bsafe-recovery-linux-build
echo "Removed: /var/cache/bsafe-recovery-linux-build (if it existed)"
echo "== [4b/5] Remove legacy /tmp BSAFE rsync workspace (if any) =="
rm -rf /tmp/bsafe-recovery-linux-build/recovery-linux/work/live-build
rm -rf /tmp/bsafe-recovery-linux-build
echo "Removed: /tmp/bsafe-recovery-linux-build (if it existed)"

if [ "${BSAFE_PURGE_LIVE_CACHE:-0}" = "1" ]; then
  echo "== [5/5] BSAFE_PURGE_LIVE_CACHE=1 — clearing persistent BSAFE apt cache =="
  rm -rf /var/cache/bsafe-live-build/*
  rm -rf /var/cache/live/bootstrap/* 2>/dev/null || true
  echo "Cleared /var/cache/bsafe-live-build (and legacy /var/cache/live/bootstrap if present)."
else
  echo "== [5/5] Persistent apt cache left intact (set BSAFE_PURGE_LIVE_CACHE=1 to wipe /var/cache/bsafe-live-build) =="
fi

REAL=$(readlink -f "$RECOVERY_LINUX")
echo ""
echo "Done."
if [[ "$REAL" == /mnt/* ]]; then
  echo "This tree is on drvfs ($REAL). Do not run build-debian-live.sh here."
  echo "From BSAFE repo root run:"
  echo "  bash recovery-linux/build-live-iso.sh"
else
  echo "This tree is on a Linux filesystem. You can build with:"
  echo "  sudo $RECOVERY_LINUX/build/build-debian-live.sh"
  echo "Or from BSAFE repo root (also works):"
  echo "  bash recovery-linux/build-live-iso.sh"
fi
