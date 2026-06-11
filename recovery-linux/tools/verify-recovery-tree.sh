#!/usr/bin/env bash
# Verify recovery-linux build/includes paths listed in 9999-bsafe.chroot manifest exist on disk.
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
INCLUDES="$ROOT/build/includes"
CHROOT="$ROOT/build/hooks/normal/9999-bsafe.chroot"
errors=0

check() {
  if [ ! -e "$1" ]; then
    echo "MISSING: $1"
    errors=$((errors + 1))
  fi
}

echo "== BSAFE recovery-linux tree verify =="
echo "includes: $INCLUDES"
echo

while IFS= read -r path; do
  case "$path" in
    /usr/bin/bsafe-recovery|/usr/bin/bsafe|/usr/bin/bsafe-diag) continue ;;
    /opt/bsafe-recovery-web/*) continue ;;
    /etc/bsafe-recovery-live|/etc/bsafe-recovery-manifest.txt) continue ;;
    */splash.png|*/spinner.png|*/bsafe-shield.png|*/bsafe-banner-dark.png) continue ;;
  esac
  rel="${path#/}"
  check "$INCLUDES/$rel"
done < <(sed -n '/^  echo "\//,/^} > \/etc\/bsafe-recovery-manifest.txt/p' "$CHROOT" \
  | sed -n 's/^  echo "\(\/[^"]*\)".*/\1/p')

# Scripts referenced by systemd units must be executable in includes.
for s in \
  usr/local/sbin/bsafe-wifi-ready \
  usr/local/sbin/bsafe-iwd-bootstrap \
  usr/local/sbin/bsafe-wifi-driver-probe \
  usr/local/sbin/bsafe-wifi-driver-probe-once \
  usr/local/sbin/bsafe-wifi-stack-start \
  usr/sbin/resolvconf \
  usr/lib/resolvconf/libc \
  usr/local/share/bsafe/resolvconf-libc \
  usr/local/sbin/bsafe-capture-float \
  usr/local/sbin/bsafe-deferred-storage \
  usr/local/sbin/bsafe-deferred-storage-start \
  usr/local/sbin/bsafe-apply-logind-powerkey \
  usr/local/sbin/bsafe-touchpad-enable \
  usr/local/sbin/bsafe-gui-teardown.sh \
  usr/local/sbin/bsafe-wait-recovery-web.sh; do
  f="$INCLUDES/$s"
  if [ -f "$f" ] && [ ! -x "$f" ]; then
    echo "NOT EXECUTABLE: $f"
    errors=$((errors + 1))
  fi
done

# Boot policy strings in chroot hook.
grep -q 'mask systemd-networkd.service' "$CHROOT" || { echo "POLICY: chroot must mask systemd-networkd"; errors=$((errors + 1)); }
grep -q 'systemctl enable bsafe-wifi-stack.service' "$CHROOT" || { echo "POLICY: chroot must enable bsafe-wifi-stack"; errors=$((errors + 1)); }
grep -q 'ProtectSystem=off' "$INCLUDES/etc/systemd/system/iwd.service.d/50-bsafe-resolvconf.conf" 2>/dev/null || {
  echo "POLICY: iwd drop-in must set ProtectSystem=off (dbus start timeout on live)"
  errors=$((errors + 1))
}
grep -q 'FallbackNameservers=' "$INCLUDES/etc/iwd/main.conf" 2>/dev/null || {
  echo "POLICY: iwd main.conf should set FallbackNameservers for live DHCP gaps"
  errors=$((errors + 1))
}
check "$INCLUDES/etc/systemd/system/systemd-modules-load.service.d/bsafe-timeout.conf"
check "$INCLUDES/etc/resolvconf/resolv.conf.d/head"
check "$INCLUDES/etc/resolvconf.conf"
check "$INCLUDES/usr/lib/resolvconf/libc"
grep -q 'mask ufw.service' "$CHROOT" 2>/dev/null || {
  echo "POLICY: chroot must mask ufw (no inbound firewall on recovery live)"
  errors=$((errors + 1))
}
grep -q 'Do NOT enable systemd-networkd' "$CHROOT" || { echo "POLICY: chroot must document no networkd enable"; errors=$((errors + 1)); }

if [ "$errors" -ne 0 ]; then
  echo
  echo "FAIL ($errors problem(s))"
  exit 1
fi
echo "OK"
