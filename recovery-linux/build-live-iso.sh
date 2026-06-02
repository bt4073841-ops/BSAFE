#!/usr/bin/env bash
# BSAFE Linux recovery ISO — single entry (WSL or native Linux).
#
#   sudo bash recovery-linux/install-build-deps.sh   # once
#   bash recovery-linux/build-live-iso.sh
#
# No exports required for HP/laptop boot: BSAFE_LAPTOP_COMPAT=1 and
# BSAFE_LIVE_BOOT_VERBOSE=1 are the defaults (nomodeset, tsc=unstable,
# hpet=disable, processor.max_cstate=1, udev caps, verbose tty1, etc.).
# Optional faster rebuilds only: export BSAFE_LB_KEEP_WORK=1
#
# If the repo is on drvfs (/mnt/...), this rsyncs to /tmp before live-build (required for reliable builds).
# Optional: export BSAFE_COPY_ISO_TO_WINDOWS=/mnt/d/BSAFE/dist
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$ROOT/.." && pwd)"
ISO_TMP="/tmp/bsafe-recovery-linux-build"
WORK_HOME="$ROOT"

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

echo "== BSAFE build defaults (no exports needed) =="
echo "  BSAFE_LAPTOP_COMPAT=${BSAFE_LAPTOP_COMPAT:-1}  BSAFE_LIVE_BOOT_VERBOSE=${BSAFE_LIVE_BOOT_VERBOSE:-1}"
echo "  BSAFE_LB_KEEP_WORK=${BSAFE_LB_KEEP_WORK:-0}  (0 = fresh workspace each run; only set =1 for faster iteration)"
if [ -n "${BSAFE_BOOTAPPEND_EXTRA:-}" ]; then
  echo "  BSAFE_BOOTAPPEND_EXTRA=${BSAFE_BOOTAPPEND_EXTRA}"
fi

real=$(readlink -f "$ROOT" 2>/dev/null || echo "$ROOT")
if [[ "$real" == /mnt/* ]]; then
  echo "== rsync to $ISO_TMP (do not build live-build on drvfs) =="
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
  echo "Copied: $BSAFE_COPY_ISO_TO_WINDOWS/$(basename "$ISO")"
  [[ -f "$META" ]] && cp -f "$META" "$BSAFE_COPY_ISO_TO_WINDOWS/bsafe-build-report.meta" 2>/dev/null || true
fi

echo ""
echo "== done =="
echo "  ISO: $ISO"
have sha256sum && echo "  SHA256: $(sha256sum "$ISO" | awk '{print $1}')"
echo "  QEMU: bash \"$ROOT/tools/boot-iso-qemu.sh\" \"$ISO\""
echo ""
