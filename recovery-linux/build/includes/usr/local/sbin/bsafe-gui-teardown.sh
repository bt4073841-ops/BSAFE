#!/bin/sh
# Runs as root during system halt/reboot/poweroff (see bsafe-gui-teardown.service).
# Stops LightDM and kills the kiosk browsers first so WebKit/Chromium cannot spawn crash-restore
# or blank helper windows while systemd is tearing the system down.
set +e

if command -v systemctl >/dev/null 2>&1; then
  systemctl stop lightdm.service 2>/dev/null || true
fi

_kill_round() {
  _sig="$1"
  for _exe in chromium chromium-browser epiphany epiphany-browser firefox google-chrome; do
    pkill -"${_sig}" -x "${_exe}" 2>/dev/null || true
  done
  if id user >/dev/null 2>&1; then
    for _exe in chromium chromium-browser epiphany epiphany-browser firefox google-chrome; do
      pkill -"${_sig}" -u user -x "${_exe}" 2>/dev/null || true
    done
    pkill -"${_sig}" -u user -f "WebKit.*Process" 2>/dev/null || true
  fi
}

_kill_round TERM
sleep 0.4
_kill_round KILL

exit 0
