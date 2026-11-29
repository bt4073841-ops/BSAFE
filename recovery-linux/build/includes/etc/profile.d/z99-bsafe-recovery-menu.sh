# Failsafe: tty1–6 auto-start the dialog recovery menu (Wi-Fi + restore).
# Graphical kiosk (if LightDM is up) stays on Alt+F7; console is the primary surface.
if [ -n "${PS1:-}" ] && [ -z "${BSAFE_NO_MENU:-}" ] && [ "$(id -un)" = "user" ] && [ -t 0 ]; then
  case $(tty 2>/dev/null) in
    /dev/tty[1-6]|/dev/console)
      if command -v bsafe-recovery-menu >/dev/null 2>&1; then
        export BSAFE_NO_MENU=1
        echo "BSAFE: console recovery menu. Alt+F7 = optional web UI (if started)."
        if ! command -v bsafe-recovery >/dev/null 2>&1; then
          echo "BSAFE: WARNING: bsafe-recovery not found. This shell may not be the BSAFE live system."
        fi
        bsafe-recovery-menu || true
      fi
      ;;
    *)
      if command -v bsafe-recovery-menu >/dev/null 2>&1; then
        export BSAFE_NO_MENU=1
        bsafe-recovery-menu || true
      fi
      ;;
  esac
fi
