# BSAFE recovery-linux: audit and stability plan

Maintainer playbook for boot and Wi-Fi reliability on laptop hardware (especially HP with RTL8852CE `10ec:c852`). Updated 2026-11 for the **failsafe NetworkManager** cutover.

## Current architecture (intended)

| Layer | Owner | Notes |
|-------|--------|------|
| Live root | casper/live-boot + overlay | USB squashfs; stateless |
| Network | **NetworkManager only** | DHCP + DNS via NM; no iwd / NetworkManager fights; no systemd-networkd |
| Wi-Fi drivers | `bsafe-wifi-stack.service` | rfkill + module probe, then `systemctl start NetworkManager` |
| Graphics boot | Dual GRUB entries (laptop default) | **Visible menu**; safe = nomodeset; full = KMS |
| Primary UI | tty1 `bsafe-recovery-menu` (dialog) | Scan / connect Wi-Fi here first |
| Optional GUI | LightDM → Openbox → WebKit kiosk | Loopback web UI on `:8765`; uses `nmcli` |
| USB automount | `bsafe-usb-automount-enable` | After LightDM active; avoids udev races |
| NVMe | `bsafe-deferred-storage` | Parallel with Wi-Fi; does not wait on USB gate |

## Product bar

1. Cold boot → console menu within ~2 minutes.
2. Network → Scan and connect → IPv4.
3. Reach a network repo / run `bsafe-recovery list`.
4. Web kiosk is optional; not required for acceptance.

## What we deliberately do not do

- Ship **iwd** as the product Wi-Fi stack (masked/purged if pulled in).
- Enable systemd-networkd or NetworkManager *and* iwd together.
- Treat a kernel `iw` SSID list as success when the network daemon is down.
- Make recovery depend on Plymouth quit, WebKit focus, or LightDM.

## Files to treat as canonical

| Concern | Files |
|---------|--------|
| Boot policy | `build/hooks/normal/9999-bsafe.chroot`, `smoke_recovery_boot_policy.py` |
| Kernel cmdline | `build/build-debian-live.sh`, `config/bsafe-bootappend-*.txt` |
| GRUB dual boot | `build/hooks/binary/0800-bsafe-efibootimg.binary`, `0810-bsafe-grub-menu.binary` |
| Wi-Fi driver | `bsafe-wifi-stack-start`, `bsafe-wifi-driver-probe-once`, chroot modules-extra |
| NetworkManager | `etc/NetworkManager/conf.d/99-bsafe-recovery.conf` |
| Console Wi-Fi | `usr/local/sbin/bsafe-recovery-menu` |
| Web Wi-Fi | `recovery-webui/server.py` (`nmcli`) |

## Verification gate

```bash
bash recovery-linux/tools/verify-recovery-tree.sh
python recovery-linux/recovery-webui/tests/smoke_recovery_boot_policy.py
python recovery-linux/recovery-webui/tests/smoke_wifi_iw_scan.py
python recovery-linux/recovery-webui/tests/smoke_wifi_ansi.py
```

Build-time: chroot fails if `rtw89_8852ce` missing; post-build squashfs must list that module.
