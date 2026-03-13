# Credentials and passwords (BSAFE desktop and service)

How BSAFE stores and uses Windows Credential Manager and related settings so behavior is consistent and secure. Includes a **registry fallback** so scheduled jobs work on Server 2016 and other environments where Credential Manager may be unavailable or not work for the service (LocalSystem).

---

## Storage: Credential Manager first, then registry fallback

1. **Primary:** **Windows Credential Manager** with `CRED_PERSIST_LOCAL_MACHINE` so the **service** (LocalSystem) can read them. Target names are prefixed with `BSAFE:`.
2. **Fallback (Server 2016 / Server Core):** If `CredWriteW` or `CredReadW` fails (e.g. Credential Manager not available or not usable by the service), credentials are stored and read from **HKLM\SOFTWARE\BSAFE\Credentials** as DPAPI-encrypted REG_BINARY blobs. Only the local machine can decrypt them; entropy is used so only BSAFE can decrypt. This allows scheduled backup jobs to access UNC shares and encrypted repos even when Credential Manager is not used.

| Type | Key (after BSAFE:) | Stored by | Used by |
|------|--------------------|-----------|---------|
| **Destination (UNC)** | Normalized share root (lowercase), e.g. `\\server\share` | `SetDestinationCredentials(name, user, password)` | `EnsureRepoConnected(repo)`, plan_add, repo_status, backup |
| **Backup path (single)** | Normalized share root in registry `CredentialTarget` + same key in Credential Manager | `SetBackupCredentials(shareRoot, user, password)` | CLI/set-backup-path flow |
| **Repo encryption** | `RepoEncrypt:` + normalized repo path (lowercase, preferred slashes, no trailing slash) | `SetRepoEncryptPassword(repo, password)` | Backup, verify, restore when repo is encrypted |

---

## Normalization (case and path)

- **UNC share roots** (destination and backup credentials): normalized to **lowercase** before store and lookup so `\\Server\Share` and `\\server\share` match.
- **Repo path** (encryption password): normalized with `make_preferred()`, trailing slash removed, then **lowercase** so path casing does not break lookup when the plan or CLI uses a different casing.

---

## When we do not overwrite (avoid clearing secrets)

1. **Destination credentials**  
   The GUI calls `set_destination_credentials` only when the user has entered a **non-empty password** in the current session (Save destination and Test read/write). Editing a destination and saving without re-entering the password does **not** call `set_destination_credentials`, so the existing credential is left intact.

2. **Repo encryption password**  
   `SetRepoEncryptPassword` **rejects empty password** (returns false). The GUI only calls `set_repo_encrypt_password` when the encryption checkbox is on and the password box is non-empty. To remove the stored encryption password the user must use delete (e.g. future UI or CLI `set-repo-encrypt-password` delete).

---

## Security

- **StoreCredentials** (bsafe_settings): after `CredWriteW`, the in-memory password blob is cleared with `SecureZeroMemory` so it is not left in process memory.
- **Registry fallback:** DPAPI (`CryptProtectData` / `CryptUnprotectData`) with machine context and fixed entropy; blobs are not readable on another machine or by another process without the entropy.
- Passwords are never logged. IPC sends them to the service only when the user explicitly saves or runs an action that requires them.

---

## Server 2016 and “test passes but job can’t write”

- **Test read/write** runs in the **GUI process** (your user). It can use your current logon to the share, so it may succeed even if the service has no stored credentials.
- **Scheduled jobs** run in the **BSAFE service** (LocalSystem). The service has no user session and must use stored credentials (Credential Manager or registry fallback).
- If Credential Manager is unavailable or fails for the service (e.g. on some Server 2016 / Server Core setups), **store** now falls back to writing an encrypted blob under `HKLM\SOFTWARE\BSAFE\Credentials`, and **read** falls back to reading and decrypting it. So after saving the destination with username and password, the service will have credentials for the job.
- Ensure you **enter username and password** and click **Save** (or use Test read/write with password filled) so the service receives and stores credentials. If you only run Test without saving credentials, the job will still have nothing to use.

---

## GUI flows (summary)

- **Destinations tab – Save:** Add destination, then if UNC and **user and password both non-empty**, call `set_destination_credentials`. If password is empty (e.g. edit without re-typing), credentials are not updated.
- **Destinations tab – Test read/write:** If UNC and name and user are set and **password non-empty**, call `add_destination` and `set_destination_credentials` before the test so the service has credentials; if password is empty, only `add_destination` (do not overwrite stored credential).
- **Add/Edit plan – Save:** After successful plan save, if encryption is on and password non-empty, call `set_repo_encrypt_password` so scheduled backups can use it. Empty password is not sent (service also rejects it).
