# Text recovery menu on serial/console. When LightDM is enabled, graphical kiosk is on Alt+F7; skip auto-menu on tty1 to avoid hiding the browser.
if [ -n "${PS1:-}" ] && [ -z "${BSAFE_NO_MENU:-}" ] && [ "$(id -un)" = "user" ] && [ -t 0 ]; then
  if systemctl is-enabled lightdm.service >/dev/null 2>&1; then
    case $(tty 2>/dev/null) in
      /dev/tty[1-6])
        echo "BSAFE: Alt+F7 = web UI. CLI: bsafe-recovery (or bsafe). Menu: bsafe-recovery-menu"
        if ! command -v bsafe-recovery >/dev/null 2>&1; then
          echo "BSAFE: WARNING: bsafe-recovery not found. This shell may not be the BSAFE live system (wrong USB/ISO or failed live boot). Try: cat /etc/bsafe-recovery-live"
        fi
        ;;
      *)
        if command -v bsafe-recovery-menu >/dev/null 2>&1; then
          export BSAFE_NO_MENU=1
          bsafe-recovery-menu || true
        fi
        ;;
    esac
  elif command -v bsafe-recovery-menu >/dev/null 2>&1; then
    export BSAFE_NO_MENU=1
    bsafe-recovery-menu || true
  fi
fi
