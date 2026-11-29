# Plan: Explorer self-service recover (shell menu)

Status: **Phase 1 landed** (probe). **Phase 2 file list/get landed** (Flashback UI + `recover_self_list` / `recover_self_get` / job status/cancel). Folder browse/extract still later.  
Audience: engineers implementing Explorer context-menu recover for multi-user endpoints.

**Related:**

- [SERVICE_ARCHITECTURE.md](./SERVICE_ARCHITECTURE.md) (IPC composition, pipe trust)
- [protocol/IPC_LOCAL_PROTOCOL.html](./protocol/IPC_LOCAL_PROTOCOL.html) (local verbs)
- [CREDENTIALS_AND_PASSWORDS.html](./CREDENTIALS_AND_PASSWORDS.html) (repo unlock / vault)
- [bsafe/MOUNT_WINFSP_DESIGN.html](./bsafe/MOUNT_WINFSP_DESIGN.html) (mount removed; extract-only is intentional)
- [bsafe/REPO_SNAPSHOT_AND_SIZE_REPORTING.html](./bsafe/REPO_SNAPSHOT_AND_SIZE_REPORTING.html) (list / ENTRY formats)
- [SECURITY_THREAT_MODEL.md](../SECURITY_THREAT_MODEL.md) (T3: local low-priv user)
- User recover UX today: Agent GUI + Manager remote recover (admin/operator), not Explorer

---

## Product name: BSAFE Flashback

Shipped Explorer add-on product name is **BSAFE Flashback**.
Installer: `bsafe_flashback_installer` → `bsafe_flashback.msi`
(`artifacts/installers/bsafe_flashback/<Config>/en-us/` or flat Release).
Installs to `C:\Program Files\BSAFE Flashback\`, registers static shell verbs
**BSAFE Flashback** on files and folders, enables
`SelfServiceRecoverEnabled`, and launches `bsafe_flashback.exe`.

Requires a BSAFE Agent whose service includes `recover_self_*` (Phase 1+).

---

## 1. Goals

1. **Right-click recover:** A signed Explorer surface (“BSAFE → Previous versions…”) on files and folders lets an interactive user list snapshots that contain that path and extract a chosen revision.
2. **Live permission gate:** Self-service is allowed only when the caller’s Windows token can **write** the live target (or create in the parent if the object is gone). Historical ACLs inside the snapshot are not a second policy DB for v1.
3. **Many users at once:** Concurrent recovers on one agent are supported as **bounded readers**; backup/GC keep exclusive writer semantics (`RepoLock` / `BackupSlot`).
4. **Secrets stay in the service:** Shell code never sees repo passwords, pack bytes, or agent tokens. Repo unlock remains LocalSystem + vault / escrow.
5. **Reuse engine primitives:** Snapshot addressing and extract use existing `list` / `browse` / `get` semantics (`ResolveManifestPath`, catalog, `ExtractFileByPath`). No WinFsp remount for v1.
6. **Admin path unchanged:** Elevated Agent GUI and Manager remote recover remain full-catalog operator tools.

## 2. Non-goals (v1)

- Drive-letter or ProjFS mount of a snapshot.
- Browser download of recovered bytes through Manager (Manager continues to extract **on the agent**).
- Per-file ACL reconstruction from the snapshot (optional later; live write remains the gate).
- Recovering paths the caller cannot write live (even if they appear in an older backup under looser ACLs).
- Cross-machine recover from another agent’s repo via the shell menu.

---

## 3. Current baseline

| Area | Today |
|------|--------|
| File extract | `bsafe.exe get` → `VirtualVolume` + NTFS extract by path |
| Catalog browse | `bsafe.exe browse` / IPC `browse_manifest` |
| Snapshot pick | `list` + `--at` / `--latest` / `--manifest` via `ResolveManifestPath` |
| Orchestration | `bsafe_service` spawns CLI/Core; Agent UI / Manager use elevated or operator IPC |
| Locking | Writers (`backup`, `gc`, `repack`, disk-backup) take `RepoLock`; `get` / `browse` / `restore` do **not** |
| Local IPC trust | Pipe historically Admin/SYSTEM-oriented; impersonation + group checks for privileged verbs |
| Shell / Explorer | **None** (no `IContextMenu` / sparse package today) |
| Path policy | `browse_filesystem` uses HKLM browse roots + canonicalize; not end-user self-service recover |

**Implication:** The missing pieces are (1) a thin Explorer host, (2) **self-service IPC verbs** that impersonate and AccessCheck, (3) a recover worker pool that shares the repo as readers, and (4) audited extract-as-user writes.

---

## 4. Target architecture

```text
Explorer.exe
  └─ bsafe_shell.dll (IContextMenu / IExplorerCommand)     [no secrets]
        │  optional: launches bsafe_recover_ui.exe picker
        ▼
   Named pipe  \\.\pipe\BSAFE.LocalControl  (or dedicated recover pipe)
        │  Authenticated Users may call SELF-SERVICE verbs only
        ▼
bsafe_service.exe (LocalSystem)
  ├─ ImpersonateNamedPipeClient
  ├─ Path canonicalize + Junction/symlink safety
  ├─ AccessCheck(write / create-child) under caller token
  ├─ Map live path → volume identity → in-snapshot NTFS path
  ├─ RecoverJobQueue (bounded parallel get/browse)
  │     └─ BsafeCore::RunBsafe* / in-proc engine helpers
  │           └─ repo packs (unlocked by service identity)
  └─ Create destination under impersonation (caller owns ACL)
        │
        ▼  (unchanged)
Admin IPC / Manager WS → full recover (operator trust model)
```

### 4.1 Trust zones

| Zone | Process | Privileges | May hold |
|------|---------|------------|----------|
| Z0 Shell | `bsafe_shell.dll` in Explorer | User | Live path only; UI strings |
| Z1 Picker (optional) | `bsafe_recover_ui.exe` | User | Same as shell; must be Authenticode-matched to install |
| Z2 Service | `bsafe_service.exe` | SYSTEM | Repo unlock, vault, job queue |
| Z3 Engine | `bsafe.exe` child or in-proc | SYSTEM (spawned by service) | Pack I/O; no UI |

Z0/Z1 never open `repo/packs` directly.

### 4.2 Permission rule (authoritative)

After successful pipe authentication as an interactive user:

1. Canonicalize requested `live_path` and optional `dest_path` (default: same as live, or parent + original name if deleted).
2. Under **impersonated** token, `AccessCheck` / `CreateFile` probe:
   - **Existing file:** require write/modify on the file **and** write on parent if replace-in-place is requested.
   - **Missing file:** require `FILE_ADD_FILE` (create) on the parent directory.
   - **Folder recover:** require write (add file/subdir) on the destination directory.
3. Fail closed on AccessCheck failure: do not list snapshots, do not extract.
4. Read-only live access is **not** enough for self-service recover.
5. Operators using elevated Agent / Manager verbs bypass this gate under the existing admin/operator model (separate verb class).

Live Windows policy wins over snapshot-era ACLs: if rights were tightened after backup, recover is denied now; if loosened, recover is allowed now.

### 4.3 Path → snapshot mapping

1. Resolve volume for `live_path` (volume GUID / serial / plan coverage).
2. Select manifests for that volume from destinations attached to the agent (plan locations already known to the service).
3. Map `live_path` to in-volume NTFS path (strip drive letter / mount point; normalize separators).
4. For each candidate snapshot (newest first, capped): `browse` or catalog probe whether the path exists (optional existence filter so the menu is not noise).
5. User picks snapshot id (concrete `.bsm` basename or equivalent). **Pin the manifest name** for the rest of the session; never re-resolve `--latest` mid-extract.
6. `get` (file) or bounded recursive extract / zip (folder) into `dest_path`.

If multiple repos/plans cover the volume, prefer the plan that last backed up that volume; allow UI disambiguation only when needed.

### 4.4 Concurrency model

| Actor | Lock | Behavior |
|-------|------|----------|
| Backup / GC / repack | Exclusive `RepoLock` + service `BackupSlot` | Writers win |
| Self-service list/browse/get | No `RepoLock` | Concurrent readers |
| Recover job queue | Soft cap | e.g. global N jobs (default 2–4), per-user M (default 1–2) |
| Writer active | — | New recover jobs return `error.repo.busy` (retryable); do not fight the lock |

Additional rules:

- Prefer **one service-owned worker pool** over unbounded `bsafe.exe` forks per menu click.
- Short TTL cache for snapshot lists and directory listing keyed by `(repo, manifest, dir)`.
- Invalidate cache when a backup completes (existing heartbeat / plan-run signals).
- Folder extracts: max file count / byte budget / depth; overflow → explicit error (no silent partial “success”).

### 4.5 Write-back ownership

Destination create/overwrite must run while impersonating the caller (or create as SYSTEM then immediately `SetNamedSecurityInfo` / inheritance so the caller’s token is owner and gets modify). Prefer impersonated create. Temp files under `%TEMP%` as SYSTEM then copy as user are discouraged (leftover SYSTEM blobs).

---

## 5. Scaffolding (components to add)

Scaffold in this order so each layer is testable without Explorer.

### 5.1 New / extended modules

| Component | Location (proposed) | Responsibility |
|-----------|---------------------|----------------|
| `RecoverAuthz` | `bsafe_service/src/recover_authz.h/.cpp` | Impersonation helpers, canonicalize, AccessCheck write/create |
| `RecoverPathMap` | `bsafe_service/src/recover_path_map.h/.cpp` | Live path → volume → NTFS path; plan/repo selection |
| `RecoverJobQueue` | `bsafe_service/src/recover_job_queue.h/.cpp` | Bounded queue, busy vs writer, cancel, progress |
| Self-service IPC verbs | Dispatcher in `service_main` / `ipc_*` | Verb allowlist separate from admin verbs |
| Audit events | Existing service audit / event log path | who, path, snapshot, dest, result |
| `bsafe_shell` | New project `bsafe_shell/` (ATL/`IContextMenu` or sparse package) | Context menu; pipe client; optional out-of-proc picker |
| `bsafe_recover_ui` (optional v1.1) | `bsafe_recover_ui/` WinUI/WPF dialog | Snapshot list + dest picker (keeps Explorer DLL tiny) |
| Installer | WiX / existing MSI | Register shell extension; deploy signed DLL; feature flag |
| Policy | HKLM `SOFTWARE\bsafe\Config` | Enable/disable self-service; caps; allowed volume roots |

### 5.2 IPC verb class: self-service

New verbs (names indicative; wire into [IPC_LOCAL_PROTOCOL.html](./protocol/IPC_LOCAL_PROTOCOL.html) when implemented):

| Verb | Purpose | AuthZ |
|------|---------|--------|
| `recover_self_probe` | Can this user recover this path? (menu visibility / enable) | Impersonate + AccessCheck only |
| `recover_self_list` | Snapshots / times that contain path | AccessCheck then list/browse |
| `recover_self_browse` | Directory children at pinned snapshot | AccessCheck on live folder |
| `recover_self_get` | Extract file/folder to dest | AccessCheck on dest/parent; enqueue job |
| `recover_self_job_status` | Poll job id | Caller must own job (SID match) |
| `recover_self_job_cancel` | Cancel own job | SID match |

**Pipe DACL / trust split (required design change):**

- **Admin verbs** (settings, run_cli, full browse_repo, remote glue): Administrators + SYSTEM (current hardening).
- **Self-service verbs:** Authenticated Users (or Interactive) may connect **only** for the verbs above; service still impersonates and AccessChecks every path.

Do not reopen `run_cli` / arbitrary `get` to low-priv callers. Self-service is a **narrow allowlist** with mandatory AuthZ.

Error codes (sketch):

| Code | Meaning |
|------|---------|
| `error.recover.access_denied` | AccessCheck failed |
| `error.recover.path_invalid` | Canonicalize / reparse / not local |
| `error.recover.not_in_backup` | No covered plan/volume or path absent in all listed snaps |
| `error.repo.busy` | Writer holds lock / backup slot |
| `error.recover.quota` | Per-user or global job cap |
| `error.recover.too_large` | Folder budget exceeded |

### 5.3 Shell extension shape

**Recommended v1:** sparse context menu entry → launch `bsafe_recover_ui.exe --path <canonical>` (out-of-proc). DLL only builds the verb and starts the picker. Avoids heavy UI and long work inside `Explorer.exe`.

**Alternative:** in-proc submenu that calls `recover_self_list` synchronously with a short timeout; still push extract to the service queue.

Signing: Authenticode on DLL and picker; installer registers only under Program Files. Service may optionally require client image path under Program Files for self-service (defense in depth), in addition to impersonation.

### 5.4 Feature flags / policy (HKLM)

| Value | Default | Purpose |
|-------|---------|---------|
| `SelfServiceRecoverEnabled` | `0` until GA | Master switch |
| `SelfServiceRecoverMaxJobs` | `4` | Global concurrent extracts |
| `SelfServiceRecoverMaxJobsPerUser` | `2` | Per-user cap |
| `SelfServiceRecoverMaxFolderBytes` | product default | Folder budget |
| `SelfServiceRecoverRequireInteractive` | `1` | Reject non-interactive tokens |

---

## 6. Implementation phases

### Phase 0 — Spec freeze (docs only)

- This plan committed.
- Threat-model note: T3 may use self-service verbs, gated by live write AccessCheck (update SECURITY_THREAT_MODEL when Phase 2 lands).
- IPC dictionary stubs marked “planned” when verb table is copied into IPC_LOCAL_PROTOCOL.

### Phase 1 — AuthZ + path map + probe IPC (**landed**)

- `RecoverAuthz` / `RecoverPathMap` / `RecoverJobQueue` / `RecoverPolicy` in `bsafe_service/src/`.
- Unit tests: ACL allow/deny, path map, job caps.
- Local IPC `recover_self_probe` behind `SelfServiceRecoverEnabled` (default `0`); Admin/SYSTEM trust gate unchanged.
- Docs: `CONFIG_REFERENCE.md`, `IPC_LOCAL_PROTOCOL.html`, `SERVICE_ARCHITECTURE.md`.

**Exit:** AccessCheck correctly allows writer and denies reader-only; junctions cannot escape via UNC; probe maps volume + NTFS path.

### Phase 2 — Self-service IPC + job queue (**file get landed**)

- Exact-verb allowlist for Flashback non-Admin skip.
- `recover_repo_select`: destinations + `ListSnapshots` + volume/path filter via browse.
- Queue workers for `recover_self_get` (`RunBsafe get` + impersonated dest write).
- Busy interaction with `BackupSlot`.
- Flashback WPF: list + Restore / Save as.

**Exit:** scripted multi-user concurrent `recover_self_get` against a test repo; backup mid-flight returns busy; extracts owned by the correct users. Folder recover still deferred.

### Phase 3 — Picker UI

- `bsafe_recover_ui` (or Agent UI hosted dialog) consuming self-service verbs only.
- Snapshot list, dest picker, progress, clear busy/denied errors.

**Exit:** manual QA with two Windows users on one agent.

### Phase 4 — Shell registration

- `bsafe_shell` project + MSI feature “Explorer previous versions”.
- Menu: probe → enable/disable; launch picker.
- Crash isolation: DLL does no pack I/O.

**Exit:** right-click file/folder on supported volume recovers a known snapshot without elevation.

### Phase 5 — Hardening / GA

- Rate limits, telemetry (counts only), fuzz paths, pentest checklist item.
- Docs for admins (enable flag, caps).
- Optional: folder-as-zip; optional Manager “user requested recover” notify (out of scope unless product asks).

---

## 7. Security checklist (design)

- [ ] Self-service verbs never unlock a path that fails AccessCheck.
- [ ] Admin `run_cli get` remains Admin-only.
- [ ] Impersonation always reverted (`RevertToSelf`) on all exits.
- [ ] Canonicalize before AccessCheck; reject remote/UNC surprise paths unless product explicitly supports them with share auth.
- [ ] Audit every allow and deny.
- [ ] Shell binary path and Authenticode validated if defense-in-depth path check is enabled.
- [ ] Repo password never passed through IPC request body for self-service (service vault only).
- [ ] Job status visible only to owning SID (and Administrators).
- [ ] Overwrite requires explicit UI confirm + write AccessCheck on existing dest.

---

## 8. Testing plan (scaffolding)

| Layer | Tests |
|-------|--------|
| AuthZ | ACL matrix: owner write, read-only, delete-only parent, denied parent, Admin bypass (separate verb) |
| Path map | Mount points, subst, junction to other volume, deleted file + writable parent |
| Queue | N parallel gets; per-user cap; cancel; busy during backup |
| IPC | Low-priv client can call `recover_self_*` only; cannot call `run_cli` |
| Shell | Menu disabled when probe denies; enabled when allows |
| Crypto | Encrypted repo: unlock via service vault; user never prompted for repo password in shell flow |

---

## 9. Open decisions

1. **Out-of-proc picker vs in-proc submenu** for v1 (recommend out-of-proc).
2. **Folder recover format:** recursive files vs zip vs WIM (recommend zip with budget for v1).
3. **Multi-destination ambiguity:** auto-pick last successful plan vs always ask.
4. **UNC live paths:** support in v1 or local volumes only (recommend local + already-mapped drives with AccessCheck; full UNC later).
5. **Whether `recover_self_probe` failures hide the menu entirely** vs show disabled “No permission / not backed up”.

---

## 10. Scaffolding checklist (first PR after this doc)

When implementation starts, preferred first code PR (Phase 1):

1. Create empty/stub files: `recover_authz.h/.cpp`, `recover_path_map.h/.cpp`, `recover_job_queue.h/.cpp` wired into `bsafe_service` vcxproj but behind `#if` or registry flag default off.
2. Add gtest (or existing test harness) targets for AuthZ ACL matrix.
3. Document planned verbs in `IPC_LOCAL_PROTOCOL.html` as **Planned — self-service recover**.
4. Add HKLM value names to [CONFIG_REFERENCE.md](./CONFIG_REFERENCE.md).
5. Do **not** register a shell extension until Phase 4.

This document is the architecture source of truth until those PRs land.
