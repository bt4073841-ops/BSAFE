#!/usr/bin/env bash
# BSAFE Linux recovery ISO — single entry (WSL or native Linux).
#
#   sudo bash recovery-linux/install-build-deps.sh   # once
#   export BSAFE_COPY_ISO_TO_WINDOWS=/mnt/f/BSAFE/dist   # optional: copy .iso to Windows
#   bash recovery-linux/build-live-iso.sh
#
# No other exports are required (laptop cmdline, verbose boot, etc. are built-in defaults).
# This script clears stale BSAFE_* overrides from your shell each run except the copy path.
#
# If the repo is on drvfs (/mnt/...), this rsyncs to /tmp before live-build (required for reliable builds).
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

# Drop stale shell exports (BSAFE_LB_KEEP_WORK, BSAFE_BOOTAPPEND_EXTRA, …) so one
# forgotten export cannot bake bad cmdline or skip a full rebuild. Keep copy target only.
_bsafe_iso_copy="${BSAFE_COPY_ISO_TO_WINDOWS:-}"
# shellcheck source=clean-build-env.sh
source "$ROOT/clean-build-env.sh"
if [ -n "$_bsafe_iso_copy" ]; then
  export BSAFE_COPY_ISO_TO_WINDOWS="$_bsafe_iso_copy"
fi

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

echo "== BSAFE build defaults (stale BSAFE_* exports were cleared; only copy path kept) =="
echo "  BSAFE_LAPTOP_COMPAT=${BSAFE_LAPTOP_COMPAT:-1}  BSAFE_LIVE_BOOT_VERBOSE=${BSAFE_LIVE_BOOT_VERBOSE:-1}"
echo "  BSAFE_LB_KEEP_WORK=${BSAFE_LB_KEEP_WORK:-0}  (always 0 unless you edit build-debian-live.sh)"
if [ -n "${BSAFE_COPY_ISO_TO_WINDOWS:-}" ]; then
  echo "  BSAFE_COPY_ISO_TO_WINDOWS=${BSAFE_COPY_ISO_TO_WINDOWS}"
fi
if [ -n "${BSAFE_BOOTAPPEND_EXTRA:-}" ]; then
  echo "  WARNING: BSAFE_BOOTAPPEND_EXTRA still set: ${BSAFE_BOOTAPPEND_EXTRA}" >&2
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
