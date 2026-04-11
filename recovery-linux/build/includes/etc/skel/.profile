# BSAFE recovery live: safe for nodm, which runs /bin/sh -l -c "$NODM_XSESSION".
# Do not exec an X session or window manager here; that is NODM_XSESSION (bsafe-nodm-xsession).
umask 022
case ":${PATH:-}:" in
  *:"$HOME/.local/bin":*) ;;
  *) [ -d "$HOME/.local/bin" ] && PATH="$HOME/.local/bin:$PATH" ;;
esac
export PATH
