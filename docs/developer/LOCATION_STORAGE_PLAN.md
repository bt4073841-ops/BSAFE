# Plan: Unrestricted backup locations (filesystem, cloud, and protocols)

This document is the implementation roadmap for moving BSAFE from **path-only** destinations (local + UNC) to **typed locations** backed by a **storage abstraction**, so CLI, agent service, GUI, and recovery (including WinPE) can support the full tier list we care about without lying to users about what a “path” is.

**Related:**

- [CREDENTIALS_AND_PASSWORDS.html](./CREDENTIALS_AND_PASSWORDS.html) (extend the same vault patterns for non-UNC secrets).
- [CLOUD_STORAGE_STRATEGY.md](./CLOUD_STORAGE_STRATEGY.md) (repo isolation, integration gates, partner storage model — **deferred**, start here for *where* to build before changing main BSAFE).

---

## 1. Goals

1. **One user-facing concept:** “Location” works the same in Manage Locations, plans, CLI, and recovery flows.
2. **No fake paths:** URLs and cloud roots are not stuffed into a single `Path` text box without a declared `kind` and structured fields.
3. **Same engine semantics:** backup, verify, restore, plan-run, and repo status share one storage contract (atomic publish, locks, list, read, write).
4. **Honest PE support:** recovery media declares which providers work there; the UI guides users when OAuth or heavy SDKs are unavailable.
5. **Operations users trust:** test connection, clear errors, resumable uploads, no silent credential loss (align with existing “do not overwrite empty password” behavior).

---

## 2. Current state (baseline)

- **Destinations** are a **name** plus a **repo root path** (local or `\\server\share\...`). UNC uses stored credentials per share root (Credential Manager + HKLM DPAPI fallback). See `bsafe_recovery.h` (`StoredDestination`), `args.cpp` (`add-destination`, `add-user`), and GUI Manage Locations.
- **Repo I/O** is built on **`std::filesystem` / Win32 files** (`bsafe_repo.h` / `bsafe_repo.cpp`): `PackStore`, `IndexReader`, `AtomicManifest`, `RepoLock`, `WriteLatestPointerAtomic`, etc. Everything assumes a real filesystem.
- **WinPE recovery** opens repos by **browsing or typing a path** to `bsafe.bst` or snapshots, with UNC credentials when needed (`MainWindow.Recover.cs`, `BSAFE_RECOVERY_MEDIA`).

**Implication:** unrestricted locations require either a **virtual storage layer** inside the engine, or a **local mount/gateway** that exposes cloud storage as a path. This plan standardizes on **virtual storage inside the product** (with optional gateway later for edge cases).

---

## 3. Target architecture

### 3.1 Location descriptor (serialized)

Replace “path string only” as the long-term source of truth with a **versioned descriptor** (JSON or structured registry values), for example:

| Field | Purpose |
|--------|---------|
| `schema_version` | Migration and compatibility. |
| `kind` | `filesystem`, `smb`, `s3`, `azure_blob`, `onedrive`, `sharepoint`, `google_drive`, `dropbox`, `box`, `webdav`, `sftp`, `ftp`, `http_read`, … |
| `display_name` | Shown in UI lists (can mirror registry destination name). |
| `root` | Provider-specific identifiers (bucket + prefix, drive id + folder id, base URL, etc.). |
| `options` | Region, endpoint override, TLS flags, multipart thresholds, timeout, proxy id. |
| `credential_key` | Stable id for lookup in vault (not the secret). |
| `pe_capable` | Optional hint computed or user-overridden for recovery UX. |

**Migration:** existing destinations become `{ kind: filesystem or smb, path: <existing> }` with no user action.

### 3.2 `IRepoStorage` (contract)

Introduce a narrow interface that **all repo file operations** use. Minimum operations (refine during inventory):

- **Object keying:** Map logical repo-relative paths to stable storage keys (for object stores, the key is the path; for SFTP, remote path).
- **Read / write streams** with **range read** for large packs.
- **Directory listing** or **prefix list** (for index and maintenance tools).
- **Atomic commit:** write temp then visible replace (mapped per backend: multipart complete, copy + delete, two-phase marker files, etc.).
- **Advisory lock:** equivalent to `RepoLock` (blob lease, lock file with TTL + heartbeat, or named lock object).
- **Delete / exists / stat** as needed by pack rotation and verify.

Implementations:

- `FilesystemRepoStorage` (current behavior, `fs::path`).
- One implementation per **kind** in the matrix below.

### 3.3 Credential vault

Extend patterns in [CREDENTIALS_AND_PASSWORDS.html](./CREDENTIALS_AND_PASSWORDS.html):

- **New target name prefixes** under `BSAFE:` per kind (e.g. `BSAFE:Location:<id>:oauth`, `BSAFE:Location:<id>:s3_keys`).
- Same rule: **Credential Manager first**, DPAPI HKLM fallback for service scenarios.
- **OAuth:** refresh token + metadata; token refresh in service process; GUI handles interactive consent where allowed.
- **Never log secrets**; same “empty means do not overwrite” rules for password fields in UI.

---

## 4. Implementation phases

Phases are ordered to **reduce risk**: prove the abstraction with zero behavior change, then add backends by difficulty and user value.

### Phase 0: Inventory and design lock (1 to 2 weeks, parallelizable)

**Work**

- Enumerate every **call site** that takes `fs::path` / `repoRoot` for **data plane** (not just logging): `bsafe_repo.cpp`, backup/restore command paths, verify, `bsafe_core` IPC helpers, license touches if any.
- Document **exactly** which operations each subsystem needs (e.g. does anything memory-map packs?).
- Define **serialization** format for the location descriptor (versioning rules).
- Define **PE capability matrix** (section 6) as product requirements, not an afterthought.

**Exit criteria**

- Written list of files and functions to refactor, with “must have” vs “nice” storage ops.
- Agreement on descriptor schema v1 and migration from current `StoredDestination`.

---

### Phase 1: `FilesystemRepoStorage` behind `IRepoStorage` (core refactor)

> **Status: started.** The interface has landed as `bsafe::storage::StorageBackend` with a filesystem implementation `LocalStorageBackend` (serving the `file` scheme: local paths, `file://` URIs, and UNC/SMB), in `bsafe/src/storage_backend.h` and `bsafe/src/storage_backend_local.cpp` (compiled into `bsafe_engine.lib`). It adds per-operation cancel + wall-clock deadline (`OpContext`), typed `Status`/`BackendCaps`, streaming reader/writer, and atomic `Commit`. See [STORAGE_BACKEND.html](./bsafe/STORAGE_BACKEND.html). Naming: `StorageBackend`/`LocalStorageBackend` fill the `IRepoStorage`/`FilesystemRepoStorage` roles named in this plan. Call-site migration (`PackStore`, `IndexReader`, `AtomicManifest`, `RepoLock`, atomic helpers) is the remaining Phase 1 work.

**Work**

- Introduce `IRepoStorage` (or equivalent) in a small module owned by the repo layer.
- Refactor `PackStore`, `IndexReader`, `AtomicManifest`, `RepoLock`, manifest resolution, and atomic helpers to use the interface with **`FilesystemRepoStorage`** only.
- Keep **public CLI and IPC** still accepting the same path strings; internally resolve to `filesystem` descriptor.

**Exit criteria**

- Full test suite (existing + new) passes with **no cloud code**.
- No measurable regression on local and UNC backup/restore (benchmark optional but recommended on large packs).

---

### Phase 2: Typed locations in persistence + CLI/GUI (still filesystem only)

**Work**

- Persist descriptor v1; **filesystem** and **smb** kinds map to existing path + UNC credentials.
- GUI: Location editor can show **Type** (Local / Network) and keep path UX; store descriptor under the hood.
- CLI: `list-destinations` / `add-destination` accept either legacy flags or `--descriptor-json` (document one canonical approach).

**Exit criteria**

- Round-trip: add location in GUI, run backup from CLI using `--destination`, service plan-run unchanged.
- Migration tool or automatic upgrade reads old registry values into descriptor v1.

---

### Phase 3: First cloud backend (S3-compatible)

**Rationale:** Forces multipart uploads, listing, credentials, endpoints, TLS, and retry policy without OAuth.

**Work**

- `S3RepoStorage` implementing `IRepoStorage` (AWS SDK or hand-rolled SigV4, team choice; prefer one dependency boundary).
- Descriptor fields: bucket, prefix, region, optional custom endpoint (MinIO, etc.).
- Vault: access key + secret (or session token fields).
- **Test connection:** list + put + get + delete test object under prefix.
- Document **consistency model** (how atomic commit is visible to readers).

**Exit criteria**

- Backup and restore round-trip against AWS or MinIO in CI or documented manual harness.
- PE: either **supported with access keys** or explicitly **unsupported** with UI messaging (pick one in Phase 0 matrix).

---

### Phase 4: Microsoft Graph (OneDrive personal, OneDrive for Business, SharePoint libraries)

**Work**

- OAuth app registration, consent, token storage, refresh.
- Resolve `root` from user-friendly inputs (folder URL or browse helper in GUI).
- `GraphRepoStorage` with Graph drive item APIs (large file upload sessions).
- Agent: headless refresh; GUI: interactive sign-in.

**Exit criteria**

- Backup/restore for at least one Graph scenario (e.g. personal OneDrive folder).
- Clear documentation for SharePoint permissions and admin consent if required.

---

### Phase 5: Google Drive, Dropbox, Box

**Work**

- Shared **OAuth pipeline** (authorize URL, callback or device code, token storage).
- Per-provider `IRepoStorage` or shared internal “REST document store” with provider adapters.
- Rate limit and pagination handling unified.

**Exit criteria**

- One provider fully done in production quality; second provider proves the adapter pattern (can be smaller milestone per release).

---

### Phase 6: Azure Blob Storage

**Work**

- Distinct from S3: SAS tokens, account keys, managed identity (future), different SDK.
- `AzureBlobRepoStorage` with same commit/lock story as S3.

**Exit criteria**

- Round-trip backup/restore to a container + prefix; test connection in UI/CLI.

---

### Phase 7: WebDAV / FTPS / SFTP / FTP

**Work**

- **SFTP** first (SSH keys + password; host key trust store).
- **FTPS** explicit (AUTH TLS, PROT P).
- **FTP** plain only if unavoidable, default off or heavily warned.
- **WebDAV:** many “cloud” stacks expose WebDAV; good catch-all.
- Implement **staging + commit** where the server lacks atomic rename.

**Exit criteria**

- Interop tests against at least one public docker image or CI service per protocol.
- Document which operations are best-effort vs strict.

---

### Phase 8: HTTP(S) read-only restore (optional but PE-friendly)

**Work**

- Immutable layout or versioned manifest URLs (product-defined).
- Read-only `IRepoStorage` for restore and verify only.
- Useful for static hosting or CDN-based disaster copies.

**Exit criteria**

- Restore from HTTP in WinPE with documented URL shape and auth (if any).

---

## 5. Cross-cutting work (throughout)

| Area | Tasks |
|------|--------|
| **Errors** | Map provider errors to actionable messages (auth, quota, clock skew, TLS). |
| **Retries** | Exponential backoff, idempotent uploads, resume checkpoints where applicable. |
| **Telemetry** | Optional aggregate metrics (no secrets): provider kind, latency buckets, failure class. |
| **Security review** | OAuth redirect URIs, token scope minimization, PE token exposure. |
| **Docs** | User: which tiers work in PE; admin: firewall and identity setup. |

---

## 6. WinPE capability matrix (set in Phase 0, implement per phase)

Fill this table during design lock; avoid surprise omissions in recovery UI.

| Provider | Full Windows + service | WinPE recovery | Notes |
|----------|-------------------------|----------------|-------|
| Local / removable | Yes | Yes | Today. |
| SMB / UNC | Yes | Yes (drivers + creds) | Today. |
| S3 (access key) | Yes | **Target: Yes** if deps fit ISO | No browser. |
| Azure (SAS / key) | Yes | **Target: Yes** if deps fit | |
| Graph / OAuth clouds | Yes | **Usually No** unless device code + cached refresh | Prefer staging or key-based fallback. |
| SFTP | Yes | Possible with lean client | |
| WebDAV | Yes | Possible | |
| HTTP read restore | Yes | **Target: Yes** | Good PE story. |

---

## 7. Testing strategy

1. **Contract tests** for `IRepoStorage` (fake in-memory implementation).
2. **Integration tests** per provider behind feature flags or env-gated CI jobs (secrets in CI vault).
3. **Chaos tests** for mid-upload failure and resume.
4. **PE smoke:** boot ISO, restore from SMB + one cloud target from the matrix.

---

## 8. Risks and mitigations

| Risk | Mitigation |
|------|------------|
| Refactor duration | Phase 1 stays behavior-identical; ship filesystem-only descriptors (Phase 2) before any cloud. |
| OAuth in PE | Product guidance + capability flags; never block restore on unsupported providers without a clear alternative. |
| Consistency bugs on cloud | Formal “commit” semantics per backend; integration tests for concurrent read during write. |
| ISO size / dependencies | Optional pluggable PE payloads; minimal HTTP + SMB first in PE. |
| Support burden | Provider health checks and structured error codes in logs. |

---

## 9. Suggested ownership and sequencing

- **Core team:** Phases 0 to 2 (`IRepoStorage`, migration, IPC).
- **Platform team:** Phases 3, 4, 6 (object stores and Graph).
- **Integrations:** Phase 5 and 7 (OAuth family and protocols).
- **UX:** Location wizard, test connection, PE warnings (parallel from Phase 2 onward).

---

## 10. Definition of done (program level)

- User can add a location for **each committed kind** in the matrix, test it, and run plans against it.
- CLI parity for add/list/test/remove credentials.
- Recovery UI shows **compatibility** for the active media build.
- Documentation states **PE vs full OS** honestly.
- No regression for existing path-based destinations after migration.

This plan should be updated when Phase 0 inventory changes the minimal `IRepoStorage` surface or the PE matrix.
