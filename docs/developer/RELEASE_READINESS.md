# Release readiness: risk scenarios and checklist

> **Audit closure status (2026-04-27):** every P0 from
> [`AUDIT_2026_04.md`](../AUDIT_2026_04.md) section 2 is closed in code,
> every P1 from section 3 is closed or named in the threat model's
> residuals list, and the section 5 commercial gaps are closed except
> for the three items that are explicitly out of engineering scope
> (third-party certifications, EV-cert provisioning, signed DPA
> contract). The mapping from each audit finding to the commit that
> closed it is in [`../AUDIT_2026_04_CLOSURE.md`](../AUDIT_2026_04_CLOSURE.md).
> The high-level threat model the customer security team will read is
> [`../SECURITY_THREAT_MODEL.md`](../SECURITY_THREAT_MODEL.md). Public
> disclosure policy is at [`../../SECURITY.md`](../../SECURITY.md).

Use this to harden BSAFE before selling. Tackle **Section 1** first (embarrassment risks), then work through **Section 2** by area.

**Single launch list:** For one merged checklist (portal go-live plus product gates plus commercial items), use [Customer launch checklist](../../operations/CUSTOMER_LAUNCH_CHECKLIST.md).

**Recovery media (drivers, DHR, Linux Secure Boot):** Field validation matrices and customer-facing Secure Boot policy wording are in [Recovery hardware validation](../../operations/RECOVERY_HARDWARE_VALIDATION.md) (checklist section **H**).

---

## 1. Top embarrassment-risk scenarios (fix these first)

These are the 5–10 situations that would embarrass you in front of a paying customer. Verify each and fix gaps before launch.

| # | Risk scenario | What to verify | Where to look |
|---|----------------|----------------|---------------|
| 1 | **Backup appears to succeed but data is missing or corrupt** | Backup completes with exit 0; verify a few files (or checksums) after restore; run verify on repo. Encrypted backup decrypts correctly. | Backup completion, catalog generation, verify command, restore of same manifest |
| 2 | **Customer needs to restore and gets a failure or unbootable image** | Restore to VHDX (and raw) completes; attached VHDX boots in a VM (or on metal with DHR when needed). Volume-only restore works. | cmd_restore, DHR flow, image writers |
| 3 | **Installer blocks or leaves machine in a bad state** | Fresh install works. Upgrade from previous version works (no "another installation in progress"). Remove launches standard `msiexec /x` for the installed product (same as appwiz) after the bootstrap MSI exits. No broken shortcuts or leftover services. | Product.wxs, ManagerJoinDlg, CloseApplication for GUI |
| 4 | **Customer pays then can't use the product (licensing)** | Activate with valid key works. Status shows licensed. Expired or invalid key is clearly reported. Product doesn't silently allow use when unlicensed if you enforce. | license-activate, license-status, License::EnforceCommandPolicy, GUI license state |
| 5 | **Extract from backup gives wrong file or no file** | Repo browser: save one file and "save selected to folder" produce the correct file on disk (path normalization; no folder-only, no wrong path). CLI `get --path` and `--out` same. | SnapshotBrowserWindow.xaml.cs, ntfs_reader ExtractFileByPath, cmd_get, path normalization |
| 6 | **Backup runs on schedule but nothing is stored / catalog missing** | Scheduled backup (service) writes to repo; manifest and catalog (.bscat) exist; browse/list work. No silent failure when destination is full or unreachable. | Service backup flow, repo write, catalog creation, error reporting |
| 7 | **Uninstall leaves junk or breaks something** | Uninstall removes binaries, service, Start Menu; does not remove repo data or HKLM config you intend to keep. Re-install after uninstall works. | Uninstall components, registry/components in Product.wxs |
| 8 | **GUI crashes or blocks (e.g. "another process")** | Only one BSAFE Agent instance runs; second launch shows clear message and exits. No hang when single-instance mutex fails. | App.xaml.cs single-instance, mutex message |
| 9 | **Encrypted repo: wrong password = confusing or silent failure** | Wrong password on backup/restore/get gives clear error (no "success" with garbage). Help text or docs mention password recovery limitations. | Decryption error paths, args/docs for --password |
| 10 | **Restore to new hardware: blue screen or "disk not found"** | When restoring to different hardware, DHR (driver injection) runs for VHD/VHDX/raw; documented that DHR is for storage drivers and when to use --driver-path. | bsafe_dhr.cpp, DHR docs, restore help |

**How to use:** For each row, run the "what to verify" manually (or add a test), fix any bugs, then tick the row (e.g. add a "Done" column or move to a "Verified" section).

---

## 2. Per-area release readiness checklist

Tick each item when verified. Use "Code/docs" to confirm implementation and "Test" to confirm behavior.

### Backup

- [ ] **Code/docs:** Resume backup reuses incomplete manifest and continues correctly; no duplicate or corrupt manifests.
- [ ] **Code/docs:** Encrypted backup writes repo.encrypted and encrypts chunks; key from --password (env/file/stdin) is used consistently.
- [ ] **Test:** Full backup to local path completes; manifest + catalog exist; `list` and `browse` work.
- [ ] **Test:** Backup to network (UNC) with stored credentials completes when destination is available.
- [ ] **Test:** Backup fails with clear error when destination is full or path invalid.
- [ ] **Test:** Scheduled backup (service) runs and writes to configured repo; check event log or repo timestamps.
- [ ] **Test:** Scheduler catch-up: confirm a plan that misses its exact minute (e.g. due to a brief share outage) still runs within the configured grace window; confirm no duplicate run when the slot fires again on the next poll.
- [ ] **Code/docs:** `SchedulerCatchupMinutes` registry key (default 5, range 0–30) is set on first service start; readable/writable via GUI (Reports tab) and CLI (`scheduler-catchup-get` / `scheduler-catchup-set`). Audit log distinguishes "scheduled time reached" vs "catch-up run within grace window".
- [ ] **Docs:** Backup exclusions and include-path documented; recovery/docs mention catalog requirement for browse/get.

### Restore

- [ ] **Code/docs:** Restore to VHDX (fixed and dynamic) and VHD produces attachable image; Finalize and BAT/metadata correct.
- [ ] **Code/docs:** Restore to raw (file and \\.\PhysicalDriveN) works; DHR supported for VHD/VHDX/raw.
- [ ] **Code/docs:** Restore progress bar is isolated from backup progress (each tracks only its own operation type via the `operation` field from `activity_status`).
- [ ] **Code/docs:** Restore cancel button sends `cli_cancel` IPC verb; service sets `g_cliCancelRequested` flag checked by the `run_cli` cancel callback. Cancelled restores report exit code 130 and terminal state "cancelled".
- [ ] **Code/docs:** On startup, if a restore is in progress the GUI auto-navigates to the Recover tab and shows the restore progress bar with cancel button. If a backup is in progress it auto-navigates to the Backup tab.
- [ ] **Test:** Restore from last backup to a VHDX; attach in Hyper-V/VM; boot (with DHR if different hardware).
- [ ] **Test:** Volume-only restore (single volume manifest) produces expected layout; --wrap-volume-disk if applicable.
- [ ] **Test:** Restore from encrypted repo with correct password; wrong password gives clear error.
- [ ] **Test:** Cancel a running restore; verify progress shows "Restore cancelled." and operation stops.
- [ ] **Test:** Close and reopen the GUI during a running restore; verify it auto-navigates to Recover and shows progress.
- [ ] **Test:** Close and reopen the GUI during a running backup; verify it auto-navigates to Backup and shows progress.
- [ ] **Docs:** Restore --format options and DHR (--dhr, --driver-path) documented.

### Install / Uninstall

- [ ] **Test:** Fresh install (no existing BSAFE): Welcome → Manager join (or skip) → License → Install; shortcuts and service present.
- [ ] **Test:** Upgrade (older version installed): choice screen → Upgrade → License → Install; new version runs; config preserved where designed.
- [ ] **Test:** Remove: choice screen → Remove → Finish; setup exits; Windows Installer uninstall runs for the existing product (`msiexec /x`); no "another installation in progress."
- [ ] **Test:** After uninstall, re-install works; no leftover service or registry that blocks install.
- [ ] **Code/docs:** CloseApplication for bsafe_ui and any other running BSAFE processes during upgrade/uninstall.

### Licensing

- [ ] **Test:** license-activate with valid server and key succeeds; license-status shows active.
- [ ] **Test:** license-refresh works when token is refreshable.
- [ ] **Test:** Expired or invalid license: product behavior matches policy (e.g. blocked with clear message or warning).
- [ ] **Code/docs:** No sensitive key material in logs or user-visible messages.
- [ ] **Docs:** How to activate, refresh, and troubleshoot activation (e.g. firewall, server URL).

### GUI and Repo browser

- [ ] **Test:** BSAFE Agent starts; single instance enforced; second launch shows message and exits.
- [ ] **Test:** Repo browser: open backup, browse folders, filter; double-click file extracts and opens; "Save selected to folder" creates correct files (no missing file, correct path).
- [ ] **Test:** Destinations and credentials: add/edit/delete; backup using --destination works from CLI.
- [ ] **Code/docs:** Path normalization for extract (no trailing slash creating directory instead of file); CLI get same behavior.

### Errors and logging

- [ ] **Code/docs:** Critical paths (backup, restore, get) report errors to user (stderr or GUI) with clear message; no silent swallow.
- [ ] **Code/docs:** Log file (if used) does not contain passwords or tokens in plaintext.
- [ ] **Docs:** Where logs live (e.g. ProgramData) and how to collect them for support.

### Documentation and help

- [ ] **Docs:** User-facing doc (e.g. DOCUMENTATION.html) describes backup, restore, get, browse, mount; --format and DHR.
- [ ] **Docs:** Install and upgrade/remove flow described; no references to removed features (e.g. ProjFS drive mount).
- [ ] **Code:** `bsafe.exe help` and command-specific help (e.g. `restore --help`) match supported options.

---

## Quick reference: key files

| Area | Key files |
|------|-----------|
| Backup | cmd_backup.cpp, catalog generation, service backup path |
| Restore | cmd_restore.cpp, image_writer_*.cpp, bsafe_dhr.cpp, MainWindow.Recover.cs (progress + cancel) |
| Install/Uninstall | Product.wxs, ManagerJoinDlg.wxs |
| Licensing | License checks in main.cpp, license-activate/status, GUI |
| Browse/Get | cmd_browse.cpp, cmd_get.cpp, ntfs_reader.cpp, SnapshotBrowserWindow.xaml.cs |
| Single instance | App.xaml.cs (GUI mutex) |

---

## 4. Security verification (each release)

Re-run internal checks in addition to functional backup and restore testing.

- [ ] **`licensing-php`:** `php licensing-php/tests/run_all.php` (exit code `0`).
- [ ] **Smoke:** [RUNTIME_SMOKE_CHECKLIST.html](ops/RUNTIME_SMOKE_CHECKLIST.html) for surfaces you changed.
- [ ] **Production gates:** [SECURITY_CHECKLIST.html](ops/SECURITY_CHECKLIST.html).
- [ ] **Playbook:** Update the verification log in [PENTEST_REPORT.md](ops/PENTEST_REPORT.md). Schedule external DAST or penetration testing when policy or risk warrants it (the markdown file is an internal playbook, not a certificate).

---

## 3. Code audit findings (fixes applied or to consider)

Issues found when reviewing code against the risk scenarios. Apply fixes and re-check.

| Finding | Location | Risk | Fix |
|--------|----------|------|-----|
| Catalog save failure still returns exit 0 | cmd_backup.cpp (catalog save in try/catch) | User thinks backup is fully OK but browse/get will fail (no catalog). | Log::Warn already present. Added Machine::key CATALOG_SAVED=no when it fails so telemetry/scripts can detect. |
| Latest-manifest scan: exception skips manifest silently | cmd_backup.cpp find_latest_manifest_for_volume, catch(...) continue | A corrupt or unreadable manifest is skipped with no log; could pick wrong previous manifest. | Log::Warn when we skip a manifest due to exception (path + optional message). |
| Pack ID parse: catch(...) in verify | engine_verify.cpp list_all_pack_ids | Malformed pack filename skipped silently. Low impact (one pack skipped from verify list). | Optional: log at debug. Left as-is; verify still runs on valid packs. |
| OneDrive roots: catch(...) in directory iteration | cmd_backup.cpp get_onedrive_roots | Permission or I/O error returns partial list. Low impact. | Optional: log. Left as-is. |
| VSS / snapshot delete: catch and log | cmd_backup.cpp, bsafe_vss.cpp | Snapshot delete failures are Log::Warn; cleanup continues. OK. | None. |
| Passwords in logs | Various | Only "WARNING: literal --password" is logged; no actual password value. | None. |
| Restore/backup on disk full | image_writer_*.cpp, raw writer | SetEndOfFile/WriteFile fail with GetLastError; we throw and return 2. | None. |
| GUI single instance | App.xaml.cs | Second launch shows message and Shutdown(1). | None. |

*Update this table as you fix or re-audit.*

For a broader codebase audit (error handling, APIs, GUI structure, security), see [CODEBASE_AUDIT.md](CODEBASE_AUDIT.md).
