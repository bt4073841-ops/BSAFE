#!/bin/sh
# Kiosk browser to the recovery web UI (systemd starts the Python server first).
export PATH="/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"
# Epiphany (GNOME Web) expects a session bus; nodm does not start one by default.
if [ -z "${BSAFE_DBUS_SESSION:-}" ] && command -v dbus-run-session >/dev/null 2>&1; then
  export BSAFE_DBUS_SESSION=1
  exec dbus-run-session -- /bin/sh "$HOME/.xsession"
fi
# X11 only (nodm); avoid Wayland confusion on hybrid stacks.
export GDK_BACKEND=x11
# Blank/black WebKit or GTK4 surfaces on some live GPUs (dma-buf, GL).
export WEBKIT_DISABLE_DMABUF_RENDERER=1
export GSK_RENDERER=cairo

URL="http://127.0.0.1:8765/"

i=0
while [ "$i" -lt 120 ]; do
  if wget -qO- http://127.0.0.1:8765/api/health >/dev/null 2>&1; then
    break
  fi
  i=$((i + 1))
  sleep 0.25
done

openbox-session &
sleep 0.8
# Not pure black if the browser is slow or fails: shows X is up.
xsetroot -solid '#2b2b40' 2>/dev/null || true

# Common Chromium flags for flaky graphics drivers on live ISOs.
_chromium_kiosk() {
  _bin=$1
  exec "$_bin" \
    --kiosk \
    --no-first-run \
    --no-default-browser-check \
    --disable-infobars \
    --disable-session-crashed-bubble \
    --disable-pinch \
    --disable-features=TranslateUI \
    --disable-dev-shm-usage \
    --password-store=basic \
    --disable-gpu \
    --disable-accelerated-video-decode \
    "$URL"
}

if command -v chromium >/dev/null 2>&1; then
  _chromium_kiosk chromium
fi
if command -v chromium-browser >/dev/null 2>&1; then
  _chromium_kiosk chromium-browser
fi
if command -v google-chrome >/dev/null 2>&1; then
  exec google-chrome \
    --kiosk \
    --no-first-run \
    --disable-infobars \
    --disable-dev-shm-usage \
    --disable-gpu \
    "$URL"
fi

# Ubuntu package is often epiphany-browser; binary may be epiphany or epiphany-browser.
for _epy in epiphany epiphany-browser; do
  if command -v "$_epy" >/dev/null 2>&1; then
    if "$_epy" --help 2>/dev/null | grep -q -- '--application-mode'; then
      exec "$_epy" --application-mode "$URL"
    fi
    exec "$_epy" "$URL"
  fi
done

xsetroot -solid '#4a2020' 2>/dev/null || true
xmessage -center "BSAFE: web UI browser failed to start.

Alt+F1: text console, then run bsafe-recovery-menu

Or try: x-www-browser $URL" 2>/dev/null || true
wait
