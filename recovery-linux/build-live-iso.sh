#!/usr/bin/env bash
# BSAFE Linux recovery ISO — single entry (WSL or native Linux).
#
#   sudo bash recovery-linux/install-build-deps.sh   # once
#   bash recovery-linux/build-live-iso.sh
#
# If the repo is on drvfs (/mnt/...), rsync to an ext4 build root before live-build.
# WSL mounts /tmp as tmpfs with nodev — debootstrap cannot create /dev/null there.
# Optional: export BSAFE_COPY_ISO_TO_WINDOWS=/mnt/d/BSAFE/dist
# Customer ISO (screenshot only, no -support.txt on USB): export BSAFE_CUSTOMER_ISO=1
#
# Faster rebuilds: BSAFE_LB_KEEP_WORK=1 (see build/build-debian-live.sh header).
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$ROOT/.." && pwd)"
ISO_TMP="${BSAFE_LIVE_BUILD_ROOT:-/var/cache/bsafe-recovery-linux-build}"
WORK_HOME="$ROOT"

bsafe_build_root_ok() {
  local dir="$1"
  local parent
  parent="$(dirname "$dir")"
  [ -d "$parent" ] || mkdir -p "$parent" 2>/dev/null || return 1
  if findmnt -no OPTIONS --target "$parent" 2>/dev/null | grep -qE '(^|,)nodev(,|$)'; then
    return 1
  fi
  return 0
}

have() { command -v "$1" >/dev/null 2>&1; }

preflight() {
  local fb=0
  echo "== BSAFE build preflight =="
  echo "  recovery-linux: $ROOT"
  echo "  repo:           $REPO"
  if [[ ! -f "$REPO/bsafe_recovery_linux/CMakeLists.txt" ]]; then
    echo "  [FAIL] need full checkout: $REPO/bsafe_recovery_linux/"
    fb=1
  else
    echo "  [ok]   bsafe_recovery_linux"
  fi
  have rsync || { echo "  [FAIL] rsync"; fb=1; }
  have lb || { echo "  [FAIL] live-build (lb)"; fb=1; }
  have cmake || { echo "  [FAIL] cmake"; fb=1; }
  have g++ || { echo "  [FAIL] g++"; fb=1; }
  have xorriso || { echo "  [FAIL] xorriso"; fb=1; }
  if [[ "$(id -u)" -ne 0 ]] && ! sudo -n true 2>/dev/null; then
    echo "  [FAIL] need sudo (passwordless or run in an interactive Ubuntu terminal)"
    fb=1
  else
    echo "  [ok]   sudo"
  fi
  if [[ "$fb" -ne 0 ]]; then
    echo "Install: sudo bash \"$ROOT/install-build-deps.sh\"" >&2
    return 1
  fi
  echo "  [ok]   ready to build"
  return 0
}

preflight || exit 1

real=$(readlink -f "$ROOT" 2>/dev/null || echo "$ROOT")
if [[ "$real" == /mnt/* ]] || ! bsafe_build_root_ok "$ROOT/work"; then
  if ! bsafe_build_root_ok "$ISO_TMP"; then
    ISO_TMP="$HOME/bsafe-recovery-linux-build"
  fi
  if ! bsafe_build_root_ok "$ISO_TMP"; then
    echo "ERROR: no writable build root without nodev (tried /var/cache and \$HOME)." >&2
    echo "Set BSAFE_LIVE_BUILD_ROOT to a path on the WSL ext4 root (not /tmp)." >&2
    exit 1
  fi
  echo "== rsync to $ISO_TMP (drvfs and nodev filesystems cannot host live-build chroots) =="
  mkdir -p "$ISO_TMP"
  rsync -a --delete --exclude work "$ROOT/" "$ISO_TMP/recovery-linux/"
  rsync -a --delete "$REPO/bsafe_recovery_linux/" "$ISO_TMP/bsafe_recovery_linux/"
  WORK_HOME="$ISO_TMP/recovery-linux"
fi

cd "$WORK_HOME/build"
if [[ "$(id -u)" -eq 0 ]]; then
  ./build-debian-live.sh
else
  sudo ./build-debian-live.sh
fi

ISO=$(find "$WORK_HOME/work/live-build" -maxdepth 4 \( -name '*.iso' -o -name '*.ISO' \) -type f -printf '%T@\t%p\n' 2>/dev/null | sort -n | tail -1 | cut -f2- || true)
if [[ -z "${ISO:-}" || ! -f "$ISO" ]]; then
  echo "ERROR: no .iso under $WORK_HOME/work/live-build/" >&2
  exit 1
fi

META="$WORK_HOME/work/live-build/.bsafe-build-report.meta"
if have sha256sum && [[ -f "$META" ]]; then
  sha256sum "$ISO" | awk '{print "BSAFE_ISO_SHA256="$1}' | sudo tee -a "$META" >/dev/null 2>&1 || \
    sha256sum "$ISO" | awk '{print "BSAFE_ISO_SHA256="$1}' >>"$META" 2>/dev/null || true
fi

if [[ -n "${BSAFE_COPY_ISO_TO_WINDOWS:-}" ]]; then
  mkdir -p "$BSAFE_COPY_ISO_TO_WINDOWS"
  cp -f "$ISO" "$BSAFE_COPY_ISO_TO_WINDOWS/"
  BSAFE_ISO_FRIENDLY="${BSAFE_ISO_FRIENDLY_NAME:-BSAFE-Recovery-linux.iso}"
  cp -f "$ISO" "$BSAFE_COPY_ISO_TO_WINDOWS/$BSAFE_ISO_FRIENDLY"
  echo "Copied: $BSAFE_COPY_ISO_TO_WINDOWS/$(basename "$ISO")"
  echo "Copied: $BSAFE_COPY_ISO_TO_WINDOWS/$BSAFE_ISO_FRIENDLY"
  [[ -f "$META" ]] && cp -f "$META" "$BSAFE_COPY_ISO_TO_WINDOWS/bsafe-build-report.meta" 2>/dev/null || true
fi

echo ""
echo "== done =="
echo "  ISO: $ISO"
have sha256sum && echo "  SHA256: $(sha256sum "$ISO" | awk '{print $1}')"
echo "  QEMU: bash \"$ROOT/tools/boot-iso-qemu.sh\" \"$ISO\""
echo ""
