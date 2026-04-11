# BSAFE recovery live: keep login profiles minimal (LightDM autologin runs openbox-session; startx may still read this).
# Do not exec an X session or window manager from here.
umask 022
case ":${PATH:-}:" in
  *:"$HOME/.local/bin":*) ;;
  *) [ -d "$HOME/.local/bin" ] && PATH="$HOME/.local/bin:$PATH" ;;
esac
export PATH
