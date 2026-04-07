# Run the recovery menu once per interactive login for the live user (Debian live default: "user").
if [ -n "${PS1:-}" ] && [ -z "${BSAFE_NO_MENU:-}" ] && [ "$(id -un)" = "user" ] && [ -t 0 ]; then
  if [ -x /usr/local/sbin/bsafe-recovery-menu ]; then
    export BSAFE_NO_MENU=1
    /usr/local/sbin/bsafe-recovery-menu || true
  fi
fi
