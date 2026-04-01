BSAFE WinPE - extra drivers folder
==================================

Place unpacked Windows driver packages here (before booting from this USB).

  Each driver folder should contain the .inf file (and usually .sys / .cat).

  At boot, WinPE runs LoadUsbDrivers.cmd from Program Files\BSAFE, which
  calls drvload on every .inf found under:

    <this USB volume>\BSAFE-PE-Drivers\   (any subfolders)

  You can also add drivers inside the WinPE image under:

    Program Files\BSAFE\Drivers\

  (requires editing the boot.wim, or rebuilding media with files copied there.)

Use drivers that match WinPE architecture (amd64) and your hardware.
Wrong drivers are skipped silently; check the recovery GUI Logs tab if needed.

Network: use the Network tab in BSAFE Recovery for IP settings. Wi-Fi needs
wireless WinPE optional components from the ADK; many images are Ethernet-only.
