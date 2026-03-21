# BSAFE Agent and Service – Config Reference

Single reference for registry keys and environment variables used by the Windows agent (bsafe.exe), service (BSAFE_Service.exe), and local GUI. For the PHP licensing server and Manager server, see `licensing-php/ENV_VARS.md` and server docs.

---

## Registry (HKLM)

All paths under `HKLM\SOFTWARE\BSAFE` (64-bit). Set by the installer or at runtime.

| Key | Name | Description |
|-----|------|-------------|
| `SOFTWARE\BSAFE` | `Installed` | 1 = product installed (installer). |
| `SOFTWARE\BSAFE\Config` | `InstalledVersion` | Product version string (e.g. 0.0.0.1). Updated by installer and updates. |
| `SOFTWARE\BSAFE\Config` | `ConfigSchemaVersion` | Config schema version (e.g. 1). |
| `SOFTWARE\BSAFE\Config` | `LocalIpcTrustMode` | `enforced` (default), `permissive`, or `off`. See IPC protocol. |
| `SOFTWARE\BSAFE\Config` | `ManagerServerUrl` | Manager dashboard URL. |
| `SOFTWARE\BSAFE\Config` | `ManagerApiKey` | API key for Manager. |
| `SOFTWARE\BSAFE\Config` | `ManagerSkipCertVerify` | 0 or 1. |
| `SOFTWARE\BSAFE\Config` | `UpdateChannel` | e.g. `stable`. |
| `SOFTWARE\BSAFE\Config` | `SigningPolicy` | e.g. `sha256-required`. |
| `SOFTWARE\BSAFE\Config` | `ServiceFailureActionsEnabled` | 0 or 1. |
| `SOFTWARE\BSAFE\Config` | `ServiceFailureRestartDelaySec` | e.g. 60. |
| `SOFTWARE\BSAFE\Config` | `SchedulerCatchupMinutes` | Integer 0–30. Grace window (in minutes) after a scheduled backup slot is missed. If the service was not polling at the exact scheduled minute (e.g. due to a brief UNC/network hiccup), the scheduler will still start the plan within this many minutes of the slot. Default 5. 0 disables catch-up. Configurable via GUI (Reports tab) or CLI (`scheduler-catchup-get` / `scheduler-catchup-set`). |
| `SOFTWARE\BSAFE\Config` | `ReportEmailTo`, `ReportEmailFrom`, `ReportSmtpHost`, `ReportSmtpPort`, `ReportSmtpUseTls`, `ReportSmtpUser` | Report email / SMTP (ReportSmtpPassword in credential store). |
| `SOFTWARE\BSAFE\Destinations` | *(value names)* | Destination names; values = repo path. |
| `SOFTWARE\BSAFE\Scheduler\Repos` | *(values)* | List of repo paths managed by scheduler. |
| `SOFTWARE\BSAFE\RecoveryInfo` | *(agent backup path etc.)* | Recovery-related state. |
| `SOFTWARE\BSAFE\Installer` | `ProductCode`, `BrandingEnvSet` | Installer metadata. |

---

## Environment variables (system or process)

Set by the installer (system env) or for dev/testing.

| Variable | Description |
|----------|-------------|
| `BSAFE_LOCAL_IPC_TRUST_MODE` | Overrides registry `LocalIpcTrustMode` (e.g. `permissive` for dev). |
| `BSAFE_BRAND_DOMAIN` | Branding domain (e.g. `bsafesoft.com`). |
| `BSAFE_PORTAL_URL` | Portal URL (installer default). |
| `BSAFE_LICENSE_SERVER_URL` | License server URL (installer). |
| `BSAFE_INSTALL_DIR` | Install directory (installer adds to Path and sets this). |
| `BSAFE_DRIVERS_DIR` | Path to folder containing storage driver INFs. Used when building or running from PE rescue media; not set by the main desktop installer. |

---

## Version source (build time)

Product version is defined in one place: **`Directory.Build.props`** at the repo root (`BsafeVersion`). All components (CLI, Service, Manager, GUI, Installer) consume it via the `BsafeVersion` MSBuild property and the `BSAFE_VERSION_STR` preprocessor define.
