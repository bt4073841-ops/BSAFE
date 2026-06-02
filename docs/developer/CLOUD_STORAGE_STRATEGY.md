# Cloud storage destinations: strategy and repo isolation

**Status:** Deferred. Documented for future work. No implementation started in the main BSAFE repo.

**Related docs:**

- [LOCATION_STORAGE_PLAN.md](./LOCATION_STORAGE_PLAN.md) — technical phases (`IRepoStorage`, backends, WinPE matrix, testing).
- [CREDENTIALS_AND_PASSWORDS.html](./CREDENTIALS_AND_PASSWORDS.html) — vault patterns for destination and OAuth secrets.
- [design/ONEDRIVE_BACKUP_DESIGN.html](./design/ONEDRIVE_BACKUP_DESIGN.html) — **different feature**: cloud folders as a *backup source* (file-change monitoring). This doc covers cloud as a *backup destination* (where repos live).

---

## 1. Problem and goal

Today BSAFE destinations are **name + path** only (local disk or UNC). All repo I/O assumes a real filesystem (`bsafe_repo.cpp`, `PackStore`, `RepoLock`, atomic manifest writes). Users and MSPs increasingly want:

1. **Cloud destinations** — backup repositories on S3-compatible object storage, Azure Blob, SFTP, WebDAV, and (later) OAuth document stores (OneDrive, Google Drive, etc.).
2. **Optional curated storage** — a "BSAFE Cloud" or partner-backed tier with discounted backup storage, provisioned through Manager rather than hand-entered bucket credentials.

The engine must keep the same semantics on every backend: atomic publish, advisory locks, range reads on large packs, resumable uploads, honest recovery-media support.

---

## 2. Why defer and isolate from main BSAFE

Cloud locations require a **repo-layer refactor** that touches the data plane across backup, restore, verify, plan-run, and recovery. The main BSAFE line still has high-priority stability and UX work (service orchestration, MVVM UI, IPC schema, auth FSM, SQLite state, etc.; see `docs/BENDOC`).

**Principle:** Do not interleave half-finished cloud storage work with ongoing fixes on the shipping product.

| Risk if done in main without isolation | Mitigation |
|----------------------------------------|------------|
| Regressions on local/UNC backup paths | Prove abstraction in a separate repo first; integrate via explicit gates |
| Long-lived feature branch conflicts | Separate repo or submodule, not a full fork of BSAFE |
| Premature UI/IPC changes | Main stays path-only until storage library API is stable |
| Support burden before backends are production-ready | Ship cloud kinds only after round-trip CI against MinIO/partner sandboxes |

---

## 3. Recommended approach: separate `BSAFE.Storage` repo (library, not fork)

Create a **new repository** for the storage abstraction and backends. Do **not** fork the entire BSAFE tree.

### 3.1 What stays in main BSAFE

- All current bug fixes, service refactor, UI/MVVM, IPC, Manager, licensing.
- Path-only destinations unchanged until integration gates pass.
- Thin integration PRs when ready: link `bsafe_storage` library, wire `FilesystemRepoStorage` behind existing code paths, then enable cloud kinds.

### 3.2 What lives in `BSAFE.Storage`

```
BSAFE.Storage/                    (new repo, own CI)
  include/bsafe_storage/
    irepo_storage.h
    location_descriptor.h
  src/
    filesystem_repo_storage.cpp
    s3_repo_storage.cpp
    location_descriptor.cpp
    ...
  tests/
    contract/                     # fake in-memory backend
    integration/minio/            # docker-compose MinIO
  tools/
    storage_smoke/                # prove repo layout on object storage without full bsafe.exe
```

**Consumption in main:** git submodule, vcpkg port, or published static library artifact. Main repo changes only at defined integration gates (section 5).

### 3.3 Alternatives considered

| Approach | When to use | Drawback |
|----------|-------------|----------|
| **Separate repo (recommended)** | Parallel stability work + greenfield storage | Second remote to manage |
| Same repo, `bsafe_storage/` subfolder + own `.sln` | Want one remote, minimal cross-contamination | Same repo psychologically; easier accidental coupling |
| Git worktree on long-lived branch | Solo dev, same remote | Branch still drifts; weaker CI separation |
| **Full fork of BSAFE** | — | **Avoid.** Two diverging codebases; every BENDOC fix duplicated |

---

## 4. Integration gates (main repo touches cloud only here)

Work in `BSAFE.Storage` until each gate is satisfied. Main BSAFE merges one gate at a time.

| Gate | Where | Scope | Exit criteria |
|------|-------|-------|---------------|
| **0** | `BSAFE.Storage` only | `IRepoStorage` + in-memory fake + filesystem backend | Contract tests pass |
| **1** | `BSAFE.Storage` only | S3-compatible backend | Round-trip against MinIO: repo layout, packs, atomic manifest, lock, list prefix, restore read path |
| **2** | Main BSAFE | Add dependency; `FilesystemRepoStorage` delegates to today's `bsafe_repo` paths | **Zero behavior change** for local/UNC; full existing test suite green |
| **3** | Main BSAFE | Typed location descriptors (filesystem + SMB only) in registry, CLI, GUI | Migration from `StoredDestination`; no cloud kinds exposed yet |
| **4** | Main BSAFE | Enable S3 (and partner endpoint) location kind | User can add, test, and run plans against S3; documented PE support |
| **5+** | Split | Graph, Azure Blob, SFTP/WebDAV, OAuth family | Per [LOCATION_STORAGE_PLAN.md](./LOCATION_STORAGE_PLAN.md) phases 4–8 |

**Spike tool (Gate 0–1):** A narrow CLI in `BSAFE.Storage` that takes a location descriptor JSON + credentials and exercises `init-repo`, `put-object`, `get-object`, `list-prefix`, `commit-manifest`, `acquire-lock` against real BSAFE repo layout (`bsafe.bst`, packs, index, `latest` pointer). This de-risks object-store consistency **without** touching `cmd_backup` or the service scheduler.

---

## 5. Product models: BYOB vs curated partner storage

Two motions; same engine backend after Gate 4.

### 5.1 Bring your own bucket (BYOB)

User chooses provider, enters bucket + keys (or OAuth for document stores). BSAFE is transport only.

- **Pros:** No vendor lock-in, no billing liability, fastest to ship after Gate 4.
- **Cons:** No margin, harder UX, credential/config support burden on customer.

### 5.2 Curated / partner storage ("BSAFE Cloud")

Manager (or a small provisioning service) issues a pre-filled location descriptor and stores keys in the agent vault.

- **Pros:** One-click setup, predictable pricing, possible revenue share, tuned defaults (region, lifecycle, encryption).
- **Cons:** Reseller responsibilities: billing, compliance, support escalations, data residency.

**Recommended sequencing:** Ship BYOB S3 first (Gate 4). Add curated tier as descriptor templates + Manager provisioning API on top of the same `S3RepoStorage` — not a separate engine path.

### 5.3 Example provisioned descriptor

```json
{
  "schema_version": 1,
  "kind": "s3",
  "display_name": "BSAFE Cloud - Acme Corp",
  "root": {
    "bucket": "bsafe-prod",
    "prefix": "tenants/acme-uuid/"
  },
  "options": {
    "endpoint": "https://s3.us-east-1.wasabisys.com",
    "region": "us-east-1"
  },
  "credential_key": "location:acme-uuid:s3_keys"
}
```

Manager responsibilities (later): tenant provisioning, key rotation, usage metering, license entitlements (e.g. "includes 500 GB cloud storage"). Agent behavior identical to BYOB S3.

---

## 6. Provider evaluation (discounted backup storage)

Target **one S3-compatible partner first** for both BYOB documentation and curated tier. Additional partners become endpoint + billing templates, not new engine code.

| Provider | Backup ISV fit | Partnership | Notes |
|----------|----------------|-------------|-------|
| **Wasabi** | Strong | Wasabi Partner Network | Hot storage, no egress fees; common backup ISV default |
| **Backblaze B2** | Strong | B2 Cloud Storage Partners | S3-compatible API, explicit partner program |
| **Cloudflare R2** | Good | Partner / Workers ecosystem | S3 API, no egress to internet |
| **AWS S3** | Ubiquitous | Volume discounts at scale | Egress cost hurts restore-heavy workloads |
| **Azure Blob** | Enterprise | Existing M365/Azure accounts | Separate SDK (Phase 6 in location plan) |

**Questions for first partner conversations:**

1. ISV / reseller program terms (margin, minimum commit, white-label buckets).
2. Object lock / immutability (ransomware-resilient backups).
3. Egress policy (restore-heavy economics).
4. Compliance (SOC 2, HIPAA BAA if needed).
5. Regional residency (EU, UK, AU).
6. Rate limits and multipart thresholds (tune upload chunk sizes).

OAuth document stores (OneDrive, Google Drive) are **destinations** in the location plan but a poor fit for discounted bulk backup storage; prioritize object storage for the partner tier.

---

## 7. WinPE and recovery media

Set expectations early (see [LOCATION_STORAGE_PLAN.md](./LOCATION_STORAGE_PLAN.md) section 6).

| Provider class | Full Windows + service | WinPE / recovery |
|----------------|------------------------|------------------|
| Local / SMB | Yes (today) | Yes (today) |
| S3 (access keys) | Yes | Target: yes if deps fit ISO |
| Azure (SAS / key) | Yes | Target: yes if deps fit |
| Graph / OAuth clouds | Yes | Usually no (no browser in PE) |
| HTTP read-only restore | Yes | Strong PE story (Phase 8) |

Market curated cloud as **scheduled backup on full OS** first. For DR from cloud in recovery media, plan HTTP read-only restore or documented key-based S3 in PE — do not promise PE cloud restore until Gate 1 + PE matrix are decided.

---

## 8. Alignment with BENDOC / main-line priorities

Cloud integration will stress the same orchestration debt. Order main-line improvements before or in parallel with Gate 2–3, not after Gate 4:

| BENDOC item | Relevance to cloud |
|-------------|-------------------|
| MVVM UI (#2) | Location wizard: type picker, OAuth, endpoint fields, test connection |
| SQLite state (#3) | Location descriptors + OAuth refresh metadata |
| JSON-RPC IPC (#4) | `list_destinations` / `test_destination` return structured descriptors |
| Auth FSM (#5) | Unrelated to storage; keep main focus here first |
| Crypto module (#7) | Vault keys for S3/OAuth; never log secrets |
| Integration tests (#10) | "Backup to MinIO, restore in CI" as contract gate |

---

## 9. What not to do

1. **Full fork of BSAFE** for cloud work — two codebases drift forever.
2. **Start Phase 1 repo refactor in main** before `BSAFE.Storage` has a working S3 proof (Gate 1).
3. **Stuff cloud URLs into the path text box** without `kind` and structured fields.
4. **Ship OAuth cloud destinations** before shared OAuth pipeline and token refresh in the service are designed.
5. **Promise WinPE cloud restore** without PE matrix sign-off.

---

## 10. Current codebase baseline (when work starts)

- `StoredDestination`: `{ name, path }` in `bsafe/src/bsafe_recovery.h`; registry `HKLM\SOFTWARE\bsafe\Destinations\<Name>`.
- Repo I/O: `bsafe/src/bsafe_repo.h`, `bsafe_repo.cpp` — all `fs::path` / Win32.
- GUI: `bsafe_ui/MainWindow.Destinations.cs` — path + UNC credentials; `test_destination` IPC runs in service account.
- **No `IRepoStorage` or location descriptor types exist yet.**

---

## 11. Checklist when ready to start

### Business track (can run in parallel anytime)

- [ ] Shortlist two S3-compatible partners (e.g. Wasabi + Backblaze B2).
- [ ] Request ISV decks, sandbox API keys, object-lock and egress terms.
- [ ] Decide v1 product: BYOB only, or bundled "BSAFE Cloud" tier ( affects Manager scope).

### Engineering track (`BSAFE.Storage` repo)

- [ ] Create `BSAFE.Storage` repository with README linking this doc and [LOCATION_STORAGE_PLAN.md](./LOCATION_STORAGE_PLAN.md).
- [ ] Phase 0 inventory: enumerate every data-plane `fs::path` / `repoRoot` call site (see location plan).
- [ ] Define location descriptor schema v1 and credential vault key naming (`BSAFE:Location:<id>:s3_keys`, etc.).
- [ ] Implement Gate 0 contract tests + MinIO docker-compose for Gate 1.
- [ ] Build `storage_smoke` tool; prove atomic commit semantics on object storage.

### Main BSAFE (only after Gate 1)

- [ ] Gate 2 PR: submodule/library link, filesystem adapter, no user-visible change.
- [ ] Gate 3 PR: typed descriptors for local/SMB; migration from legacy registry.
- [ ] Gate 4 PR: S3 location kind in UI/CLI/service; update user docs and PE matrix.

---

## 12. Document history

| Date | Note |
|------|------|
| 2026-06-02 | Initial strategy doc: repo isolation, integration gates, partner model, deferred status. |
