BSAFE Bundled Storage Drivers for Different Hardware Restore (DHR)
===================================================================

This folder contains stub INF files for common boot-critical storage
controllers.  They are used by the --dhr feature to inject drivers into
a restored Windows volume so it can boot on hardware different from the
original machine.

Included drivers:
  storahci   - Standard SATA AHCI (covers most SATA controllers)
  stornvme   - Standard NVM Express (covers most NVMe SSDs)
  storvsc    - Hyper-V Virtual Storage Controller
  pvscsi     - VMware Paravirtual SCSI
  viostor    - VirtIO Block + VirtIO SCSI (KVM/QEMU)
  iaStorAC   - Intel Rapid Storage Technology (RST)

How it works:
  BSAFE enumerates PnP hardware IDs for storage controllers on the
  target machine, matches them against the [Models] sections in these
  INFs, and uses DISM to inject the matching drivers into the offline
  Windows volume.

Adding custom drivers:
  Place additional INF + SYS + CAT files in a folder and use:
    BSAFE.exe restore ... --dhr --driver-path "C:\my_drivers"
  The --driver-path flag can be repeated.  Folders are searched
  recursively.

Note:
  The .sys binaries for inbox Windows drivers (storahci, stornvme,
  storvsc) are part of Windows itself.  For third-party drivers
  (pvscsi, viostor, iaStorAC), the actual .sys files should be
  obtained from the vendor and placed alongside the INF.
