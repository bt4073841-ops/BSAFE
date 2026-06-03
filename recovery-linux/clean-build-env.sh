#!/usr/bin/env bash
# Clear stale BSAFE live-ISO build exports from the current shell.
#
# Safe to run before every build. Keeps BSAFE_COPY_ISO_TO_WINDOWS if already set.
# build-live-iso.sh also runs this logic automatically.
#
#   source recovery-linux/clean-build-env.sh
#   export BSAFE_COPY_ISO_TO_WINDOWS=/mnt/f/BSAFE/dist
#   bash recovery-linux/build-live-iso.sh
#
# To clear everything including the copy path:
#   source recovery-linux/clean-build-env.sh --all
#
# Self-heals CRLF when the repo lives on /mnt/f (drvfs) or was edited on Windows.

if [ "${BSAFE_CLEAN_ENV_LOADER:-}" != 1 ]; then
  if grep -q $'\r' "${BASH_SOURCE[0]}" 2>/dev/null; then
    export BSAFE_CLEAN_ENV_LOADER=1
    # shellcheck disable=SC1090
    source <(sed 's/\r$//' "${BASH_SOURCE[0]}") "$@"
    return 0 2>/dev/null || exit 0
  fi
  export BSAFE_CLEAN_ENV_LOADER=1
fi

set -u

_copy="${BSAFE_COPY_ISO_TO_WINDOWS:-}"
_clear_all=0
if [ "${1:-}" = "--all" ]; then
  _clear_all=1
fi

# Build-time overrides only. Runtime/live env (web UI, kiosk) is unrelated.
_vars=(
  BSAFE_LB_KEEP_WORK
  BSAFE_LB_APT_CACHE_DIR
  BSAFE_LB_CACHE_STAGES
  BSAFE_BOOTAPPEND_EXTRA
  BSAFE_LAPTOP_COMPAT
  BSAFE_LIVE_BOOT_VERBOSE
  BSAFE_LIVE_SERIAL_CONSOLE
  BSAFE_LIVE_DISTRIBUTION
  BSAFE_BOOT_THEME
  BSAFE_SAFE_GRAPHICS_DEFAULT
  BSAFE_LIVE_PERSISTENCE
  BSAFE_QEMU_VGA
)

for _v in "${_vars[@]}"; do
  unset "$_v" 2>/dev/null || true
done

if [ "$_clear_all" -eq 1 ]; then
  unset BSAFE_COPY_ISO_TO_WINDOWS 2>/dev/null || true
  echo "BSAFE build env: cleared all overrides (including copy path)."
else
  if [ -n "$_copy" ]; then
    export BSAFE_COPY_ISO_TO_WINDOWS="$_copy"
  else
    unset BSAFE_COPY_ISO_TO_WINDOWS 2>/dev/null || true
  fi
  echo "BSAFE build env: cleared stale overrides."
  if [ -n "${BSAFE_COPY_ISO_TO_WINDOWS:-}" ]; then
    echo "  kept BSAFE_COPY_ISO_TO_WINDOWS=${BSAFE_COPY_ISO_TO_WINDOWS}"
  else
    echo "  (no copy path; set export BSAFE_COPY_ISO_TO_WINDOWS=/mnt/f/BSAFE/dist if wanted)"
  fi
fi
