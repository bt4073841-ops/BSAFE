#!/usr/bin/env bash
# Build BSAFE Linux recovery ISO. If the repo lives on drvfs (/mnt/c|d|f/...), rsync to /tmp first (faster, fewer live-build issues).
#
# Faster rebuilds:
#   BSAFE_LB_KEEP_WORK=1 — keep work/live-build/ (lb skips finished stages + CMake reuse).
#   BSAFE_LB_APT_CACHE_DIR — defaults to /var/cache/bsafe-live-build so .deb downloads survive
#   work/ wipes; use BSAFE_LB_APT_CACHE_DIR=none to disable. Full clean: unset KEEP_WORK and
#   optionally rm -rf /var/cache/bsafe-live-build after changing distro or if apt misbehaves.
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
  if [[ ! -f "$ISO_TMP_ROOT/bsafe_recovery_linux/CMakeLists.txt" ]]; then
    echo "ERROR: after rsync, $ISO_TMP_ROOT/bsafe_recovery_linux/CMakeLists.txt is missing (wrong SOURCE_REPO or empty tree?)." >&2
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

# Match build-debian-live.sh: newest mtime wins if several *.iso exist under work/live-build.
ISO=$(find "$RECOVERY_BUILD_HOME/work/live-build" -maxdepth 4 \( -name '*.iso' -o -name '*.ISO' \) -type f -printf '%T@\t%p\n' 2>/dev/null | sort -n | tail -1 | cut -f2- || true)
if [[ -z "$ISO" || ! -f "$ISO" ]]; then
  echo "No .iso found under $RECOVERY_BUILD_HOME/work/live-build/" >&2
  exit 1
fi

META="$RECOVERY_BUILD_HOME/work/live-build/.bsafe-build-report.meta"
if command -v sha256sum >/dev/null 2>&1; then
  SHA_VAL=$(sha256sum "$ISO" | awk '{print $1}')
  if [[ -f "$META" ]]; then
    if [ "$(id -u)" -eq 0 ]; then
      echo "BSAFE_ISO_SHA256=$SHA_VAL" >>"$META"
    else
      echo "BSAFE_ISO_SHA256=$SHA_VAL" | sudo tee -a "$META" >/dev/null
    fi
  fi
fi

if [[ -n "${BSAFE_COPY_ISO_TO_WINDOWS:-}" ]]; then
  mkdir -p "$BSAFE_COPY_ISO_TO_WINDOWS"
  cp -f "$ISO" "$BSAFE_COPY_ISO_TO_WINDOWS/"
  echo "Copied ISO to: $BSAFE_COPY_ISO_TO_WINDOWS/$(basename "$ISO")"
  if [[ -f "$META" ]]; then
    cp -f "$META" "$BSAFE_COPY_ISO_TO_WINDOWS/bsafe-build-report.meta"
    echo "Copied build report meta to: $BSAFE_COPY_ISO_TO_WINDOWS/bsafe-build-report.meta"
  fi
fi

_bsafe_meta_get() {
  local key=$1 f=$2
  [[ -f "$f" ]] || return 0
  grep -E "^${key}=" "$f" 2>/dev/null | head -1 | cut -d= -f2-
}

bsafe_print_final_report() {
  local sqfs_verify iso_path iso_bytes sha256 win_path
  sqfs_verify="$(_bsafe_meta_get BSAFE_SQUASHFS_VERIFY "$META")"
  iso_path="$(_bsafe_meta_get BSAFE_ISO_PATH "$META")"
  iso_bytes="$(_bsafe_meta_get BSAFE_ISO_BYTES "$META")"
  sha256="$(_bsafe_meta_get BSAFE_ISO_SHA256 "$META")"
  [[ -z "$iso_path" ]] && iso_path="$ISO"

  echo ""
  echo "================================================================"
  echo "  BSAFE recovery ISO — final report"
  echo "================================================================"
  echo ""
  echo "Automated checks (this run already did these if the build exited 0):"
  echo "  - bsafe_recovery_linux present and rsynced (when using /tmp build)"
  echo "  - CMake produced bsafe-recovery and it was staged as ELF in includes"
  echo "  - live-build chroot hook required /usr/bin/bsafe-recovery and web UI on disk"
  echo ""
  echo "Squashfs deep check: ${sqfs_verify:-unknown}"
  case "${sqfs_verify:-}" in
    ok)
      echo "  -> Live filesystem image lists bsafe-recovery, web UI, autostart scripts, manifest."
      ;;
    skipped_no_squashfs)
      echo "  -> binary/live/filesystem*.squashfs was not left on disk after lb build (often normal)."
      echo "     The chroot hook still enforced BSAFE files before squash was packed."
      ;;
    skipped_no_unsquashfs)
      echo "  -> Install package squashfs-tools (unsquashfs) on the build host for this check."
      ;;
    unknown)
      echo "  -> No meta file or verify did not set status (unexpected)."
      ;;
  esac
  echo ""
  echo "Output ISO:"
  echo "  $iso_path"
  [[ -n "$iso_bytes" ]] && echo "  size bytes: $iso_bytes"
  if [[ -n "$sha256" ]]; then
    echo ""
    echo "SHA256 (re-check after any copy to Windows):"
    echo "  $sha256"
    echo "  Windows:  certutil -hashfile \"<path-to-iso>\" SHA256"
  fi
  if command -v wslpath >/dev/null 2>&1 && wslpath -w "$ISO" >/dev/null 2>&1; then
    win_path=$(wslpath -w "$ISO")
    echo ""
    echo "Same ISO in Windows path form:"
    echo "  $win_path"
  fi
  echo ""
  echo "----------------------------------------------------------------"
  echo "  Do you need to do anything?"
  echo "----------------------------------------------------------------"
  echo ""
  echo "  YES — normal next steps (not build errors):"
  echo "    1) Flash ONLY this .iso to the USB with Rufus (whole device, erases the stick)."
  echo "    2) Optional: compare SHA256 on Windows to the value above after copying the file."
  echo "    3) After boot from USB:  cat /etc/bsafe-recovery-manifest.txt"
  echo "       and   ls -l /usr/bin/bsafe-recovery"
  echo "       If those fail, the PC did not boot this live image (wrong boot entry or wrong stick)."
  echo ""
  echo "  NO — build fix needed only if:"
  echo "    - The build failed or printed ERROR from build-debian-live.sh, or"
  echo "    - Squashfs check reported ok but manifest is still missing on the USB (then suspect Rufus/copy/boot path)."
  echo ""
  echo "================================================================"
  echo ""
}

bsafe_print_final_report
