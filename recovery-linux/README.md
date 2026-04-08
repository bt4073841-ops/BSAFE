# BSAFE Linux recovery (experimental)

Minimal **live ISO** (on **Ubuntu/WSL** you get **Ubuntu** matching the host, e.g. noble; on **Debian** you get **bookworm**) with **Wi‑Fi** (**iwd** + **linux-firmware** / **firmware-linux**), **Ethernet**, **storage tools**, and optional **BSAFE** splash. Use this alongside **WinPE** when you want Linux’s driver stack for wireless.

## This ISO is not WinPE (recovery “UI” here)

| | **WinPE** (`tools/Build-RecoveryIso.ps1`) | **This Linux ISO** |
|---|-------------------------------------------|---------------------|
| **Graphical app** | **`bsafe_recovery_ui.exe`** (WPF) | **No WPF.** A **text dialog** menu at login (`bsafe-recovery-menu`) plus **`bsafe-recovery`** on the command line |
| **Bootable USB on Windows** | ADK + `Build-RecoveryIso.ps1 -UsbDrive X` | Build **`.iso`** in WSL, then **[Rufus](https://rufus.ie/)** (or `dd` on Linux) to the USB stick |

If you want the **same** WPF recovery window as on Windows, stay on the **WinPE** pipeline. Use **this repo** when you want a **Linux live** system (better Wi‑Fi firmware, `mount.cifs`, `bsafe-recovery` for list, repo-preview, browse, get, verify, restore, etc.).

## Finish line: bootable USB from WSL

1. **Install build tools** (once), in Ubuntu WSL:
   ```bash
   sudo bash /mnt/d/BSAFE/recovery-linux/install-build-deps.sh
   ```
   (Adjust the path if your repo is not on `D:`.)

2. **Build the ISO** (takes a while; run as root or let the wrapper use `sudo`):
   ```bash
   export BSAFE_COPY_ISO_TO_WINDOWS=/mnt/d/BSAFE/dist
   mkdir -p "$BSAFE_COPY_ISO_TO_WINDOWS"
   bash /mnt/d/BSAFE/recovery-linux/build/run-wsl-or-native-build.sh
   ```

3. **Flash the stick on Windows** with [Rufus](https://rufus.ie/):
   - **Device:** your USB stick (for example **`F:`** when it is the empty target drive; Rufus lists the whole device, not only the letter).
   - **Boot selection:** the **`.iso`** from **`dist\`** (same file `Build-FromWindows.ps1` copies out of WSL).
   - Click **START**. For Debian/Ubuntu hybrid ISOs, Rufus usually recommends **ISO image** mode; accept unless you know you need **DD** for a quirky PC.
   - **Warning:** this **erases** that USB stick.

4. **Boot** the PC from USB (UEFI or legacy per firmware; try UEFI first). Login user is **`user`** (live image). You should see the **BSAFE Linux Recovery** **dialog** menu (Wi‑Fi help, **list backups**, **repo-preview**, **browse list-dir**, **verify** quick or full, **restore** to a raw file, shell, etc.). **Wi‑Fi:** follow the menu or run **`iwctl`**. **Ethernet** usually comes up with DHCP. For a shell: **`bsafe-recovery list --repo /path/to/repo`**.

If the build fails, clear a bad live-build cache then retry: `sudo rm -rf /var/cache/live`

## Important limitation

The **WPF** recovery app (**`bsafe_recovery_ui.exe`**) ships only on **WinPE**, not on this Linux live image.

This project is a **separate boot path** with strong hardware support. The Linux side already ships **`bsafe-recovery`** (CLI) and the **dialog** menu. A future **cross-platform UI** (e.g. Avalonia) is described in **`docs/developer/bsafe/RECOVERY_LINUX_PORT.md`**. **Wine** for the Windows exe is fragile and not recommended as the primary plan.

## Why Linux here

Linux live images ship **broad Wi‑Fi firmware** and **kernel drivers** without fighting Windows **wlansvc** / NDIS / WinPE service merges. Many rescue distributions lean on that same stack.

## Contents

| Path | Purpose |
|------|---------|
| `install-build-deps.sh` | **`sudo bash` once** on Ubuntu/Debian/WSL: installs `live-build`, `xorriso`, etc. |
| `build/build-debian-live.sh` | Creates a `live-build` workspace under `work/` and builds a hybrid ISO (run on **Debian or Ubuntu** with `live-build` installed). |
| `build/write-usb.sh` | Writes that hybrid **`.iso`** to a **USB whole-disk** device with `dd` (Linux; confirmation required). |
| `build/includes/` | Files merged into the live **chroot** (systemd units, helper scripts, **dialog** menu). |
| **`bsafe-recovery`** | Built from **`bsafe_recovery_linux/`** during **`build-debian-live.sh`** and installed to **`/usr/bin`** on the ISO (same repo checkout required). |
| `assets/` | Place `banner-main.png` here (or let the script copy from `bsafe_ui/Assets/`). |
| `Build-FromWindows.ps1` | **Windows:** runs the build inside **WSL**, **rsyncs off `/mnt/...`** to `/tmp`, copies the finished **`.iso`** to **`dist/`** (repo root). |
| `build/run-wsl-or-native-build.sh` | **WSL/Linux:** same rsync trick when the repo is on drvfs; optional **`BSAFE_COPY_ISO_TO_WINDOWS`** (e.g. `/mnt/d/BSAFE/dist`). |
| `Makefile` | **`make iso`** / **`make usb DEV=/dev/sdX`** when you are already on native Linux. |

## One-command flows (“make it so”)

**Windows (WSL2 + Debian/Ubuntu distro, `live-build` installed in that distro):**

```powershell
powershell -File recovery-linux\Build-FromWindows.ps1
```

Default output: **`dist\*.iso`** at the repo root (folder is gitignored). Override: `-OutputDirectory D:\ISO`. Optional: `-WslDistribution Ubuntu-24.04`.

**WSL default distro:** if `*` is **docker-desktop**, the script uses **Ubuntu-24.04** (or another distro with `/bin/bash`) automatically.

**Sudo:** `live-build` must run as root. From an IDE or automation there is **no TTY** for a password. Either open an **Ubuntu terminal** and run `bash recovery-linux/build/run-wsl-or-native-build.sh`, or configure **passwordless sudo** in WSL for your user. Otherwise the wrapper exits with an error instead of hanging.

**Ubuntu 24.04 `lb config`:** that release uses an older-compatible `lb config` surface (no `--bootloaders` / `--debootstrap-options`). `build-debian-live.sh` probes `lb config --help` and passes the right flags for both Ubuntu and Debian hosts.

**Wrong mirror (`archive.ubuntu.com/.../bookworm`):** when building **Debian** live on Ubuntu, the script sets `--mode debian` and `deb.debian.org` mirrors.

**`Contents-amd64.gz` 404 during `lb_chroot_linux-image`:** Ubuntu’s packaged live-build is often too old to build **Debian bookworm** (Debian [#1041261](https://bugs.debian.org/1041261)). On **Ubuntu/WSL** hosts the build script defaults to an **Ubuntu live** matching your release (e.g. **noble**) instead, which avoids that bug. On **Debian** hosts it still defaults to **bookworm**. Override with `BSAFE_LIVE_DISTRIBUTION=bookworm` only if you have a new enough `live-build`. Clear stale cache if needed: `sudo rm -rf /var/cache/live`.

**Linux (repo already on ext4, or you are fine building in place):**

```bash
cd recovery-linux
sudo make iso
sudo make usb DEV=/dev/sdX   # after lsblk; whole disk, not partition
```

**WSL but repo only exists under `/mnt/d/...`:** run the same script from a WSL shell (no PowerShell required):

```bash
bash /mnt/d/BSAFE/recovery-linux/build/run-wsl-or-native-build.sh
```

It syncs to **`/tmp/bsafe-recovery-linux-build`**, runs **`sudo ./build-debian-live.sh`**, and leaves the ISO there unless you set:

```bash
export BSAFE_COPY_ISO_TO_WINDOWS=/mnt/d/BSAFE/dist
mkdir -p "$BSAFE_COPY_ISO_TO_WINDOWS"
bash /mnt/d/BSAFE/recovery-linux/build/run-wsl-or-native-build.sh
```

## Requirements (build host)

- **Debian 12+** or **Ubuntu 22.04+** (native or VM).
- Packages: `live-build`, `debootstrap`, `squashfs-tools`, `xorriso`, `isolinux` (as needed by your distro’s live-build docs).
- On **Ubuntu/WSL**: `install-build-deps.sh` pulls **`debian-archive-keyring`** too (needed if you ever build **Debian** live; harmless for Ubuntu-only ISOs).
- **Root or sudo** for `lb build` (chroot).

### Building from WSL2 (Windows)

Yes. Use **WSL2** with an **Ubuntu** or **Debian** distro (not WSL1 if you can avoid it).

1. **Install packages inside WSL**, same as on native Linux, for example:
   `sudo apt update && sudo apt install -y live-build debootstrap squashfs-tools xorriso isolinux syslinux`
2. **Work on the Linux filesystem**, not `/mnt/d/...`. `live-build` uses chroots, many small files, and root-owned artifacts; builds on **drvfs** (`/mnt/c`, `/mnt/d`) are often **slow** and can hit permission or metadata quirks. Copy or clone the repo to something like `~/src/BSAFE`, then:
   `cd ~/src/BSAFE/recovery-linux/build && sudo ./build-debian-live.sh`
3. **Read the ISO from Windows** via `\\wsl$\Ubuntu\home\you\src\BSAFE\recovery-linux\work\live-build\` (distro name may differ), or `cp` the `.iso` to `/mnt/d/BSAFE/dist/`.

If `lb build` fails in WSL (uncommon on recent WSL2, but possible around loop devices or `isohybrid`), run the same script on a **native Linux** machine or VM; the script does not require Windows.

## Firmware and non-free

Good Wi‑Fi often needs **non-free firmware** blobs. The script enables Debian **`non-free-firmware`** (and contrib) so metapackages like **`firmware-linux`** can pull **linux-firmware**. Review your redistribution policy before shipping ISOs to customers.

## Full pipeline: build the ISO, then put it on USB

`build-debian-live.sh` runs **CMake** on the **build host** to produce **`bsafe-recovery`**, copies that binary into the live chroot includes, then runs **`lb build`** (debootstrap, packages, squashfs, `xorriso`). You end up with one **`.iso`**. The build host should match the live target family (Ubuntu host for Ubuntu live, Debian for Debian) so **glibc** stays compatible.

On the live system, **`bsafe-recovery`** is on **`PATH`**; the login **dialog** menu can list backups, run **repo-preview**, **browse --list-dir**, **verify** (quick or full chunk SHA-256 when the binary is built with OpenSSL), and **restore** to a raw image file (encrypted repos and block-device targets: use a shell with **`--password`** or **`--i-know-this-will-erase-the-disk`** as documented in **`bsafe-recovery help`**). For **file extraction**, run **`get`** from a shell (example: **`bsafe-recovery get --repo /mnt/r --manifest host-....bsm --path '\\Users\\you\\file.txt' --out /tmp/out.bin`**). **`cifs-utils`** is included so you can **`mount.cifs`** SMB backup locations before pointing **`--repo`** at the mounted path.

### 1) Build the ISO (Linux or WSL2)

```bash
sudo apt update
sudo apt install -y live-build debootstrap squashfs-tools xorriso isolinux syslinux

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

## Splash

A **framebuffer splash** (`fbi`) shows **`banner-main.png`** for a few seconds early in `multi-user.target`, then normal getty remains. Replace the image under `assets/` or keep the Windows tree copy in `bsafe_ui/Assets/banner-main.png` for the script to pick up.

## Next steps (product)

- **Full BSAFE recovery on Linux:** see **[`docs/developer/bsafe/RECOVERY_LINUX_PORT.md`](../docs/developer/bsafe/RECOVERY_LINUX_PORT.md)** and **`bsafe_recovery_linux/`** (CMake builds **`bsafe-recovery`** with **`list`**, **`repo-preview`**, **`browse`**, **`get`**, **`verify`** (quick and full with OpenSSL), and **`restore`** raw to a file or block device). The live **dialog** menu exposes the common flows; **`iwd`** and shell access remain for advanced use.
- Sign **Secure Boot** if required (separate effort; Debian live + SB is non-trivial).
