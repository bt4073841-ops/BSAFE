#!/bin/bash
# Build a Debian or Ubuntu live hybrid ISO (Wi‑Fi firmware, iwd, disk tools).
# On Ubuntu hosts we build the host's release (e.g. noble): stock live-build cannot fetch
# bookworm's kernel Contents file (404; Debian #1041261) until live-build >= 1:20240810.
# Override: BSAFE_LIVE_DISTRIBUTION=bookworm on Debian, or noble/jammy on Ubuntu.
set -euo pipefail

SCRIPT_DIR=$(cd "$(dirname "$0")" && pwd)
RECOVERY_LINUX=$(cd "$SCRIPT_DIR/.." && pwd)
REPO_ROOT=$(cd "$RECOVERY_LINUX/.." && pwd)
WORK="$RECOVERY_LINUX/work/live-build"
BSAFE_CLI_SRC="$REPO_ROOT/bsafe_recovery_linux"

# WSL drvfs (/mnt/c, /mnt/d, …) often breaks debootstrap (tar extract fails) and leaves a broken chroot;
# follow-up errors can look like env/apt-get noise. Build from ext4 via recovery-linux/build-live-iso.sh instead.
RECOVERY_LINUX_REAL=$(readlink -f "$RECOVERY_LINUX")
if [[ "$RECOVERY_LINUX_REAL" == /mnt/* ]]; then
  echo "ERROR: recovery-linux is on drvfs ($RECOVERY_LINUX_REAL). Do not run this script here." >&2
  echo "From the BSAFE repo root (any path), run:" >&2
  echo "  bash recovery-linux/build-live-iso.sh" >&2
  echo "That copies recovery-linux + bsafe_recovery_linux under /tmp and runs the ISO build there." >&2
  exit 1
fi

if [ "$(id -u)" -ne 0 ]; then
  echo "Run as root (live-build needs chroot): sudo $0" >&2
  exit 1
fi

if ! command -v lb >/dev/null 2>&1; then
  echo "Install live-build first, e.g.: apt install live-build xorriso isolinux" >&2
  exit 1
fi

if [ ! -f "$BSAFE_CLI_SRC/CMakeLists.txt" ]; then
  echo "ERROR: Linux recovery CLI not found at $BSAFE_CLI_SRC (need full BSAFE repo with bsafe_recovery_linux/)." >&2
  exit 1
fi

if ! command -v cmake >/dev/null 2>&1 || ! command -v g++ >/dev/null 2>&1; then
  echo "ERROR: This ISO embeds bsafe-recovery; install a C++17 toolchain on the build host:" >&2
  echo "  apt install -y build-essential cmake" >&2
  exit 1
fi

# shellcheck source=/dev/null
[ -f /etc/os-release ] && . /etc/os-release

if [ -n "${BSAFE_LIVE_DISTRIBUTION:-}" ]; then
  LIVE_DIST="$BSAFE_LIVE_DISTRIBUTION"
elif [ "${ID:-}" = "ubuntu" ]; then
  LIVE_DIST="${VERSION_CODENAME:-noble}"
else
  LIVE_DIST="bookworm"
fi

if [ "${ID:-}" = "ubuntu" ] && [ "$LIVE_DIST" = "bookworm" ]; then
  echo "Building Debian bookworm on Ubuntu often hits live-build bug #1041261 (Contents-amd64.gz 404)." >&2
  echo "Unset BSAFE_LIVE_DISTRIBUTION to build Ubuntu ${VERSION_CODENAME:-noble} instead, or install newer live-build from Debian (>= 1:20240810)." >&2
fi

LIVE_FAMILY=debian
if [ "$LIVE_DIST" = "bookworm" ] || [ "$LIVE_DIST" = "trixie" ] || [ "$LIVE_DIST" = "sid" ]; then
  LIVE_FAMILY=debian
else
  # Assume Ubuntu-style codename (noble, jammy, …)
  LIVE_FAMILY=ubuntu
fi

if [ "$LIVE_FAMILY" = "debian" ]; then
  if [ ! -f /usr/share/keyrings/debian-archive-keyring.gpg ]; then
    echo "Missing /usr/share/keyrings/debian-archive-keyring.gpg (debootstrap cannot verify Debian)." >&2
    echo "On Ubuntu/WSL when forcing Debian live:  apt install debian-archive-keyring" >&2
    exit 1
  fi
fi

# Default: wipe the workspace every run (predictable, slow). For day-to-day iteration set
#   BSAFE_LB_KEEP_WORK=1
# to reuse bootstrap/chroot/binary artifacts under work/live-build/ when live-build allows it.
#
# Downloaded .deb files live under work/live-build/cache/ (e.g. cache/packages.chroot). Wiping work
# deletes that pool unless you keep it elsewhere:
#   BSAFE_LB_APT_CACHE_DIR (default: /var/cache/bsafe-live-build) — symlink work/live-build/cache here
#   so apt reuses packages across full cleans. Disable with:  BSAFE_LB_APT_CACHE_DIR=none
if [ "${BSAFE_LB_KEEP_WORK:-0}" = "1" ]; then
  echo "== BSAFE: BSAFE_LB_KEEP_WORK=1 — reusing workspace $WORK (incremental lb build) =="
  mkdir -p "$WORK"
else
  rm -rf "$WORK"
  mkdir -p "$WORK"
fi
cd "$WORK"

LB_HELP="$(lb config --help 2>&1 || true)"

# Kernel cmdline for the live session (single shipped recovery image):
#   - default: BSAFE_LAPTOP_COMPAT=1 (nomodeset, tsc=unstable, hpet=disable, driver blacklists) for broad laptop USB boot
#   - default: BSAFE_LIVE_BOOT_VERBOSE=1 (noplymouth + systemd status on tty1; keep until HP boot is stable)
#   - BSAFE_LIVE_BOOT_VERBOSE=0: quiet splash + Plymouth (use after boot is sorted on target hardware)
#   - BSAFE_LAPTOP_COMPAT=0: drop noapic/nomodeset/laptop driver blacklists (QEMU/dev only)
#   - BSAFE_BOOT_THEME=1: legacy no-op
# Optional: BSAFE_BOOTAPPEND_EXTRA='acpi_osi=Linux' (extra tokens, one experiment at a time)
bsafe_bootappend_live() {
  local mid v
  if [ "${BSAFE_LIVE_BOOT_VERBOSE:-1}" = "1" ]; then
    # Diagnostics: no Plymouth; full kernel + systemd status on the console.
    mid="noplymouth loglevel=7 systemd.show_status=yes"
  else
    # Single-purpose recovery UI: Plymouth + quiet console (BSAFE_BOOT_THEME=1 is a legacy no-op alias).
    # vt.handoff=7 tells the kernel to silently allocate VT7 for Plymouth and
    # then hand it off to the display server without clearing the framebuffer.
    # Without it the splash bitmap is wiped during the VT1 -> VT7 switch and
    # the user sees a black gap between the spinner and the recovery UI even
    # when Plymouth quits with --retain-splash.
    # console=tty1 forces all kernel/systemd text to VT1; X owns VT7 alone so
    # no service log can clobber the splash plane during early userspace.
    # bgrt_disable stops Linux/Plymouth handoff gaps from reusing the OEM UEFI
    # boot logo (seen as a second Dell logo on some laptops).
    mid="quiet splash loglevel=1 rd.systemd.show_status=false systemd.show_status=no vt.handoff=7 console=tty1 bgrt_disable"
  fi
  # Default: no console=ttyS0 (that makes the VGA console idle in QEMU until X; use
  # BSAFE_LIVE_SERIAL_CONSOLE=1 for serial-only debugging).
  v="boot=live components ${mid} username=user hostname=bsafe-live"
  # Cap udev worker hangs during live-boot initramfs (HP USB boot). 25s per stuck worker;
  # boot continues after timeout instead of waiting for the kernel default (~180s).
  v="${v} rd.udev.event_timeout=25 udev.event_timeout=25"
  # Optional: make the default entry QEMU-friendly (simple KMS path).
  if [ "${BSAFE_SAFE_GRAPHICS_DEFAULT:-0}" = "1" ]; then
    v="${v} nomodeset"
  fi
  # HP Pavilion and similar: nomodeset avoids GPU hang; i8042.noloop helps touchpad.
  # tsc=unstable + hpet=disable avoid clocksource/TSC watchdog stalls (see README).
  # Do NOT default noapic: on many newer HP laptops it hangs at "Disabling IRQ #11".
  if [ "${BSAFE_LAPTOP_COMPAT:-1}" = "1" ]; then
    v="${v} nomodeset i8042.noloop modprobe.blacklist=ucsi_ccg modprobe.blacklist=i2c_nvidia_gpu"
    # Broken BIOS timers on HP Pavilion/EliteBook: kernel 6.x can hang or freeze
    # >60s at clocksource/TSC watchdog ("Switched to clocksource tsc/hpet").
    # tsc=unstable + hpet=disable avoid clocksource/TSC watchdog stalls; processor.max_cstate=1
    # limits deep C-states that can hang some HP firmware after timer init.
    v="${v} tsc=unstable hpet=disable processor.max_cstate=1"
    # HP USB sticks often enumerate after udev timeout; delay live-medium scan so initramfs
    # can find /live/filesystem.squashfs (avoids "Unable to find a medium containing a live file system").
    v="${v} live-media-delay=8 rootdelay=5"
    # NVMe APST/PCIe PM: reduces "timeout, completion polled" on HP internal SSDs.
    # Do NOT modprobe.blacklist=nvme here — that also blocks bsafe-deferred-storage.
    v="${v} nvme_core.default_ps_max_latency_us=0 pcie_aspm=off"
  fi
  if [ "${BSAFE_LIVE_SERIAL_CONSOLE:-0}" = "1" ]; then
    v="${v} console=ttyS0"
  fi
  if [ -n "${BSAFE_BOOTAPPEND_EXTRA:-}" ]; then
    v="${v} ${BSAFE_BOOTAPPEND_EXTRA}"
  fi
  printf '%s\n' "$v"
}
BSAFE_BOOTAPPEND_LIVE=$(bsafe_bootappend_live)
echo "== BSAFE: live kernel cmdline: $BSAFE_BOOTAPPEND_LIVE =="

# Audit W8.1: the EFI boot image hook (0800-bsafe-efibootimg.binary) needs
# the SAME kernel cmdline as the BIOS / isolinux path so a UEFI fallback
# does not silently boot a different kernel cmdline (different loglevel,
# missing vt.handoff=7 / console=tty1, etc., causing the splash gap and
# the audit's reported "boot diverges" symptom).
#
# Both producer (this script) and consumer (hooks/binary/0800-...) now
# read the canonical APPEND from a single artefact: config/bsafe-bootappend-live.txt.
# The hook treats absence of this file as a fatal build error rather than
# silently substituting a hardcoded fallback that drifts over time.
mkdir -p "$WORK/config"
printf '%s\n' "$BSAFE_BOOTAPPEND_LIVE" >"$WORK/config/bsafe-bootappend-live.txt"

if [ "$LIVE_FAMILY" = "ubuntu" ]; then
  echo "== BSAFE live target: Ubuntu $LIVE_DIST (matches host live-build; avoids bookworm Contents 404) =="
  LB_ARGS=(
    --distribution "$LIVE_DIST"
    --binary-images iso-hybrid
    # Ubuntu live-build appends -generic; "linux-generic" becomes linux-generic-generic.
    --linux-packages "linux"
    --memtest none
    --security false
    --archive-areas "main restricted universe multiverse"
    --bootappend-live "$BSAFE_BOOTAPPEND_LIVE"
  )
else
  echo "== BSAFE live target: Debian $LIVE_DIST =="
  LB_ARGS=(
    --distribution "$LIVE_DIST"
    --binary-images iso-hybrid
    --linux-packages "linux-image-amd64"
    --memtest none
    --security false
    --archive-areas "main contrib non-free non-free-firmware"
    --bootappend-live "$BSAFE_BOOTAPPEND_LIVE"
  )
fi

if printf '%s\n' "$LB_HELP" | grep -qF -- '--iso-volume'; then
  LB_ARGS+=(--iso-volume "BSAFE Recovery")
fi

# Never use --bootloader grub alone: it pulls grub-legacy (removed on Ubuntu 24.04+).
# Ubuntu noble+: default LB_SYSLINUX_THEME ubuntu-oneiric pulls gfxboot-theme-ubuntu and
# syslinux-themes-ubuntu-oneiric (removed from the archive). We override theme to live-build
# (see bsafe_fix_ubuntu_syslinux_theme) and keep syslinux in the image so isolinux/ exists.
if printf '%s\n' "$LB_HELP" | grep -qF -- '--bootloaders'; then
  LB_ARGS+=(--bootloaders syslinux,grub-efi,grub-pc)
fi
if printf '%s\n' "$LB_HELP" | grep -qF -- '--updates'; then
  LB_ARGS+=(--updates true)
fi
if printf '%s\n' "$LB_HELP" | grep -qF -- '--cache-packages'; then
  LB_ARGS+=(--cache-packages true)
fi
if printf '%s\n' "$LB_HELP" | grep -qF -- '--cache'; then
  LB_ARGS+=(--cache true)
fi
# Cache the chroot tree too (optional; large on disk) so incremental rebuilds skip less work.
if printf '%s\n' "$LB_HELP" | grep -qF -- '--cache-stages'; then
  if [ "${BSAFE_LB_CACHE_STAGES:-}" != "" ]; then
    LB_ARGS+=(--cache-stages "$BSAFE_LB_CACHE_STAGES")
  fi
fi
if printf '%s\n' "$LB_HELP" | grep -qF -- '--debootstrap-options'; then
  LB_ARGS+=(--debootstrap-options "--variant=minbase --include=ca-certificates,openssl")
elif printf '%s\n' "$LB_HELP" | grep -qF -- '--bootstrap-flavour'; then
  LB_ARGS+=(--bootstrap-flavour minimal)
fi

if [ "$LIVE_FAMILY" = "debian" ]; then
  if printf '%s\n' "$LB_HELP" | grep -qF -- '--mode'; then
    LB_ARGS+=(--mode debian)
  fi
  if printf '%s\n' "$LB_HELP" | grep -qF -- '--parent-mirror-bootstrap'; then
    LB_ARGS+=(
      --parent-mirror-bootstrap http://deb.debian.org/debian/
      --parent-mirror-chroot http://deb.debian.org/debian/
      --parent-mirror-chroot-security http://security.debian.org/debian-security/
      --parent-mirror-binary http://deb.debian.org/debian/
      --parent-mirror-binary-security http://security.debian.org/debian-security/
    )
  fi
else
  if printf '%s\n' "$LB_HELP" | grep -qF -- '--mode'; then
    LB_ARGS+=(--mode ubuntu)
  fi
fi

# Ubuntu live-build ships /etc/live/build.conf defaults that still pull syslinux + gfxboot-theme-ubuntu
# (removed from noble). --ignore-system-defaults stops that when generating config.
LB_CONFIG_PREFIX=()
if [ "$LIVE_FAMILY" = "ubuntu" ] && printf '%s\n' "$LB_HELP" | grep -qF -- '--ignore-system-defaults'; then
  LB_CONFIG_PREFIX=(--ignore-system-defaults)
fi

lb config "${LB_CONFIG_PREFIX[@]}" "${LB_ARGS[@]}"

# Hard override: Ubuntu's lb often omits --bootloaders from --help, so lb config never sets ours.
# Host defaults can also list syslinux twice. Strip every LB_BOOTLOADERS= line, then set once.
bsafe_fix_bootloaders_no_legacy() {
  local c="$WORK/config/common"
  mkdir -p "$WORK/config"
  [[ -f "$c" ]] || touch "$c"
  local bl note tmp
  if [ "$LIVE_FAMILY" = "ubuntu" ]; then
    bl="syslinux grub-efi grub-pc"
    note="# BSAFE: Ubuntu — syslinux + GRUB; theme overridden to live-build (no gfxboot / oneiric metapackages)."
  else
    bl="syslinux grub-efi grub-pc"
    note="# BSAFE: Debian — syslinux + GRUB2; grub-legacy not used."
  fi
  tmp=$(mktemp)
  grep -v '^LB_BOOTLOADERS=' "$c" >"$tmp" || true
  mv -f "$tmp" "$c"
  printf '%s\nLB_BOOTLOADERS="%s"\n' "$note" "$bl" >>"$c"
}
bsafe_fix_bootloaders_no_legacy

# Stock lb_binary_grub2 always adds per-kernel "(fail-safe mode)" menu entries unless patched;
# LB_BOOTAPPEND_FAILSAFE=none only suppressed the first fail-safe block. See patch_lb_binary_grub2_nofailsafe.py.
bsafe_set_lb_bootappend_failsafe_none() {
  local f="$WORK/config/source"
  mkdir -p "$WORK/config"
  touch "$f"
  local tmp
  tmp=$(mktemp)
  grep -vE '^LB_BOOTAPPEND_FAILSAFE=' "$f" >"$tmp" || true
  mv -f "$tmp" "$f"
  printf '\n# BSAFE: no fail-safe GRUB entries (paired with host lb_binary_grub2 patch).\nLB_BOOTAPPEND_FAILSAFE="none"\n' >>"$f"
  sed -i 's/\r$//' "$f" || true
}
bsafe_set_lb_bootappend_failsafe_none

# Ubuntu mode defaults LB_INITRAMFS to casper, so lb_binary_linux-image puts vmlinuz under
# binary/casper/. Stock isolinux live.cfg.in handling in lb_binary_syslinux only moves
# binary/live/vmlinuz-*, so we force live-boot layout to match our live-boot packages and theme.
# With ubuntu + live-boot, live-build defaults LB_INITSYSTEM to upstart, which pulls the removed
# live-config-upstart package on noble; force systemd to match live-config-systemd in the image.
# Strip LB_* lines from config/* and set all three in config/source (sourced last).
bsafe_fix_ubuntu_syslinux_theme() {
  if [ "$LIVE_FAMILY" != "ubuntu" ]; then
    return 0
  fi
  mkdir -p "$WORK/config"
  local f tmp
  while IFS= read -r f; do
    grep -qE '^(LB_SYSLINUX_THEME|LB_INITRAMFS|LB_INITSYSTEM|GENISOIMAGE_OPTIONS_EXTRA|ISOHYBRID_OPTIONS)=' "$f" || continue
    tmp=$(mktemp)
    grep -vE '^(LB_SYSLINUX_THEME|LB_INITRAMFS|LB_INITSYSTEM|GENISOIMAGE_OPTIONS_EXTRA|ISOHYBRID_OPTIONS)=' "$f" >"$tmp"
    mv -f "$tmp" "$f"
  done < <(find "$WORK/config" -maxdepth 1 -type f 2>/dev/null)
  touch "$WORK/config/source"
  tmp=$(mktemp)
  grep -vE '^(LB_SYSLINUX_THEME|LB_INITRAMFS|LB_INITSYSTEM|GENISOIMAGE_OPTIONS_EXTRA|ISOHYBRID_OPTIONS)=' "$WORK/config/source" >"$tmp" || true
  mv -f "$tmp" "$WORK/config/source"
  printf '\n# BSAFE: noble: live-boot + systemd + binary/live kernels (not casper/upstart).\nLB_SYSLINUX_THEME="live-build"\nLB_INITRAMFS="live-boot"\nLB_INITSYSTEM="systemd"\n' >>"$WORK/config/source"
  # If a prior run used casper, wrong init stack, or stale ISO/hook stages, force rebuild.
  rm -f "$WORK/.build/binary_linux-image" "$WORK/.build/binary_syslinux" "$WORK/.build/chroot_live-packages" \
    "$WORK/.build/binary_hooks" "$WORK/.build/binary_iso" 2>/dev/null || true
}
bsafe_fix_ubuntu_syslinux_theme

# UEFI El Torito + isohybrid -u for GPT USB (0800-bsafe-efibootimg.binary). Both Ubuntu and Debian.
bsafe_set_uefi_hybrid_opts() {
  mkdir -p "$WORK/config"
  local f tmp
  while IFS= read -r f; do
    grep -qE '^(GENISOIMAGE_OPTIONS_EXTRA|ISOHYBRID_OPTIONS)=' "$f" || continue
    tmp=$(mktemp)
    grep -vE '^(GENISOIMAGE_OPTIONS_EXTRA|ISOHYBRID_OPTIONS)=' "$f" >"$tmp"
    mv -f "$tmp" "$f"
  done < <(find "$WORK/config" -maxdepth 1 -type f 2>/dev/null)
  touch "$WORK/config/source"
  tmp=$(mktemp)
  grep -vE '^(GENISOIMAGE_OPTIONS_EXTRA|ISOHYBRID_OPTIONS)=' "$WORK/config/source" >"$tmp" || true
  mv -f "$tmp" "$WORK/config/source"
  printf '\n# BSAFE: UEFI hybrid (Rufus / bare UEFI) alongside isolinux.\nGENISOIMAGE_OPTIONS_EXTRA="-eltorito-alt-boot -e boot/efiboot.img -no-emul-boot -boot-load-size 4"\nISOHYBRID_OPTIONS="-u"\n' >>"$WORK/config/source"
  rm -f "$WORK/.build/binary_hooks" "$WORK/.build/binary_iso" 2>/dev/null || true
}
bsafe_set_uefi_hybrid_opts

# Ubuntu 24.04+: stock /usr/share/live/build/bootloaders/isolinux symlinks point at
# /usr/lib/syslinux/{isolinux.bin,vesamenu.c32}, but Noble uses /usr/lib/ISOLINUX/isolinux.bin and
# modules under /usr/lib/syslinux/modules/bios/. cp -aL inside the chroot then fails. Seeding
# config/bootloaders/isolinux with real files makes lb_binary_syslinux use that tree first.
bsafe_seed_ubuntu_isolinux_bootloader() {
  if [ "$LIVE_FAMILY" != "ubuntu" ]; then
    return 0
  fi
  local src="/usr/share/live/build/bootloaders/isolinux"
  local iso vesadir f
  if [ -f /usr/lib/ISOLINUX/isolinux.bin ]; then
    iso="/usr/lib/ISOLINUX/isolinux.bin"
  elif [ -f /usr/lib/syslinux/isolinux.bin ]; then
    iso="/usr/lib/syslinux/isolinux.bin"
  else
    echo "ERROR: isolinux.bin not found on build host (install isolinux / syslinux-common)." >&2
    exit 1
  fi
  if [ -d /usr/lib/syslinux/modules/bios ] && compgen -G "/usr/lib/syslinux/modules/bios/*.c32" >/dev/null; then
    vesadir="/usr/lib/syslinux/modules/bios"
  elif [ -f /usr/lib/syslinux/vesamenu.c32 ]; then
    vesadir="/usr/lib/syslinux"
  else
    echo "ERROR: vesamenu.c32 / bios modules not found on build host (install syslinux-common)." >&2
    exit 1
  fi
  mkdir -p "$WORK/config/bootloaders/isolinux"
  for f in install.cfg isolinux.cfg live.cfg.in menu.cfg splash.svg.in stdmenu.cfg; do
    [ -f "$src/$f" ] && cp -a "$src/$f" "$WORK/config/bootloaders/isolinux/"
  done
  cp -f "$iso" "$WORK/config/bootloaders/isolinux/isolinux.bin"
  cp -a "$vesadir"/*.c32 "$WORK/config/bootloaders/isolinux/"
  echo "== BSAFE: seeded config/bootloaders/isolinux from host ($iso + $vesadir/*.c32) =="
}
bsafe_seed_ubuntu_isolinux_bootloader

# BSAFE isolinux/vesamenu + UEFI GRUB splash: full raster from splash.svg (not Ubuntu menu colors / banner-only).
bsafe_finish_bootloader_graphics() {
  local id svg tmp svgdir
  id="$WORK/config/bootloaders/isolinux"
  svg="$SCRIPT_DIR/includes/usr/share/bsafe-recovery/splash.svg"
  svgdir="$(dirname "$svg")"
  mkdir -p "$id"
  rm -f "$WORK/config/bsafe-efiboot-splash.png" "$id/splash.png"
  # splash.svg uses xlink:href="bsafe-banner-dark.png"; stage branding PNG beside it so rsvg-convert resolves it.
  if [ ! -f "$svgdir/bsafe-banner-dark.png" ]; then
    for _src in \
      "$REPO_ROOT/licensing-php/public/images/banner-main.png" \
      "$RECOVERY_LINUX/assets/branding/bsafe-banner-dark.png" \
      "$RECOVERY_LINUX/assets/branding/banner-main.png"; do
      if [ -f "$_src" ]; then
        cp -f "$_src" "$svgdir/bsafe-banner-dark.png"
        break
      fi
    done
  fi
  if [ -f "$SCRIPT_DIR/bootloaders/isolinux/stdmenu.cfg" ]; then
    cp -f "$SCRIPT_DIR/bootloaders/isolinux/stdmenu.cfg" "$id/stdmenu.cfg"
  fi
  if command -v rsvg-convert >/dev/null 2>&1 && [ -f "$svg" ]; then
    if ( cd "$(dirname "$svg")" && rsvg-convert -w 1920 -h 1080 -o "$id/splash.png" "$(basename "$svg")" ); then
      cp -f "$id/splash.png" "$WORK/config/bsafe-efiboot-splash.png"
      echo "== BSAFE: bootloader splash from splash.svg (isolinux + efiboot.img) =="
    else
      echo "WARNING: rsvg-convert splash.svg failed for bootloader (install librsvg2-bin)." >&2
    fi
  fi
  if [ ! -f "$id/splash.png" ] && [ -n "${BANNER_SRC:-}" ] && [ -f "$BANNER_SRC" ]; then
    cp -f "$BANNER_SRC" "$id/splash.png"
    cp -f "$BANNER_SRC" "$WORK/config/bsafe-efiboot-splash.png"
    echo "== BSAFE: bootloader splash from banner-main.png (fallback) =="
  fi
  if [ -f "$id/splash.png" ] && [ -f "$id/menu.cfg" ]; then
    if ! grep -qiE '^[[:space:]]*menu[[:space:]]+background' "$id/menu.cfg"; then
      tmp=$(mktemp)
      if awk 'BEGIN{ins=0} tolower($0) ~ /^include[[:space:]]+stdmenu\.cfg/ && !ins {print; print "MENU BACKGROUND splash.png"; ins=1; next} {print}' "$id/menu.cfg" >"$tmp" 2>/dev/null && [ -s "$tmp" ]; then
        mv -f "$tmp" "$id/menu.cfg"
      else
        rm -f "$tmp"
        tmp=$(mktemp)
        { printf '%s\n' 'MENU BACKGROUND splash.png'; cat "$id/menu.cfg"; } >"$tmp" && mv -f "$tmp" "$id/menu.cfg"
      fi
    fi
  fi
  if [ -f "$id/menu.cfg" ]; then
    sed -i -E 's/^[Mm][Ee][Nn][Uu][[:space:]]+[Tt][Ii][Tt][Ll][Ee].*/MENU TITLE BSAFE Recovery/' "$id/menu.cfg" || true
  fi
  if [ -f "$id/live.cfg.in" ]; then
    sed -i 's/Debian GNU\/Linux/BSAFE Recovery/g; s/Ubuntu/BSAFE Recovery/g' "$id/live.cfg.in" || true
    # LB_BOOTAPPEND_FAILSAFE="none" can leak as a literal trailing token in syslinux failsafe lines.
    sed -i -E 's/(^[[:space:]]*append[[:space:]].*)[[:space:]]+none([[:space:]]*)$/\1\2/' "$id/live.cfg.in" || true
  fi
  # BIOS isolinux: TIMEOUT in 0.1s units. TIMEOUT 1 + PROMPT 0 + MENU HIDDEN = no menu paint, instant boot.
  if [ -f "$id/isolinux.cfg" ]; then
    if grep -qE '^[[:space:]]*TIMEOUT[[:space:]]' "$id/isolinux.cfg"; then
      sed -i -E 's/^([[:space:]]*)TIMEOUT[[:space:]]+[0-9]+/\1TIMEOUT 1/' "$id/isolinux.cfg" || true
    else
      printf '\nTIMEOUT 1\n' >>"$id/isolinux.cfg"
    fi
    if grep -qE '^[[:space:]]*PROMPT[[:space:]]' "$id/isolinux.cfg"; then
      sed -i -E 's/^([[:space:]]*)PROMPT[[:space:]]+[0-9]+/\1PROMPT 0/' "$id/isolinux.cfg" || true
    else
      printf 'PROMPT 0\n' >>"$id/isolinux.cfg"
    fi
  fi
  for _menucfg in "$id/menu.cfg" "$id/stdmenu.cfg"; do
    [ -f "$_menucfg" ] || continue
    if ! grep -qiE '^[[:space:]]*MENU[[:space:]]+HIDDEN' "$_menucfg"; then
      printf '\n# BSAFE: suppress the syslinux menu entirely; TIMEOUT 1 auto-boots default.\nMENU HIDDEN\n' >>"$_menucfg"
    fi
  done
}

# If a previous BSAFE run replaced lb_binary_syslinux with a stub, restore the original once.
bsafe_restore_stale_lb_binary_syslinux_host() {
  local f="/usr/lib/live/build/lb_binary_syslinux"
  [ -f "${f}.bsafe-orig" ] || return 0
  [ -f "$f" ] || return 0
  if grep -q 'BSAFE: skipping lb_binary_syslinux' "$f" 2>/dev/null; then
    echo "== BSAFE: restoring $f from ${f}.bsafe-orig (removing old skip stub) ==" >&2
    mv -f "${f}.bsafe-orig" "$f"
  fi
}

# Ubuntu live + live-build theme: skip gfxboot tar and bootlogo cpio when files are absent (noble).
# Restore host script on script exit so apt's live-build is not left modified.
bsafe_restore_lb_binary_syslinux_noble() {
  local x=/usr/lib/live/build/lb_binary_syslinux
  trap - EXIT INT HUP TERM 2>/dev/null || true
  if [ -f "${x}.bsafe-noble-orig" ]; then
    cp -a "${x}.bsafe-noble-orig" "$x" 2>/dev/null || true
  fi
}

# Restore all /usr/lib/live/build host tweaks (called once from EXIT trap).
bsafe_restore_all_lb_host_patches() {
  trap - EXIT INT HUP TERM 2>/dev/null || true
  local x
  x=/usr/lib/live/build/lb_binary_syslinux
  if [ -f "${x}.bsafe-noble-orig" ]; then
    cp -a "${x}.bsafe-noble-orig" "$x" 2>/dev/null || true
  fi
  x=/usr/lib/live/build/lb_binary_grub2
  if [ -f "${x}.bsafe-grub2-orig" ]; then
    cp -a "${x}.bsafe-grub2-orig" "$x" 2>/dev/null || true
  fi
}

bsafe_apply_lb_binary_grub2_nofailsafe_patch() {
  if ! command -v python3 >/dev/null 2>&1; then
    echo "ERROR: python3 required for ISO build (apt install python3)." >&2
    exit 1
  fi
  local LBG2=/usr/lib/live/build/lb_binary_grub2
  local PATCH="$SCRIPT_DIR/patch_lb_binary_grub2_nofailsafe.py"
  if [ ! -f "$PATCH" ]; then
    echo "ERROR: missing $PATCH" >&2
    exit 1
  fi
  if [ ! -f "$LBG2" ]; then
    echo "ERROR: $LBG2 not found (install live-build)" >&2
    exit 1
  fi
  if [ ! -f "${LBG2}.bsafe-grub2-orig" ]; then
    cp -a "$LBG2" "${LBG2}.bsafe-grub2-orig"
    echo "== BSAFE: saved ${LBG2}.bsafe-grub2-orig (delete after: apt upgrade live-build) =="
  fi
  cp -a "${LBG2}.bsafe-grub2-orig" "$LBG2"
  python3 "$PATCH" "$LBG2" || {
    echo "ERROR: patch_lb_binary_grub2_nofailsafe.py failed (live-build version mismatch?)" >&2
    exit 1
  }
  trap 'bsafe_restore_all_lb_host_patches' EXIT INT HUP TERM
}

bsafe_apply_lb_binary_syslinux_noble_patch() {
  if [ "$LIVE_FAMILY" != "ubuntu" ]; then
    return 0
  fi
  if ! command -v python3 >/dev/null 2>&1; then
    echo "ERROR: python3 required for Ubuntu ISO build (apt install python3)." >&2
    exit 1
  fi
  local LBBS=/usr/lib/live/build/lb_binary_syslinux
  local PATCH="$SCRIPT_DIR/patch_lb_binary_syslinux_noble.py"
  if [ ! -f "$PATCH" ]; then
    echo "ERROR: missing $PATCH" >&2
    exit 1
  fi
  if [ ! -f "$LBBS" ]; then
    echo "ERROR: $LBBS not found (install live-build)" >&2
    exit 1
  fi
  if [ ! -f "${LBBS}.bsafe-noble-orig" ]; then
    cp -a "$LBBS" "${LBBS}.bsafe-noble-orig"
    echo "== BSAFE: saved ${LBBS}.bsafe-noble-orig (delete after: apt upgrade live-build) =="
  fi
  cp -a "${LBBS}.bsafe-noble-orig" "$LBBS"
  python3 "$PATCH" "$LBBS" || {
    echo "ERROR: patch_lb_binary_syslinux_noble.py failed (live-build version mismatch?)" >&2
    exit 1
  }
  trap 'bsafe_restore_all_lb_host_patches' EXIT INT HUP TERM
}

mkdir -p config/package-lists
if [ "$LIVE_FAMILY" = "ubuntu" ]; then
  cat > config/package-lists/bsafe.list.chroot << 'PKGS'
# Kernel + live (user account + autologin for menu)
live-boot
live-config-systemd
live-config
systemd-sysv
sudo
user-setup
ca-certificates
openssl

# Firmware (Ubuntu metapackage)
linux-firmware

# Session bus for Epiphany / Chromium (dbus-user-session + logind under LightDM)
dbus-user-session
dbus-x11

# Network
iwd
iw
rfkill
openssh-client
curl
wget
iproute2
isc-dhcp-client
ifupdown
resolvconf
nftables
# live-boot init writes /etc/network/interfaces; without ifupdown, /etc/network may be missing and /init aborts.
cifs-utils

# Storage / disks
fdisk
parted
gdisk
dosfstools
e2fsprogs
exfatprogs
xfsprogs
btrfs-progs
hfsprogs
# NTFS: ntfs-3g (ntfsfix, mount.ntfs-3g, solid read/write via FUSE). linux-image-amd64 also ships the
# ntfs3 kernel driver; use mount -t ntfs3 for the in-kernel path when you want it. fuse3 is explicit
# so FUSE stacks are clearly present on the live system.
ntfs-3g
fuse3
cryptsetup-bin
nvme-cli
smartmontools
rsync
usbutils
pciutils
# Audit W8.4: mdadm + lvm2 so the recovery image actually recognises
# RAID arrays and LVM volume groups on a customer's disks. Without
# them the kernel saw the underlying drives but the recovery UI
# reported "no eligible volumes" for any Linux fileserver / NAS that
# used md/LVM, even though the data was perfectly recoverable.
mdadm
lvm2

# live-build syslinux theme "live-build" uses rsvg in the chroot
librsvg2-bin

# isohybrid for iso-hybrid lives in syslinux-utils on Ubuntu (not in syslinux alone)
syslinux-utils

# grub-mkstandalone for UEFI efiboot.img (0800-bsafe-efibootimg.binary)
grub-common
grub-efi-amd64-bin

# dconf update in chroot hook (Epiphany default-browser prompt off)
dconf-cli

# UI (text recovery shell; fbi optional for local use)
dialog
fbi
kbd
fonts-dejavu-core

# Graphical recovery web UI (Python server on 127.0.0.1:8765 + kiosk browser via LightDM autologin)
python3
polkitd
xserver-xorg-core
# All generic X input drivers (libinput, evdev, wacom, legacy synaptics path where packaged).
xserver-xorg-input-all
libinput-tools
evtest
# modesetting: KMS path for most Intel/AMD laptops (vesa/fbdev alone often yield a dead X session)
xserver-xorg-video-modesetting
xserver-xorg-video-vesa
xserver-xorg-video-fbdev
openbox
lightdm
lightdm-gtk-greeter
accountsservice
wmctrl
x11-utils
xterm
x11-apps
scrot
feh
plymouth
# Compositor: rounded window corners so kiosk windows match polished WinPE-style chrome.
picom
# Kiosk shell: bsafe-kiosk-shell (Python + GTK3 + WebKit2GTK) renders the recovery web
# UI in a 1040x620 centered window with no URL bar / toolbar / dev-tools and no F11
# escape, exactly like the WinPE BSAFE Recovery WPF window. WebKit2GTK is already on
# the image (epiphany-browser pulls it in); python3-gi + gir1.2-webkit2-4.1 are the
# only extras needed to drive it from Python. Chromium / Epiphany remain as fallbacks
# for systems where the kiosk shell fails to start.
python3-gi
gir1.2-webkit2-4.1
gir1.2-gtk-3.0
# Ubuntu noble+: "chromium" / "chromium-browser" are often snap-only stubs (no snapd on this live image).
# Epiphany from .deb is the secondary fallback; 9999-bsafe.chroot purges snap stub packages on Ubuntu.
chromium
epiphany-browser
gnome-keyring
# Do not install "firefox" on Ubuntu live: noble+ default is a snap/transitional package that
# often breaks under autologin X (snapd/session requirements). Epiphany is the supported kiosk browser.
# For Gecko, add Mozilla's deb repo in a forked package list or test with CHROMIUM_EXTRA_FLAGS.

less
nano
PKGS
else
  cat > config/package-lists/bsafe.list.chroot << 'PKGS'
# Kernel + live (user account + autologin for menu)
live-boot
live-config-systemd
live-config
systemd-sysv
sudo
user-setup
ca-certificates
openssl

# Firmware (Wi-Fi / GPU / NIC blobs; large but effective)
firmware-linux-free
firmware-linux

# Session bus for Epiphany / Chromium (dbus-user-session + logind under LightDM)
dbus-user-session
dbus-x11

# Network
iwd
iw
rfkill
openssh-client
curl
wget
iproute2
isc-dhcp-client
ifupdown
resolvconf
nftables
# live-boot init writes /etc/network/interfaces; without ifupdown, /etc/network may be missing and /init aborts.
cifs-utils

# Storage / disks
fdisk
parted
gdisk
dosfstools
e2fsprogs
exfatprogs
xfsprogs
btrfs-progs
hfsprogs
# NTFS: ntfs-3g (ntfsfix, mount.ntfs-3g, solid read/write via FUSE). linux-image-amd64 also ships the
# ntfs3 kernel driver; use mount -t ntfs3 for the in-kernel path when you want it. fuse3 is explicit
# so FUSE stacks are clearly present on the live system.
ntfs-3g
fuse3
cryptsetup-bin
nvme-cli
smartmontools
rsync
usbutils
pciutils
# Audit W8.4: mdadm + lvm2 so the recovery image actually recognises
# RAID arrays and LVM volume groups on a customer's disks. Without
# them the kernel saw the underlying drives but the recovery UI
# reported "no eligible volumes" for any Linux fileserver / NAS that
# used md/LVM, even though the data was perfectly recoverable.
mdadm
lvm2

# isohybrid for iso-hybrid (package split safety on newer distros)
syslinux-utils

# grub-mkstandalone for UEFI efiboot.img (0800-bsafe-efibootimg.binary)
grub-common
grub-efi-amd64-bin

# Splash SVG -> PNG in chroot hook (matches Ubuntu theme rsvg use)
librsvg2-bin

# dconf update in chroot hook (Epiphany default-browser prompt off)
dconf-cli

# UI (text recovery shell; fbi optional for local use)
dialog
fbi
kbd
fonts-dejavu-core

# Graphical recovery web UI (Python server on 127.0.0.1:8765 + kiosk browser via LightDM autologin)
python3
polkitd
xserver-xorg-core
# All generic X input drivers (libinput, evdev, wacom, legacy synaptics path where packaged).
xserver-xorg-input-all
libinput-tools
evtest
xserver-xorg-video-modesetting
xserver-xorg-video-vesa
xserver-xorg-video-fbdev
openbox
lightdm
lightdm-gtk-greeter
accountsservice
wmctrl
x11-utils
xterm
x11-apps
scrot
feh
plymouth
picom
# Kiosk shell: bsafe-kiosk-shell (Python + GTK3 + WebKit2GTK) renders the recovery web
# UI in a 1040x620 centered window with no URL bar / toolbar / dev-tools and no F11
# escape, exactly like the WinPE BSAFE Recovery WPF window. WebKit2GTK is already on
# the image (epiphany-browser pulls it in); python3-gi + gir1.2-webkit2-4.1 are the
# only extras needed to drive it from Python.
python3-gi
gir1.2-webkit2-4.1
gir1.2-gtk-3.0
# Real .deb Chromium on Debian; Epiphany is the reliable fallback when Chromium is absent or misbehaves.
chromium
firefox-esr
epiphany-browser
gnome-keyring

less
nano
PKGS
fi

# Binary-stage packages: genisoimage/syslinux/isohybrid in the chroot for lb_binary_iso / lb_binary_syslinux.
cat > config/package-lists/bsafe.list.binary << 'BINPKGS'
isolinux
syslinux-common
syslinux
syslinux-utils
BINPKGS

mkdir -p config/includes.chroot_after_packages
rsync -a "$SCRIPT_DIR/includes/" config/includes.chroot_after_packages/
chmod 0755 config/includes.chroot_after_packages/usr/local/sbin/bsafe-diag 2>/dev/null || true
chmod 0755 config/includes.chroot_after_packages/etc/initramfs-tools/hooks/bsafe-live-rootfs 2>/dev/null || true
# live-build invokes `rsvg`; noble only provides rsvg-convert (see includes/usr/bin/rsvg shim).
chmod 0755 config/includes.chroot_after_packages/usr/bin/rsvg 2>/dev/null || true

WEBUI_SRC="$RECOVERY_LINUX/recovery-webui"
if [ ! -f "$WEBUI_SRC/server.py" ] || [ ! -d "$WEBUI_SRC/static" ]; then
  echo "ERROR: recovery web UI missing at $WEBUI_SRC (need server.py and static/)." >&2
  exit 1
fi
mkdir -p config/includes.chroot_after_packages/opt/bsafe-recovery-web
cp -a "$WEBUI_SRC/server.py" config/includes.chroot_after_packages/opt/bsafe-recovery-web/
cp -a "$WEBUI_SRC/static" config/includes.chroot_after_packages/opt/bsafe-recovery-web/
chmod 0755 config/includes.chroot_after_packages/opt/bsafe-recovery-web/server.py

# Brand PNGs: splash.svg (rsvg-convert) reads from /usr/share/bsafe-recovery/; web UI uses /static/branding/.
# Must run after copying recovery-webui/static so this directory is not wiped.
# Preferred source: licensing-php/public/images/ (canonical, high-quality RGBA PNGs).
# Fallback: recovery-linux/assets/branding/ (checked-in copies synced from licensing-php).
_bsafe_dest=config/includes.chroot_after_packages/usr/share/bsafe-recovery
_webui_dest=config/includes.chroot_after_packages/opt/bsafe-recovery-web/static/branding
mkdir -p "$_bsafe_dest" "$_webui_dest"
bsafe_stage_branding_png() {
  local src="$1" name="$2"
  cp -f "$src" "$_bsafe_dest/$name"
  cp -f "$src" "$_webui_dest/$name"
}
# licensing-php/public/images/ is the canonical source (RGBA PNGs with alpha).
# recovery-linux/assets/branding/ holds checked-in copies synced from there.
_lp="$REPO_ROOT/licensing-php/public/images"
_ab="$RECOVERY_LINUX/assets/branding"
# banner (shield + wordmark + slogan)
for _src in "$_lp/banner-main.png" "$_ab/bsafe-banner-dark.png" "$_ab/banner-main.png"; do
  if [ -f "$_src" ]; then
    bsafe_stage_branding_png "$_src" bsafe-banner-dark.png
    bsafe_stage_branding_png "$_src" banner-main.png
    echo "== BSAFE: branding banner from $_src =="
    break
  fi
done
# shield icon (512x512 preferred)
for _src in "$_lp/og-banner.png" "$_lp/android-chrome-512x512.png" "$_ab/bsafe-shield.png"; do
  if [ -f "$_src" ]; then
    bsafe_stage_branding_png "$_src" bsafe-shield.png
    echo "== BSAFE: branding shield from $_src =="
    break
  fi
done

echo "== Building bsafe-recovery (Release) for live image =="
BSAFE_CMAKE_BUILD="$WORK/bsafe-recovery-cmake-build"
if [ "${BSAFE_LB_KEEP_WORK:-0}" != "1" ]; then
  rm -rf "$BSAFE_CMAKE_BUILD"
fi
cmake -S "$BSAFE_CLI_SRC" -B "$BSAFE_CMAKE_BUILD" -DCMAKE_BUILD_TYPE=Release -DBSAFE_VERSION_STR="${BSAFE_VERSION_OVERRIDE:-0.1.0.0}"
cmake --build "$BSAFE_CMAKE_BUILD" --parallel "$(nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)"
mkdir -p config/includes.chroot_after_packages/usr/bin
if [ ! -x "$BSAFE_CMAKE_BUILD/bsafe-recovery" ]; then
  echo "ERROR: CMake did not produce $BSAFE_CMAKE_BUILD/bsafe-recovery (build failed or wrong generator output path)." >&2
  exit 1
fi
install -m0755 "$BSAFE_CMAKE_BUILD/bsafe-recovery" config/includes.chroot_after_packages/usr/bin/bsafe-recovery
strip config/includes.chroot_after_packages/usr/bin/bsafe-recovery 2>/dev/null || true
STAGED_BIN="config/includes.chroot_after_packages/usr/bin/bsafe-recovery"
if [ ! -x "$STAGED_BIN" ]; then
  echo "ERROR: Staged $PWD/$STAGED_BIN is missing or not executable." >&2
  exit 1
fi
if command -v file >/dev/null 2>&1; then
  if ! file "$STAGED_BIN" | grep -qi ELF; then
    echo "ERROR: $STAGED_BIN is not an ELF binary: $(file "$STAGED_BIN")" >&2
    exit 1
  fi
fi
echo "== BSAFE: staged $(readlink -f "$STAGED_BIN") ($(wc -c < "$STAGED_BIN") bytes) =="

# Encrypted repos need OpenSSL-linked bsafe-recovery (CMake find_package OpenSSL on the build host).
if [ "${BSAFE_ISO_REQUIRE_OPENSSL:-1}" != "0" ]; then
  if command -v ldd >/dev/null 2>&1 && ldd "$STAGED_BIN" 2>/dev/null | grep -q 'not a dynamic executable'; then
    :
  elif command -v ldd >/dev/null 2>&1 && ! ldd "$STAGED_BIN" 2>/dev/null | grep -qE 'libcrypto\.so|libssl\.so'; then
    echo "ERROR: bsafe-recovery is not dynamically linked to OpenSSL (no libcrypto in ldd output)." >&2
    echo "  Install libssl-dev (Debian/Ubuntu) on this build host and rebuild, or set BSAFE_ISO_REQUIRE_OPENSSL=0 to override (not recommended for shipping ISOs)." >&2
    exit 1
  fi
fi

# live-build only runs config/hooks/*.chroot (flat; see lb_chroot_hooks). Subdirs like hooks/normal/ are ignored.
mkdir -p config/hooks
install -m0755 "$SCRIPT_DIR/hooks/normal/9999-bsafe.chroot" config/hooks/9999-bsafe.chroot
# CRLF in hook shebangs makes Linux report "not found" (interpreter /bin/sh\r). Strip after copy from Windows trees.
sed -i 's/\r$//' config/hooks/9999-bsafe.chroot

mkdir -p config/hooks
install -m0755 "$SCRIPT_DIR/hooks/binary/0800-bsafe-efibootimg.binary" config/hooks/0800-bsafe-efibootimg.binary
sed -i 's/\r$//' config/hooks/0800-bsafe-efibootimg.binary

# GRUB on the ISO filesystem (not only the slim efiboot.img from 0800): drop failsafe / safe graphics, instant boot.
mkdir -p config/hooks
install -m0755 "$SCRIPT_DIR/hooks/binary/0810-bsafe-grub-menu.binary" config/hooks/0810-bsafe-grub-menu.binary
sed -i 's/\r$//' config/hooks/0810-bsafe-grub-menu.binary
install -m0755 "$SCRIPT_DIR/hooks/binary/0820-bsafe-sync-initrd.binary" config/hooks/0820-bsafe-sync-initrd.binary
sed -i 's/\r$//' config/hooks/0820-bsafe-sync-initrd.binary

BANNER_SRC=""
for candidate in \
  "$REPO_ROOT/licensing-php/public/images/banner-main.png" \
  "$RECOVERY_LINUX/assets/branding/banner-main.png" \
  "$RECOVERY_LINUX/assets/banner-main.png" \
  "$REPO_ROOT/bsafe_ui/Assets/banner-main.png"; do
  if [ -f "$candidate" ]; then
    BANNER_SRC=$candidate
    break
  fi
done
if [ -n "$BANNER_SRC" ]; then
  mkdir -p config/includes.chroot_after_packages/usr/share/bsafe-recovery
  cp -f "$BANNER_SRC" config/includes.chroot_after_packages/usr/share/bsafe-recovery/banner-main.png
  echo "Using banner: $BANNER_SRC"
else
  echo "No banner-main.png found (optional)."
fi

# live-build copies only config/includes.chroot/ into the image (lb_chroot_includes). We stage under
# includes.chroot_after_packages so ordering vs lb config is explicit; merge here or the ISO has no BSAFE files.
mkdir -p config/includes.chroot
rsync -a config/includes.chroot_after_packages/ config/includes.chroot/

# Windows checkouts often use CRLF; bash and systemd treat \r as part of tokens ("in\r" breaks case … in).
find config/includes.chroot -type f ! -path '*/usr/bin/bsafe-recovery' ! -name '*.png' ! -name '*.jpg' \
  \( -name '*.sh' -o -name '*.py' -o -name '*.html' -o -name '*.css' -o -name '*.js' -o -name '*.json' \
  -o -name '*.service' -o -name '*.conf' -o -name '*.rules' -o -name '*.svg' -o -name '*.plymouth' \
  -o -path '*/usr/share/plymouth/themes/bsafe/*' \
  -o -name '.xsession' -o -name '.profile' -o -name 'autostart' -o -name 'dialogrc' \
  -o -path '*/etc/default/*' -o -path '*/etc/lightdm/*' -o -path '*/etc/network/interfaces' -o -path '*/etc/systemd/system/lightdm.service.d/*' -o -path '*/usr/share/xsessions/*' -o -path '*/var/lib/AccountsService/users/*' -o -path '*/usr/local/sbin/*' -o -path '*/usr/bin/rsvg' \
  -o -path '*/initramfs-tools/hooks/*' -o -path '*/initramfs-tools/modules' \
  -o -path '*/opt/bsafe-recovery-web/*' -o -path '*/gtk-3.0/settings.ini' \
  -o -path '*/dconf/db/local.d/*' \) -print0 2>/dev/null \
  | while IFS= read -r -d '' f; do sed -i 's/\r$//' "$f"; done

# live-build stores apt .deb pools under $PWD/cache (packages.bootstrap, packages.chroot, …).
# Replacing that directory with a symlink keeps downloads across rm -rf of work/live-build.
bsafe_wire_persistent_lb_cache() {
  local target
  target="${BSAFE_LB_APT_CACHE_DIR-/var/cache/bsafe-live-build}"
  if [ "$target" = "none" ] || [ "$target" = "0" ]; then
    return 0
  fi
  if [ -z "$target" ]; then
    return 0
  fi
  mkdir -p "$target"
  if [ -L cache ]; then
    if [ "$(readlink -f cache 2>/dev/null)" = "$(readlink -f "$target" 2>/dev/null)" ]; then
      echo "== BSAFE: live-build cache already linked → $target =="
      return 0
    fi
    rm -f cache
  elif [ -d cache ]; then
    rsync -a cache/ "$target/"
    rm -rf cache
  fi
  ln -sfn "$target" cache
  echo "== BSAFE: live-build cache → $target (override with BSAFE_LB_APT_CACHE_DIR, or none to disable) =="
}
bsafe_wire_persistent_lb_cache

echo "Starting lb build (this takes a while)..."
# Chroot package postinst can run systemd-tmpfiles before systemd-sysusers/passwd entries exist.
# That prints "Failed to resolve user systemd-network" / group systemd-journal; usually harmless.
# SYSTEMD_OFFLINE=1 tells systemd tooling it is an image build (may reduce noise when inherited by chroot steps).
export SYSTEMD_OFFLINE=1
# Re-apply in case any step touched config.
bsafe_fix_bootloaders_no_legacy
bsafe_fix_ubuntu_syslinux_theme
bsafe_seed_ubuntu_isolinux_bootloader
# Re-apply after seed (stock menu.cfg / stdmenu.cfg are Ubuntu-colored).
bsafe_finish_bootloader_graphics
bsafe_restore_stale_lb_binary_syslinux_host
bsafe_set_lb_bootappend_failsafe_none
bsafe_apply_lb_binary_syslinux_noble_patch
bsafe_apply_lb_binary_grub2_nofailsafe_patch
if [ "$LIVE_FAMILY" = "ubuntu" ]; then
  echo "== BSAFE: Ubuntu bootloaders (common) + live-build overrides (config/source):"
  grep -E '^LB_BOOTLOADERS=' "$WORK/config/common" 2>/dev/null || true
  grep -E '^(LB_SYSLINUX_THEME|LB_INITRAMFS|LB_INITSYSTEM|GENISOIMAGE_OPTIONS_EXTRA|ISOHYBRID_OPTIONS)=' "$WORK/config/source" 2>/dev/null || true
fi

# lb_binary_hooks skips all *.binary hooks when this stamp exists; incremental builds could
# regenerate grub.cfg without re-running 0810-bsafe-grub-menu.binary. Also nuke the grub2 / syslinux
# / iso stamps so live-build re-emits grub.cfg + isolinux.cfg fresh and our hooks then patch them
# (otherwise BSAFE_LB_KEEP_WORK=1 keeps the previous unpatched grub.cfg under binary/boot/grub/).
# 9999-bsafe.chroot applies initramfs config; never skip it on incremental lb or USB boot breaks.
# binary_linux-image must re-copy initrd.img-* or binary/live/initrd.img stays stale.
rm -f \
  "$WORK/.build/chroot_hooks" \
  "$WORK/.build/binary_linux-image" \
  "$WORK/.build/binary_hooks" \
  "$WORK/.build/binary_grub2" \
  "$WORK/.build/binary_grub-pc" \
  "$WORK/.build/binary_grub-efi" \
  "$WORK/.build/binary_syslinux" \
  "$WORK/.build/binary_iso" 2>/dev/null || true

lb build

# Prove initramfs still contains live-root modules (MODULES=list requires explicit listing).
BSAFE_INITRD_VERIFY_RESULT=unknown
bsafe_verify_initramfs_modules() {
  local initrd f miss listing src cand
  initrd=""
  for cand in \
    "$WORK/binary/live/initrd.img" \
    "$WORK/chroot/boot/initrd.img" \
    "$WORK"/chroot/boot/initrd.img-*
  do
    if [ -f "$cand" ]; then
      initrd=$cand
      break
    fi
  done
  if [ -z "$initrd" ]; then
    echo "WARNING: BSAFE initramfs verify skipped (no initrd.img under binary/live or chroot/boot)." >&2
    BSAFE_INITRD_VERIFY_RESULT=skipped_no_initrd
    return 0
  fi
  if ! command -v lsinitramfs >/dev/null 2>&1; then
    echo "WARNING: install initramfs-tools to enable BSAFE initramfs module check." >&2
    BSAFE_INITRD_VERIFY_RESULT=skipped_no_lsinitramfs
    return 0
  fi
  bsafe_initrd_listing_ok() {
    local img="$1"
    listing=$(lsinitramfs "$img" 2>/dev/null) || return 1
    printf '%s\n' "$listing" | grep -qF 'usb-storage.ko' || return 1
    printf '%s\n' "$listing" | grep -qF 'isofs.ko' || return 1
    printf '%s\n' "$listing" | grep -qF 'overlay.ko' || return 1
    return 0
  }
  if ! bsafe_initrd_listing_ok "$initrd"; then
    src=""
    if ls "$WORK"/chroot/boot/initrd.img-* >/dev/null 2>&1; then
      src=$(ls -1 "$WORK"/chroot/boot/initrd.img-* | tail -1)
    elif [ -f "$WORK/chroot/boot/initrd.img" ]; then
      src=$WORK/chroot/boot/initrd.img
    fi
    if [ -n "$src" ] && [ "$src" != "$initrd" ] && bsafe_initrd_listing_ok "$src"; then
      echo "WARNING: BSAFE initramfs verify: $initrd stale; copying $src -> binary/live/initrd.img" >&2
      mkdir -p "$WORK/binary/live"
      cp -f "$src" "$WORK/binary/live/initrd.img"
      initrd=$WORK/binary/live/initrd.img
    fi
  fi
  miss=""
  listing=$(lsinitramfs "$initrd" 2>/dev/null) || listing=""
  if [ -z "$listing" ]; then
    echo "ERROR: BSAFE verify: lsinitramfs failed on $initrd" >&2
    BSAFE_INITRD_VERIFY_RESULT=failed
    return 1
  fi
  for f in usb-storage isofs overlay; do
    if ! printf '%s\n' "$listing" | grep -qF "${f}.ko"; then
      miss="${miss} ${f}"
    fi
  done
  if [ -n "$miss" ]; then
    echo "ERROR: BSAFE verify: initramfs $initrd missing modules:${miss}" >&2
    echo "ERROR: check 9999-bsafe.chroot initramfs block and hooks/bsafe-live-rootfs; re-run without BSAFE_LB_KEEP_WORK=1." >&2
    BSAFE_INITRD_VERIFY_RESULT=failed
    return 1
  fi
  echo "== BSAFE: initramfs module verify ok ($initrd) =="
  BSAFE_INITRD_VERIFY_RESULT=ok
}
bsafe_verify_initramfs_modules || exit 1

# Newest .iso only: find | head is arbitrary order; stale *.iso in work/ could be picked first.
ISO=$(find . -maxdepth 4 \( -name '*.iso' -o -name '*.ISO' \) -type f -printf '%T@\t%p\n' 2>/dev/null | sort -n | tail -1 | cut -f2- || true)
ABS_ISO=""
if [ -n "$ISO" ] && [ -f "$ISO" ]; then
  ABS_ISO=$(readlink -f "$ISO")
  echo "Done. ISO: $ABS_ISO"
  echo "Write to USB (Linux, replace /dev/sdX after lsblk): sudo \"$SCRIPT_DIR/write-usb.sh\" \"$ABS_ISO\" /dev/sdX"
  echo "From Windows: open Rufus, pick this .iso (via \\\\wsl\$\\... if built in WSL), write in DD or ISO mode per Rufus hints."
else
  echo "Build finished but no .iso found under $WORK; check lb output above."
fi

# Prove the live rootfs still contains BSAFE after pack (catches odd lb layouts if binary/ is left behind).
BSAFE_SQFS_VERIFY_RESULT=unknown
bsafe_verify_squashfs_listing() {
  local sqfs f miss listing brf rootbase pfx T
  sqfs=""
  if ! command -v unsquashfs >/dev/null 2>&1; then
    echo "WARNING: install squashfs-tools to enable BSAFE squashfs listing check." >&2
    BSAFE_SQFS_VERIFY_RESULT=skipped_no_unsquashfs
    return 0
  fi
  # Prefer the largest squashfs that contains a normal rootfs (avoid tiny helper images; order is not reliable).
  best=""
  bestsz=0
  while IFS= read -r f; do
    [ -f "$f" ] || continue
    listing=$(unsquashfs -l "$f" 2>&1 || true)
    printf '%s\n' "$listing" | grep -qF 'usr/bin/bash' || continue
    sz=$(stat -c '%s' "$f" 2>/dev/null || echo 0)
    if [ "$sz" -gt "$bestsz" ]; then
      bestsz=$sz
      best=$f
    fi
  done < <(find binary -type f \( -name '*.squashfs' -o -name '*.squashfs.lz4' \) 2>/dev/null | LC_ALL=C sort)
  sqfs=$best
  if [ -z "$sqfs" ]; then
    for f in binary/live/filesystem.squashfs binary/live/filesystem.squashfs.lz4; do
      if [ -f "$f" ]; then
        sqfs=$f
        break
      fi
    done
  fi
  if [ -z "$sqfs" ] || [ ! -f "$sqfs" ]; then
    echo "WARNING: BSAFE post-build check skipped (no usable *.squashfs under $PWD/binary; lb may have removed it after ISO)." >&2
    BSAFE_SQFS_VERIFY_RESULT=skipped_no_squashfs
    return 0
  fi
  brf=""
  rootbase=""
  # Paths inside the archive may be usr/bin/... or squashfs-root/usr/bin/... depending on mksquashfs/unsquashfs.
  for pfx in '' 'squashfs-root/'; do
    T=$(mktemp -d)
    unsquashfs -q -d "$T" "$sqfs" \
      "${pfx}usr/bin/bsafe-recovery" \
      "${pfx}opt/bsafe-recovery-web/server.py" \
      "${pfx}usr/local/sbin/bsafe-openbox-autostart" \
      "${pfx}usr/local/sbin/bsafe-recovery-menu" \
      "${pfx}etc/bsafe-recovery-manifest.txt" 2>/dev/null || true
    brf=$(find "$T" -type f -name bsafe-recovery 2>/dev/null | head -1 || true)
    if [ -n "$brf" ]; then
      rootbase=${brf%/usr/bin/bsafe-recovery}
      miss=""
      [ -f "$rootbase/usr/bin/bsafe-recovery" ] || miss="$miss usr/bin/bsafe-recovery"
      [ -f "$rootbase/opt/bsafe-recovery-web/server.py" ] || miss="$miss opt/bsafe-recovery-web/server.py"
      [ -f "$rootbase/usr/local/sbin/bsafe-openbox-autostart" ] || miss="$miss usr/local/sbin/bsafe-openbox-autostart"
      [ -f "$rootbase/usr/local/sbin/bsafe-recovery-menu" ] || miss="$miss usr/local/sbin/bsafe-recovery-menu"
      [ -f "$rootbase/etc/bsafe-recovery-manifest.txt" ] || miss="$miss etc/bsafe-recovery-manifest.txt"
      rm -rf "$T"
      if [ -z "$miss" ]; then
        break
      fi
      brf=""
      rootbase=""
    else
      rm -rf "$T"
    fi
  done
  if [ -z "$brf" ] || [ -z "$rootbase" ]; then
    echo "ERROR: BSAFE verify: usr/bin/bsafe-recovery not found in $sqfs after extract (prefix tried '' and squashfs-root/)." >&2
    echo "Listing line count (stdout+stderr): $(unsquashfs -l "$sqfs" 2>&1 | wc -l)" >&2
    echo "Sample paths (grep usr/bin):" >&2
    unsquashfs -l "$sqfs" 2>&1 | grep -F 'usr/bin/' | head -8 >&2 || true
    echo "BSAFE-related (if any):" >&2
    unsquashfs -l "$sqfs" 2>&1 | grep -iE 'bsafe|recovery-web' | head -15 >&2 || true
    exit 1
  fi
  BSAFE_SQFS_VERIFY_RESULT=ok
  echo "== BSAFE: squashfs extract-verify ok ($sqfs, root=$rootbase) =="
}
bsafe_verify_squashfs_listing

# Audit W13.C: emit a CycloneDX 1.5 SBOM for the ISO so customers in regulated
# industries can answer "what is on this ISO" without unpacking it themselves.
# This is best-effort; if unsquashfs / python3 / sha256sum are missing we keep
# the build green and just skip the SBOM.
BSAFE_SBOM_PATH=""
if [ -n "$ABS_ISO" ] && [ "$BSAFE_SQFS_VERIFY_RESULT" = "ok" ]; then
  bsafe_sbom_sqfs=""
  for f in binary/live/filesystem.squashfs binary/live/filesystem.squashfs.lz4; do
    if [ -f "$f" ]; then bsafe_sbom_sqfs=$(readlink -f "$f"); break; fi
  done
  if [ -z "$bsafe_sbom_sqfs" ]; then
    bsafe_sbom_sqfs=$(find binary -type f \( -name '*.squashfs' -o -name '*.squashfs.lz4' \) -printf '%s\t%p\n' 2>/dev/null \
      | sort -rn | head -1 | cut -f2-)
    [ -n "$bsafe_sbom_sqfs" ] && bsafe_sbom_sqfs=$(readlink -f "$bsafe_sbom_sqfs")
  fi
  if [ -n "$bsafe_sbom_sqfs" ] && [ -f "$bsafe_sbom_sqfs" ]; then
    BSAFE_SBOM_PATH="${ABS_ISO%.iso}.cdx.json"
    if bash "$SCRIPT_DIR/generate-sbom.sh" "$bsafe_sbom_sqfs" "$ABS_ISO" "$BSAFE_SBOM_PATH"; then
      echo "== BSAFE: SBOM written to $BSAFE_SBOM_PATH =="
    else
      echo "WARNING: SBOM generation failed; continuing without one." >&2
      BSAFE_SBOM_PATH=""
    fi
  else
    echo "WARNING: SBOM skipped (no squashfs located under $PWD/binary)." >&2
  fi
fi

# Machine-readable summary for build-live-iso.sh / Build-FromWindows.ps1.
{
  echo "BSAFE_META_VERSION=1"
  echo "BSAFE_SQUASHFS_VERIFY=${BSAFE_SQFS_VERIFY_RESULT:-unknown}"
  echo "BSAFE_INITRD_VERIFY=${BSAFE_INITRD_VERIFY_RESULT:-unknown}"
  if [ -n "$ABS_ISO" ]; then
    echo "BSAFE_ISO_PATH=$ABS_ISO"
    if command -v stat >/dev/null 2>&1; then
      echo "BSAFE_ISO_BYTES=$(stat -c '%s' "$ABS_ISO" 2>/dev/null || echo 0)"
    fi
  fi
  if [ -n "$BSAFE_SBOM_PATH" ] && [ -f "$BSAFE_SBOM_PATH" ]; then
    echo "BSAFE_SBOM_PATH=$BSAFE_SBOM_PATH"
  fi
} >"$WORK/.bsafe-build-report.meta"
echo "== BSAFE: wrote $WORK/.bsafe-build-report.meta (initrd verify: ${BSAFE_INITRD_VERIFY_RESULT:-unknown}; squashfs verify: ${BSAFE_SQFS_VERIFY_RESULT:-unknown}) =="
