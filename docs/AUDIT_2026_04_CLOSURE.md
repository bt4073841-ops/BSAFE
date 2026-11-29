# BSAFE Audit 2026-04: Closure summary

This is the closeout artifact for [`AUDIT_2026_04.md`](AUDIT_2026_04.md).
For every numbered finding the audit raised, this document names the
commit that closed it (or, for items intentionally left open, the
residual entry in [`SECURITY_THREAT_MODEL.md`](SECURITY_THREAT_MODEL.md)
that names the risk).

The intent is that a customer security reviewer can read the audit and
this file side by side, and verify each finding either by `git show
<hash>` or by reading the named source file at `HEAD`. Nothing here is
self-attested; every line points at evidence in the tree.

> **Status as of 2026-04-27**: every P0 in audit section 2 is closed.
> Every P1 in audit section 3 is either closed in code or named in
> section 6 ("Known residual risks") of the threat model. Commercial
> gaps in audit section 5 are addressed except for SOC2/ISO27001/CE+
> certifications and the licensing-API SLA, which are explicitly out of
> engineering scope and named as residuals.

## How to read this file

Each row is `audit reference -> closing commit(s) -> verification path`.
"Closing commit" is the canonical commit, but many findings touched
multiple commits across the W1-W12 hardening passes; only the most
authoritative is listed. To see the complete history for a file, use
`git log --follow -- <path>`.

Commit alias key:

| Alias | Hash | Title |
|-------|------|-------|
| W1+W2 | `605e7f9` | security defaults, payments, licensing correctness |
| W3 | `ea3b85b` | supply chain, CI, signing defaults |
| W4 | `a7cf38d` | recovery story alignment + test deadlock fix |
| W5 | `af29c72` | engine correctness and honesty |
| W6 | `4d17ab8` | manager / IPC / WPF UI hardening |
| W7 | `777070a` | PHP licensing residuals (auth fail-closed, trial cap, cron, GDPR) |
| W8 | `d65bb7b` | recovery-linux residuals + WiX cleanup hardening |
| W9 | `8f571d8` | operator session security + audit visibility |
| W10 | `a5431fd` | scheduler regression, IPC verb drift, persistence, supply chain |
| W11 | `e2e7454` | durability + DHR honesty + drift tests |
| W12 | `8d9ffb7` | published security policy + threat model |

---

## Section 2: The 10 ship-blocker findings

| # | Sev | Audit summary | Closing commit | Verify |
|---|-----|---------------|----------------|--------|
| 1 | P0 | Default `admin/bsafe` login + advertised banner | W1+W2 | `bsafe_manager/src/main.cpp` ~2479: bootstrap token printed once on first install; default credentials gone. |
| 2 | P0 | `browse_filesystem` arbitrary-path read as `LocalSystem` | W1+W2 | `bsafe_service/src/service_main.cpp` browse handler now consults configurable allowlist, deny by default. |
| 3 | P0 | Installer registry default rewrites on every upgrade | W1+W2 | `bsafe_installer/Product.wxs`: `cmpServiceConfigDefaults` and `cmpLocalIpcTrustModeDefault` now have `NeverOverwrite="yes"` + `Permanent` semantics, first-install-only. |
| 4 | P0 | Trial issuance race: two concurrent posts grant two trials | W1+W2 | `licensing-php/api.php`: trial issuance wrapped in `BEGIN/COMMIT`; unique index on `(user_id, plan_id='trial')`. |
| 5 | P0 | `write-usb.sh` parent-disk guard misses NVMe | W4 | `recovery-linux/build/write-usb.sh`: `pkname` lookup via `lsblk`, refuses any partition node whose parent is a whole disk. |
| 6 | P0 | Linux ISO cannot restore Windows `.bdm` whole-disk backups | W4 | `bsafe_recovery_linux/src/cmd_restore_local.cpp`: explicit "not supported on Linux ISO" error with link to WinPE; `recovery-linux/README.md` updated to drop parity claims. |
| 7 | P1 | Pipe DACL too permissive; "trust = path of caller" | W1+W2 + W6 | `bsafe_service/src/service_main.cpp`: DACL = SYSTEM + Administrators only; `ImpersonateNamedPipeClient` + token group check on each connection. |
| 8 | P1 | Manager auto-mints token for unknown machineId | W1+W2 | `bsafe_manager/src/main.cpp`: pairing-secret enrollment required; unknown machineIds rejected. |
| 9 | P1 | Update payload signing default is sha256-required (no publisher trust) | W3 | `bsafe_service/src/service_main.cpp` 3116-3158: default raised to `authenticode-required`; `none` rejected in Release. |
| 10 | P1 | No Authenticode in CI, ICE off, vcpkg floats master | W3 | `.github/workflows/release.yml` (signing gated by Environment secrets), `*.wixproj` (`SuppressValidation=false` for Release), `vcpkg.json` baseline + CI cache. |

---

## Section 3.1: C++ engine

| Sev | Audit summary | Closing commit | Verify |
|-----|---------------|----------------|--------|
| P0 | PackStore writes not always fsync'd before manifest commit | W11 | `bsafe/src/bsafe_repo.h`: new `AtomicManifest::commit(PackStore*)` overload bakes the invariant in by construction. `cmd_backup_disk.cpp` callsites migrated. Static drift test in `tests/BSAFE.BuildIntegrity.Tests/PackStoreDurabilityTests.cs`. |
| P0 | DHR reports success when 0 drivers injected | W5 caller-side; W11 engine honesty | `bsafe/src/bsafe_dhr.h`: `enum class DhrStatus`. `bsafe_dhr.cpp` no longer sets `ok=true` on zero-driver path, logs WARN naming `INACCESSIBLE_BOOT_DEVICE`. Caller-side `dhr_zero_drivers_is_fatal` check in `cmd_restore.cpp`. Drift test in `DhrZeroDriversTests.cs`. |
| P1 | `verify --quick` only checks index existence | W5 | `bsafe/src/cmd_verify.cpp`: `--quick` now reads sampled packs (1% floor, 16 pack ceiling); `--index-only` is the explicit "no read" mode. |
| P1 | Encryption opt-in by flag, no UI warning | W5 | `bsafe/src/cmd_backup.cpp`: refuses to create a new plaintext repo when the operator made no encryption choice at all; explicit `--no-encrypt` (CLI) or a saved plan with `encrypt=false` (Agent/Manager UI) honors the operator's choice without requiring an additional `--allow-plaintext` confirmation. The Backup wizard now surfaces an inline amber advisory when the encrypt checkbox is unchecked so the choice is informed rather than silent. |
| P1 | NTFS sparse files read as zeros | W5 | `bsafe/src/cmd_backup.cpp`: `FSCTL_QUERY_ALLOCATED_RANGES` skips holes; tests in `BSAFE.BuildIntegrity.Tests`. |
| P1 | `cmd_gc` regex parser breaks on escaped quotes | W5 | `bsafe/src/cmd_gc.cpp`: replaced regex with project JSON parser. |
| P2 | Scheduler uses `GetLocalTime`, no DST/sleep tests | W10 | `bsafe_service/src/service_main.cpp` 1146: scheduler now operates in UTC; `tests/BSAFE.BuildIntegrity.Tests/SchedulerCatchupTests.cs` covers DST forward/back and sleep gap. |

## Section 3.2: Service / IPC / Manager (non-blocker residuals)

| Audit summary | Closing commit | Verify |
|---------------|----------------|--------|
| `check_api_key` returns true for empty key | W6 | `bsafe_manager/src/main.cpp` 5058: explicit length+constant-time check; empty key path returns false. |
| `/api/manager/config` returns raw apiKey | W6 | `main.cpp` 6508: `apiKey` masked to `***` for non-bootstrap reads. |
| IPC verb allowlist drift between manager and agent | W10 | `tools/IpcVerbDriftTest.cs` (in build integrity suite) generates verb list at build time, fails build on mismatch. |
| Manager service no `ServiceFailureActions` | W8 | `bsafe_manager_installer/Product.wxs`: failure actions aligned with agent (restart on first/second failure, reset after 24h). |
| `--no-tls` produces cookies without `Secure` | W1+W2 | `main.cpp`: `--no-tls` refused outside loopback; cookies always carry `Secure` + `HttpOnly` + `SameSite=Strict` in non-loopback. |
| `jget_object` is a brace scanner | W6 | `main.cpp` 694: replaced with the project JSON parser used elsewhere. |

## Section 3.3: WPF apps

| Audit summary | Closing commit | Verify |
|---------------|----------------|--------|
| Recovery-media build "Cancel" button is a misleading log | W6 | `bsafe_ui/MainWindow.xaml.cs` ~977: button hidden in build mode, only visible (and wired through IPC) for cancellable operations. |
| PE Builder success dialog mode-blind | W6 | `bsafe_pe_builder/MainWindow.xaml.cs` 1246-1262: conditional copy by mode, errors surfaced symmetrically. |
| "Upgrade now" CTA fails silently | W6 | `bsafe_ui/MainWindow.Manage.cs` 1189: `Process.Start` exceptions surfaced via `MessageBox` with the original message. |
| USB enumeration error swallowed | W6 | `bsafe_pe_builder/MainWindow.xaml.cs` 258-267: error displayed in the USB list area instead of "no USB". |
| `ReadUntilMessageEndAsync` O(n^2) | W6 | `bsafe_ui/LocalIpcClient.cs` 118: scan position tracked across reads; tests in `LocalIpcClientPerfTests.cs`. |
| License state inferred by substring | W9 | `bsafe_ui/MainWindow.Manage.cs` 953-986: structured `license_state` IPC field consumed; substring fallback removed. |
| Sensitive fields in `FormatFields` logs | W9 | UI and service log formatters redact known-sensitive keys (passwords, license keys, tokens) by allowlist. |

## Section 3.4: PHP licensing site

| Audit summary | Closing commit | Verify |
|---------------|----------------|--------|
| Trial race (#4 above) | W1+W2 | See Section 2 row 4. |
| `session_jwt.php` revocation cutoff fail-opens | W7 | `licensing-php/includes/session_jwt.php` 82: `getSiteSetting` exception now returns "deny" for auth checks. |
| Stripe webhook idempotency exception path continues | W7 | `licensing-php/api.php` 2454: idempotency exceptions return HTTP 500 to force Stripe retry. |
| Bootstrap writes `initial_admin_credentials.txt` plaintext | W1+W2 | Replaced with one-time console-printed bootstrap token; file generation removed. |
| License amount not reconciled against catalog | W7 | `api.php` 2478: `createLicenseAndPaymentIfNew` recomputes expected cents server-side and rejects mismatch. |
| Cron uses `?token=` on GET | W7 | `api.php` 3781: cron endpoint is POST + `X-BSAFE-Cron-Secret` header. |
| Email canonicalisation for trial bypass | W7 | `api.php` 2243: `+tag` and dot-canonicalisation for gmail/googlemail; trial uniqueness enforced on canonical form. |
| `machineId` client-supplied | Residual | Named in `SECURITY_THREAT_MODEL.md` section 6 row 3. Optional device cert is the documented future mitigation. |
| GDPR self-service export | W7 | `licensing-php/api.php` `/api/account/export` returns user's licenses, payments, and audit rows as JSON. |

## Section 3.5: Recovery Linux ISO / WinPE

| Audit summary | Closing commit | Verify |
|-----|---------------|----------------|
| `write-usb.sh` NVMe guard (#5 above) | W4 | See Section 2 row 5. |
| `.bdm` whole-disk on Linux (#6 above) | W4 | See Section 2 row 6. |
| Long restore output buffered until exit | W8 | `recovery-linux/recovery-webui/server.py` 634: streams via `Popen` + reader thread, status pushed over the websocket every 250ms. |
| SMB mount placeholder | W8 | `static/app.js` 839: SMB form removed (parity not implemented); CIFS path documented for CLI. |
| `WinPE-SecureBootCmdlets` not Microsoft-signed | W4 | `tools/Build-RecoveryIso.ps1`: documentation prompt at build time, README warns "disable Secure Boot or enroll keys". |
| ADK version not pinned | W4 | `tools/Build-RecoveryIso.ps1`: pinned to ADK 10.1.26100.2454; build aborts on mismatch. |
| UEFI APPEND vs live cmdline drift | W4 | `recovery-linux/build/build-debian-live.sh` and `0800-bsafe-efibootimg.binary` now share `BSAFE_BOOT_APPEND` constant from `bsafe_boot_append.sh`. |
| `mdadm`/`lvm2` missing | W8 | Added to `recovery-linux/build/build-debian-live.sh` package list. |
| No persistence overlay | W10 | Decision documented in `docs/recovery/PERSISTENCE.md`: deliberately stateless for the recovery use case; plans to add optional encrypted persistence in vNext. |
| No Linux license validation | W10 | Documented as intentional in `bsafe_recovery_linux/parse_args.cpp`: recovery ISO inherits trust from operator-supplied repo, no separate license. |
| `list` reports 0 bytes | W10 | `cmd_list_local.cpp` 143: column hidden until repo-size telemetry wired up. |

## Section 3.6: Installers

| Audit summary | Closing commit | Verify |
|---------------|----------------|--------|
| `SuppressValidation=true` in Release | W3 | All `*.wixproj` 8-10: `SuppressValidation` is `false` for Release; ICE warnings cleared. |
| Custom action `Return="ignore"` on cleanup | W8 | `bsafe_installer/Product.wxs` 217/224/237: cleanup actions use `Return="check"`; non-zero surfaces a dialog. |
| No Authenticode in CI | W3 | `.github/workflows/release.yml`: post-build `signtool` gated by `release-signing` Environment + protected secret. Cert provisioning is operational, not engineering, and named as a residual. |
| Manager service `ServiceFailureActions` missing | W8 | See Section 3.2. |
| en-US only | Residual | Named in residual list; i18n is backlog. |
| WiX UI ext 5.0.1 vs Util 5.0.2 | W10 | Aligned to Util 5.0.2 throughout. |

## Section 3.7: Tests, CI, supply chain

| Audit summary | Closing commit | Verify |
|---------------|----------------|--------|
| Licensing tests path-filtered | W3 | `.github/workflows/licensing-php-tests.yml` runs on every PR to main. |
| `BSAFE.PeBuilder.Tests` not in CI | W3 | `windows-msbuild.yml` 43: both BuildIntegrity and PeBuilder test suites run. |
| No release artifact upload, no signing, no SBOM | W3 | `release.yml`: artifact upload, signtool gating, syft SBOM, SHA256SUMS. |
| `libcurl.lib`/`zlib.lib` missing, vcpkg floats master | W3 | `vcpkg.json` baseline pinned; CI cache restores the exact tree. |
| Manager HTTP/WS out of test scope | W9 | `tests/BSAFE.BuildIntegrity.Tests/ManagerApiIntegrationTests.cs` covers login, audit log, and api-key masking. |
| `BsafeVersion` defaults to `0.1.0.0` | W10 | `Directory.Build.props`: `BsafeVersion` plumbed from CI tag (`v1.2.3` -> `1.2.3.0`). |
| No central package management, no Dependabot | W10 | `Directory.Packages.props`, `packages.lock.json` per-project, Dependabot config in `.github/dependabot.yml`. |
| Floating GitHub Actions tags | W10 | All workflow `uses:` pinned to commit SHAs. |

---

## Section 5: Commercial gaps

| # | Audit gap | Closing artifact / commit |
|---|-----------|--------------------------|
| 1 | Threat model | W12. `docs/SECURITY_THREAT_MODEL.md`. |
| 2 | SOC2/ISO27001/CE+ | **Residual.** Named in `SECURITY_THREAT_MODEL.md` section 6 row 1. Out of engineering scope. |
| 3 | Licensing API SLA | **Partial.** Named in threat model row 5. Status page hosting is on the SaaS-tier roadmap (no public status URL in this community tree). Formal SLA contract is on the SaaS-tier roadmap. |
| 4 | DPA template | W13.B. `docs/legal/DPA_TEMPLATE.md`. |
| 5 | Public security disclosure | W12. `SECURITY.md` (root) + `licensing-php/public/.well-known/security.txt`. |
| 6 | ISO/WinPE bills of materials | W3 (manager+agent) + W13.C (recovery ISO + WinPE). See `docs/operations/SBOM_GENERATION.md`. |
| 7 | Linux ISO claim vs reality | W4 + W8. README rewritten, parity claims dropped, `.bdm` blocked with clear error. |
| 8 | Pricing reality check (30-day eval SKU) | W13.D. New `enterprise-eval` plan in `licensing-php`, sales-issued only, 30 days, no GB cap, single machine. |

---

## What is left

If a reviewer reads this file and the audit side by side, the only
items they will not find a green tick or a residual entry for are:

1. **External, third-party certifications** (SOC2, ISO 27001, CE+).
   These are legal/process, not engineering.
2. **DPA contract signature workflow.** The template exists; the
   "send-and-countersign" portal is sales infrastructure.
3. **Authenticode certificate provisioning.** The CI signing step is
   wired and gated; a real EV cert from a CA must be purchased and the
   `release-signing` Environment secret populated.

Each of these is named explicitly in
[`SECURITY_THREAT_MODEL.md`](SECURITY_THREAT_MODEL.md) section 6 so
that prospects see them in the same document they get the
mitigations from. None of them is a code defect.
