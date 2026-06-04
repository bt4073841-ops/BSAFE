# BSAFE recovery live: laptop acceptance (cold checklist)

This is the **definition of done** for a USB recovery stick on a real laptop (HP/Dell class). QEMU-only builds (`BSAFE_LAPTOP_COMPAT=0`) are not this profile.

## What must work

| # | Requirement | How to verify |
|---|-------------|----------------|
| 1 | Stick boots without hanging on udev | Reaches Plymouth or tty1 within ~2 min; no infinite "udev queue" |
| 2 | Graphical recovery UI appears | Alt+F7: kiosk at `http://127.0.0.1:8765/` |
| 3 | USB mouse or touchpad moves cursor | Pointer visible and clicks in kiosk |
| 4 | Wi-Fi can join a network | Network tab or `iwctl` |
| 5 | Internal disk visible (if present) | Within ~30s: `lsblk` shows NVMe after deferred storage |
| 6 | Short press **power button** powers off | Machine off, not greeter/logout flash |
| 7 | Web **Shut down** works | Same as (6) |

## One command on a broken boot

On **tty1** (Alt+F1):

```bash
bsafe-diag
less /tmp/bsafe-diag.txt
```

Send that file when reporting hardware issues.

## Root causes we kept hitting (why it felt circular)

1. **Two different boot phases**  
   - *Initramfs / live-boot*: must not run USB automount from udev (udev queue timeout).  
   - *Userspace*: NVMe and pointers come up later.  
   Mixing these caused fixes that helped boot but broke the desktop, or the reverse.

2. **LightDM + kiosk browser are not a desktop**  
   They start **after** input devices and may take **logind `handle-power-key` inhibitors**. Physical power then ends the session (looks like logout) unless `PowerKeyIgnoreInhibited` and polkit are correct **after** the browser starts.

3. **Pointers enumerate late on HP**  
   One-shot touchpad enable before X is not enough; X session and Openbox must retry with `xinput`.

4. **Too many build knobs**  
   `BSAFE_LAPTOP_COMPAT`, media delay, i8042, verbose boot: easy to ship a stick without knowing which profile was built.

## Default build (intended production stick)

```bash
export BSAFE_COPY_ISO_TO_WINDOWS=/mnt/f/BSAFE/dist
bash recovery-linux/build-live-iso.sh
```

Defaults: laptop cmdline on, `live-media-delay=3`, `rootdelay=2`, udev-safe USB automount, iwd-only networking (no systemd-networkd), deferred NVMe in **background**.

Before building, run **`bash recovery-linux/tools/verify-recovery-tree.sh`** (checks manifest paths and boot policy in the chroot hook).

## If something still fails

| Symptom | Likely cause | Next step |
|---------|--------------|-----------|
| udev queue timeout | Old ISO or automount not gated | Rebuild; confirm `/run/bsafe-usb-automount-enabled` exists after boot |
| Black screen | GPU | `BSAFE_LIVE_BOOT_VERBOSE=1` rebuild; external display |
| Slow boot | USB firmware / NVMe probe | Normal on HP USB; UI should still start before NVMe finishes |
| No pointer | Late I2C / inhibitor N/A | `cat /run/bsafe-touchpad-enable.log`; try USB mouse on USB2 port |
| Power = logout | logind inhibitor | `loginctl list-inhibitors` in diag; rebuild with current tree |
| No Wi-Fi | iwd/resolvconf | `journalctl -u iwd -b`; not networkd |

## Explicit non-goals on the stick

- Not identical to WinPE WPF agent (web UI only on Linux).
- Not Secure Boot signed.
- Not a persistent "installed" system; stateless live unless operator adds persistence manually.
