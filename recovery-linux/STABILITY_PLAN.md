# BSAFE recovery-linux: audit and stability plan

This document is the maintainer playbook for boot and Wi-Fi reliability on laptop hardware (especially HP with RTL8852CE `10ec:c852`). It reflects an audit of the tree as of 2026-06.

## Current architecture (intended)

| Layer | Owner | Notes |
|-------|--------|------|
| Live root | casper/live-boot + overlay | USB squashfs; stateless |
| Network | **iwd only** | DHCP + DNS via iwd; no NetworkManager/networkd/resolved |
| DNS | Custom `/usr/sbin/resolvconf` stub | iwd `NameResolvingService=resolvconf` |
| Wi-Fi drivers | Deferred scripts | Not `modules-load.d` at sysinit |
| GUI | LightDM → Openbox → Chromium/Epiphany kiosk | Loopback web UI on `:8765` |
| Plymouth | Stubs satisfy ordering; real quit from X session-setup | |

## Problems found (audit)

### Boot

1. **Too many parallel units at `multi-user.target`** (12+ BSAFE services) with overlapping work.
2. **Plymouth quit in three places** (`bsafe-plymouth-quit-when-x-ready`, `bsafe-x-session-setup`, openbox autostart) causing races and early quit before splash paint.
3. **`systemd-modules-load` stalls** when distro or BSAFE lists load `i2c_hid`, NVMe, or Wi-Fi modules synchronously (HP can hang minutes).
4. **Plymouth `/dev/null` masks** (older builds) blocked `graphical.target`; fixed with stub units — must not regress.
5. **LightDM `After=` stripped too aggressively** — missing `dbus.service` / `systemd-user-sessions` causes autologin races.
6. **USB block udev re-trigger at T+25s** overlaps LightDM and Wi-Fi probe udev work.

### Wi-Fi / SSIDs

1. **iwd started before `rtw89_8852ce` netdev exists** — `iwctl device list` empty, Scan shows nothing.
2. **`linux-modules-extra-${kver}` install failure is silent** — build succeeds without `rtw89_8852ce`.
3. **`bsafe-wifi-ready` runs up to 3×** (service, iwd ExecStartPre, bootstrap script).
4. **NVMe/deferred-storage udev** competes with Wi-Fi PCI probe on HP (APST workers 100s+).
5. **DNS/DHCP**: CRLF in `main.conf`, resolved not purged, or `EnableNetworkConfiguration=false` breaks connect after associate.

## Stability principles (target state)

1. **One owner per concern** — one script path for Wi-Fi prep, one for Plymouth quit, one for touchpad.
2. **Graphical boot never waits on network** — LightDM, recovery-web, Plymouth handoff parallel with Wi-Fi.
3. **Driver before iwd** — always run `bsafe-wifi-driver-probe-once` before first `systemctl start iwd`.
4. **No heavy modprobe at sysinit** — modules-load.d stripped; 45s cap on `systemd-modules-load`.
5. **Build fails loud** — missing `rtw89_8852ce` / `linux-modules-extra` fails chroot verify, not runtime surprise.
6. **Operator visibility** — `bsafe-diag`, `/run/bsafe-wifi-driver-probe.log`, screenshot `-support.txt` bundle.

## Phased plan

### Phase 1 — Boot + Wi-Fi ordering (implemented in tree)

| Change | Why |
|--------|-----|
| Remove `bsafe-plymouth-quit-when-x-ready` | Eliminates Plymouth race; quit only in `bsafe-x-session-setup` |
| Restore LightDM `After=dbus.service systemd-user-sessions` | Safer autologin without blocking on web |
| Drop duplicate `bsafe-wifi-ready` from iwd drop-in and bootstrap script | Less udev churn |
| `bsafe-iwd-bootstrap` **After** `bsafe-wifi-driver-probe` | iwd starts after first driver probe |
| Disable `bsafe-touchpad-enable.service` at boot | Touchpad only from `bsafe-x-session-setup` |
| Disable standalone `bsafe-apply-logind-powerkey.service` | Keep LightDM `ExecStartPost` only |
| Chroot **warn** if `rtw89_8852ce` missing after modules-extra install | Surfaces broken Wi-Fi without blocking ISO build |

### Phase 2 — Consolidate units (next PR)

Replace parallel Wi-Fi units with one **`bsafe-wifi-stack.service`**:

```
ExecStart sequence (oneshot, TimeoutStartSec=120):
  bsafe-wifi-ready
  bsafe-wifi-driver-probe-once
  systemctl start --no-block iwd
  background: probe retries every 60s × 5
```

Disable: `bsafe-wifi-ready`, `bsafe-iwd-bootstrap`, `bsafe-wifi-driver-probe` as separate enables.

### Phase 3 — udev / storage decoupling

- Move USB block re-trigger to **after** LightDM active (or user opens Storage tab).
- Keep NVMe in background only; never `After=` Wi-Fi stack.
- Optional: `BSAFE_DEFER_USB_AUTOMOUNT=1` kernel/cmdline knob.

### Phase 4 — Verification gate

Before shipping ISO:

```bash
bash recovery-linux/tools/verify-recovery-tree.sh
python recovery-linux/recovery-webui/tests/smoke_recovery_boot_policy.py
python recovery-linux/recovery-webui/tests/smoke_wifi_iw_scan.py
# In chroot or QEMU:
modinfo rtw89_8852ce
systemctl list-dependencies multi-user.target | grep bsafe
curl -sS http://127.0.0.1:8765/api/health
/usr/local/sbin/bsafe-wifi-status
iwctl device list
```

Add CI job: build ISO in WSL + `unsquashfs` manifest check for `rtw89_8852ce.ko` path.

### Phase 5 — HP acceptance test (manual)

On RTL8852CE laptop:

1. Cold boot USB → GUI **< 90s** (spinner may show until X paints).
2. Alt+F1: `bsafe-diag` — `lightdm` active, `iwd` active within 2 min.
3. Web UI Scan → SSIDs within **60s** of page load.
4. Open network connect → DHCP → `curl -4 ifconfig.me` works.
5. Enterprise SSID (if applicable) with PEAP + skip cert.
6. Screenshot → `-support.txt` includes Wi-Fi triage block.

## Operator triage (field)

| Symptom | Check | Likely fix |
|---------|-------|------------|
| Spinner forever | `systemctl is-active lightdm graphical.target` | Rebuild with plymouth stubs (not `/dev/null` mask) |
| Stuck `systemd-modules-load` | `journalctl -b -u systemd-modules-load` | Rebuild without modules-load.d Wi-Fi/touchpad |
| No SSIDs | `lsmod \| grep rtw89`; `iwctl device list` | Rebuild with modules-extra; wait 2 min or hit Scan |
| SSIDs but no IP | `journalctl -u iwd`; `cat /etc/resolv.conf` | CRLF/resolvconf/resolved conflict |
| GUI but no web | `curl 127.0.0.1:8765/api/health` | `journalctl -u bsafe-recovery-web` |

## Files to treat as canonical

| Concern | Files |
|---------|--------|
| Boot policy | `build/hooks/normal/9999-bsafe.chroot`, `smoke_recovery_boot_policy.py` |
| Wi-Fi driver | `bsafe-wifi-driver-probe-once`, `bsafe-wifi-pci.conf`, chroot modules-extra |
| iwd | `etc/iwd/main.conf`, `usr/sbin/resolvconf`, `iwd.service.d/50-bsafe-resolvconf.conf` |
| GUI handoff | `bsafe-x-session-setup`, `plymouth-quit*.service` stubs, `lightdm.conf.d/70-bsafe-autologin.conf` |
| Web Wi-Fi | `recovery-webui/server.py` `_wifi_prepare_station`, `_wifi_fetch_networks` |

## What we deliberately do not do

- Enable NetworkManager or systemd-networkd at boot (fights iwd on wlan).
- Load NVMe/touchpad/Wi-Fi via `modules-load.d` at sysinit.
- Block LightDM on `network.target` or recovery-web HTTP.
- Mask `plymouth-quit*` to `/dev/null`.
