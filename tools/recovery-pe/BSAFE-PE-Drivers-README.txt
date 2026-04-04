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

Network: use the Network tab in BSAFE Recovery for IP settings, Wi-Fi scan,
and optional XML profile import (enterprise Wi-Fi). Microsoft documents that
WinPE is not a full consumer Wi-Fi environment; many copype images are
Ethernet-first. Add NIC/wireless drivers here if Wi-Fi hardware is not seen.

By default the Windows agent runs driver export after backup. Use --no-capture-pe-drivers on bsafe.exe backup to skip it.
  BSAFE writes driver packages under <backup>\repo\pe-drivers\packages\ (one
  folder per package). Copy those folders into BSAFE-PE-Drivers on the USB.

There is no single "covers 80% of PCs" driver bundle from BSAFE. For broad
coverage, combine:
  - OEM driver packs for your fleet (same models as production)
  - pnputil /export-drivers from a working Windows install on a reference PC,
    then copy only needed net and storage packages
  - Intel / Realtek / vendor Ethernet packs where Wi-Fi is not required
  - Extra storage (NVMe/RAID) inf folders if disks do not appear in diskpart

Always use amd64 packages that match your WinPE version. See docs:
  docs/developer/bsafe/PE_RECOVERY.html
