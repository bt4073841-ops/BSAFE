# BSAFE Agent and Service – Config Reference

Single reference for registry keys and environment variables used by the Windows agent (`bsafe.exe`), service (`bsafe_service.exe`), and local GUI (`bsafe_ui.exe`). For the PHP licensing server, see `licensing-php/ENV_VARS.md`. **Manager** (`bsafe_manager.exe`) has no registry profile here; run `bsafe_manager.exe --help` for `--port`, `--bind`, `--api-key`, `--data-dir`, `--cert` / `--cert-key` / `--cert-password`, `--no-tls`, and `--self-test-json-keys`. Primary machine config lives under `HKLM\SOFTWARE\bsafe\`.

---

## Registry (HKLM)

All paths under `HKLM\SOFTWARE\bsafe` (64-bit). Set by the installer or at runtime.

| Key | Name | Description |
|-----|------|-------------|
| `SOFTWARE\bsafe` | `Installed` | 1 = product installed (installer). |
| `SOFTWARE\bsafe\Config` | `InstalledVersion` | Product version string (from build). Updated by installer and updates. |
| `SOFTWARE\bsafe\Config` | `ConfigSchemaVersion` | Config schema version (e.g. 1). |
| `SOFTWARE\bsafe\Config` | `LocalIpcTrustMode` | `enforced` (default), `permissive`, or `off`. See IPC protocol. |
| `SOFTWARE\bsafe\Config` | `ManagerServerUrl` | Manager dashboard URL. |
| `SOFTWARE\bsafe\Config` | `ManagerApiKey` | Connection Key for Manager enrollment (sent as HTTP `x-api-key`). |
| `SOFTWARE\bsafe\Config` | `AgentToken` | Per-agent token issued by the Manager on enrollment. Sent as `X-Agent-Token` on all agent REST calls (report, activity, heartbeat, commands) and on WebSocket upgrade. Stored as DPAPI-protected registry value, not in bsafe.bst. |
| `SOFTWARE\bsafe\Config` | `ManagerSkipCertVerify` | REG_DWORD 0 or 1. When 1, agent HTTP clients (report push, activity, heartbeat, command poll) skip TLS certificate validation for the Manager URL. Required for default self-signed Manager certs unless a trusted CA cert is installed. Set via Agent Manage tab or `set-server --dont-verify-cert`. The per-repo `<skip_cert_verify>` flag in bsafe.bst is ignored in release builds (see `SAFETY_HARDENING.md` D3); the registry DWORD is the supported operator control. |
| `SOFTWARE\bsafe\Config` | `MachineIdProtected` | DPAPI-encrypted GUID used as the canonical machine identity in all manager traffic (`X-Machine`, `register`, `heartbeat`, command poll). Generated on first agent run; persists across hostname changes and VM clones. The NetBIOS name is sent separately as `label` for display. Delete this value AND `MachineIdPlain` to force a fresh identity (e.g. during VM template provisioning). See `docs/developer/SAFETY_HARDENING.md` (D6). |
| `SOFTWARE\bsafe\Config` | `MachineIdPlain` | Plain-text fallback for `MachineIdProtected` when DPAPI is unavailable. |
| `SOFTWARE\bsafe\Config` | `UpdateChannel` | e.g. `stable`. |
| `SOFTWARE\bsafe\Config` | `SigningPolicy` | One of `authenticode+sha256` (default, recommended), `authenticode`, `sha256-required`, or `none`. `none` is refused at runtime unless the service environment has `BSAFE_ALLOW_UNSIGNED_UPDATES=1` (lab/dev only). |
| `SOFTWARE\bsafe\Config` | `ServiceFailureActionsEnabled` | 0 or 1. |
| `SOFTWARE\bsafe\Config` | `ServiceFailureRestartDelaySec` | e.g. 60. |
| `SOFTWARE\bsafe\Config` | `SchedulerCatchupMinutes` | Integer 0–30. Grace window (in minutes) after a scheduled backup slot is missed. If the service was not polling at the exact scheduled minute (e.g. due to a brief UNC/network hiccup), the scheduler will still start the plan within this many minutes of the slot. Default 5. 0 disables catch-up. Configurable via GUI (Reports tab) or CLI (`scheduler-catchup-get` / `scheduler-catchup-set`). |
| `SOFTWARE\bsafe\Config` | `SelfServiceRecoverEnabled` | `0` (default) or `1`. Explicit lab/dev enable for self-service recover without Flashback installed. |
| `SOFTWARE\bsafe\Config` | `SelfServiceRecoverForceOff` | `1` forces self-service recover off even if Flashback is installed. |
| `SOFTWARE\bsafe\Flashback` | `Installed` | `1` while **BSAFE Flashback** MSI is installed. Service treats this as enabling self-service recover (unless ForceOff). |
| `SOFTWARE\bsafe\Config` | `SelfServiceRecoverMaxJobs` | Max concurrent self-service recover jobs machine-wide (default `4`). |
| `SOFTWARE\bsafe\Config` | `SelfServiceRecoverMaxJobsPerUser` | Max concurrent jobs per Windows user SID (default `2`). |
| `SOFTWARE\bsafe\Config` | `SelfServiceRecoverMaxFolderMiB` | Folder recover size budget in MiB (default `512`). |
| `SOFTWARE\bsafe\Config` | `SelfServiceRecoverRequireInteractive` | `1` (default) or `0`. When `1`, reject non-interactive tokens for `recover_self_*`. |
| `SOFTWARE\bsafe\Config` | `LiveGuardEnabled` | `0` (default) or `1`. Explicit master switch for LiveGuard. Also enabled while `Software\bsafe\LiveGuard\Installed=1` (LiveGuard MSI). |
| `SOFTWARE\bsafe\Config` | `LiveGuardForceOff` | `0` (default) or `1`. Force LiveGuard off even if the MSI or `LiveGuardEnabled` is set. |
| `SOFTWARE\bsafe\Config` | `LiveGuardAdsEnabled` | `1` (default) or `0`. When LiveGuard is on, allow writing previous capture(s) into NTFS streams `:BSAFE.LiveGuard` / `.N`. |
| `SOFTWARE\bsafe\Config` | `LiveGuardAdsKeep` | Default ADS previous-copy count when per-file `ads_keep` is 0 (default `1`, clamped 0–5). |
| `SOFTWARE\bsafe\Config` | `LiveGuardMaxVersions` | Generations per tracked path in ProgramData (default `3`). |
| `SOFTWARE\bsafe\Config` | `LiveGuardMaxFileMiB` | Skip capture when live file larger than this many MiB (default `100`). |
| `SOFTWARE\bsafe\Config` | `LiveGuardMaxBytesPerUserMiB` | Per-SID staging quota in MiB (default `1024`). |
| `SOFTWARE\bsafe\Config` | `LiveGuardIntervalSec` | Minimum seconds between non-forced captures of the same path (default `15`). |
| `SOFTWARE\bsafe\Config` | `LiveGuardCloseGraceSec` | Cooldown before purge after close (default `30`; used by future close heuristics). |
| `SOFTWARE\bsafe\Config` | `LiveGuardRoots` | Optional `;`-separated absolute roots for future directory watchers. |
| `SOFTWARE\bsafe\Config` | `ReportEmailTo`, `ReportEmailFrom`, `ReportSmtpHost`, `ReportSmtpPort`, `ReportSmtpUseTls`, `ReportSmtpUser`, `ReportSmtpPassword` | Report email / SMTP basic auth settings. |
| `SOFTWARE\bsafe\Config` | `ReportSmtpAuth` | `password` (default) or `oauth2`. When `oauth2`, uses XOAUTH2 bearer token instead of password. |
| `SOFTWARE\bsafe\Config` | `ReportSmtpOAuthProvider`, `ReportSmtpOAuthClientId`, `ReportSmtpOAuthClientSecret`, `ReportSmtpOAuthTenantId` | OAuth2 Client Credentials settings for M365 / Google Workspace SMTP. |
| `SOFTWARE\bsafe\Destinations` | *(value names)* | Destination names; values = repo path. |
| `SOFTWARE\bsafe\Scheduler\Repos` | *(values)* | List of repo paths managed by scheduler. |
| `SOFTWARE\bsafe\RecoveryInfo` | *(agent backup path etc.)* | Recovery-related state. |
| `SOFTWARE\bsafe\Installer` | `ProductCode`, `BrandingEnvSet`, `PathEnvSet` | Installer metadata. |

### Installer and Manager enrollment

The Agent MSI **always** shows Manager URL, Connection Key, and **Do not verify Manager TLS certificate** on the management options page (`ManagerJoinDlg`) for both first-time install and upgrade (after **Upgrade**). Values are written to the registry **only** when the user selects **Yes, join a Manager** (`MANAGER_JOIN` not equal to `2`). If you choose **standalone**, that component is skipped and those registry values are not created by the installer (you can still set them later in the Agent **Manage** tab or via `bsafe.exe set-server`).

- **Silent install** defaults `MANAGER_JOIN` to `2` (standalone). To enroll silently, pass `MANAGER_JOIN=1` and set `MANAGER_SERVER_URL` and `MANAGER_JOIN_KEY` (see `Product.wxs` properties). Optional: `MANAGER_PAIRING_SECRET` when the Manager service uses `BSAFE_ENROLLMENT_POLICY=pairing-required` (strict enrollment).
- If URL or Connection Key is missing or wrong, the service will not send heartbeats and the Manager dashboard will show **no registered agents**. The Agent GUI uses `manager_status`: `hasManager` is `1` only when **both** URL and Connection Key are non-empty; `managerOnline` is `1` when a successful heartbeat occurred within the last two minutes; `managerLastError` carries the latest manager communication error string when not online.
- When enrolled, the Manager merges each heartbeat’s license fields (`licensed`, `license_state`, plan identifiers) into the persisted agent row so **`GET /api/agents` and the dashboard stay consistent** after a Manager restart, not only while heartbeats are held in memory.

---

## Environment variables (system or process)

Set by the installer (system env) or for dev/testing.

| Variable | Description |
|----------|-------------|
| `BSAFE_LOCAL_IPC_TRUST_MODE` | Overrides registry `LocalIpcTrustMode` (e.g. `permissive` for dev). |
| `BSAFE_BRAND_DOMAIN` | Branding domain (e.g. `example.com`). |
| `BSAFE_PORTAL_URL` | Portal URL (installer default). |
| `BSAFE_LICENSE_SERVER_URL` | License server URL (installer). |
| `BSAFE_INSTALL_DIR` | Install directory (installer adds to Path and sets this). |
| `BSAFE_ENROLLMENT_POLICY` | **Manager only.** `pairing-required` (or `strict`): new agents must present a one-time secret from `POST /api/agents/enroll` (or MSI `MANAGER_PAIRING_SECRET`). If unset, the Manager defaults to **trust-on-first-use**: any holder of the Manager API key can enroll a new machine id on first `/api/register`, heartbeat, or WebSocket connect. |

---

## Version source (build time)

**`Directory.Build.props`** at the repo root sets `<BsafeVersion>` (four parts: `major.minor.patch.build`, e.g. `0.1.0.0`). That value flows to C++ `bsafe_version.h`, `BSAFE_VERSION_STR` / `BSAFE_VERSION_DEFAULT`, `bsafe_ui` assembly metadata, and WiX `BSAFE_VERSION`. **Release workflow:** bump `<BsafeVersion>` before you tag or publish; for CI builds use `msbuild /p:BsafeVersion=1.2.3.4` if the pipeline computes the number. The agent MSI is still named **`bsafe_agent.msi`**; file properties show the version.

### Licensing portal vs build artifact naming

The Windows build produces **`bsafe_agent.msi`**. The PHP licensing server’s **`GET /api/updates/download/:version`** handler and admin upload logic currently store and look up agent files as **`BSAFE_Installer_<version>.msi`** under `<data-dir>/releases/` (see `licensing-php/api.php`). That is intentional on-disk layout for the portal until PHP naming is aligned with `bsafe_agent.msi`. Manager-hosted updates use a single file path: `<data-dir>/updates/releases/bsafe_agent.msi` (see `UPDATES_DESIGN.html`).
