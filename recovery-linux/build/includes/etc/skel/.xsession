#!/bin/sh
# Keep this minimal: real work lives in /etc/xdg/openbox/autostart (bsafe-openbox-autostart).
export PATH="/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"
if [ -z "${DBUS_SESSION_BUS_ADDRESS:-}" ] && command -v dbus-run-session >/dev/null 2>&1; then
  exec dbus-run-session -- /bin/sh "$HOME/.xsession"
fi
export GDK_BACKEND=x11
export WEBKIT_DISABLE_DMABUF_RENDERER=1
export GSK_RENDERER=cairo
export LIBGL_ALWAYS_SOFTWARE=1

xsetroot -solid '#2b2b40' 2>/dev/null || true
exec openbox-session
