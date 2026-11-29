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
  usr/local/sbin/bsafe-wifi-driver-probe-once \
  usr/local/sbin/bsafe-wifi-stack-start \
  usr/local/sbin/bsafe-usb-automount-enable \
  usr/local/sbin/bsafe-usb-data-setup \
  usr/local/sbin/bsafe-capture-float \
  usr/local/sbin/bsafe-deferred-storage \
  usr/local/sbin/bsafe-deferred-storage-start \
  usr/local/sbin/bsafe-usb-automount-enable \
  usr/local/sbin/bsafe-apply-logind-powerkey \
  usr/local/sbin/bsafe-touchpad-enable \
  usr/local/sbin/bsafe-gui-teardown.sh \
  usr/local/sbin/bsafe-wait-recovery-web.sh \
  usr/local/sbin/bsafe-recovery-menu; do
  f="$INCLUDES/$s"
  if [ -f "$f" ] && [ ! -x "$f" ]; then
    echo "NOT EXECUTABLE: $f"
    errors=$((errors + 1))
  fi
done

# Boot policy strings in chroot hook.
grep -q 'mask systemd-networkd.service' "$CHROOT" || { echo "POLICY: chroot must mask systemd-networkd"; errors=$((errors + 1)); }
grep -q 'systemctl enable bsafe-wifi-stack.service' "$CHROOT" || { echo "POLICY: chroot must enable bsafe-wifi-stack"; errors=$((errors + 1)); }
grep -q 'systemctl enable NetworkManager.service' "$CHROOT" || { echo "POLICY: chroot must enable NetworkManager"; errors=$((errors + 1)); }
grep -q 'ERROR: rtw89_8852ce not found' "$CHROOT" || { echo "POLICY: chroot must fail build when rtw89_8852ce missing"; errors=$((errors + 1)); }
if grep -q '_wait_for_wlan' "$INCLUDES/usr/local/sbin/bsafe-wifi-stack-start" 2>/dev/null; then
  echo "POLICY: wifi stack must not wait for wl* before starting NetworkManager"
  errors=$((errors + 1))
fi
grep -q 'do not wait for wl\* first' "$INCLUDES/usr/local/sbin/bsafe-wifi-stack-start" 2>/dev/null || {
  echo "POLICY: wifi stack must start NetworkManager before waiting for wl*"
  errors=$((errors + 1))
}
grep -q 'systemctl start NetworkManager' "$INCLUDES/usr/local/sbin/bsafe-wifi-stack-start" 2>/dev/null || {
  echo "POLICY: wifi stack must start NetworkManager"
  errors=$((errors + 1))
}
grep -q 'systemctl start iwd' "$INCLUDES/usr/local/sbin/bsafe-wifi-stack-start" 2>/dev/null && {
  echo "POLICY: wifi stack must not start iwd"
  errors=$((errors + 1))
}
check "$INCLUDES/usr/local/sbin/bsafe-usb-automount-enable"
check "$INCLUDES/etc/NetworkManager/conf.d/99-bsafe-recovery.conf"
grep -q 'bsafe-usb-automount-enable' "$INCLUDES/etc/systemd/system/bsafe-usb-automount-ready.service" 2>/dev/null || {
  echo "POLICY: USB automount ready unit must call bsafe-usb-automount-enable"
  errors=$((errors + 1))
}
grep -q 'bsafe-usb-automount-ready.service' "$INCLUDES/etc/systemd/system/bsafe-deferred-storage.service" 2>/dev/null && {
  echo "POLICY: deferred storage must not wait on USB automount gate"
  errors=$((errors + 1))
}
grep -qF 'rtw89_8852ce' "$ROOT/build/build-debian-live.sh" 2>/dev/null || {
  echo "POLICY: build-debian-live.sh must verify rtw89_8852ce in squashfs"
  errors=$((errors + 1))
}
grep -q 'network-manager' "$ROOT/build/build-debian-live.sh" 2>/dev/null || {
  echo "POLICY: build package list must include network-manager"
  errors=$((errors + 1))
}
check "$INCLUDES/etc/systemd/system/systemd-modules-load.service.d/bsafe-timeout.conf"
grep -q 'mask ufw.service' "$CHROOT" 2>/dev/null || {
  echo "POLICY: chroot must mask ufw (no inbound firewall on recovery live)"
  errors=$((errors + 1))
}
grep -q 'Do NOT enable systemd-networkd' "$CHROOT" || { echo "POLICY: chroot must document no networkd enable"; errors=$((errors + 1)); }
grep -q 'Wi-Fi: Scan and connect' "$INCLUDES/usr/local/sbin/bsafe-recovery-menu" 2>/dev/null || {
  echo "POLICY: recovery menu must offer Scan and connect"
  errors=$((errors + 1))
}

if [ "$errors" -ne 0 ]; then
  echo
  echo "FAIL ($errors problem(s))"
  exit 1
fi
echo "OK"
