# Customer launch checklist

Use this **single** list before you sell BSAFE or run a major public release. It merges the agent/product release gates from [RELEASE_READINESS.md](../developer/RELEASE_READINESS.md) with the licensing server go-live steps from [GO_LIVE_CHECKLIST.md](../developer/licensing-php/GO_LIVE_CHECKLIST.md).

**How to use:** Work top to bottom. Check boxes as you complete verification. Deep detail stays in the linked docs; this file is the control tower.

> **Audit closure status (2026-04-27):** Every P0 from [`AUDIT_2026_04.md`](../AUDIT_2026_04.md) section 2 is closed in code; every P1 from section 3 is closed or named in the threat model residuals. Engineering items from this checklist that were closed during the W1-W14 hardening passes are pre-ticked below; only operational items (cert provisioning, signing the DPA contract, populating prod secrets) remain. The full mapping is in [`../AUDIT_2026_04_CLOSURE.md`](../AUDIT_2026_04_CLOSURE.md).

---

## A. Trust and commercial readiness (do not skip)

These items block credible sales even when the software works.

- [ ] **Code signing:** Authenticode-sign shipped binaries and the Agent MSI so SmartScreen and IT policies do not block installs. Document renewal and who holds the certificate. _Pipeline ready (W3.11); waiting on EV cert procurement and `release-signing` Environment secret._
- [x] **Legal pages live:** Terms of sale, privacy policy, plain-language data handling, and the GDPR Article 28 DPA published at [`/legal/dpa`](https://www.bsafesoft.com/legal/dpa), sub-processors at [`/legal/sub-processors`](https://www.bsafesoft.com/legal/sub-processors), and security policy at [`/legal/security`](https://www.bsafesoft.com/legal/security). DPA template canonical source: [`../legal/DPA_TEMPLATE.md`](../legal/DPA_TEMPLATE.md). Public security policy mirror: [`../../SECURITY.md`](../../SECURITY.md). Threat model: [`../SECURITY_THREAT_MODEL.md`](../SECURITY_THREAT_MODEL.md). _(W14.A)_
- [x] **DPA request workflow:** Customers can request a countersigned DPA via the form on [`/legal/dpa`](https://www.bsafesoft.com/legal/dpa); request lands in Admin -> Audit as `legal.dpa_requested` with a stable request id. Legal must reply within 5 business days. _(W14.B)_
- [ ] **Support bundle:** Publish where logs live (for example under `%ProgramData%\BSAFE`), how to collect them, and what to send with a ticket (version, license status, last error). Align with [ERROR_HANDLING.md](../developer/ERROR_HANDLING.md) if you cite behavior.
- [x] **SKU clarity:** Seats, renewal, trial limits, and what happens at seat limit match what the portal and in-app copy say. The 7-day trial cap (100 GB) and the sales-issued 30-day enterprise evaluation are both enforced server-side and named in the same place the customer reads (audit W7 + W13.D).
- [x] **Enterprise evaluation path:** Sales can issue 30-day full-feature evaluations from Admin -> Licenses -> Enterprise eval (calls `POST /api/admin/issue-enterprise-eval`, audited as `license.enterprise_eval_issued`, refuses duplicates per user). _(W13.D + W14.C)_
- [x] **Public security disclosure policy:** [`/.well-known/security.txt`](https://www.bsafesoft.com/.well-known/security.txt) plus [`/legal/security`](https://www.bsafesoft.com/legal/security) name the contact, scope, triage SLA, coordinated-disclosure window, and safe harbour. _(W12.D)_
- [x] **Customer SBOMs:** CycloneDX 1.5 SBOMs are emitted alongside the Manager/Agent MSIs (W3.11), the recovery Linux ISO (`recovery-linux/build/generate-sbom.sh`, audit W13.C), and the WinPE recovery image (`tools/Generate-WinPeSbom.ps1`, audit W13.C). Operator runbook: [`SBOM_GENERATION.md`](SBOM_GENERATION.md).

---

## B. Licensing portal (production)

Complete before the store and activation endpoint are public. Full detail: [GO_LIVE_CHECKLIST.md](../developer/licensing-php/GO_LIVE_CHECKLIST.md).

- [ ] **Env and config:** `BSAFE_SITE_URL` is the public HTTPS URL. `BSAFE_AUTH_SECRET` (or `auth_secret` in config) is set or you accept auto-generated persistence on first use.
- [ ] **SMTP:** Admin → Email → Save SMTP; signup and test email work.
- [ ] **Cron:** `BSAFE_CRON_TOKEN` or Admin → Site → admin secret set. Schedule `/api/cron/activity-alerts` (hourly) and `/api/cron/license-expiry` (daily). Optional: `/api/cron/refresh-rates` every 5 minutes (not required for USD-only checkout display).
- [ ] **Stripe (paid plans):** Customer portal enabled (test and live). Webhook `https://your-public-origin/api/store/webhook` with events: `checkout.session.completed`, `invoice.paid`, `customer.subscription.updated`, `customer.subscription.deleted`, `invoice.payment_failed`. Secrets in Admin → Products → Billing. See [STRIPE_SETUP.md](../developer/licensing-php/STRIPE_SETUP.md).
- [ ] **Portal backup:** Back up `lic-data/` and `config.php` (if it holds secrets). Test one restore.
- [ ] **Staging gate:** For a public site, turn off "Require sign-in" in Admin → Site so signup and store are reachable.
- [ ] **Maintenance mode:** Know how `lic-data/maintenance.on` works for emergency read-only messaging.
- [ ] **HTTPS:** Production uses HTTPS; `site_url` matches the public URL.
- [ ] **Secrets:** `config.php` not in git; backup of secrets is secure.

**After go-live:** Confirm signup and test email; confirm cron in Admin → Email; monitor Application errors log.

---

## C. Money path: trial → pay → activate → use

Run end-to-end on a clean VM or machine.

- [ ] Trial signup (if offered) completes and email arrives.
- [ ] Paid checkout (Stripe test or live as appropriate) creates or updates license as expected.
- [ ] `bsafe.exe license-activate` (or installer flow) with production server URL and key succeeds; `license-status` shows active policy.
- [ ] `license-refresh` works when the token is refreshable.
- [ ] Expired or invalid key: behavior matches your policy (clear block or message, not silent unlimited use if you enforce licensing).
- [ ] No license key material or tokens in logs or screenshots you would send to customers.

---

## D. Top embarrassment-risk scenarios (agent and backup product)

These are the situations that hurt you most in front of a paying customer. Verify each before launch. Expanded notes: [RELEASE_READINESS.md §1](../developer/RELEASE_READINESS.md).

| # | Scenario | Verified |
|---|----------|----------|
| 1 | Backup exit 0 but data wrong or missing; `verify` and sample restore prove integrity; encrypted path decrypts. | [ ] |
| 2 | Restore to VHDX (and raw where you support it) completes; VM or target boots; DHR/driver path when hardware differs. | [ ] |
| 3 | Fresh install, upgrade, and remove paths work; no stuck "another installation"; Remove triggers normal `msiexec /x` for the installed product. | [ ] |
| 4 | Licensing: paid customer can activate and run; failures are clear. | [ ] |
| 5 | Repo browser and `get --path` / `--out` extract the correct file (paths, no silent wrong file). | [ ] |
| 6 | Scheduled backup (service) writes manifest and catalog; destination full or unreachable fails loudly, not silently. | [ ] |
| 7 | Uninstall leaves no broken service or blocked reinstall; repo data retention matches your policy. | [ ] |
| 8 | GUI single instance: second launch message, no hang. | [ ] |
| 9 | Wrong encryption password: clear failure, no false success. | [ ] |
| 10 | Restore to different storage hardware: DHR and `--driver-path` documented and tested where you claim support. | [ ] |

---

## E. Extended product checklist (tick when ready)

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

## F. Security verification each release

- [ ] **licensing-php:** `php licensing-php/tests/run_all.php` exits `0`.
- [ ] **Smoke:** [RUNTIME_SMOKE_CHECKLIST.html](../developer/ops/RUNTIME_SMOKE_CHECKLIST.html) for surfaces you changed.
- [ ] **Production gates:** [SECURITY_CHECKLIST.html](../developer/ops/SECURITY_CHECKLIST.html).
- [ ] **Playbook:** [PENTEST_REPORT.md](../developer/ops/PENTEST_REPORT.md) (internal); schedule external review when risk warrants.

---

## G. Automation in CI

The repository runs **build integrity** tests on push/PR when relevant paths change, including:

- [Pe boot script parity](../../tests/BSAFE.BuildIntegrity.Tests/PeBootScriptParityTests.cs) via `tools/Verify-PeBootScriptParity.ps1`.
- Presence and structure of this checklist ([CustomerLaunchDocsTests](../../tests/BSAFE.BuildIntegrity.Tests/CustomerLaunchDocsTests.cs)).

Full **backup/verify/restore** smoke still requires a Windows build of `bsafe.exe` (local or release pipeline). This checklist is the manual gate until you wire a release job that builds the C++ agent and runs a scripted backup + verify.

---

## H. Recovery media (hardware)

Complete before you promise **bare-metal**, **UNC restore from WinPE**, or **Linux USB** recovery to a customer. Full procedures, DHR matrix, and Secure Boot deliverable wording: **[RECOVERY_HARDWARE_VALIDATION.md](RECOVERY_HARDWARE_VALIDATION.md)**.

- [ ] **Linux USB:** Customer-facing doc states **Secure Boot policy A or B** (disable vs customer signing); BitLocker/LUKS key procedure referenced if policy A.
- [ ] **WinPE:** Driver bundle validated on at least one **NVMe** and one **SATA or VM** path per the driver sign-off table in [RECOVERY_HARDWARE_VALIDATION.md §2.3](RECOVERY_HARDWARE_VALIDATION.md#23-driver-bundle-sign-off-minimum-matrix).
- [ ] **DHR:** Scenarios **D1–D5** (or your contracted subset) executed and logged per [RECOVERY_HARDWARE_VALIDATION.md §3.2](RECOVERY_HARDWARE_VALIDATION.md#32-test-scenarios); no silent “zero drivers” success when `--dhr` was required unless `--allow-no-drivers` was explicit policy.

---

## Quick reference links

| Topic | Document |
|------|----------|
| Recovery media: Secure Boot, WinPE drivers, DHR matrix | [RECOVERY_HARDWARE_VALIDATION.md](RECOVERY_HARDWARE_VALIDATION.md) |
| Full release scenarios and audit table | [RELEASE_READINESS.md](../developer/RELEASE_READINESS.md) |
| Licensing server go-live only | [GO_LIVE_CHECKLIST.md](../developer/licensing-php/GO_LIVE_CHECKLIST.md) |
| Installer behavior | [INSTALLER_NOTES.html](../developer/ops/INSTALLER_NOTES.html) |
| Codebase health | [CODEBASE_AUDIT.md](../developer/CODEBASE_AUDIT.md) |
| User docs index | [User docs](../user/index.html) |
