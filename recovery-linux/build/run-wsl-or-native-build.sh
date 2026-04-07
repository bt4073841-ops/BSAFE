#!/usr/bin/env bash
# Build BSAFE Linux recovery ISO. If the repo lives on drvfs (/mnt/c|d/...), rsync to /tmp first (faster, fewer live-build issues).
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SOURCE_RECOVERY="$(cd "$SCRIPT_DIR/.." && pwd)"

resolve_build_root() {
  local real
  real=$(readlink -f "$SOURCE_RECOVERY" 2>/dev/null || echo "$SOURCE_RECOVERY")
  if [[ "$real" == /mnt/* ]]; then
    echo "/tmp/bsafe-recovery-linux-build"
  else
    echo "$SOURCE_RECOVERY"
  fi
}

BUILD_ROOT=$(resolve_build_root)

if [[ "$BUILD_ROOT" != "$SOURCE_RECOVERY" ]]; then
  echo "== Syncing recovery-linux to $BUILD_ROOT (avoid building on drvfs) =="
  mkdir -p "$BUILD_ROOT"
  rsync -a --delete --exclude work "$SOURCE_RECOVERY/" "$BUILD_ROOT/"
fi

cd "$BUILD_ROOT/build"
if [ "$(id -u)" -eq 0 ]; then
  ./build-debian-live.sh
else
  sudo ./build-debian-live.sh
fi

ISO=$(ls -t "$BUILD_ROOT/work/live-build/"*.iso 2>/dev/null | head -1 || true)
if [[ -z "$ISO" || ! -f "$ISO" ]]; then
  echo "No .iso found under $BUILD_ROOT/work/live-build/" >&2
  exit 1
fi

echo "Built: $ISO"

if [[ -n "${BSAFE_COPY_ISO_TO_WINDOWS:-}" ]]; then
  mkdir -p "$BSAFE_COPY_ISO_TO_WINDOWS"
  cp -f "$ISO" "$BSAFE_COPY_ISO_TO_WINDOWS/"
  echo "Copied to: $BSAFE_COPY_ISO_TO_WINDOWS/$(basename "$ISO")"
fi
