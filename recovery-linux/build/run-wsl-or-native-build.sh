#!/usr/bin/env bash
# Build BSAFE Linux recovery ISO. If the repo lives on drvfs (/mnt/c|d/...), rsync to /tmp first (faster, fewer live-build issues).
#
# Faster rebuilds: export BSAFE_LB_KEEP_WORK=1 before running so build-debian-live.sh does not
# rm -rf work/live-build (reuses live-build stages + CMake build when possible). Do a full clean
# build (unset) after changing the live distribution or if live-build misbehaves.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SOURCE_RECOVERY="$(cd "$SCRIPT_DIR/.." && pwd)"
SOURCE_REPO="$(cd "$SOURCE_RECOVERY/.." && pwd)"

# recovery-linux/ alone under /tmp breaks REPO_ROOT for ISO hooks; keep a mini tree:
#   $ISO_TMP_ROOT/recovery-linux/
#   $ISO_TMP_ROOT/bsafe_recovery_linux/
ISO_TMP_ROOT="/tmp/bsafe-recovery-linux-build"
RECOVERY_BUILD_HOME="$SOURCE_RECOVERY"

resolve_use_tmp() {
  local real
  real=$(readlink -f "$SOURCE_RECOVERY" 2>/dev/null || echo "$SOURCE_RECOVERY")
  [[ "$real" == /mnt/* ]]
}

if resolve_use_tmp; then
  echo "== Syncing recovery-linux + bsafe_recovery_linux to $ISO_TMP_ROOT (avoid building on drvfs) =="
  mkdir -p "$ISO_TMP_ROOT"
  rsync -a --delete --exclude work "$SOURCE_RECOVERY/" "$ISO_TMP_ROOT/recovery-linux/"
  if [[ -d "$SOURCE_REPO/bsafe_recovery_linux" ]]; then
    rsync -a --delete "$SOURCE_REPO/bsafe_recovery_linux/" "$ISO_TMP_ROOT/bsafe_recovery_linux/"
  else
    echo "ERROR: expected $SOURCE_REPO/bsafe_recovery_linux (full BSAFE repo checkout)." >&2
    exit 1
  fi
  RECOVERY_BUILD_HOME="$ISO_TMP_ROOT/recovery-linux"
fi

if [ "$(id -u)" -ne 0 ] && ! sudo -n true 2>/dev/null; then
  echo "ERROR: sudo needs a password; non-interactive sessions (IDE, CI) cannot type it." >&2
  echo "Fix one of:" >&2
  echo "  1) Open an Ubuntu WSL terminal and run:  bash $SOURCE_RECOVERY/build/run-wsl-or-native-build.sh" >&2
  echo "  2) Or allow passwordless sudo for your user in WSL (e.g. sudo visudo, NOPASSWD for apt/live-build)." >&2
  exit 1
fi

cd "$RECOVERY_BUILD_HOME/build"
if [ "$(id -u)" -eq 0 ]; then
  ./build-debian-live.sh
else
  sudo ./build-debian-live.sh
fi

ISO=$(ls -t "$RECOVERY_BUILD_HOME/work/live-build/"*.iso 2>/dev/null | head -1 || true)
if [[ -z "$ISO" || ! -f "$ISO" ]]; then
  echo "No .iso found under $RECOVERY_BUILD_HOME/work/live-build/" >&2
  exit 1
fi

echo "Built: $ISO"

if [[ -n "${BSAFE_COPY_ISO_TO_WINDOWS:-}" ]]; then
  mkdir -p "$BSAFE_COPY_ISO_TO_WINDOWS"
  cp -f "$ISO" "$BSAFE_COPY_ISO_TO_WINDOWS/"
  echo "Copied to: $BSAFE_COPY_ISO_TO_WINDOWS/$(basename "$ISO")"
fi
