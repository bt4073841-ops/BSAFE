#!/bin/sh
# Append human-readable boot lines to /run/bsafe-boot.log for the recovery boot splash (read via /api/boot-status).
# Runs until lightdm is active or a safety timeout. Idempotent: skips duplicate consecutive lines.
# Log must be world-readable: bsafe-recovery-web runs as user "user".
set +e
umask 022
LOG=/run/bsafe-boot.log
STAMP=/run/bsafe-boot.started
WEB_WAIT_SEC=35

mkdir -p /run 2>/dev/null || true
: >"$LOG" 2>/dev/null || true
if ! date +%s >"$STAMP" 2>/dev/null; then
  echo "0" >"$STAMP" 2>/dev/null || true
fi
chmod 0644 "$LOG" "$STAMP" 2>/dev/null || true

_plymouth_say() {
  # Push the same friendly milestone onto the Plymouth splash bottom status line.
  # bsafe.script handles SetMessageFunction; safe no-op once Plymouth has quit
  # (X / lightdm tear-down, see bsafe-openbox-autostart "plymouth quit").
  if command -v plymouth >/dev/null 2>&1; then
    plymouth --ping >/dev/null 2>&1 || return 0
    plymouth display-message --text="$1" >/dev/null 2>&1 || true
  fi
}

_append() {
  line="$1"
  last=""
  if [ -f "$LOG" ]; then
    last=$(tail -n 1 "$LOG" 2>/dev/null)
  fi
  if [ "$last" = "$line" ]; then
    return 0
  fi
  echo "$line" >>"$LOG" 2>/dev/null || true
  chmod 0644 "$LOG" 2>/dev/null || true
  _plymouth_say "$line"
}

_web_health_ok() {
  if command -v wget >/dev/null 2>&1; then
    wget -qO- --timeout=1 "http://127.0.0.1:8765/api/health" >/dev/null 2>&1
    return $?
  fi
  if command -v curl >/dev/null 2>&1; then
    curl -fsS --max-time 1 "http://127.0.0.1:8765/api/health" >/dev/null 2>&1
    return $?
  fi
  return 1
}

_started=$(date +%s 2>/dev/null || echo 0)

_append "Starting BSAFE recovery"
sleep 1
_append "Booting kernel and live system"
sleep 2
_append "Loading drivers and core services"
sleep 2

if [ -d /sys/module/overlay ] || grep -q overlay /proc/mounts 2>/dev/null; then
  _append "Live overlay file system is ready"
else
  _append "Preparing storage layers"
fi
sleep 1

if command -v lsblk >/dev/null 2>&1; then
  _append "Detecting disks and volumes"
fi
sleep 1

if ip -br link 2>/dev/null | grep -q '^wl'; then
  _append "Wi-Fi radio detected"
elif systemctl is-active --quiet iwd 2>/dev/null; then
  _append "Wi-Fi service started (waiting for radio)"
elif systemctl is-active --quiet NetworkManager 2>/dev/null; then
  _append "Network is up (NetworkManager)"
elif systemctl is-active --quiet systemd-networkd 2>/dev/null; then
  _append "Network is up (systemd-networkd)"
else
  _append "Initializing network (iwd)"
fi
sleep 1

i=0
while [ "$i" -lt "$WEB_WAIT_SEC" ]; do
  if _web_health_ok; then
    _append "Recovery console is responding"
    break
  fi
  i=$((i + 1))
  sleep 1
done
if [ "$i" -ge "$WEB_WAIT_SEC" ]; then
  _append "Recovery console is still starting"
fi

_append "Preparing graphical session"

# Keep Plymouth status honest while graphical.target/LightDM start (stub plymouth-quit no longer blocks).
i=0
while [ "$i" -lt 90 ]; do
  if systemctl is-active --quiet lightdm.service 2>/dev/null; then
    _append "Graphical session is starting"
    break
  fi
  if [ -S /tmp/.X11-unix/X0 ] 2>/dev/null; then
    _append "Display server is ready"
    break
  fi
  case "$i" in
    15) _append "Still starting graphical session (HP storage can be slow)" ;;
    35) _append "Graphical boot in progress — Alt+F1 opens a shell" ;;
    55) _append "If this persists, run bsafe-diag on Alt+F1" ;;
  esac
  i=$((i + 1))
  sleep 1
done
exit 0
