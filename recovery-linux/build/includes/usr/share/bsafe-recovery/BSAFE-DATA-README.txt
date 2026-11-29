BSAFE recovery USB - operator data folder
========================================

This BSAFE folder is for files you want to keep on the boot stick:

  * notes, checklists, license or pairing text
  * extra tools you copied from another PC
  * screenshots from Linux recovery (saved under BSAFE\screens)

It is ordinary storage. It is not a live-boot persistence overlay:
Wi-Fi passwords and the recovery session still reset unless you follow
the separate persistence document.

WinPE driver packages do not go here. Put those in:

  BSAFE-PE-Drivers\

on the same USB volume (see that folder's README).

You can read and write this folder from Windows Explorer when the stick
is plugged into a PC, from WinPE (the USB drive letter, not X:\), and
from Linux recovery under /media/bsafe/<volume>/BSAFE.
