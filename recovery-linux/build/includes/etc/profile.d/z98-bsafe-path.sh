# bsafe-recovery-menu and bsafe-wifi-status live under /usr/local/sbin; Debian/Ubuntu omit
# that directory from non-root PATH, so interactive shells could not find them by name.
case ":${PATH}:" in
*:/usr/local/sbin:*) ;;
*)
	PATH="/usr/local/sbin:${PATH}"
	export PATH
	;;
esac
