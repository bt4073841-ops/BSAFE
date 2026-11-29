# BSAFE recovery live: laptop acceptance (cold checklist)

Definition of done for a USB recovery stick on a real **Wi-Fi-only** laptop (HP/Dell class). QEMU-only builds (`BSAFE_LAPTOP_COMPAT=0`) are not this profile.

## What must work

| # | Requirement | How to verify |
|---|-------------|----------------|
| 1 | Stick boots without hanging on udev | Reaches tty1 / menu within ~2 min; no infinite "udev queue" |
| 2 | Console recovery menu appears | Autologin on tty1 runs `bsafe-recovery-menu` |
| 3 | Wi-Fi can join a network | Menu → Network → Scan and connect → IPv4 |
| 4 | Network repo reachable | Ping gateway; mount SMB or open repo path; `bsafe-recovery list` |
| 5 | Internal disk visible (if present) | Within ~30s: `lsblk` shows NVMe after deferred storage |
| 6 | Optional web UI | Alt+F7 kiosk; Network tab uses NetworkManager (not required for pass) |
| 7 | Short press power button powers off | Machine off, not greeter/logout flash |

## One command on a broken boot

On **tty1** (Alt+F1):

```bash
bsafe-diag
less /tmp/bsafe-diag.txt
```

## Default build

```bash
export BSAFE_COPY_ISO_TO_WINDOWS=/mnt/d/BSAFE/dist
bash recovery-linux/build-live-iso.sh
```

Before building: `bash recovery-linux/tools/verify-recovery-tree.sh`.

## If something still fails

| Symptom | Likely cause | Next step |
|---------|--------------|-----------|
| udev queue timeout | Old ISO or automount not gated | Rebuild; confirm `/run/bsafe-usb-automount-enabled` |
| Black screen | GPU | Pick **full graphics** from the visible GRUB menu |
| No SSIDs | Driver / rfkill | Wait 2 min; `cat /run/bsafe-wifi-driver-probe.log`; `bsafe-diag` |
| SSIDs but no IP | AP DHCP / NM | `nmcli device status`; `journalctl -u NetworkManager -b` |
| No pointer in kiosk | Late I2C | USB mouse on USB2; optional for console path |

## Explicit non-goals

- Not identical to WinPE WPF agent.
- Not Secure Boot signed.
- Not a persistent installed system unless the operator adds persistence manually.
