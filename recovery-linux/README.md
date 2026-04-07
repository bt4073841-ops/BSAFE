# BSAFE Linux recovery (experimental)

Minimal **Debian-based live ISO** focused on **Wi‑Fi, Ethernet, storage, USB, and chipset** support via the mainline Linux kernel and **linux-firmware**, with optional **BSAFE branding** on boot.

## Important limitation

The existing **BSAFE recovery UI** (`bsafe_recovery_ui.exe`) is **.NET / WPF on Windows**. It does **not** run natively on this Linux image.

This project gives you a **separate boot path** with strong hardware support. Ways to align with BSAFE later:

- Run **recovery workflows from shell scripts** (mount disks, imaging, rsync) that mirror what the Windows tool does.
- Add a **small cross-platform UI** (e.g. Tauri, Avalonia for Linux) in the future.
- Use **Wine** for the Windows exe (fragile for WPF; not recommended as primary plan).

## Why Linux here

Linux live images ship **broad Wi‑Fi firmware** and **kernel drivers** without fighting Windows **wlansvc** / NDIS / WinPE service merges. Many rescue distributions lean on that same stack.

## Contents

| Path | Purpose |
|------|---------|
| `build/build-debian-live.sh` | Creates a `live-build` workspace under `work/` and builds a hybrid ISO (run on **Debian or Ubuntu** with `live-build` installed). |
| `build/includes/` | Files merged into the live **chroot** (systemd units, helper scripts). |
| `assets/` | Place `banner-main.png` here (or let the script copy from `bsafe_ui/Assets/`). |

## Requirements (build host)

- **Debian 12+** or **Ubuntu 22.04+** (native or VM).
- Packages: `live-build`, `debootstrap`, `squashfs-tools`, `xorriso`, `isolinux` (as needed by your distro’s live-build docs).
- **Root or sudo** for `lb build` (chroot).

## Firmware and non-free

Good Wi‑Fi often needs **non-free firmware** blobs. The script enables Debian **`non-free-firmware`** (and contrib) so metapackages like **`firmware-linux`** can pull **linux-firmware**. Review your redistribution policy before shipping ISOs to customers.

## Quick build

```bash
cd recovery-linux/build
sudo ./build-debian-live.sh
```

ISO appears under `recovery-linux/work/live-build/` (exact name printed at end).

## Splash

A **framebuffer splash** (`fbi`) shows **`banner-main.png`** for a few seconds early in `multi-user.target`, then normal getty remains. Replace the image under `assets/` or keep the Windows tree copy in `bsafe_ui/Assets/banner-main.png` for the script to pick up.

## Next steps (product)

- Decide the **default shell experience** (menu script, `iwd` + `iwctl`, `nmcli`, or a future small GUI).
- Map **BSAFE recovery operations** to shell or a new Linux UI.
- Sign **Secure Boot** if required (separate effort; Debian live + SB is non-trivial).
