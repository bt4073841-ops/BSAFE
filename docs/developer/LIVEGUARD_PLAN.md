# Plan: BSAFE LiveGuard (open-file rapid local copies)

Status: **Phase 2.5 implemented** (store + engine + RDCW watcher + LiveGuard UI MSI + unit tests). Default off until LiveGuard MSI or `LiveGuardEnabled=1`.  
Product name: **LiveGuard** (crash / power-loss cushion for open files).
**Related:**

- [SERVICE_ARCHITECTURE.md](./SERVICE_ARCHITECTURE.md)
- [SHELL_SELF_SERVICE_RECOVER_PLAN.md](./SHELL_SELF_SERVICE_RECOVER_PLAN.md) (Flashback; different feature)
- [CONFIG_REFERENCE.md](./CONFIG_REFERENCE.md)
- [protocol/IPC_LOCAL_PROTOCOL.html](./protocol/IPC_LOCAL_PROTOCOL.html)
- User: [USER_LIVEGUARD.html](../user/USER_LIVEGUARD.html)
- Existing engine: VSS at plan-backup time already snapshots open files into the **repo**; LiveGuard does **not** replace that

---

## 1. Goals

1. While a user has an interesting file **open / dirty**, keep a small number of **local rapid copies** on disk so a crash or power cut is less likely to lose recent edits.
2. When the file is **closed** (and after a short cooldown), **delete** those rapid copies.
3. After close, the real file is protected only by **normal BSAFE plan backups** (VSS + packs). LiveGuard must not invent repo snapshots.
4. Opt-in, quota-bounded, per-user ACL isolation under `%ProgramData%\BSAFE\LiveGuard\`.
5. Never write LiveGuard payloads into the backup repository path.
6. On NTFS, keep previous saves in the live file's named streams `:BSAFE.LiveGuard[.N]`. `%ProgramData%\BSAFE\LiveGuard\` holds only `meta.json`, `scratch.bsb` (last seen live bytes), and optional `pending.bsb`.

## 2. Non-goals (v1)

- Continuous Data Protection into `.bsm` / packs.
- App plug-ins for Word / Visual Studio (v1 uses generic open/dirty heuristics).
- Guaranteeing every keystroke.
- Replacing Office AutoRecover / VS temps (we may *include* known temp patterns later).
- Cross-machine sync of LiveGuard copies.

## 3. Mental model

```text
  ┌─────────────────────────────────────────────────────────┐
  │  Durable history     →  BSAFE repo (plans, VSS, packs)  │
  │  Crash cushion       →  LiveGuard local staging only    │
  └─────────────────────────────────────────────────────────┘

  open/dirty ──► rapid copy N (local) ──► … ──► close ──► purge local
                                                          │
                                                          ▼
                                              next plan backup (normal)
```

Flashback recovers **repo** previous versions. LiveGuard recovers **local crash copies** of currently (or recently) open files. Keep the UX labels distinct.

## 4. Storage layout

```text
%ProgramData%\BSAFE\LiveGuard\
  <user-sid>\
    index.jsonl          # one JSON line per tracked live path (optional Phase 1.5)
    <path-hash>\
      meta.json          # canonical live path, mtimes, sizes, creation time, state
      v001.bsb           # rapid copy generation (BSAFE binary)
      v002.bsb
      ...
```

- ACL: LiveGuard root is SYSTEM + Administrators only; each SID folder adds that
  user SID (skipped when `store_root_override` is set for tests, or when the
  token is not a convertible SID).
- Volume backups always exclude `\ProgramData\BSAFE\LiveGuard\` so crash copies
  never enter the repo.
- `<path-hash>` = SHA-256 of normalized NT path (UTF-8), hex truncated to 32 chars is fine for uniqueness.
- The hash keys on **path**, so an entry has to prove it still belongs to the file
  living there. `meta.json` records `create_time_ft`; see *File identity* below.
- Generations: keep last `LiveGuardMaxVersions` (default 3); rotate FIFO.
- Hard exclude LiveGuard root from plan sources / catalog (document + optional path filter later).

### NTFS named stream (keep-N on the file)

After the second successful capture of a path, LiveGuard writes the **previous**
live bytes into named `$DATA` streams on the same NTFS file:

```text
<live-path>:BSAFE.LiveGuard
<live-path>:BSAFE.LiveGuard.2
...
```

That is not a second Explorer item. Explorer size usually ignores it; `dir /r` shows it.

| Capture | File `$DATA` | `:BSAFE.LiveGuard[.N]` | ProgramData |
|---------|--------------|------------------------|-------------|
| 1 (A)   | A            | (none)                 | scratch = A |
| 2 (B)   | B            | A                      | scratch = B |
| 3 (C)   | C            | B, A                   | scratch = C |

Keep-N is only those streams. `scratch.bsb` is the last seen live `$DATA`, used to fill slot 1 on the next capture. It is not a parallel history.

Word / Excel / many editors save via temp + `ReplaceFile` / rename. That
creates a new file and **drops** named streams unless they are copied onto the
incoming file first. The minifilter does that for `:BSAFE.LiveGuard*`. Copy to
FAT/exFAT, zip, email, or many cloud clients still strips ADS. Volumes without
`FILE_NAMED_STREAMS` skip the write (fail soft).

Set `LiveGuardAdsEnabled=0` to disable the streams.

### When each copy was saved

NTFS stores timestamps on the file record, not per stream. Every
`:BSAFE.LiveGuard[.N]` therefore reports the **live file's** write time, so the
streams cannot say when their own contents were saved and the Explorer restore
submenu showed the same clock reading on every entry. The save time of each copy
is recorded in `meta.json` as `ads_mtimes`, index 0 = slot 1, shifted alongside
the streams by `PromotePreviousToAds`. `bsafe_shell` reads that array to label
the menu; copies written before the field existed show "earlier save".

The same NTFS behaviour has a second consequence: writing a stream moves the
live file's write time to now. Unchecked, that rewrote the document's modified
date on every capture, and the watcher then read the change as a fresh user edit
and scheduled another capture, which wrote another stream. Each round promoted
content that was already in slot 1, storing one version twice and pushing a
genuinely older one off the end. `PromotePreviousToAds` now reads the live write
time up front and restores it once the shuffle is done, and `Capture` additionally
refuses to promote bytes whose recorded save time already sits in slot 1.

## 5. Lifecycle

| Event | Action |
|-------|--------|
| Track / interested path becomes live | Create entry; capture generation 1 if file readable (`liveguard_track` seeds `v001.bsb`) |
| Dirty / interval tick | If size ≤ max and mtime/USN changed, capture next generation |
| Still open | Refresh heartbeat in meta |
| Closed + cooldown | Purge entry directory |
| Quota exceeded | Drop oldest generations / oldest entries for that SID |
| Plan backup starts | Pause new captures briefly (optional Phase 2) |

**Open detection (phased):**

1. **Phase 1:** Explicit IPC `liveguard_track` / `liveguard_capture` / `liveguard_purge` (admin or policy) for tests + Agent UI “protect this path”.
2. **Phase 2:** Service worker tick over tracked paths (mtime/size + interval).
2.5. **Phase 2.5:** `ReadDirectoryChangesW` on parents of tracked files (IOCP) + 30s fallback sweep.
2.7. **Phase 2.7:** `bsafe_liveguard.sys` minifilter posts one save event per cleanup/flush/rename/overwrite of a watched path. RDCW remains the fallback when the driver is not loaded.
3. **Phase 3:** Office/VS tempfile heuristics; Flashback/Agent “LiveGuard copies” picker; optional USN / `LiveGuardRoots` recursive watch.

**File identity (why creation time):**

Entries are keyed by path, so delete `report.docx` and save an unrelated new
`report.docx` and the new file would inherit the old one's settings, history, and
restore points. Restoring would then overwrite it with a stranger's content.

The NTFS file id cannot be used to tell these apart: a normal Word/Excel save goes
through `ReplaceFile`, which changes the file id. Measured on Win11 26200:

| Event | File id | Creation time |
|-------|---------|---------------|
| Original | `003D…1453` | 07:38:12.419 |
| `ReplaceFile` save | `0021…E0F0` **changed** | 07:38:12.419 **kept** |
| Delete + recreate 20s later | `003E…1453` **changed** | 07:38:35.462 **fresh** |

So `meta.json.create_time_ft` is the discriminator, via
`LiveGuardIsDifferentFile()` (2s tolerance for FAT granularity; only a *newer*
time counts, since copying and recreating both stamp the current time). When it
fires, `Capture` purges the entry plus `:BSAFE.LiveGuard*` and stops tracking;
`ListVersions` / `GetConfig` hide the stale entry and `Restore` returns
`error.liveguard.stale_entry`. `bsafe_shell` repeats the check against
`meta.json` so the Explorer submenu never offers a predecessor's versions.

Known gap: recreating within ~15s in the same directory triggers NTFS **file
tunneling**, which hands the new file the old creation time. That is Windows
itself declaring them the same file, and it is the mechanism that makes
`ReplaceFile` saves work, so it is accepted rather than worked around.

**Deleted files:** two paths, both skipped when `GetVolumePathNameW`'s root is
unreachable so an unplugged USB drive or a downed share never destroys history.

1. *Observed* (fast, the normal case). The RDCW watcher already gets a
   notification when a tracked file disappears. `FlushDueCaptures` sees the path
   is gone, re-arms the job once for `kLiveGuardDeleteConfirmMs` (3s), and on the
   second flush calls `PurgeIfDeleted()`. Any fresh notification for the path
   clears `missing_confirmed_pending`, so a save that unlinks and rewrites the
   file restarts the confirmation instead of losing history. Measured
   delete-to-purge: **~3.7s**.
2. *Unobserved* (backstop). `PurgeVanishedEntries()` on the 30s sweep stamps
   `missing_since_ft` and purges after `kLiveGuardMissingGraceSeconds` (60s).
   Covers deletions that happened while the service was stopped, or on
   directories that could not be watched.

`SyncDirWatches` watches **every tracked** entry, not just autosave ones;
autosave now gates capturing only. A file the user captures by hand still has to
notice its own deletion.

Why 3s matters: it has to beat the user recreating a file under the same name.
Below that delay the entry would still exist, and NTFS tunneling (15s) would have
handed the new file the old creation time, so neither signal would fire.

## 6. Policy (HKLM `SOFTWARE\bsafe\Config`)

| Name | Default | Meaning |
|------|---------|---------|
| `LiveGuardEnabled` | `0` | Explicit on (also on while LiveGuard MSI Installed) |
| `LiveGuardForceOff` | `0` | Force off regardless of MSI / Enabled |
| `LiveGuardAdsEnabled` | `1` | Allow NTFS named streams `:BSAFE.LiveGuard` / `.N` |
| `LiveGuardAdsKeep` | `1` | Default ADS previous-copy count (0–5) |
| `LiveGuardMaxVersions` | `3` | Generations per path in ProgramData |
| `LiveGuardMaxFileMiB` | `100` | Skip larger files |
| `LiveGuardMaxBytesPerUserMiB` | `1024` | Per-SID quota |
| `LiveGuardIntervalSec` | `15` | Min seconds between captures of same path |
| `LiveGuardCloseGraceSec` | `30` | Delay after last-seen before purge (close heuristics) |
| `LiveGuardRoots` | empty | `;`-separated absolute roots for future auto-watch |

Force-off: `LiveGuardForceOff=1`. Otherwise enabled when LiveGuard MSI sets `Software\bsafe\LiveGuard\Installed=1`, or `LiveGuardEnabled=1` for lab use without the MSI.

## 7. Service modules

| Module | Role |
|--------|------|
| `liveguard_policy` | Load registry policy (+ MSI Installed marker) |
| `liveguard_store` | Path helpers, meta, list/purge, multi-ADS, quota |
| `liveguard_engine` | Capture / configure / track / purge |
| `liveguard_watch` | Minifilter save events when `bsafe_liveguard.sys` is loaded; RDCW fallback + 30s sweep |

Namespace: `bsafe::service`.

## 8. IPC (local pipe)

Exact verbs (not a wild prefix for trust skips):

| Verb | Phase | Trust | Purpose |
|------|-------|-------|---------|
| `liveguard_status` | 1–2 | Admin/SYSTEM or LiveGuard UI | Enabled, roots, counts, quota |
| `liveguard_list` | 1–2 | Admin/SYSTEM or LiveGuard UI (own SID) | Entries for a SID |
| `liveguard_get_config` | 2 | Admin/SYSTEM or LiveGuard UI + AccessCheck | Per-file settings |
| `liveguard_configure` | 2 | Admin/SYSTEM or LiveGuard UI + AccessCheck | Enable / autosave / interval / keep N / ADS |
| `liveguard_capture` | 1–2 | Admin/SYSTEM or LiveGuard UI + AccessCheck | Force one rapid copy of `path` |
| `liveguard_purge` | 1–2 | Admin/SYSTEM or LiveGuard UI + AccessCheck | Delete ProgramData rapid copies for `path` |
| `liveguard_track` | 1–2 | Admin/SYSTEM or LiveGuard UI + AccessCheck | Mark path live / seed capture |
| `liveguard_untrack` | 1–2 | Admin/SYSTEM or LiveGuard UI + AccessCheck | Close → schedule purge |

Self-service UI: `bsafe_liveguard.exe` under Program Files (exact verb allowlist), same AccessCheck pattern as Flashback.

## 9. Security

- Staging only under ProgramData LiveGuard; no UNC LiveGuard stores in v1.
- Copy using `FILE_SHARE_READ|WRITE|DELETE` so Word/VS stay happy; fail soft if exclusive lock.
- Do not elevate LiveGuard into Flashback’s non-Admin verb skip.
- Audit capture/purge with SID + path hash (avoid logging secrets from paths if policy tightens).
- Exclude LiveGuard from repo backup sources.

## 10. Phases

### Phase 0 — Plan (this doc)

### Phase 1 — Store + capture/purge + IPC (**landed**)

- Policy + store + capture engine.
- Admin IPC: status / list / capture / purge / track / untrack.
- Unit tests: temp tree capture round-trip, version rotation, purge.
- Default **disabled**.

### Phase 2 — Watcher + LiveGuard UI (**landed**)

- Background tick over tracked+autosave entries (mtime/size change + interval).
- Multi-ADS optional (`LiveGuardAdsKeep` / per-file `ads_keep`).
- `bsafe_liveguard.msi`: Explorer **BSAFE LiveGuard** verb, per-file Enable / Autosave / interval / keep N / ADS.
- MSI sets `Software\bsafe\LiveGuard\Installed=1` so the Agent enables LiveGuard without a separate Config write.

### Phase 2.5 — Event-driven watch (**landed**)

- `ReadDirectoryChangesW` (non-recursive) on each unique parent of tracked+autosave files via IOCP.
- 500ms debounce coalesces Word/Excel temp+replace storms; capture still honors per-file interval.
- 30s fallback sweep for missed notifications / dirs that cannot be opened.
- Does not prevent ADS wipe on `ReplaceFile` by itself. The minifilter copies
  `:BSAFE.LiveGuard*` onto the incoming file before rename/overwrite so keep-N
  stays on the live file. Next capture promotes `scratch.bsb` into ADS slot 1.
- Sweep also runs `PurgeVanishedEntries()` so a deleted file's history cannot
  outlive it (see *File identity*).

### Phase 2.6 — Explorer restore submenu (**landed**)

- `IExplorerCommand::EnumSubCommands` turns the **BSAFE LiveGuard** verb into a
  flyout listing up to 5 restore points, newest first.
- `bsafe_shell` reads the store directly (recomputes the path hash, probes
  `:BSAFE.LiveGuard[.2..5]`) because the menu must build in milliseconds.
  The per-SID folder grants the owning user access, so no IPC is needed.
- Entries are labelled with the copy's local timestamp **to the second**, since
  saves are routinely less than a minute apart.
- `ads_keep` is retention, not a read filter: it bounds how many copies
  `Capture` writes. `ListVersions` and `Restore` accept any slot up to
  `LiveGuardStore::kMaxAdsCopies`, which is what `bsafe_shell` offers. Gating
  reads on `EffectiveAdsKeep` broke restore after a rename, because the new
  path hash has no `meta.json` and the effective value fell back to the machine
  default while the copies were still sitting on the file.
- Clicking an entry launches `bsafe_liveguard.exe --restore <kind> <index> <path>`,
  which confirms and then calls `liveguard_restore`. The restore deliberately does
  **not** go through the DLL: the service only trusts `bsafe_liveguard.exe` under
  Program Files for `liveguard_*` verbs, and allowlisting the COM surrogate host
  would weaken that.
- `EnumSubCommands` receives no `IShellItemArray`, so the command caches the
  selection from the preceding `GetTitle` / `GetState` call.

### Phase 2.7 — Kernel save hook

- Minifilter `bsafe_liveguard.sys` (activity-monitor altitude 385010). It does
  **not** copy the live `$DATA` and does **not** register `IRP_MJ_WRITE`.
- Before rename onto a watched path, or overwrite of one, it copies only
  `:BSAFE.LiveGuard*` onto the incoming file so keep-N stays on-file.
- Watches are `(volume serial, NTFS file id, NT path hash)` pushed by the
  service. A normal open only queries `FileInternalInformation`. Name lookup
  runs on overwrite/create and on rename destination.
- Save events (cleanup after modify, flush, rename onto a watched path,
  overwrite) are queued to a work item and sent with a zero timeout so the
  callback never waits on the service.
- `liveguard_watch` captures immediately on those events. RDCW stays as
  fallback (and for delete/rename retarget) when the driver is not loaded or
  not signed.
- Building the `.sys` requires the Windows Driver Kit
  (`WindowsKernelModeDriver10.0` **and** `Include\...\km\fltKernel.h`).
  Toolset props alone are not enough (GitHub-hosted VS images often have
  the toolset stubs without km headers). Without both, the filter project
  is a Utility no-op and the agent MSI omits the driver; LiveGuard keeps
  RDCW. Loading an unsigned `.sys` needs test signing. Default CI does
  not install the full WDK.

### Phase 3 — UX polish

- Flashback or Recover wizard lists LiveGuard generations for a path.
- App-specific temp inclusion; optional USN / recursive `LiveGuardRoots`.
- Pause captures around backup slot.

## 11. Success criteria (Phase 1)

1. With `LiveGuardEnabled=1`, `liveguard_capture` on a writable test file creates `v001.bsb` under ProgramData (or test override root).
2. Second capture within interval is skipped; after interval creates `v002.bsb`; versions capped.
3. `liveguard_purge` removes the entry directory.
4. Disabled policy → IPC returns `error.liveguard.disabled`.

