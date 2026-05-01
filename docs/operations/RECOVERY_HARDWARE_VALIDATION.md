# Recovery hardware validation (WinPE + Linux)

Use this document when you **ship recovery media to customers** or sign off a release that claims bare-metal / different-hardware restore. It complements [CUSTOMER_LAUNCH_CHECKLIST.md](CUSTOMER_LAUNCH_CHECKLIST.md) section **H** and the developer guides [PE_RECOVERY.html](../developer/bsafe/PE_RECOVERY.html) and [DHR.html](../developer/bsafe/DHR.html).

**Scope:** driver coverage on WinPE, **Different Hardware Restore (DHR)** behaviour, and **Secure Boot** policy for the Linux live ISO. Deep implementation detail stays in `bsafe/src/bsafe_dhr.cpp` and `recovery-linux/README.md`.

---

## 1. Customer deliverable: Secure Boot policy (Linux USB ISO)

Pick **one** policy per deliverable and document it in the customer pack (statement of work, runbook, or cover letter). Both are valid; mixing them without clarity confuses help desks.

### Policy A — Operator disables Secure Boot (default BSAFE test path)

| Item | Requirement |
|------|-------------|
| **Firmware** | Customer (or field tech) disables **Secure Boot** for the recovery session. |
| **BitLocker** | **Recovery key** available before toggling Secure Boot if the source or target Windows install uses TPM-bound protectors (toggle can trigger BitLocker recovery). |
| **LUKS** | Passphrase available if any involved Linux volume uses full-disk encryption. |
| **After restore** | Re-enable Secure Boot when the runbook says it is safe (often after the restored OS has been verified to boot once). |
| **Acceptance** | USB boots on a **representative OEM PC** (same vendor line as your fleet) with SB off; graphical recovery UI reaches `http://127.0.0.1:8765/` health. |

**Technical basis:** The hybrid ISO from `recovery-linux/build/build-debian-live.sh` uses the normal Debian/Ubuntu live boot chain; it is **not** enrolled in the Microsoft UEFI CA as a single turnkey product. See **Secure Boot** in [`recovery-linux/README.md`](../../recovery-linux/README.md).

### Policy B — Customer signs or chains boot (enterprise)

| Item | Requirement |
|------|-------------|
| **Ownership** | Customer owns signing keys, **shim**/MOK enrollment, or firmware DB updates. |
| **Build** | Their pipeline wraps the same `.iso` output (for example signed GRUB/shim, module signing, reduced initrd). |
| **Validation** | Test matrix on **each** OEM firmware family they support (some UEFI builds ship a reduced certificate store). |
| **Acceptance** | USB boots with **Secure Boot ON** on agreed reference machines; document serials or SKUs. |

**BSAFE does not ship** Policy B artifacts; we ship Policy A media unless a contract says otherwise.

### Linux deliverable checklist (copy into customer docs)

- [ ] Stated policy: **A (disable SB)** or **B (customer signing)**.
- [ ] If A: BitLocker / LUKS key procedure linked or attached.
- [ ] If B: named owner for signing and firmware test evidence.
- [ ] Reference ISO build id or git SHA and SBOM path ([SBOM_GENERATION.md](SBOM_GENERATION.md)).

---

## 2. WinPE: driver bundle validation

**Goal:** disks and NICs needed for restore are visible before the operator depends on the GUI.

### 2.1 Preconditions

| Check | Notes |
|-------|--------|
| Architecture | Drivers are **amd64** and match the **WinPE/ADK** build used for `tools/Build-RecoveryIso.ps1`. |
| Layout | Unpacked driver packages (each folder contains at least one `.inf`, usually `.sys`/`.cat`) per [`tools/recovery-pe/BSAFE-PE-Drivers-README.txt`](../../tools/recovery-pe/BSAFE-PE-Drivers-README.txt). |
| Load path | Boot-time load from `<USB>\BSAFE-PE-Drivers\` (recursive `drvload`) and/or `Program Files\BSAFE\Drivers\` inside the image as built. |

### 2.2 Validation procedure (per golden machine or VM)

1. Boot WinPE from the **same** media you ship.
2. Open **Command Prompt** (recovery UI tab) and run:
   - `diskpart` → `list disk` → confirm **expected** disks and sizes (NVMe, RAID, USB target present).
   - `ipconfig` (or recovery **Network** tab) if restore uses **UNC**; confirm the adapter has an IP or static config works.
3. If a disk or NIC is **missing**, add the vendor **storage** or **Ethernet** package to `BSAFE-PE-Drivers` (or inject into the image), rebuild, repeat.

**Silent failure note:** Wrong-arch or incompatible INFs may be skipped without a loud UI error; use **Logs** in recovery UI and `X:\Windows\System32\wpeinit.log` when diagnosing ([PE_RECOVERY.html](../developer/bsafe/PE_RECOVERY.html)).

### 2.3 Driver bundle sign-off (minimum matrix)

| Class | Example hardware | `list disk` | UNC / IP | Sign-off |
|-------|-------------------|-------------|----------|----------|
| NVMe laptop | OEM 2020+ | [ ] | [ ] if UNC | |
| SATA/AHCI | Legacy desktop | [ ] | optional | |
| VMware / Hyper-V | Lab VM | [ ] | optional | |
| Customer-specific | _____________ | [ ] | [ ] | |

Add rows for **Intel RST**, **Broadcom/QLC NIC**, or **SAN HBA** if your contracts mention them.

---

## 3. DHR (Different Hardware Restore) test matrix

**DHR** injects **boot-critical storage** drivers into the **offline restored Windows volume** using DISM (`bsafe/src/bsafe_dhr.cpp`). It is relevant when the **restore target** has a different storage stack than the backup source (STOP 0x7B / `INACCESSIBLE_BOOT_DEVICE` class failures).

### 3.1 CLI flags (restore)

From `bsafe.exe restore` help (`bsafe/src/args.cpp`):

| Flag | Purpose |
|------|---------|
| `--dhr` | Enable injection after restore completes. |
| `--driver-path <folder>` | Extra folder(s), recursive search; **repeatable**. If omitted, bundled `drivers/` next to the agent is used when present. |
| `--dhr-force-unsigned` | Maps to DISM **ForceUnsigned** when your policy allows. |
| `--allow-no-drivers` | **Do not** treat “0 drivers injected” as failure. Default is to **fail** when `--dhr` was requested and nothing matched (avoids silent no-op DHR). |

Bundled stub INFs live under [`drivers/README.txt`](../../drivers/README.txt); many real `.sys` files come from **vendor** packages.

### 3.2 Test scenarios

Run each on a **clean** target (VM disk or lab spare) where failure is acceptable. Use a small test repo or snapshot.

| ID | Scenario | Command shape (illustrative) | Pass criteria |
|----|----------|------------------------------|----------------|
| D1 | Same hardware, no DHR | `restore ... --out \\.\PhysicalDriveN` (no `--dhr`) | Restore completes; VM or disk **boots** to Windows (or expected stage). |
| D2 | Different controller, **with DHR** | `restore ... --out ... --dhr` (+ `--boot` if bootable disk scenario) | Restore completes; **first boot** reaches Windows login or OOBE without 0x7B. |
| D3 | DHR + **custom** vendor path | `restore ... --dhr --driver-path "D:\OemStoragePack"` | Logs show matched INFs; boot succeeds on target that **failed** D2 without the path. |
| D4 | DHR **zero drivers** (negative) | `restore ... --dhr` on image where no HW ID matches | Restore **exits non-zero** unless `--allow-no-drivers` (proves audit W5.2 path). |
| D5 | DHR to **VHDX** then attach | Restore to `.vhdx`, attach in Hyper-V/VMware | Guest boots; if host storage differs from backup source, use `--dhr` and re-test. |

**Recording:** Capture `bsafe` log lines tagged `dhr` (inject success/warn) and the final exit code.

### 3.3 What DHR does **not** replace

- **WinPE boot** storage drivers still come from **PE driver load** (section 2). DHR helps the **restored OS volume**, not PE itself.
- **Non-storage** class problems (GPU, application stack) are out of scope for DHR.

---

## 4. WinPE Secure Boot (summary)

Vanilla **unmodified** WinPE from the ADK often boots with **Secure Boot on** because Microsoft signs the stock boot chain. **BSAFE customization** (custom `winpeshl`, extra packages, or replaced boot files) may break that chain; see the yellow callout in [PE_RECOVERY.html](../developer/bsafe/PE_RECOVERY.html). Treat **“SB on with custom ISO”** as a **separate customer test** unless you have signing evidence.

---

## 5. Linux-only hardware limits (operator truth)

| Topic | Fact |
|-------|------|
| **Whole-disk `.bdm` restore** | **Not** supported on Linux recovery; use WinPE for full disk replay ([`recovery-linux/README.md`](../../recovery-linux/README.md)). |
| **Wi‑Fi** | Depends on **linux-firmware** + kernel; exotic chips may need a custom image. |
| **Disk tools tab** | Uses **parted/sfdisk/mkfs** on allowlisted `/dev/*` names; unusual multipath/`dm-*` layouts may need CLI instead. |

---

## 6. Revision log

| Date | Change |
|------|--------|
| 2026-04-30 | Initial publication: Secure Boot deliverable split, WinPE driver validation, DHR matrix aligned with `args.cpp` / `bsafe_dhr.cpp`. |
