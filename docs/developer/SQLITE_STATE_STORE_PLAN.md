# SQLite-backed state store plan (BENDOC Task 3)

Status: **spike landed (2026-05-21). `bsafe::service::StateStore`
interface in place, `FilePerLineStateStore` concrete preserves the
legacy `cmd_dedup.txt` file format byte-for-byte, `CommandDedupStore`
now consumes the interface, all existing tests are green plus six new
StateStore-level regressions.** SQLite implementation itself is the
next session (see "Phase 2" below).

## The grievance (verbatim from BENDOC)

> "I count at least: bsafe.bst, manager_state.db.jsonl,
>  updater_state.txt, cmd_dedup.txt, agent_events.jsonl,
>  repack_swap_journal.txt, index.bsi, users.bst, registry blobs,
>  plus various *.bdm files. Today I had to invent
>  atomic-rename-with-journal patterns in three places (cmd_gc,
>  cmd_repack, updater_state) and each one is subtly different.
>  Each one is also a re-invented wheel for transactionality."

## End state

A small set of well-typed state-store interfaces sit in
`bsafe_service_common/`. Production code uses
`SqliteStateStore` (WAL mode, single file per state shape, no
hand-rolled atomic rename); the file-backed implementation stays
in tree so:

- a downgrade or in-place upgrade from a previous service version
  finds its persisted state and migrates it forward,
- tests can drive a fast, no-third-party-dependencies backend.

## Why a spike and not a single rip-and-replace

Three independent risks if we tried to land SQLite + the
abstraction + the migration in one PR:

1. The abstraction surface might be wrong; new consumers (UpdaterState,
   scheduler last-fire minute) might need shapes the cmd_dedup-shaped
   interface does not cover. Discovering that during a 1500-line PR
   reverts everything.
2. SQLite integration on Windows MSVC has its own footprint (amalgamation
   `sqlite3.c`, `/W3` vs `/WX`, NTSTATUS-incompatible
   `sqlite3_threadsafe()` defaults, etc). Threading that into the
   existing build needs its own focused commit.
3. The cmd_dedup test surface is the only place we can validate the
   abstraction. We want it green when we flip the production factory
   so a regression localises immediately.

Staging Phase 1 (interface + legacy adapter, this session) and Phase 2
(SQLite backend behind the same interface) keeps each diff reviewable
and keeps the suite green at every commit.

## Phase 1 (landed this session)

| File | Change |
|------|--------|
| `bsafe_service_common/state_store.h` | New. Declares `StateStore` (`load_set`, `add_to_set_bounded`) and `FilePerLineStateStore` concrete. Header documents scope, threading, and the migration path. |
| `bsafe_service_common/state_store.cpp` | New. `FilePerLineStateStore` implementation. Preserves the legacy `<setName>.txt` on-disk format, the duplicate-tolerant load, and the atomic-rename flush (`.tmp.<pid>` + `MoveFileExW` with `MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH`). |
| `bsafe_service/src/command_dedup.h` | `CommandDedupStore` now owns either a `unique_ptr<StateStore>` (legacy path-based constructor) or a `StateStore*` borrowed via the new spike constructor. The legacy constructor's behaviour is identical to before. |
| `bsafe_service/src/command_dedup.cpp` | `load_locked` / `promote_to_completed` route through the `StateStore` interface. No file I/O lives in this TU any more. |
| `bsafe_service/bsafe_service.vcxproj` (+ `.filters`) | Compile `state_store.cpp` into the service binary. |
| `bsafe_service_tests/bsafe_service_tests.vcxproj` | Compile `state_store.cpp` into the test binary. |
| `bsafe_service_tests/src/main.cpp` | 6 new tests: 5 lock in the StateStore contract (`load_set`, `add_to_set_bounded`, FIFO eviction, set-name scoping, cross-instance persistence) and 1 exercises `CommandDedupStore` against an externally-provided StateStore. |

Backward compatibility note. The on-disk file the production service
writes is `<updater_dir>/cmd_dedup.txt`. The legacy
`CommandDedupStore` constructor derives the new StateStore root and
setName from that path so the file the StateStore writes is the same
byte-for-byte path. In-place upgrade is preserved.

## Phase 2 (next session)

1. Vendor SQLite into `third_party/sqlite/` (amalgamation:
   `sqlite3.c`, `sqlite3.h`, `sqlite3ext.h`, `shell.c` only if we
   want the CLI). MSVC build with `/W3` (the SQLite amalgamation
   triggers a handful of `/W4` warnings that are out of our control).
2. Add `bsafe_service_common/sqlite_state_store.{h,cpp}`. Schema:

   ```sql
   CREATE TABLE IF NOT EXISTS state_set_entry (
     set_name TEXT NOT NULL,
     value    TEXT NOT NULL,
     ordinal  INTEGER NOT NULL,
     PRIMARY KEY (set_name, value)
   );
   CREATE INDEX IF NOT EXISTS ix_state_set_entry_ord
     ON state_set_entry (set_name, ordinal);
   ```

   `load_set` -> `SELECT value FROM state_set_entry WHERE set_name=? ORDER BY ordinal ASC`.

   `add_to_set_bounded` ->
   - `BEGIN IMMEDIATE TRANSACTION`,
   - `INSERT OR IGNORE` with the next ordinal (subquery),
   - delete oldest until count fits the bound,
   - `COMMIT`.

   WAL mode (`PRAGMA journal_mode=WAL`) + `synchronous=FULL` for the
   service-process connection. WAL gives us crash safety with much
   less I/O than the current full-file rewrite.
3. Run the existing CommandDedup + FilePerLineStateStore tests with
   the SqliteStateStore swapped in (template the test fixture so each
   block runs against both backends). Confirm green.
4. Add a small one-time migration helper: on first start with a
   SqliteStateStore, if the SQLite file is missing but the legacy
   `<setName>.txt` file exists, import the legacy entries (preserving
   order) and delete the legacy file. Document the migration in this
   plan.
5. Flip the production factory in `cmd_dedup_store()` to construct a
   `SqliteStateStore`. Re-run the full solution build + all 5 test
   suites.

Acceptance: an in-place upgrade with a legacy `cmd_dedup.txt`
containing 8 ids ends with a SQLite file containing those 8 ids in
order, no `cmd_dedup.txt` on disk, all CommandDedup tests green
against both backends.

## Phase 3+ (later sessions, one consumer per PR)

Lift the next on-disk state shape behind the same interface. Order
chosen to balance "value per session" against "size of the diff":

1. **UpdaterState** -- already has its own atomic-write helper, the
   diff is a strict simplification (delete the helper, route through
   the StateStore). Likely needs a new `KeyValueStateStore` interface
   alongside the set one (or an extension method on the existing
   interface) because UpdaterState is a small fixed record.
2. **Scheduler last-fire minute** -- single tiny key/value, fits
   the same shape as UpdaterState.
3. **`repack_swap_journal.txt`** -- the journal pattern in `cmd_repack`
   is exactly what SQLite transactions express in two lines. Largest
   win in terms of "delete a hand-rolled wheel"; also the riskiest
   because the journal recovery path runs at startup and we must
   migrate cleanly.

We do NOT in scope migrate `bsafe.bst`, `manager_state.db.jsonl`,
`agent_events.jsonl`, `index.bsi`, or the registry blobs. Those have
their own shapes (large structured records, append-only event logs,
binary indices) that the cmd_dedup-shaped interface does not fit.
Each would be its own per-shape migration evaluated separately.

## Open questions to resolve in Phase 2 design

- **Where the SQLite file lives.** Today the legacy file lives
  under `ProgramData\BSAFE\Updater\`. The SQLite file should
  probably live under a sibling `ProgramData\BSAFE\State\bsafe.db`
  so multiple state shapes can co-exist in one database. The
  migration step needs to handle the cross-directory move.

- **Concurrency model.** SQLite single-writer is fine for our
  workload (cmd_dedup writes only when a manager command completes,
  i.e. tens of writes per day). The SqliteStateStore can keep one
  long-lived connection on a private mutex.

- **Process-shared writes.** Today there is exactly one writer
  (`bsafe_service.exe`). If `bsafe.exe` ever needs to mutate the
  same state shape (it does not today), WAL mode is the
  intended escape hatch.

- **Schema versioning.** PRAGMA `user_version` should be bumped
  whenever the schema changes. Phase 2 ships at v1.
