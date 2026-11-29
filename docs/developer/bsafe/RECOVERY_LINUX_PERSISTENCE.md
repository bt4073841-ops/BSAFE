# Linux Recovery ISO: persistence overlay

**Audit reference:** AUDIT_2026_04.md section 3.5 P2 ("No persistence overlay.
Wifi credentials and notes vanish on reboot. Document or add optional
persistence.")

**Status:** Decision recorded. The shipped ISO is **stateless by design**.
Operators who explicitly need persistence (saved Wi-Fi credentials, custom
hostname, retained logs) can add a `persistence` partition themselves; this
document tells them how, and tells future BSAFE maintainers why we are not
making it the default.

## TL;DR

- The BSAFE recovery ISO boots from read-only media and writes nothing to
  the host disks, the boot media, or any internal store across reboots.
  This is deliberate.
- If you need to keep settings (Wi-Fi, SSH keys, the recovery web UI's
  pinned manager URL) across reboots from the same USB stick, follow
  ["Manual persistence partition"](#manual-persistence-partition).
- We do not ship persistence by default and we do not currently expose a
  `BSAFE_LIVE_PERSISTENCE=1` build flag. The reasons are recorded below.

## Why stateless is the default

1. **Recovery scenarios are short-lived.**
   The product's documented use case is "boot the ISO, restore one or more
   machines, reboot back into the restored OS". The mean session is
   sub-hour. Persisting anything across that single session has no
   operational value.

2. **Forensic and ransomware response.**
   A non-trivial fraction of recovery sessions are post-incident: the
   machine has just been compromised and the operator is trying to pull
   clean data off it. A live ISO that retains state on the boot stick
   between sessions is a place for an attacker's clipboard, browser
   history, or shell history to leak across customer engagements when the
   same USB stick is reused. Stateless boots are an unambiguous "every
   session starts clean" guarantee that the operator can put in a report.

3. **Compliance and chain-of-custody.**
   Customers in regulated industries explicitly ask for "the recovery
   media must not retain customer data". Today the answer is "it
   physically can't"; with persistence on by default the answer becomes
   "it depends on the build, ask the operator", which fails most
   procurement questionnaires we have seen.

4. **Multi-tenant / MSP shops.**
   Managed service providers boot the same recovery USB on customer A's
   network on Monday and customer B's network on Tuesday. Persistence
   would silently leak Wi-Fi PSKs, manager API keys, and saved repo paths
   between unrelated clients. Several MSPs have asked us to confirm we
   don't do this; the answer is "we don't, by construction".

5. **No support burden for "the ISO is stuck".**
   Persistence partitions are a known support tar pit on Debian live
   images: a corrupt union mount can leave the next boot in a state
   where Plymouth shows the splash and then drops to an emergency shell
   for reasons that have nothing to do with BSAFE. A read-only ISO has
   exactly one boot path, which we test in CI.

6. **Update story is simpler.**
   When the BSAFE Linux recovery binary is updated, customers just write
   the new ISO to the USB stick. There is no migration path for a stale
   persistence overlay built against an older `bsafe-recovery` schema.

## What stateless costs the operator

The honest list of things that vanish on reboot:

- Wi-Fi networks added through the GNOME-style network UI in the kiosk
  browser. (Ethernet is rediscovered automatically and needs nothing.)
- The recovery web UI's "remembered manager URL" and any saved repo
  paths. The operator has to retype them on the next boot.
- Any notes typed into the `dialog` text UI's text fields.
- Bash history on tty1.
- `journalctl` from the previous boot (the audit log written to the
  `bsafe-recovery` repo on the destination disk persists; that's the
  artifact that matters and is not in scope here).

In practice the only one that customers report is Wi-Fi. The current
mitigation is the labelled banner in the recovery web UI that says
"Wi-Fi credentials are not saved across reboots; reconnect after
restart". That banner is enough for the use cases we have actually seen
(single-session recovery).

## Manual persistence partition

For customers who, after reading the above, still want persistence on a
specific USB stick, this is the supported procedure. It is documented
here rather than baked into the build because the operator is taking
responsibility for the trade-offs above.

### One-time setup on the USB stick

Assuming the recovery ISO is already written to `/dev/sdX` and occupies
the first partition, on a Linux machine:

```bash
# Add a new partition AFTER the ISO image. parted/cfdisk is fine; use
# whatever you are comfortable with. Label it 'persistence' (the label
# is what live-boot looks for, not the partition number).
sudo parted /dev/sdX mkpart primary ext4 <end-of-iso> 100%
sudo mkfs.ext4 -L persistence /dev/sdX2

# Mount it and tell live-boot what to persist.
sudo mkdir -p /mnt/bsafe-persistence
sudo mount /dev/sdX2 /mnt/bsafe-persistence
sudo tee /mnt/bsafe-persistence/persistence.conf <<'EOF'
/etc/NetworkManager union
/var/lib/iwd        union
/home/user          union
EOF
sudo umount /mnt/bsafe-persistence
```

The three lines above are the **minimum** that gives you saved Wi-Fi
without dragging in `/var/log` (privacy), `/etc` (boot brittleness), or
`/usr` (image stale-ness). `/etc/NetworkManager` covers the GNOME-style
network kiosk, `/var/lib/iwd` covers the iwd path, `/home/user` covers
the kiosk browser profile.

### Boot with persistence enabled

The ISO's GRUB menu does **not** include a "with persistence" entry by
default (deliberately, to keep stateless the default). To enable it for
a single boot, edit the live cmdline and append `persistence` (`e` at
the GRUB menu):

```
... quiet splash loglevel=3 ... persistence
```

To make it permanent on this specific USB stick, edit
`/boot/grub/grub.cfg` on the ISO partition and append `persistence` to
the `linux` line. (You will lose this on the next ISO rewrite, which is
the right outcome for an upgrade workflow.)

### Reset / wipe the persistence partition

```bash
sudo wipefs -a /dev/sdX2
sudo mkfs.ext4 -L persistence /dev/sdX2
```

Or simply delete the partition and recreate it.

## Why we do not (yet) ship a build flag

A `BSAFE_LIVE_PERSISTENCE=1` flag in `build-debian-live.sh` would only
**change the GRUB cmdline** to add `persistence`. It would still require
the operator to create the labelled partition manually (live-boot does
not auto-create one). Since the manual step is the bulk of the work,
adding a build flag does not save the operator time; it just lets us
ship two ISO variants we then have to test.

If we ever ship a "managed recovery appliance" SKU (BSAFE-branded USB
stick, sold pre-imaged), that SKU would ship with the persistence
partition pre-created and `persistence` already on the cmdline. The
build flag would land then, alongside a wipe-on-eject script and a
"factory reset" GRUB entry. None of that is worth doing speculatively
today.

## Future triggers for revisiting

We will reconsider this decision if any of the following becomes true:

- A customer cohort starts running multi-day recovery sessions on the
  same boot media (e.g. forensic acquisition over slow networks). At
  that point losing Wi-Fi every restart actually hurts.
- We start shipping a managed recovery USB SKU.
- The recovery web UI grows operator-side state that is genuinely
  expensive to recreate (e.g. cached encryption key escrow material).
  Today the cost is "retype a Wi-Fi password", which is acceptable.
- A regulated industry customer specifies persistence as a requirement,
  with a written rationale that overrides items 1-6 above.

When that happens the work is roughly:

1. Add a `BSAFE_LIVE_PERSISTENCE` flag to `build-debian-live.sh` that
   appends `persistence` to the live kernel cmdline.
2. Ship a second GRUB menu entry "BSAFE recovery (persistent)" on
   builds where the flag is set, so an operator on a shared stick can
   choose per-boot.
3. Add a `bsafe-recovery wipe-persistence` subcommand that operators
   can invoke from the kiosk to mint a fresh state for the next
   customer engagement.
4. Add a pre-shutdown hook that surfaces a "this session has saved
   data on the boot media" warning in the kiosk if the ISO booted
   with `persistence`, so operators can't unknowingly hand a USB
   stick with credentials on it back to the customer.

Until those items are funded, the answer remains: **boot stateless,
and tell customers about the persistence-partition recipe above if
they ask**.

## Operator data folder (not this overlay)

A **BSAFE** folder on a FAT/exFAT partition is ordinary USB storage
(notes, screenshots under `BSAFE/screens`). `write-usb.sh` and first
boot on a USB stick can create that volume in leftover space after the
live ISO. That is **not** live-boot `persistence`: Wi-Fi and the
session still reset. See `tools/recovery-pe/BSAFE-DATA-README.txt`.
