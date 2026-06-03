# BSAFE Linux recovery (experimental)

**HTML documentation (full guide):** [`docs/developer/bsafe/BSAFE_LINUX_RECOVERY.html`](../docs/developer/bsafe/BSAFE_LINUX_RECOVERY.html) in the repo (browse on GitHub or open locally in a browser).

**Persistence overlay (saving Wi-Fi etc. across reboots):** the ISO is **stateless by design**. See [`docs/developer/bsafe/RECOVERY_LINUX_PERSISTENCE.md`](../docs/developer/bsafe/RECOVERY_LINUX_PERSISTENCE.md) for the rationale, the trade-offs, and the supported manual procedure for operators who explicitly want a persistence partition on a specific USB stick.

Minimal **live ISO** (on **Ubuntu/WSL** you get **Ubuntu** matching the host, e.g. noble; on **Debian** you get **bookworm**) with **Wi‑Fi** (**iwd** + **linux-firmware** / **firmware-linux**), **Ethernet**, **storage tools**, a **localhost web recovery UI** (browser kiosk, same flows as WinPE), plus a **text dialog** fallback. Use this alongside **WinPE** when you want Linux’s driver stack for wireless.

## Where everything lives (one `recovery-linux/` tree)

There is **one** live-ISO directory in the repo: **`recovery-linux/`**. Subfolders are not separate projects:

| Path | Role |
|------|------|
| **`recovery-linux/build/`** | `build-debian-live.sh`, hooks, chroot **includes**; this is what runs **live-build**. |
| **`recovery-linux/recovery-webui/`** | Python server + static web UI, staged into the ISO as **`/opt/bsafe-recovery-web`**. |
| **`recovery-linux/assets/`** | **`assets/branding/`** PNGs (shield + banner) for **feh** / web header; optional **`banner-main.png`** as **`splash.png`** fallback (else **`bsafe_ui/Assets/banner-main.png`**). |
| **`bsafe_recovery_linux/`** at **repo root** | **C++** **`bsafe-recovery`**; **CMake** compiles it during **`build-debian-live.sh`** and installs **`/usr/bin/bsafe-recovery`** on the ISO. |

If you build from **`/mnt/d/...`** in WSL, **`build-live-iso.sh`** rsyncs **`recovery-linux/`** and **`bsafe_recovery_linux/`** under **`/tmp/bsafe-recovery-linux-build/`** before running **live-build**. That is a **build cache**, not a second source tree you maintain.

## This ISO is not WinPE (recovery “UI” here)

| | **WinPE** (`tools/Build-RecoveryIso.ps1`) | **This Linux ISO** |
|---|-------------------------------------------|---------------------|
| **Graphical app** | **`bsafe_recovery_ui.exe`** (WPF) | **No WPF.** **Web UI** at **`http://127.0.0.1:8765/`** (kiosk browser) driven by **`bsafe-recovery`**, plus **dialog** on the text console and CLI |
| **Bootable USB on Windows** | ADK + `Build-RecoveryIso.ps1 -UsbDrive X` | Build **`.iso`** in WSL, then **[Rufus](https://rufus.ie/)** (or `dd` on Linux) to the USB stick |

If you want the **identical** WPF binary as on Windows, stay on the **WinPE** pipeline. This Linux path adds a **second implementation**: HTML/CSS/JS plus a tiny **Python** server that only spawns **`bsafe-recovery`** with validated arguments (no shell). It is the closest practical match without shipping a separate desktop runtime (for example .NET GUI on Linux).

## Finish line: bootable USB from WSL

1. **Install build tools** (once), in Ubuntu WSL:
   ```bash
   sudo bash /mnt/d/BSAFE/recovery-linux/install-build-deps.sh
   ```
   (Adjust the path if your repo is not on `D:`. Installs **live-build**, **CMake**, **QEMU**, **OVMF**, etc.)

2. **Build the ISO** (single script; preflight + drvfs rsync + **live-build**). From repo root in WSL:

   ```bash
   export BSAFE_COPY_ISO_TO_WINDOWS=/mnt/f/BSAFE/dist
   mkdir -p "$BSAFE_COPY_ISO_TO_WINDOWS"
   bash recovery-linux/build-live-iso.sh
   ```

   **Only `BSAFE_COPY_ISO_TO_WINDOWS` is worth exporting.** `build-live-iso.sh` clears other stale `BSAFE_*` overrides from your shell each run (`BSAFE_LB_KEEP_WORK`, `BSAFE_BOOTAPPEND_EXTRA`, etc.). To reset manually first: `source recovery-linux/clean-build-env.sh`.

   **Try the ISO in QEMU:** `bash recovery-linux/tools/boot-iso-qemu.sh /path/to/the.iso` (opens a normal QEMU window; pass extra **QEMU** flags at the end if you need them). For guided nomodeset testing, run `bash recovery-linux/tools/boot-iso-qemu.sh --safe-graphics /path/to/the.iso`.

3. **Flash the stick on Windows** with [Rufus](https://rufus.ie/):
   - **Device:** your USB stick (for example **`F:`** when it is the empty target drive; Rufus lists the whole device, not only the letter).
   - **Boot selection:** the **`.iso`** from **`dist\`** (same file `Build-FromWindows.ps1` copies out of WSL).
   - **UEFI PCs:** Ubuntu-target ISOs from this tree add a small **FAT EFI boot image** inside the hybrid ISO and run **`isohybrid -u`**, so the stick should enumerate as **UEFI bootable**, not only BIOS/isolinux. If the firmware is **UEFI-only** (no CSM), an older ISO without that path would not offer a boot entry; rebuild with a current **`build-debian-live.sh`**.
   - **Partition scheme:** for pure UEFI, **GPT** is typical; Rufus usually picks this when you select the ISO.
   - Click **START**. Try **ISO image** mode first. If you see **GRUB** but **vmlinuz not found**, use **DD image** mode or rebuild with the current EFI hook (embedded GRUB **search**es for `/live/vmlinuz`). If the firmware does not show the stick, try **DD** mode (verbatim write).
   - **Secure Boot:** the embedded loader is **not** Microsoft-signed; you **will** need **Secure Boot off** in the firmware setup screen, or your own signing flow. See the [Secure Boot](#secure-boot) section below for details and the BitLocker / LUKS recovery-key warning.
   - **Warning:** this **erases** that USB stick.

4. **Boot** the PC from USB (UEFI or legacy per firmware; try UEFI first). Login **`user`** / **`bsafe`** for text consoles or any greeter; **`sudo`** is passwordless for **`user`**. **Graphical recovery** comes up on **tty7** (often **Alt+F7**); the kiosk browser opens **`http://127.0.0.1:8765/`** (localhost only). **Alt+F1** shows the text console with a short hint; run **`bsafe-recovery-menu`** for the **dialog** UI. **Wi‑Fi:** web **Network** tab or **`iwctl`**. **Ethernet** usually gets DHCP. **CLI:** **`bsafe-recovery list --repo /path/to/repo`**.

## Security during recovery (practical, not paranoid)

You already have **physical access** to the machine; the recovery stick is built for that. The risk we care about is **someone on the same network** (café Wi‑Fi, compromised VLAN, etc.) reaching the recovery session while you are connected and restoring.

| What the image does | Why |
|---------------------|-----|
| **Web UI on `127.0.0.1` only** | Remote hosts cannot drive restore/verify/wipe APIs |
| **`bsafe-recovery-firewall`** at boot | **Blocks all inbound** on Wi‑Fi/Ethernet; outbound still works (DHCP, DNS, **SMB to your backup server**) |
| **No SSH server** | Only **`openssh-client`** is installed; **`ssh.service` is masked** |
| **No remote login daemons** | **`avahi`**, **`cups`**, **`rpcbind`**, etc. masked if present |

**Still your responsibility:** mount **trusted** backup paths (correct SMB server / USB repo). A malicious server you point the UI at is a social/engineering problem, not something the stick can fully solve. Prefer **cable to a known NAS**, **USB repo**, or **corporate Wi‑Fi you trust** for restore.

**Not the goal:** locking down the console, blocking **`sudo`**, or adding MFA. The operator at the keyboard must be able to work quickly.

**Safe vs “normal” boot (Linux live jargon):** some installers ship two GRUB lines for the same kernel: a **default** line (full kernel mode-setting / GPU stack) and a **“fail-safe” / “safe graphics”** line that adds **`nomodeset`** (and sometimes other tokens) so difficult laptops get a text console or a simpler framebuffer path. BSAFE ships **one recovery image for all hardware**: the default kernel cmdline includes **`nomodeset`**, capped udev timeouts, and laptop driver blacklists (**`BSAFE_LAPTOP_COMPAT=1`** by default), plus **`noplymouth`** and visible **systemd** status on **tty1** (**`BSAFE_LIVE_BOOT_VERBOSE=1`** by default until HP/target boot is fully stable). Set **`BSAFE_LIVE_BOOT_VERBOSE=0`** when rebuilding for quiet splash after boot is sorted.

**Black screen after firmware hands off to the stick (no text, no cursor):** the default build already uses **`nomodeset`** and a verbose console. If you still see almost no text, try a **wired USB keyboard** on a **USB2** port and **Alt+F1** for **tty1**. Add extra tokens one at a time when rebuilding:

```bash
export BSAFE_BOOTAPPEND_EXTRA='acpi_osi=Linux'
bash recovery-linux/build-live-iso.sh
```

To restore the older quiet Plymouth boot (not recommended for customer sticks):

```bash
export BSAFE_LIVE_BOOT_VERBOSE=0
export BSAFE_LAPTOP_COMPAT=0
bash recovery-linux/build-live-iso.sh
```

**Dell laptop, black screen, but an LED lights up on a function key (often around F5):** on many Latitudes that key is **keyboard backlight** (or another **Dell WMI** LED). If it flips on while the panel stays black, the **kernel and ACPI are often already running**; try an **external HDMI or USB‑C display**, **BIOS** hybrid vs discrete graphics, then a rebuild with **`BSAFE_BOOTAPPEND_EXTRA='acpi_osi=Linux'`** ( **`nomodeset`** is already in the default cmdline). **Nvidia‑Optimus** machines sometimes need **`modprobe.blacklist=nouveau`** added via **`BSAFE_BOOTAPPEND_EXTRA`** for a first boot test only.

**HP laptop: `Timed out for waiting the udev queue being empty` during USB boot:** this comes from **live-boot** waiting for **udev** to finish probing hardware. It is common on **HP Pavilion / EliteBook** when booting from USB, especially if other USB devices are attached or the firmware enumerates many internal USB endpoints (fingerprint reader, Bluetooth, camera). After the timeout message, boot may continue slowly (wait 2–3 minutes) or **sit forever** on a black/splash screen (that is a hang, not a slow boot).

Try first **without rebuilding**:

1. Use a **rear USB 2.0 port** if available; avoid hubs and dongles.
2. Unplug **all other USB devices** (drives, docks, receivers) except the recovery stick.
3. **Secure Boot off**; try **UEFI** boot (not Legacy) with Rufus **ISO image** mode.
4. In firmware setup, **reset BIOS defaults** and disable **Fast Boot** if present.

If it **sits forever** after the udev message, **rebuild and re-flash the stick**. A normal build is enough (HP boot tokens are already in the default cmdline):

```bash
bash recovery-linux/build-live-iso.sh
```

Only **`export BSAFE_COPY_ISO_TO_WINDOWS=...`** is needed for normal builds. **`build-live-iso.sh` clears other stale `BSAFE_*` exports** (`BSAFE_LB_KEEP_WORK`, `BSAFE_BOOTAPPEND_EXTRA`, …) each run. Optional: **`source recovery-linux/clean-build-env.sh`** to reset your shell before exporting the copy path.

**HP boot is slow but progressing:** on Pavilion/EliteBook over USB this is common. You may see **udev queue timeout** or **`nvme nvme0: I/O tag … timeout, completion polled`** while the kernel waits on the internal SSD firmware (often **NVMe APST**). Current builds use a **small initramfs** (`MODULES=list` plus **`/etc/initramfs-tools/modules`**, not **`most`** / **`dep`**), **`nvme_core.default_ps_max_latency_us=0 pcie_aspm=off`**, and **`bsafe-deferred-storage.service`** (loads **`vmd`** then **`nvme`** before the recovery UI). Check **`cat /run/bsafe-deferred-storage.log`** on **tty1** if disks are missing.

**Internal NVMe not visible in the recovery UI:** on many Intel laptops the SSD is behind **Intel VMD**. The image loads **`vmd`** before **`nvme`**. If **`lsblk`** still shows no **`nvme*n*`**, open HP firmware setup and try **disable Intel VMD** (or switch storage from **RAID** to **AHCI/NVMe**), then reboot the stick. Until then, use a **USB backup drive** for repo access.

The default cmdline includes **`nomodeset i8042.noloop tsc=unstable hpet=disable processor.max_cstate=1`**, udev timeout caps, and driver blacklists for HP/Nvidia laptops.

**HP boot hangs at `Disabling IRQ #11`:** this is usually caused by **`noapic`** on the kernel cmdline. Current default builds **do not** include **`noapic`**. If you added it manually or use an older stick that baked it in, rebuild with a current tree (or **`BSAFE_BOOTAPPEND_EXTRA`** without **`noapic`**). Some **other** HP models still need **`noapic`** for the udev timeout; try **`export BSAFE_BOOTAPPEND_EXTRA='noapic'`** only if udev timeout returns and you are **not** stuck at IRQ #11.

**HP boot hangs at `clocksource` / `Switched to clocksource tsc` (or a long freeze with no progress):** common on **Pavilion / EliteBook** with kernel **6.x** when the firmware exposes a broken **TSC** or **HPET**. Default builds already add **`tsc=unstable hpet=disable processor.max_cstate=1`** (via **`BSAFE_LAPTOP_COMPAT=1`**, on by default). Rebuild with **`bash recovery-linux/build-live-iso.sh`** and re-flash. If it still stalls, try **`export BSAFE_BOOTAPPEND_EXTRA='clocksource=acpi_pm'`** once (never combine **`noapic`** with an IRQ #11 hang).

**`(initramfs) Unable to find a medium containing a live file system` (drops to BusyBox shell):** the kernel and initramfs started, but **live-boot** could not mount **`/live/filesystem.squashfs`** on the USB stick. Common causes: **missing `usb-storage` in initramfs** (fixed in current builds via **`/etc/initramfs-tools/modules`** in **`9999-bsafe.chroot`**), **`live-media=removable`** on the cmdline (removed; some sticks/SSDs are not marked removable), **HP USB 3.0 ports** enumerating slowly, or a bad Rufus flash. Try first **without rebuilding**: rear **USB 2.0** port, no other USB devices, Rufus **ISO image** mode (if that fails, try **DD image** mode), **Secure Boot off**, UEFI boot. On the **initramfs** shell: **`cat /proc/cmdline`**, **`ls /dev/sd* /dev/sr*`**, **`dmesg | tail -40`**. Rebuild and re-flash with a current tree:

```bash
export BSAFE_COPY_ISO_TO_WINDOWS=/mnt/f/BSAFE/dist
bash recovery-linux/build-live-iso.sh
```

Confirm the build log shows **`initramfs module verify ok`** and **`live-media-delay=8 rootdelay=5`** in the kernel cmdline line (and **no** **`live-media=removable`**).

**Boot hangs at `Job bsafe-recovery-firewall.service/start` / long `(N of 5)` on tty1:** ensure **`systemd-networkd-wait-online`** stays masked (default in current hooks). Firewall runs **after iwd** with a **15 s** timeout so it cannot block Wi‑Fi for minutes.

**Boot hangs 2–3 minutes / “Wait for Network”:** older images enabled **`systemd-networkd-wait-online`**, which blocks until Ethernet gets DHCP. On a **Wi‑Fi-only laptop with no cable**, that waits ~**2 min** for nothing. Current builds **mask wait-online**, set wired **`RequiredForOnline=no`**, and use **`resolvconf`** with iwd (not **`systemd-resolved`**). **`smartd`** is masked (harmless package install, no daemon at boot).

**`iwd.service` failed / Wi‑Fi scan empty / no SSIDs:** use **`NameResolvingService=resolvconf`** and **`iwd.service.d/50-bsafe-resolvconf.conf`** (RuntimeDirectory + ReadWritePaths). Do **not** switch iwd to **`systemd-resolved`** on the live image. **`bsafe-wifi-ready.service`** unblocks rfkill and fixes **`/etc/resolv.conf`** before iwd. On **tty1**: **`systemctl status iwd bsafe-wifi-ready`**, **`journalctl -u iwd -b --no-pager | tail -40`**, **`rfkill list`**, **`iwctl device list`**, **`iwctl station wlan0 get-networks`**.

**Touchpad not working (HP and other laptops):** default builds ship **`xserver-xorg-input-all`**, **`libinput-tools`**, early **`i2c_hid`** module load, **`psmouse.synaptics_intertouch=1`**, **`i8042.noloop`**, and **`bsafe-touchpad-enable.service`**. Use a **USB mouse** if needed, then on **tty1** run **`libinput list-devices`**.

**Wi‑Fi connects but no IP / “Still waiting for DHCP”:** iwd runs DHCP (`EnableNetworkConfiguration=true`). Enterprise joins wait up to **90 s**, then **`iwd` restart + `dhclient`**. On **tty1**: **`ip -4 addr show`** and **`journalctl -u iwd -b --no-pager | tail -40`**.

If the build fails after a bad cache, wipe the workspace and (if needed) the persistent apt pool: `sudo rm -rf recovery-linux/work/live-build` and `sudo rm -rf /var/cache/bsafe-live-build`.

**Build looks stuck after many `Del …` lines:** that is **`apt-get autoremove`** after purging Ubuntu chromium/snap stubs inside **`9999-bsafe.chroot`**. It can sit silent for several minutes while removing large packages (e.g. old **`linux-firmware`** metadata). Current hooks **`apt-mark manual`** on **`linux-firmware`**, **`iwd`**, kernel metapackages, etc., so autoremove must not strip Wi‑Fi firmware. You should then see **`9999-bsafe.chroot: enabling systemd units...`** and **`chroot hook finished`**. Earlier in the same hook, **`update-initramfs -u -k all`** often runs **5–15 minutes** with almost no output; wait for **`update-initramfs finished`**. In another terminal: `ps aux | grep -E 'lb build|update-initramfs|apt-get'`.

### Why every run used to download “everything”

By default **`build-debian-live.sh` deletes `recovery-linux/work/live-build/`** each time, which used to throw away live-build’s **`cache/`** directory inside that tree. That **`cache/`** holds the downloaded **`.deb`** pools (**`packages.bootstrap`**, **`packages.chroot`**, etc.), so a full wipe forced **apt** to fetch hundreds of packages again.

**What the script does now:** unless you opt out, **`work/live-build/cache`** is a **symlink** to **`/var/cache/bsafe-live-build`** on the build host (WSL ext4, not drvfs). The **`.deb`** files stay there across clean workspace deletes. Opt out with **`BSAFE_LB_APT_CACHE_DIR=none`**.

**Three knobs:**

| Knob | What it does |
|------|----------------|
| **`BSAFE_LB_APT_CACHE_DIR`** | Persistent directory for **`cache/`** (default **`/var/cache/bsafe-live-build`**). Set to **`none`** to keep the pool only inside **`work/live-build`** (lost when work is deleted). |
| **`BSAFE_LB_KEEP_WORK=1`** | Keeps **`work/live-build/`** itself so **`lb build`** can skip finished stages when inputs are unchanged; also keeps the **CMake** build under that tree. |
| **`BSAFE_LB_CACHE_STAGES`** | Optional; if set, passed to **`lb config --cache-stages`** (e.g. **`bootstrap chroot`**) to snapshot whole stages. **Large on disk**; only if you know you want it. |
| **`BSAFE_BOOT_THEME=1`** | Legacy no-op. |
| **`BSAFE_LIVE_BOOT_VERBOSE=1`** | **Default (for now).** **`noplymouth`**, **`loglevel=7`**, **`systemd.show_status=yes`** on **tty1** so HP boot hangs stay visible. Set **`=0`** for quiet splash once boot is sorted. |
| **`BSAFE_LAPTOP_COMPAT=1`** | **Default.** **`nomodeset i8042.noloop tsc=unstable hpet=disable processor.max_cstate=1`**, **`nvme_core.default_ps_max_latency_us=0 pcie_aspm=off`**, initramfs **`MODULES=list`**, **`bsafe-deferred-storage`**, udev **25s** caps. Set **`=0`** only for dev/QEMU. |
| **`BSAFE_SAFE_GRAPHICS_DEFAULT=1`** | Legacy alias: adds **`nomodeset`** (redundant when **`BSAFE_LAPTOP_COMPAT=1`**, the default). |

**Faster iteration:** export **`BSAFE_LB_KEEP_WORK=1`** before **`recovery-linux/build-live-iso.sh`** or **`build/build-debian-live.sh`**. Use a **full** clean (unset **`BSAFE_LB_KEEP_WORK`**) after you change the live **distribution**, change the package set in a breaking way, or if **live-build** misbehaves. If apt acts strange after a distro bump, clear **`/var/cache/bsafe-live-build`** once.

## Important limitations

> **Whole-disk `.bdm` restore is Windows-only (W4.17).** The Linux ISO can **list** `.bdm` whole-disk backups (so you can see what is in a repo) but **cannot restore** them. `restore`, `verify`, `get`, and `browse` on a `.bdm` will refuse with an explicit error and a pointer to the per-volume `.bsm` you should use instead. Whole-disk restore (MBR/GPT replay, `diskmeta_manifest` playback, multi-volume sequencing) lives in the WinPE pipeline (`tools\Build-RecoveryIso.ps1`); use that ISO if you need to put a full disk image back. The Linux ISO is a per-volume restore tool plus a hardware-friendly Wi-Fi-capable shell.

> **Secure Boot is not supported by default (W4.20).** The `live-build` GRUB / shim that ships in this ISO is **not** signed by the Microsoft UEFI CA. UEFI machines with Secure Boot **on** will refuse to boot it. See [Secure Boot](#secure-boot) below for what to do.

> **No license check on the Linux ISO (W8.6, by design).** The Linux recovery image (`bsafe-recovery` and the web UI under `/opt/bsafe-recovery-web`) does **not** validate a BSAFE license at runtime. A booted recovery USB will list, browse, verify, and restore from any BSAFE backup repository it can read, regardless of whether the original Windows agent is still licensed. The reasoning, made explicit so it does not look like a bug:
>
> - The licensable surface is **creating new backups** (the Windows agent / service / manager). Restore is the customer reaching their own data and must not be gated on a still-working license server. A "your license expired so you cannot restore" prompt during a real disaster is the worst possible failure mode.
> - The Windows recovery binary that ships inside WinPE follows the same policy (it carries `--recovery-mode` so it bypasses license checks too). The Linux ISO is the same restore-only product, just on a different OS.
> - This is a deliberate policy, not "we forgot to wire it". If you need a different policy (e.g. you sell paid recovery support and want to gate the ISO behind a token), the place to add it is `bsafe_recovery_linux/parse_args.cpp` and the `recovery-linux/recovery-webui/server.py` startup, both of which currently accept any caller on loopback.

**`bsafe_recovery_ui.exe`** (WPF) does not run on Linux. This ISO ships a **separate web-based recovery console** that calls the same **`bsafe-recovery`** operations behind a small API (**`recovery-linux/recovery-webui/`**).

For a **single native** binary GUI across OSes, something like **Avalonia** is still an option; see **`docs/developer/bsafe/RECOVERY_LINUX_PORT.md`**. **Wine** for the Windows exe is fragile and not recommended as the primary plan.

## Secure Boot

**Customer / release packaging:** Use [`docs/operations/RECOVERY_HARDWARE_VALIDATION.md`](../docs/operations/RECOVERY_HARDWARE_VALIDATION.md) section 1 for the **deliverable wording** (policy A: disable Secure Boot vs policy B: customer signing) and acceptance checks. The technical summary below is the same content in short form.

The Debian/Ubuntu live ISO produced by `build-debian-live.sh` uses the unsigned upstream `live-build` boot path (GRUB / isolinux from `live-build` itself, plus the kernel and modules from the live distro). It is **not** signed by Microsoft and is **not** chained into a `shim` that the Microsoft UEFI CA trusts. On UEFI hardware with Secure Boot enforced (the default on essentially every retail PC since 2017, and required on every Windows 11 OEM machine), this means:

- The firmware will **refuse** to boot the USB. Symptoms: the USB does not appear in the firmware boot menu, or it appears and shows "Security Violation" / "Verification Failed" / "Image is not authorized" right after selection.
- This is **not** a bug in BSAFE recovery; it is the firmware doing exactly what Secure Boot is designed to do.

There are two supported workarounds, in order of operator effort:

1. **Disable Secure Boot in the firmware** for the recovery session, then re-enable it after the OS partition is restored. This is the BSAFE recovery flow we test against.
   - Have the **BitLocker recovery key** (Windows targets) or the **LUKS passphrase** (Linux targets) in hand first. Toggling Secure Boot on a TPM-bound key protector triggers a one-time recovery prompt.
   - Some OEMs (Lenovo, HP) hide the Secure Boot toggle until you set a UEFI Supervisor / Admin password. Set one, toggle Secure Boot off, save, boot the BSAFE USB, restore, re-enable Secure Boot, remove the Admin password if you do not want to keep it.
2. **Sign the BSAFE Linux boot artifacts yourself** and enroll your CA into the firmware DB (or use Microsoft's `shim-signed` chain with a MOK enrolled at first boot). BSAFE does **not** ship this pipeline; it is a separate signing project that wraps the `.iso` produced by `build-debian-live.sh`. If you need it, you typically:
   - Switch the live-build bootloader to `grub-efi-amd64-signed` (Debian) or `grub-efi-amd64-signed` + `shim-signed` (Ubuntu) so the EFI binaries Microsoft already signed (via Canonical / Debian) chain correctly.
   - Re-sign your custom kernel modules with a MOK (`mokutil --import`) at first boot.
   - Validate against the actual customer firmware before declaring it production-ready; some OEM firmwares ship a reduced DB that excludes Debian / Canonical CAs.

The Windows pipeline (WinPE) has the same Secure Boot caveat with the same workaround; see [`docs/developer/bsafe/PE_RECOVERY.html`](../docs/developer/bsafe/PE_RECOVERY.html) for the WinPE-specific operator instructions.

## Why Linux here

Linux live images ship **broad Wi‑Fi firmware** (**linux-firmware** / **firmware-linux**) and **kernel drivers** without fighting Windows **wlansvc** / NDIS / WinPE service merges. This ISO adds **iwd**, **iw**, and **rfkill**, plus **`bsafe-wifi-status`** and web **Network** / **Diagnostics** actions so operators can see block state and interfaces quickly (something the WinPE stack does not give you in the same way).

## Contents

| Path | Purpose |
|------|---------|
| `install-build-deps.sh` | **`sudo bash` once** on Ubuntu/Debian/WSL: installs `live-build`, `xorriso`, etc. |
| `build/build-debian-live.sh` | Creates a `live-build` workspace under `work/` and builds a hybrid ISO (run on **Debian or Ubuntu** with `live-build` installed). |
| `build/hooks/binary/0810-bsafe-grub-menu.binary` | After live-build writes **`binary/`**, patches every **`grub.cfg`**: removes **failsafe** / **safe graphics** entries, **`set timeout=0`** + **`timeout_style=hidden`**, copies **`splash.png`** into **`binary/boot/grub/`** for GRUB background. |
| `build/patch_lb_binary_grub2_nofailsafe.py` | Host patch for **`/usr/lib/live/build/lb_binary_grub2`**: stock **`[ "${LB_BOOTAPPEND_FAILSAFE}" != "none" ]`** is still true when the variable is **empty** (live-build default), so fail-safe lines were emitted anyway; the patch uses a **`-n`** guard and wraps the per-kernel fail-safe line. Restored on exit from **`lb_binary_grub2.bsafe-grub2-orig`**. |
| `build/write-usb.sh` | Writes that hybrid **`.iso`** to a **USB whole-disk** device with `dd` (Linux; confirmation required). |
| `build/includes/` | Files merged into the live **chroot** (systemd, **polkit** (power off / reboot for the web UI), **dialog** menu, **LightDM** autologin + Openbox kiosk, **`bsafe-wifi-status`**, etc.). |
| `recovery-webui/` | **Python** **stdlib** server + static web app; copied to **`/opt/bsafe-recovery-web`** on the ISO. |
| **`bsafe-recovery`** | Built from **`bsafe_recovery_linux/`** during **`build-debian-live.sh`** and installed to **`/usr/bin`** on the ISO (same repo checkout required). |
| `assets/branding/` | **`bsafe-shield.png`**, **`bsafe-banner-dark.png`** (from **`bsafe_assets/resources/`**); copied into the ISO by **`build-debian-live.sh`**. |
| `assets/` | Optional **`banner-main.png`** (fallback **`splash.png`** if **`rsvg-convert`** fails). **BIOS isolinux** and **UEFI `efiboot.img`** use a full-viewport PNG from **`includes/usr/share/bsafe-recovery/splash.svg`** via **`rsvg-convert`** (see **`build/bootloaders/isolinux/stdmenu.cfg`** for menu colors). |
| `build-live-iso.sh` | **Only build entry you need:** preflight, drvfs → **`/tmp`** rsync when required, **`sudo ./build/build-debian-live.sh`**, optional **`BSAFE_COPY_ISO_TO_WINDOWS`**. |
| `tools/boot-iso-qemu.sh` | Boot an **`.iso`** in **QEMU** with a simple **`qemu-system-x86_64`** line (install **`qemu-system-x86`**). |
| `Build-FromWindows.ps1` | **Windows:** runs **`build-live-iso.sh`** in **WSL**, copies the **`.iso`** to **`dist/`**. |

## One-command flows (“make it so”)

**Windows (WSL2 + Debian/Ubuntu distro, `live-build` installed in that distro):**

```powershell
powershell -File recovery-linux\Build-FromWindows.ps1
```

Default output: **`dist\*.iso`** at the repo root (folder is gitignored). Override: `-OutputDirectory D:\ISO`. Optional: `-WslDistribution Ubuntu-24.04`.

**WSL default distro:** if `*` is **docker-desktop**, the script uses **Ubuntu-24.04** (or another distro with `/bin/bash`) automatically.

**Sudo:** `live-build` must run as root. From an IDE or automation there is **no TTY** for a password. Open an **Ubuntu terminal** and run **`bash recovery-linux/build-live-iso.sh`**, or configure **passwordless sudo** in WSL.

**Ubuntu 24.04 `lb config`:** that release uses an older-compatible `lb config` surface (no `--bootloaders` / `--debootstrap-options`). `build-debian-live.sh` probes `lb config --help` and passes the right flags for both Ubuntu and Debian hosts.

**`lb_binary_syslinux` on Ubuntu 24.04+ (noble):** several upstream mismatches are addressed: (1) Default **`LB_SYSLINUX_THEME=ubuntu-oneiric`** pulls removed packages; the script strips **`LB_SYSLINUX_THEME=`** from top-level **`config/*`** files and sets **`LB_SYSLINUX_THEME="live-build"`** in **`config/source`**. (2) Ubuntu mode defaults **`LB_INITRAMFS=casper`** (kernel under **`binary/casper/`**), but stock isolinux only renames **`binary/live/vmlinuz-*`**; the script sets **`LB_INITRAMFS="live-boot"`** in **`config/source`** and drops **`binary_linux-image` / `binary_syslinux`** stage files so **`lb`** recopies the kernel into **`binary/live/`** after that change. **`ubuntu` + `live-boot`** otherwise defaults **`LB_INITSYSTEM=upstart`**, which installs **`live-config-upstart`** (gone on noble); the script sets **`LB_INITSYSTEM="systemd"`** and clears **`.build/chroot_live-packages`** when applying these overrides. (3) Stock **`/usr/share/live/build/bootloaders/isolinux`** symlinks point at **`/usr/lib/syslinux/isolinux.bin`** and **`vesamenu.c32`**, but noble ships **`/usr/lib/ISOLINUX/isolinux.bin`** and **`.c32`** modules under **`/usr/lib/syslinux/modules/bios/`**; the script seeds **`config/bootloaders/isolinux`** with real files from the **build host**. (4) **`lb_binary_syslinux`** still runs Ubuntu **gfxboot** steps and an unconditional **bootlogo** **cpio** pass that fail without **gfxboot-theme-ubuntu**; for Ubuntu live targets the script applies **`patch_lb_binary_syslinux_noble.py`** to **`/usr/lib/live/build/lb_binary_syslinux`** for the duration of **`lb build`** (restored on exit from **`lb_binary_syslinux.bsafe-noble-orig`**). The same patch switches splash rendering from **`rsvg`** to **`rsvg-convert`** (noble’s **`librsvg2-bin`** does not ship **`/usr/bin/rsvg`**; **`chroot … /usr/bin/env -i … rsvg`** would fail even with an includes shim if that shim never landed in the tree). Chroot packages include **`librsvg2-bin`**, **`syslinux-utils`**, and **`bsafe.list.binary`** as before. Delete **`.bsafe-noble-orig`** after **`apt upgrade live-build`**. If an old BSAFE stub replaced **`lb_binary_syslinux`**, restore from **`lb_binary_syslinux.bsafe-orig`** or reinstall **`live-build`**.

**Wrong mirror (`archive.ubuntu.com/.../bookworm`):** when building **Debian** live on Ubuntu, the script sets `--mode debian` and `deb.debian.org` mirrors.

**`Contents-amd64.gz` 404 during `lb_chroot_linux-image`:** Ubuntu’s packaged live-build is often too old to build **Debian bookworm** (Debian [#1041261](https://bugs.debian.org/1041261)). On **Ubuntu/WSL** hosts the build script defaults to an **Ubuntu live** matching your release (e.g. **noble**) instead, which avoids that bug. On **Debian** hosts it still defaults to **bookworm**. Override with `BSAFE_LIVE_DISTRIBUTION=bookworm` only if you have a new enough `live-build`. Clear stale apt pool if needed: `sudo rm -rf /var/cache/bsafe-live-build`.

**Linux (repo already on ext4, or you are fine building in place):**

```bash
cd recovery-linux/build
sudo ./build-debian-live.sh
sudo ./write-usb.sh "$(ls -t ../work/live-build/*.iso 2>/dev/null | head -1)" /dev/sdX   # after lsblk; whole disk, not a partition
```

**WSL but repo only exists under `/mnt/d/...`:** run the same script from a WSL shell (no PowerShell required):

```bash
bash /mnt/d/BSAFE/recovery-linux/build-live-iso.sh
```

Same with **`BSAFE_COPY_ISO_TO_WINDOWS`** set if you want the **`.iso`** copied to **`dist/`** on the Windows drive.

## Requirements (build host)

- **Debian 12+** or **Ubuntu 22.04+** (native or VM).
- Packages: `live-build`, `debootstrap`, `squashfs-tools`, `xorriso`, `isolinux` (as needed by your distro’s live-build docs).
- On **Ubuntu/WSL**: `install-build-deps.sh` pulls **`debian-archive-keyring`** too (needed if you ever build **Debian** live; harmless for Ubuntu-only ISOs).
- **Root or sudo** for `lb build` (chroot).

### Building from WSL2 (Windows)

Yes. Use **WSL2** with an **Ubuntu** or **Debian** distro (not WSL1 if you can avoid it).

1. **Install packages inside WSL**, same as on native Linux, for example:
   `sudo apt update && sudo apt install -y live-build debootstrap squashfs-tools xorriso isolinux syslinux syslinux-common`
2. **Work on the Linux filesystem**, not `/mnt/d/...`. `live-build` uses chroots, many small files, and root-owned artifacts; builds on **drvfs** (`/mnt/c`, `/mnt/d`) are often **slow** and can hit permission or metadata quirks. Copy or clone the repo to something like `~/src/BSAFE`, then:
   `cd ~/src/BSAFE/recovery-linux/build && sudo ./build-debian-live.sh`
3. **Read the ISO from Windows** via `\\wsl$\Ubuntu\home\you\src\BSAFE\recovery-linux\work\live-build\` (distro name may differ), or `cp` the `.iso` to `/mnt/d/BSAFE/dist/`.

If `lb build` fails in WSL (uncommon on recent WSL2, but possible around loop devices or `isohybrid`), run the same script on a **native Linux** machine or VM; the script does not require Windows.

### Troubleshooting: `cp: cannot stat '/root/isolinux/isolinux.bin'` (or `vesamenu.c32`)

That path appears inside **`lb_binary_syslinux`** when it runs **`cp -aL /root/isolinux/...`** after copying the **live-build** isolinux theme into the chroot. On **Ubuntu 24.04+**, the theme’s **symlinks** point at paths that no longer exist; the script **pre-materializes** **`config/bootloaders/isolinux`** on the **build host** and patches **`lb_binary_syslinux`** as described above. Use a current **`build-debian-live.sh`**, **`python3`** on the host, and a **clean** **`work/live-build`** when testing (unset **`BSAFE_LB_KEEP_WORK`** once).

## Firmware and non-free

Good Wi‑Fi often needs **non-free firmware** blobs. The script enables Debian **`non-free-firmware`** (and contrib) so metapackages like **`firmware-linux`** can pull **linux-firmware**. Review your redistribution policy before shipping ISOs to customers.

## Full pipeline: build the ISO, then put it on USB

`build-debian-live.sh` runs **CMake** on the **build host** to produce **`bsafe-recovery`**, copies that binary into the live chroot includes, then runs **`lb build`** (debootstrap, packages, squashfs, `xorriso`). You end up with one **`.iso`**. The build host should match the live target family (Ubuntu host for Ubuntu live, Debian for Debian) so **glibc** stays compatible.

On the live system, **`bsafe-recovery`** is on **`PATH`**; the login **dialog** menu can list backups, run **repo-preview**, **browse --list-dir**, **verify** (quick or full chunk SHA-256 when the binary is built with OpenSSL), and **restore** to a raw image file, a fixed or dynamic **VHD**, a fixed or dynamic **VHDX**, or directly to a block device. Pick the container with **`--format raw|vhd|vhd-dynamic|vhdx|vhdx-dynamic`** (omit to auto-detect from the **`--out`** file extension). Encrypted repos and block-device targets need **`--password`** or **`--i-know-this-will-erase-the-disk`** as documented in **`bsafe-recovery help`**. For **file extraction**, run **`get`** from a shell (example: **`bsafe-recovery get --repo /mnt/r --manifest host-....bsm --path '\\Users\\you\\file.txt' --out /tmp/out.bin`**). **`cifs-utils`** is included so you can **`mount.cifs`** SMB backup locations before pointing **`--repo`** at the mounted path.

**File catalog (`.bscat`) - automatic rebuild on miss:** `browse` and `get` consult the per-manifest **file catalog** under **`<repo>/repo/manifests/catalogs/<stem>.bscat`** to enumerate NTFS files without restoring the whole volume. The Windows agent normally writes this file at backup time. When it is missing (older agent, the per-volume `BuildFileCatalog` step failed during backup, the catalog file was not copied with the manifest, or the file lives under a sibling stem after a synthetic-full rotation), **`bsafe-recovery`** now walks the NTFS **MFT** directly from the backed-up volume image, builds the catalog in memory, and persists it to the same **`catalogs/`** directory so subsequent calls hit the fast path. The first browse against a missing-catalog backup will log **`[catalog] no .bscat for ...; rebuilding from volume image`** on stderr and can take from a few seconds (small volume) to a minute or two (multi-hundred-GiB NTFS with millions of MFT records). If the rebuild also fails (volume image is not NTFS, key is wrong, etc.) the error message lists the exact path that was checked, every catalog that does exist in the same repo, and the **`restore`** workaround.

**NTFS volumes:** the live image installs **ntfs-3g** (and **fuse3**) for **`ntfsfix`**, **`mount.ntfs-3g`**, and dependable read/write access via FUSE. The same kernel also ships the **ntfs3** module; use **`mount -t ntfs3`** when you want the in-kernel driver instead. The recovery **Diagnostics** disk table uses Windows-style labels (**Disk 0**, **Partition 1**, **NTFS**, GPT/MBR) to match operator expectations.

### 1) Build the ISO (Linux or WSL2)

```bash
sudo apt update
sudo apt install -y live-build debootstrap squashfs-tools xorriso isolinux syslinux syslinux-common

cd recovery-linux/build
sudo ./build-debian-live.sh
```

The script prints the **absolute path** to the `.iso` under `recovery-linux/work/live-build/`. On **WSL2**, keep the repo under **`~/...`** in the Linux filesystem (see above), not `/mnt/d/...`.

### 2a) Write USB from **Linux** (native or dual-boot)

1. Plug in the USB stick.
2. Run **`lsblk`** and identify the **whole disk** (e.g. `/dev/sdb`), not a partition (`/dev/sdb1`).
3. Run (example paths; use your real ISO and device):

```bash
cd recovery-linux/build
sudo ./write-usb.sh /path/to/live-image-*.hybrid.iso /dev/sdX
```

You must type the device path again to confirm. **Wrong device wipes the wrong disk.**

**WSL2:** attaching a physical USB to WSL is non-trivial; for a Windows-first workflow, use **2b** after copying the ISO out.

### 2b) Write USB from **Windows**

1. Copy the `.iso` to a Windows folder if it was built in WSL, e.g. from WSL:
   `cp ~/src/BSAFE/recovery-linux/work/live-build/*.iso /mnt/d/BSAFE/dist/`
2. Use **[Rufus](https://rufus.ie/)** (or similar): select the ISO, select the USB drive, write. Hybrid Debian live ISOs usually work with Rufus’s default or **DD** mode if it asks.

## Quick build (reference)

```bash
cd recovery-linux/build
sudo ./build-debian-live.sh
```

## Look and feel

The default live kernel cmdline is **`noplymouth loglevel=7 systemd.show_status=yes`** plus **`nomodeset`**, **`tsc=unstable hpet=disable processor.max_cstate=1`**, udev timeout caps, and laptop driver blacklists (**`BSAFE_LIVE_BOOT_VERBOSE=1`** and **`BSAFE_LAPTOP_COMPAT=1`** by default). Operators see **systemd** service lines on **tty1** during early boot; **Alt+F7** switches to the graphical recovery UI once **LightDM** starts. Set **`BSAFE_LIVE_BOOT_VERBOSE=0`** when rebuilding if you want the older **`quiet splash`** + **Plymouth** path (**`bsafe`** theme, same **`splash.png`** as **GRUB**, **LightDM**, and **Openbox** via **feh**). **`console=ttyS0`** is **off by default** so the VGA console stays active in QEMU until **X**; set **`BSAFE_LIVE_SERIAL_CONSOLE=1`** when rebuilding the ISO if you need serial logs (**`qemu … -display none -serial stdio`**). Stock **live-build** always added a second fail-safe GRUB line per kernel; the build pins **`LB_BOOTAPPEND_FAILSAFE="none"`** and patches **`/usr/lib/live/build/lb_binary_grub2`** via **`build/patch_lb_binary_grub2_nofailsafe.py`** so **no fail-safe menu entries** are generated. **`0810-bsafe-grub-menu.binary`** still post-edits **`grub.cfg`** (and **`build-debian-live.sh`** clears **`.build/binary_hooks`** before **`lb build`** so hooks are not skipped on incremental runs). Branding is the same **`splash.png`** (from **`splash.svg`**) end to end: **GRUB** (embedded **`efiboot.img`** from **`0800-bsafe-efibootimg.binary`** and the ISO **`grub.cfg`** patched by **`0810-bsafe-grub-menu.binary`**) uses **`timeout=0`** and **`timeout_style=hidden`**, drops any remaining **failsafe** / **safe graphics** style entries, and may show **`/boot/grub/splash.png`** before the kernel loads. **BIOS isolinux** keeps **`MENU BACKGROUND`** for a fraction of a second (**`TIMEOUT 1`** in 0.1s units, ~0.1s) then boots. **LightDM** autologins immediately (**`autologin-user-timeout=0`**). After **X** starts, **`bsafe-openbox-autostart`** calls **`plymouth quit`**, paints **feh**, polls **`/api/health`**, then the kiosk browser opens **`http://127.0.0.1:8765/`** (same WinPE-style web shell as **`recovery-webui/static/`**). The main page still shows a short “connecting” overlay until **`/api/health`** succeeds. Optional legacy page **`/boot-splash`** still exists for diagnostics. **`9999-bsafe.chroot`** copies **`splash.png`** into **`/usr/share/plymouth/themes/bsafe/`**, runs **`plymouth-set-default-theme bsafe -R`**, then **`update-initramfs`** so the initramfs matches.

**Ordering and permissions:** **`bsafe-recovery-web.service`** uses **`Type=simple`**, so systemd can mark the unit **active** before Python has bound **127.0.0.1:8765**. It runs as **`root`** (block devices, **iwd**, **systemctl**). It is ordered **`After=bsafe-deferred-storage.service`** (not **`network.target`**) so a slow network does not delay the loopback server. **`lightdm.service.d/bsafe-after-web.conf`** runs **`ExecStartPre=-/usr/local/sbin/bsafe-wait-recovery-web.sh`**, which polls **`/api/health`** for up to ~25s (then exits 0 anyway) so **LightDM** usually does not start while the port is still closed. **`bsafe-boot-milestones.service`** (root) runs **`After=`** the web unit, appends to **`/run/bsafe-boot.log`** with **`umask 022`** and **`chmod 0644`**, and detects the console with **`wget`/`curl`** on **`/api/health`** (not only **`systemctl is-active`**) so splash lines match a listening server. **`9999-bsafe.chroot`** strips **`\r`** from BSAFE unit files and scripts so **systemd** is not fed CRLF from Windows checkouts. **`bsafe-openbox-autostart`** keeps only a **short** **`/api/health`** poll (~10s max), then launches the browser on **`/`** so operators land in the main recovery UI; **`boot-splash.html`** remains available at **`/boot-splash`** if needed.

**LightDM** autologins **`user`** into the **`bsafe-recovery`** X session (`/usr/share/xsessions/bsafe-recovery.desktop` → **`bsafe-lightdm-session`** → **`openbox-session`**), avoiding Ubuntu’s stock **`/etc/X11/Xsession`** path for the default **`openbox`** session. **`/var/lib/AccountsService/users/user`** sets **`XSession=bsafe-recovery`** so LightDM does not prefer AccountsService over **`autologin-session`** and keep a stock session. **`/etc/xdg/openbox/autostart`** starts **`bsafe-openbox-autostart`** and the **wmctrl** loop with **`nohup … &`** (never a blocking **`wait`**) because **`openbox-autostart`** runs that script to completion **before** Openbox starts; blocking there leaves a blank **X** with only the root cursor. There is **no** **`~/.config/openbox/autostart`** in skel (some distros would run both and start the kiosk twice). **`bsafe-openbox-autostart`** uses **`flock`** so a duplicate autostart still only yields one browser. **`~/.xsession`** still runs **`bsafe-nodm-xsession`** for **`startx`**-style use only. Browser order: **`bsafe-kiosk-shell`**, then **Chromium** (real **.deb** only), then **Firefox** (Debian ESR / non-snap), then **Epiphany**. **`bsafe-recovery-web.service`** runs **`python3 /opt/bsafe-recovery-web/server.py`** as **`root`** on **127.0.0.1** only, ordered **before** **`lightdm.service`**. On **tty1** you get a short hint instead of the auto **dialog** menu when **LightDM** is enabled; run **`bsafe-recovery-menu`** for the text UI or **`bsafe-diag`** for a one-file support bundle (**`/tmp/bsafe-diag.txt`**). Optional **`banner-main.png`** remains available for **`fbi`** from a shell; **dialog** still uses **`/etc/dialogrc`**.

To hack the UI, edit **`recovery-linux/recovery-webui/static/`** and rebuild the ISO. Optional env: **`BSAFE_RECOVERY_WEB_BIND`**, **`BSAFE_RECOVERY_WEB_PORT`**, **`BSAFE_RECOVERY_BIN`**. Optional **`CHROMIUM_EXTRA_FLAGS`** (e.g. **`--no-sandbox`**) is appended when launching Chromium if you customize the live image.

### Troubleshooting: “it crashes” or blank graphical session

0. **QEMU shows “Display output is not active” then a black screen for a long time:** Older ISOs defaulted to **`console=ttyS0`**, which steers the primary console to **serial** and leaves the **VGA** window idle until **X** (OVMF may print “Display output is not active”). Rebuild with a current **`build-debian-live.sh`** (serial is **`BSAFE_LIVE_SERIAL_CONSOLE=1`** only). **`tools/boot-iso-qemu.sh`** defaults to **`-vga std`**; use **`BSAFE_QEMU_VGA=virtio`** only if you need it. **TCG** without KVM is slow; allow several minutes before **LightDM**.

0a. **Build fails at `lb_chroot_hacks` with `mkinitramfs: failed to determine device for /`:** live-build chroots have no block device for **`/`**, so **`MODULES=dep`** (Ubuntu **`driver-policy`**) cannot run **`update-initramfs`**. Current tree ships **`zz-bsafe-fast-initramfs.conf`** with **`MODULES=list`**. Do a **full** rebuild: **`unset BSAFE_LB_KEEP_WORK`**, remove **`recovery-linux/work/live-build`**, then **`bash recovery-linux/build-live-iso.sh`** (do **not** run **`build-debian-live.sh`** directly from **`/mnt/f/...`** drvfs).

0b. **Initramfs error `can't create /root/etc/network/interfaces: nonexistent directory` then black screen:** **live-boot** stages **`/etc/network/interfaces`** onto **`/root`** during **`/init`**; the squashfs root must already contain **`/etc/network/`**. Fixes in tree: **`ifupdown`** in **`bsafe.list.chroot`**, a stub **`build/includes/etc/network/interfaces`**, and **`9999-bsafe.chroot`** re-creates the tree if it is missing before **`update-initramfs`**. After pulling these changes, do **one full rebuild** so the chroot and squashfs are not stale: **`unset BSAFE_LB_KEEP_WORK`** (or **`BSAFE_LB_KEEP_WORK=0`**) and remove **`recovery-linux/work/live-build`**, then **`bash recovery-linux/build-live-iso.sh`**. Until **`/init`** succeeds you never reach **X**, so the graphical boot splash does not appear.

0c. **Brief blue splash then black screen with only a mouse cursor:** Often **Chromium** failing its sandbox or exiting under minimal **X11**. Current ISOs pass **`--no-sandbox --disable-setuid-sandbox`** by default (set **`BSAFE_CHROMIUM_ALLOW_SANDBOX=1`** before LightDM if you need the sandbox). On the live system check **`/tmp/bsafe-chromium.log`**, **`/tmp/bsafe-openbox.log`**, and **`/tmp/bsafe-session.log`**. **Alt+F1** (or **Ctrl+Alt+F1**) for a text console, then **`curl -sS http://127.0.0.1:8765/api/health`**.

1. **Stuck on `plymouth-quit-wait.service` (systemd status “running … / no limit”):** That unit waits for Plymouth to finish. Current images use **`quiet splash`** (no **`noplymouth`**) and a real **`bsafe`** Plymouth theme so **plymouthd** starts and can exit cleanly. If you still see this on a custom fork, confirm the live kernel cmdline is not **`noplymouth`** while Plymouth packages remain installed, and that **`plymouth-set-default-theme bsafe -R`** ran in **`9999-bsafe.chroot`**.
2. **Separate boot hang vs session hang:** A **blinking cursor** after firmware with almost no text is often **kernel/graphics** (defaults already include **`nomodeset`** and verbose **tty1**; try **`BSAFE_BOOTAPPEND_EXTRA`** tokens). A **visible X background** with a small terminal but **no browser** is often **browser packaging** (addressed above for Ubuntu/Firefox) or **Epiphany/WebKit** GPU issues; the script already sets **`LIBGL_ALWAYS_SOFTWARE=1`**, **`WEBKIT_DISABLE_DMABUF_RENDERER=1`**, and **`GSK_RENDERER=cairo`**.
3. **Check the web server:** On **tty1** (or **Alt+F1**): `curl -sS http://127.0.0.1:8765/api/health` should return JSON **`"ok": true`**. If it fails, `systemctl status bsafe-recovery-web.service` and `journalctl -u bsafe-recovery-web.service -b --no-pager`.
4. **Try the text UI:** `bsafe-recovery-menu` does not depend on X or a browser.
5. **CLI:** `bsafe-recovery version` confirms the embedded binary runs; a segfault here points at **glibc/OpenSSL/build**, not the browser.
6. **Black X with only a cursor:** On **tty1**, `cat /var/lib/AccountsService/users/user` should list **`XSession=bsafe-recovery`**. **`tail -80 /tmp/bsafe-session.log`** shows whether **`bsafe-nodm-xsession`** waited for **X** and started **`openbox-session`**; **`tail -80 /tmp/bsafe-openbox.log`** covers the browser launcher. If **`XSession`** is **`openbox`** or **`ubuntu`**, LightDM never ran **`bsafe-lightdm-session`**. If **Openbox** never appears, rebuild with **`BSAFE_BOOTAPPEND_EXTRA='nomodeset'`** (the ISO no longer ships a separate **safe graphics** GRUB entry). After ~18s without **Openbox**, **`xmessage`** may pop a hint on **X** (no WM required).

## Release integration checklist (maintainers)

Use this before calling a Linux ISO “good to ship”:

| Area | Check |
|------|--------|
| **Build host** | Same distro family as the live target (Ubuntu host for Ubuntu ISO, Debian for Debian) so **glibc** matches the embedded **`bsafe-recovery`**. |
| **OpenSSL** | Build host has **`libssl-dev`**; staged binary **`ldd`** shows **`libcrypto`**. The script fails the build if not (override with **`BSAFE_ISO_REQUIRE_OPENSSL=0`** only for experiments). |
| **Chroot hook** | **`9999-bsafe.chroot`** runs: **`/usr/bin/bsafe-recovery`**, **`/opt/bsafe-recovery-web/server.py`**, **`systemctl enable`** for **iwd**, **bsafe-recovery-web**, **bsafe-boot-milestones**, **lightdm**, **bsafe-graphical-vt**; strips **`\r`** from BSAFE unit files and scripts. |
| **Web UI vs CLI** | **`recovery-webui/static/app.js`** ops match **`server.py`** **`build_argv`** (including **`.bdm`** manifest names). |
| **`--at` resolution** | **`manifest_resolve.cpp`** considers both **`.bsm`** and **`.bdm`** when picking a prefix match. |
| **Graphical stack** | **`NODM_XSESSION=/etc/X11/Xsession`**, **`dbus-x11`**, **`xserver-xorg-video-modesetting`**. Openbox autostart uses **`nohup`** for long-running kiosk jobs so they survive autostart shell exit without blocking **`openbox --startup`**. Ubuntu ISO: **Epiphany** with **`WEBKIT_FORCE_SANDBOX=0`**. **`lightdm`** **`ExecStartPre`** runs **`bsafe-wait-recovery-web.sh`**; **`bsafe-openbox-autostart`** does a short **`/api/health`** poll then launches **`/`**. |
| **Power / reboot** | Polkit rule **`99-bsafe-recovery.rules`**; **`busctl`** calls **logind** (works for user **`user`**). |
| **UEFI** | **`0800-bsafe-efibootimg.binary`** on Ubuntu and Debian; **`LB_BOOTAPPEND_LIVE`** synced into embedded GRUB cfg via **`config/bsafe-bootappend-live.txt`**. |
| **Line endings** | Hooks copied from Windows use **`sed -i 's/\r$//'`** so **`/bin/sh`** shebangs are not broken. |

## Next steps (product)

- **Full BSAFE recovery on Linux:** see **[`docs/developer/bsafe/RECOVERY_LINUX_PORT.md`](../docs/developer/bsafe/RECOVERY_LINUX_PORT.md)** and **`bsafe_recovery_linux/`** (CMake builds **`bsafe-recovery`** with **`list`**, **`repo-preview`**, **`browse`**, **`get`**, **`verify`** (quick and full with OpenSSL), and **`restore`** raw to a file or block device). The **web UI** and **dialog** menu expose the common flows; **`iwd`** and shell access remain for advanced use.
- Sign **Secure Boot** if required (separate effort; Debian live + SB is non-trivial).
