# Customer launch checklist

Use this **single** list before a major public release of BSAFE. It merges the agent/product release gates from [RELEASE_READINESS.md](../developer/RELEASE_READINESS.md) with recovery-media gates from [RECOVERY_HARDWARE_VALIDATION.md](RECOVERY_HARDWARE_VALIDATION.md).

This public tree ships **without** a commercial shop or paid activation portal. Money-path / storefront gates belong in a private commercial tree if you run one; they are intentionally absent here.

**How to use:** Work top to bottom. Check boxes as you complete verification. Deep detail stays in the linked docs; this file is the control tower.

---

## A. Trust and release readiness

These items block a credible public release even when the software builds.

- [ ] **Code signing (optional for MIT builds):** Authenticode-sign shipped binaries and MSIs when you distribute outside trusted channels so SmartScreen and IT policies do not block installs.
- [ ] **Support bundle:** Publish where logs live (for example under `%ProgramData%\BSAFE`), how to collect them, and what to send with a ticket (version, last error). Align with [ERROR_HANDLING.md](../developer/ERROR_HANDLING.md) if you cite behavior.
- [ ] **Public security disclosure policy:** [`SECURITY.md`](../../SECURITY.md) names the contact, scope, and coordinated-disclosure expectations.
- [ ] **Customer SBOMs:** Emit CycloneDX SBOMs alongside release artifacts when you publish installers. Operator runbook: [`SBOM_GENERATION.md`](SBOM_GENERATION.md).

---

## B. Product embarrassment-risk scenarios

These are the situations that hurt most in front of users. Verify each before release. Expanded notes: [RELEASE_READINESS.md §1](../developer/RELEASE_READINESS.md).

| # | Scenario | Verified |
|---|----------|----------|
| 1 | Backup exit 0 but data wrong or missing; `verify` and sample restore prove integrity; encrypted path decrypts. | [ ] |
| 2 | Restore to VHDX (and raw where you support it) completes; VM or target boots; DHR/driver path when hardware differs. | [ ] |
| 3 | Fresh install, upgrade, and remove paths work; no stuck "another installation"; Remove triggers normal `msiexec /x` for the installed product. | [ ] |
| 4 | Repo browser and `get --path` / `--out` extract the correct file (paths, no silent wrong file). | [ ] |
| 5 | Scheduled backup (service) writes manifest and catalog; destination full or unreachable fails loudly, not silently. | [ ] |
| 6 | Uninstall leaves no broken service or blocked reinstall; repo data retention matches your policy. | [ ] |
| 7 | GUI single instance: second launch message, no hang. | [ ] |
| 8 | Wrong encryption password: clear failure, no false success. | [ ] |
| 9 | Restore to different storage hardware: DHR and `--driver-path` documented and tested where you claim support. | [ ] |

---

## C. Extended product checklist

Condensed from [RELEASE_READINESS.md §2](../developer/RELEASE_READINESS.md). Use the original file for full bullet text and file references.

### Backup and scheduler

- [ ] Full backup to local path; manifest + catalog; `list` / browse.
- [ ] UNC backup with stored credentials when you support it.
- [ ] Failure modes: bad path, full disk, clear errors.
- [ ] Service schedule and catch-up behavior match docs and registry keys.

### Restore and GUI

- [ ] VHDX/VHD/raw restore scenarios you ship; cancel restore; progress UI; reopen GUI during long jobs.
- [ ] Encrypted repo: good password works; bad password fails clearly.

### Install, GUI, browse

- [ ] Fresh install wizard path; upgrade preserves intended config; extract and "save selected" in browser.
- [ ] Help and user docs match shipped commands (no removed features).

### Errors, logging, docs

- [ ] Critical paths surface errors to stderr or GUI.
- [ ] Logs do not contain passwords or bearer tokens.
- [ ] User-facing documentation covers backup, restore, get, browse, DHR as shipped.

---

## D. Security verification each release

- [ ] **Production gates:** [SECURITY_CHECKLIST.html](../developer/ops/SECURITY_CHECKLIST.html).
- [ ] Review [SECURITY.md](../../SECURITY.md) for disclosure contact and scope accuracy.

---

## E. Automation in CI

The repository runs **build integrity** tests on push/PR when relevant paths change, including:

- [Pe boot script parity](../../tests/BSAFE.BuildIntegrity.Tests/PeBootScriptParityTests.cs) via `tools/Verify-PeBootScriptParity.ps1`.
- Presence and structure of this checklist ([CustomerLaunchDocsTests](../../tests/BSAFE.BuildIntegrity.Tests/CustomerLaunchDocsTests.cs)).

Full **backup/verify/restore** smoke still requires a Windows build of `bsafe.exe` (local or release pipeline). This checklist is the manual gate until you wire a release job that builds the C++ agent and runs a scripted backup + verify.

**LiveGuard driver note:** `bsafe_liveguard.sys` requires the Windows Driver Kit (`fltKernel.h`). GitHub-hosted CI skips the driver when km headers are absent; the agent MSI omits the `.sys` and LiveGuard uses RDCW. Build the `.sys` on a machine with the full WDK when you need the minifilter.

---

## F. Recovery media (hardware)

Complete before you promise **bare-metal**, **UNC restore from WinPE**, or **Linux USB** recovery. Full procedures, DHR matrix, and Secure Boot deliverable wording: **[RECOVERY_HARDWARE_VALIDATION.md](RECOVERY_HARDWARE_VALIDATION.md)**.

- [ ] **Linux USB:** Customer-facing doc states **Secure Boot policy A or B** (disable vs customer signing); BitLocker/LUKS key procedure referenced if policy A.
- [ ] **WinPE:** Driver bundle validated on at least one **NVMe** and one **SATA or VM** path per the driver sign-off table in [RECOVERY_HARDWARE_VALIDATION.md §2.3](RECOVERY_HARDWARE_VALIDATION.md#23-driver-bundle-sign-off-minimum-matrix).
- [ ] **DHR:** Scenarios **D1–D5** (or your contracted subset) executed and logged per [RECOVERY_HARDWARE_VALIDATION.md §3.2](RECOVERY_HARDWARE_VALIDATION.md#32-test-scenarios); no silent "zero drivers" success when `--dhr` was required unless `--allow-no-drivers` was explicit policy.

---

## Quick reference links

| Topic | Document |
|------|----------|
| Recovery media: Secure Boot, WinPE drivers, DHR matrix | [RECOVERY_HARDWARE_VALIDATION.md](RECOVERY_HARDWARE_VALIDATION.md) |
| Full release scenarios | [RELEASE_READINESS.md](../developer/RELEASE_READINESS.md) |
| Installer behavior | [INSTALLER_NOTES.html](../developer/ops/INSTALLER_NOTES.html) |
| Codebase health | [CODEBASE_AUDIT.md](../developer/CODEBASE_AUDIT.md) |
| User docs index | [User docs](../user/index.html) |
