# BSAFE Service: Architecture

Status: living document. Last updated alongside the BENDOC Task 1 decomposition.

This document explains how `bsafe_service.exe` is wired together AFTER the
Task 1 refactor that broke the monolithic `service_main.cpp` into focused
modules. It is the on-ramp for any developer touching the service today.

## Why decompose?

`bsafe_service/src/service_main.cpp` started life as one ~7000-line file
mixing IPC, Manager HTTP, WebSocket, background workers, registry I/O,
update orchestration, signature verification, and the Windows service
boilerplate. That made it:

- Hard to reason about which mutex protects which global.
- Hard to test, because every code path needed a live ProgramData layout
  plus working Windows services.
- Hard to evolve, because every "small" change risked touching unrelated
  responsibilities by accident.

The decomposition extracted single-responsibility classes that each own
one concern and accept their dependencies explicitly. `service_main.cpp`
is now mostly **composition glue** plus the IPC verb dispatcher; the real
behaviour lives in the modules below.

## Module map

All modules live in `bsafe_service/src/*.{h,cpp}` unless otherwise noted.
Shared primitives that are also used by `bsafe_manager` live in
`bsafe_service_common/*.h`.

### 1. Configuration + identity

| File | What it owns |
| --- | --- |
| `registry_settings.h/.cpp` | Typed `Get/Set` over `HKLM\SOFTWARE\bsafe\Config`. Replaces the per-call `RegGetValue` flurry that used to live in service_main. |
| `manager_session.h/.cpp` | Server URL + apiKey + agent header bundle (`X-Machine-Id`, `X-Agent-Protocol`, ...). Owns `EnsureHttps()` and the `ShouldSkipCertVerify()` policy read. |

### 2. Manager transport

| File | What it owns |
| --- | --- |
| `manager_http_client.h/.cpp` | `ManagerHttpClient` class wrapping WinHTTP. Owns the session/connection/request setup, the response body cap, cert-bypass policy, and the `.part`-then-rename atomic file download. |
| `manager_ws_client.h/.cpp` | WebSocket upgrade handshake + `WsSendText` + close. The persistent receive loop and the token-wipe policy stay in `service_main` for now (Task 5). |
| `manager_transport.h/.cpp` | Composition facade tying `ManagerSession` + `ManagerHttpClient` into the `Heartbeat()` and `PollPending()` operations the agent's HTTP fallback uses. |
| `manager_health_monitor.h/.cpp` | Tracks the manager's reachability state machine ("healthy" / "degraded" / "down") used to gate WebSocket reconnect attempts. |
| `ws_handle_gate.h` | RAII wrapper that publishes an active WebSocket handle to other threads only after the upgrade succeeds, and atomically clears it on close, preventing stale-handle bugs. |

### 3. IPC server (named pipe)

| File | What it owns |
| --- | --- |
| `ipc_server.h/.cpp` | Pipe accept loop + connection lifecycle. Spawns one short-lived worker thread per request. |
| `ipc_request_reader.h/.cpp` | Parser for the historical `key=value\n\n`-terminated wire format. Capped reads, malformed-frame handling, and the "request id" assignment rule live here. |

### 4. Background workers

| File | What it owns |
| --- | --- |
| `backup_slot.h/.cpp` | `BackupSlotService`: a single-slot guard so a remote-issued backup cannot start while another one is still running. |
| `command_dedup.h/.cpp` | Two-phase dedup for Manager command deliveries. Inflight set is in-memory; completed set is persisted with FIFO eviction and atomic replace. See `CommandDedupGuard` for the RAII helper. |
| `backup_watchdog.h/.cpp` | `BackupProgressWatchdog` for the `run_with_watchdog` pattern (was inlined twice with subtle differences). Also drives `gc` / `repack`: those operations construct it with `enable_snapshot_stall=false` because retention has no pre-data snapshot phase, but they still get the no-progress kill via the `gc_*` / `repack_*` telemetry heartbeats. See "Watchdog work phases" below. |
| `recover_policy.h/.cpp` | HKLM `SelfServiceRecover*` policy loader (default disabled). |
| `recover_authz.h/.cpp` | Live path canonicalize + write/create AccessCheck under a caller token. |
| `recover_path_map.h/.cpp` | Live path → volume root / GUID + in-snapshot NTFS path. |
| `recover_job_queue.h/.cpp` | Bounded per-user/global job reservation (Phase 1 scaffold; workers in Phase 2). |
| `audit_logger.h` | `bsafe::service::log::Logger` callback alias. Every extracted module takes one of these by value instead of reaching into `append_audit_log`. |

### 5. Self-update

| File | What it owns |
| --- | --- |
| `updater_state.h/.cpp` | `UpdaterStateStore`: thread-safe read/write of `updater_state.txt` (the pending-update descriptor). Atomic `.tmp.PID` -> `MoveFileExW` replace. |
| `update_status_tracker.h` | Header-only `UpdateStatusTracker`: the small finite vocabulary of status strings (`idle`, `checking`, `update_available`, ...) plus the **sticky** correlation id for the in-flight update operation. |
| `updater_service.h/.cpp` | `UpdaterService`: owns the autonomous poll loop and the per-attempt `/api/updates/check` round trip. Per BENDOC, this closes the "UpdaterService" gap. The IPC `update_apply` / `update_rollback` handlers still live in `service_main` for now because their MSI / Authenticode / msiexec dependencies have not yet been extracted (see "Open seams" below). |

### 6. Shared primitives (used by service AND manager)

| File | What it owns |
| --- | --- |
| `bsafe_service_common/bsafe_ct.h` | Constant-time `eq()`, `secure_zero()`, and the fixed-size RAII `Secret<N>` wrapper. Both `bsafe_service` and `bsafe_manager` delegate their constant-time comparisons here. Replaces an earlier length-modulo-256 implementation bug. |
| `bsafe_service_common/json_helpers.h` | The minimal `json_field()` / `json_escape()` / `trim_copy()` helpers used by the wire protocol. Header-only so newly extracted modules can use them without linking to service_main. |
| `bsafe_service_common/bsafe_corr.h` | Correlation-id primitives (`Generate`, `Current`, `Scope`). See "Correlation IDs" below for the propagation model. |
| `bsafe_service_common/metrics_registry.h` | Process-wide metrics collector with Prometheus 0.0.4 text-exposition rendering. Counters + gauges, thread-safe. See "Observability". |
| `bsafe_service_common/health_registry.h` | Process-wide named-check aggregator with worst-of overall status, exception isolation. See "Observability". |
| `bsafe_service_common/structured_log.h` | The `BsafeStructuredLog` level enum + helper used by the audit log writer. Auto-attaches `bsafe::corr::Current()` to every line when a Scope is active. |
| `bsafe_service_common/ipc_*.h` | IPC verb allow-list + wire protocol shared with the UI / CLI. |

## Correlation IDs

Every operation (IPC verb invocation, scheduler tick, auto-update poll,
remote command) should be wrapped in a `bsafe::corr::Scope` at its
outer boundary. The Scope is a stack RAII guard: it sets a per-thread
correlation id on construction and restores the previous value on
destruction, supporting both nested operations and clean reuse of a
worker thread for an unrelated next request.

Once a Scope is active:

- `bsafe::corr::Current()` returns the id from anywhere in the call
  graph; no need to plumb it through function signatures.
- Every `append_audit_log()` (and every other call into
  `BsafeStructuredLog::write_line`) automatically embeds it as the
  `opId` field on the JSONL line. Outside a Scope the field is
  omitted, so a `grep opId` reliably finds only correlated lines.

Generation defaults to 16 hex chars (~64 bits) so the id fits inline
in a log line and the birthday probability of collision in any
realistic single-machine workload is negligible. Callers that already
have a foreign id (e.g. an IPC request that supplied `requestId`)
should pass it to `Scope(id)` so the agent UI / service / CLI all
share the same id for one logical click.

Today the IPC verb dispatcher (`handle_request`) opens a Scope around
every verb and the auto-update poll (`UpdaterService::PerformCheck`)
opens a nested Scope for each attempt.

### CLI propagation (BENDOC Task 8e)

The CLI (`bsafe.exe`) understands `--op-id <hex>` as a first-class arg.
On startup, `main()` installs a process-lifetime `bsafe::corr::Scope`
using the following priority:

1. `--op-id <id>` on the command line (highest priority; the caller is
   the authority on what id this subprocess should advertise).
2. `BSAFE_OP_ID` environment variable (transition path for shell
   wrappers; lower priority so explicit args always win).
3. `bsafe::corr::Generate()` (default; ensures even ad-hoc developer
   invocations end up in logs with a coherent id).

When `--telemetry` is enabled, the CLI emits a single `OP_ID\t<id>`
line at startup so the parent (service `run_cli` handler, GUI launcher,
or future CI harness) can record what id the child actually ran with.

Service-side injection is automatic and lives in **one place**:
`bsafe_core::RunBsafe` / `bsafe_core::RunBsafeStream` call
`with_propagated_op_id(args)` which appends `--op-id <Current()>`
unless the caller already specified `--op-id` explicitly. This means
**no per-`cmd_*.cpp` change was required**: every code path that
spawns the CLI through `bsafe_core` automatically inherits the
parent's correlation scope (today: service `run_cli` IPC, scheduler
tick, manager remote command, agent UI section actions).

The propagation chain in production:

```
GUI button click
  -> agent UI generates op-id "X" (or adopts the user's)
     -> sends IPC verb run_cli with requestId="X"
        -> bsafe_service::handle_request opens Scope("X")
           -> append_audit_log("...", opId="X")   [auto via structured_log]
           -> bsafe_core::RunBsafeStream
              -> with_propagated_op_id appends --op-id X
                 -> bsafe.exe spawns, main() installs Scope("X")
                    -> bsafe.exe --telemetry emits "OP_ID\tX"
                    -> every cmd_*.cpp Log::Info / Machine::* line
                       carries opId="X" via bsafe::corr::Current()
              <- captured stdout includes OP_ID line so the service
                 knows the child's id matches the parent's
```

A single `grep "X"` across `service_audit.log`, the manager log, the
agent UI event log, and the CLI's own stderr/stdout reconstructs the
timeline. The 4 `CorrCli_*` tests in `bsafe_service_tests` lock the
injection helper's contract (no Scope -> verbatim args; Scope ->
append; explicit --op-id wins; default-ctor Scope yields 16-hex id).

The Recovery build (`bsafe_recovery.exe`) inherits the same CLI seam
because `args.cpp` and `main.cpp` are shared sources; `bsafe.vcxproj`
adds `..\bsafe_service_common` to the include path in all three
configurations (Debug, Release, Recovery).

Open follow-ups (out of scope for Task 8e):

- WS message envelopes (agent -> manager and back) do not yet carry
  the opId. Plumbing it through `ManagerWsClient::SendText` is a
  small contained change once the JSON-RPC migration (Task 4) lands.
- The agent UI (`bsafe_ui`) does not yet generate its own opId at
  the outer-most button-click boundary. Today the id originates in
  `handle_request` for IPC verbs; UI-direct CLI spawns (recovery
  flows under WinPE) get a fresh generated id rather than one that
  matches the UI event log.

## Agent <-> Manager auth FSM

`bsafe_service/src/agent_auth_state.h` implements a finite state
machine for the agent's authentication relationship with the manager.
It exists because the legacy code carried this policy as ad-hoc
branches in two places (the WebSocket hello handler and the HTTP
heartbeat fallback) that could drift apart, and because operators
had no single place to ask "what is this agent's auth state right
now?"

States:

| State                              | Meaning                                                                  | Operator action                                              |
| ---------------------------------- | ------------------------------------------------------------------------ | ------------------------------------------------------------ |
| `unenrolled`                       | No `AgentToken`, no `PairingSecret` in registry.                         | Place a `PairingSecret` via installer or manager UI.         |
| `pairing_presented`                | `PairingSecret` is present; next request uses `x-pairing-secret`.        | None (will auto-transition to `token_active` on success).    |
| `token_active`                     | Steady state. `AgentToken` is honoured by manager.                       | None.                                                        |
| `token_rejected_needs_operator`    | Manager returned 401 `invalid` or `missing`. Token kept on disk so       | Rotate token on manager UI and issue a fresh PairingSecret.  |
|                                    | operator can recover; sticky until next 2xx clears it.                   |                                                              |
| `blocked`                          | Reserved for "administratively blocked" (manager does not emit yet).     | Re-enroll via PairingSecret.                                 |

Response classification: every manager response is fed through
`AgentAuthState::Apply(http_status, body, body_agent_token)`, which:

1. Recognises the four distinct 401 bodies the manager emits ("server
   has no record", "Agent token invalid", "Agent token missing",
   "has not enrolled") via substring fragments declared as
   `kFragXxx` constants. A rename on the manager side fails the
   unit test that pins each fragment, so the agent never silently
   drifts from the manager's wire vocabulary.
2. Persists a new `agent_token` from any 2xx body that carries one,
   and clears the single-use `PairingSecret` on the same response
   (it has been consumed).
3. On 401 "server has no record" only, clears `AgentToken` so the
   agent can recover by re-bootstrapping with a freshly placed
   pairing secret. Other 401s keep the token deliberately so
   operator recovery actions still have state to work with.
4. Emits one counter per response class (`bsafe_agent_auth_<class>
   _total`) and an audit log line per state transition. The metrics
   appear in the `metrics` IPC verb output; the audit lines pick up
   the active `bsafe::corr::Scope` and are greppable by `opId`.

Testing: the FSM takes an injected `Backend` interface for the four
registry operations it needs. Tests pass an in-memory fake; the
production wiring (`HklmAuthBackend` in `service_main.cpp`) is a
thin shim over the existing registry helpers. 15 unit tests cover
state derivation, every response classification, sticky rejection
clearing on subsequent 2xx, idempotent writes, log emission, and
metric emission.

Wiring status: both production paths are fully migrated.

- HTTP heartbeat (`agent_comm_loop`) calls `auth_state().Apply()`
  once per heartbeat response and once again on the post-recovery
  retry.
- WebSocket upgrade rejection (`ws_agent_loop`, the non-101 branch)
  feeds the upgrade response body and status through `Apply()`. The
  legacy path only recognised "server has no record" here; the FSM
  now also classifies "Agent token invalid / missing / has not
  enrolled" with consistent registry-mutation policy.
- WebSocket `hello` message handler synthesises a 200 status and
  delegates to `Apply(200, msg, agent_token)`. A WS hello carrying a
  token is the semantic equivalent of a successful HTTP enrollment;
  the FSM stores the token, clears any one-shot pairing secret, and
  clears a sticky token-rejected flag if one was set on a previous
  attempt.

The current FSM state is also published as the `manager.auth` health
check, so `health` IPC verb consumers see `ok` / `degraded` / `down`
without having to read registry values directly.

## Watchdog work phases (backup vs retention)

The progress watchdog needs to know when the child is doing real work
so it does not misfire on a legitimately long operation. Two helpers in
`service_main.cpp` classify the telemetry `phase` string:

- `is_backup_data_phase()` - the backup data phases (`ntfs_*`,
  `disk_*`, `smb_*`, ...).
- `is_retention_phase()` - the retention phases emitted by the CLI:
  `gc_lock`, `gc_scan`, `gc_liveset`, `gc_index`, `gc_packs`,
  `gc_manifests`, `gc_finalize`, plus the `repack_*` family.
- `is_monitored_work_phase()` - the union of the two. This is what all
  three `on_progress` call sites (scheduler worker, `plan_run` worker,
  remote command worker, and the generic `run_cli` handler) now pass so
  a long but healthy `gc` / `repack` latches "reached work" and is not
  killed by the pre-data snapshot-stall guard.

Before this, `gc` / `repack` ran with no watchdog at all and emitted no
telemetry, so a wedged retention run sat until the 2 hour operation
timeout and looked identical to a healthy one. Now `run_cli` (and the
remote command worker) build a `BackupProgressWatchdog` with
`enable_snapshot_stall=false` for `op == "gc" || op == "repack"`, and the
CLI's throttled `gc_*` PROGRESS heartbeats reset the no-progress timer.
Because a hard kill would orphan the repo lock, GC is also cooperatively
cancellable before its atomic index swap (see
`docs/developer/bsafe/RETENTION_AND_GC.html`).

## Fleet status sync (agent side)

When the Manager wants an agent to refresh what the dashboard shows, it
sends a `sync_status` trigger over one of two channels (a WS
`{"type":"sync_status"}` frame, or a one-shot `sync_status: true` field
on an HTTP heartbeat response). `service_main.cpp` handles both:

- `maybe_run_manager_sync_from_response()` inspects every heartbeat
  response body for the flag; the WS receive loop calls
  `sync_manager_status_async()` directly on the frame.
- `sync_manager_status()` pushes a heartbeat, re-posts live activity if
  an operation is running, and calls
  `BsafeCore::PushLastRunReportsForRepos()` to push each known repo's
  persisted `<last_run>` report (`collect_repos_for_manager_sync()`
  unions destination repos and scheduled-plan repos).
- `sync_manager_status_async()` enforces a **single-flight** guard
  (`g_managerSyncInProgress`) plus a ~5 s throttle
  (`kMinManagerSyncIntervalMs`) so a probe arriving on both channels, or
  from multiple operators / browser tabs, spawns at most one detached
  worker doing repo I/O. The Manager dedupes reports by identity, so any
  duplicate that does slip through updates in place.

`BsafeCore::PushLastRunReportHttp()` / `PushLastRunReportsForRepos()`
(in `bsafe_core`) read `<last_run>` from each repo's `bsafe.bst` and
POST it to `/api/report`; they return the count actually pushed for the
audit line. The Manager-side probe (`POST /api/fleet/probe` and the
debounced dashboard-open probe) lives in `bsafe_manager/src/main.cpp`.

## Observability (metrics + health)

The service exposes two diagnostic IPC verbs that any local client
(the UI's Diagnostics tab, the manager, or `bsafe.exe`) can call to
inspect process-internal state without grepping log files.

`metrics` returns the entire
`bsafe::observability::MetricsRegistry::Default()` rendered as
Prometheus 0.0.4 text exposition. Any module can publish into the
registry without registration:

```cpp
bsafe::observability::MetricsRegistry::Default()
    .IncrementCounter("bsafe_backups_total",
                      "Backups completed since service start", 1);
```

Counter names follow the Prometheus convention (lowercase, `_`,
`:` for namespacing, `_total` suffix on monotonic counters).

`health` returns a JSON aggregate of every check registered with
`bsafe::observability::HealthRegistry::Default().Register(name, fn)`.
The overall status is the worst of all individual checks, mirroring
Kubernetes liveness/readiness semantics (one `down` produces an
overall `down`; otherwise `degraded` if any check is degraded;
otherwise `ok`). A producer that throws is converted to a `down`
result for that check only; sibling checks still evaluate so one
buggy producer cannot poison the aggregate.

Default observability registered at startup
(`register_default_observability` in `service_main.cpp`):

- Health `service.uptime` — always `ok`, message is uptime seconds.
- Health `updater.status` — mirrors `UpdateStatusTracker`. Any
  status string ending in `_failed` is reported as `degraded`.
- Counter `bsafe_service_starts_total` — bumped at startup.
- Gauge `bsafe_service_up` — set to 1 while the service is running.

Modules are encouraged to register their own counters / health checks
during composition; the registry takes ownership of the registration
for the process lifetime.

## Composition root

`service_main.cpp` constructs ONE process-wide instance of each
singleton-style module via function-local statics. The factory shape is:

```cpp
// Lazy so the singleton picks up post-impersonation ProgramData paths.
static bsafe::service::UpdaterStateStore& updater_state_store() {
  static bsafe::service::UpdaterStateStore store(updater_state_file());
  return store;
}
```

The `updater_service()` factory is a good example of the composition
pattern in full: it wires together the state store, status tracker, an
`HttpClient` with the correct UA, an audit-log adapter, and lambdas that
read fresh registry values on every poll. None of these dependencies are
reached for via globals from inside `UpdaterService`; they are passed in
at construction.

## Threading model

| Thread | Owner | Notes |
| --- | --- | --- |
| Service control thread | `service_main` SCM entry point | Drives start / stop / shutdown. |
| IPC accept loop | `IpcServer` | One worker thread spawned per connection; workers are detached and ride out their own request. |
| Manager WebSocket loop | `service_main::ws_agent_loop` | One persistent receive loop; uses `WsHandleGate` to publish/clear the handle safely. |
| HTTP poll fallback | `service_main::agent_comm_loop` | Runs only when WS is unavailable; uses `ManagerTransport`. |
| Background update poll | `UpdaterService::RunBackgroundLoop` | 3-minute startup grace + configurable interval. Skips when `AutoUpdateChecksEnabled=0`. |
| Watchdog | `BackupProgressWatchdog` | Per-operation ticker thread (backup, and now `gc` / `repack`). |
| Manager status sync | `sync_manager_status_async` | Detached worker, at most one at a time (single-flight + throttle). Does repo I/O to push `<last_run>`. |
| Repo lock heartbeat | `RepoLock` | **Detached**, never joined. Bumps the lock-file mtime; detaching prevents `~RepoLock` from hanging on a wedged SMB share. Stops via a shared `atomic<bool>` flag. |

Mutex inventory (the ones that matter):

- `UpdateStatusTracker::mtx_` - protects status + correlation strings.
- `UpdaterStateStore::mtx_` - serializes load/save.
- `CommandDedupStore::mtx_` - protects inflight + completed sets.
- `WsHandleGate` internal CS - protects the active WebSocket handle.
- `g_managerSyncInProgress` / `g_lastManagerSyncTick` (atomics) - the
  single-flight + throttle guard for fleet status sync.

## Open seams (not yet extracted)

These are explicitly out of scope for Task 1 and are tracked as their own
follow-ups:

- **MSI install + Authenticode + msiexec orchestration**: still inline in
  the `update_apply` IPC verb. Extracting it requires also moving
  `verify_authenticode`, `sha256_file_hex`, and `run_process` into
  dedicated helpers; the verbs themselves stay tiny shims afterwards.
- **`ManagerWsClient` receive loop**: only the upgrade handshake is
  extracted; the persistent receive loop and token-wipe policy stay in
  `service_main` until Task 5 (auth FSM).
- **Compatibility wrappers in `service_main.cpp`** (`post_json`,
  `get_json`, `download_to_file_winhttp`, `ct_str_equal`,
  `ensure_manager_https`, the registry get/set quartet, etc.) are kept
  intentionally to minimize churn during decomposition. They are clearly
  marked with a "wrapper kept because..." comment and should be removed
  once every call site has been migrated to the underlying module.
- **`service_main.cpp` size**: ~6.8k lines as of this writing. The
  remaining bulk is the IPC verb dispatcher (each verb is a self-
  contained block) plus the SCM glue and one-time setup. Splitting the
  verbs into per-domain dispatchers (`update_*`, `backup_*`, `repo_*`,
  `manager_*`) is a separate future task.

## Testing

`bsafe_service_tests/` (vcxproj) is a console exe that runs hand-rolled
unit tests against the extracted modules. The test runner lives in
`bsafe_service_tests/src/main.cpp`; see the comment at the top for the
intentional design choices and how to add new test cases. Today it
covers:

- `UpdateStatusTracker`: default state, status set, sticky correlation,
  Reset, concurrency smoke.
- `CommandDedupStore`: accept / reject / promote / release / FIFO
  eviction / guard semantics / persistence across instances.
- `UpdaterStateStore`: missing-file handling, round-trip, atomic
  replace.
- `bsafe::ct`: constant-time equality (incl. length-mismatch regression
  for the historical mod-256 bug), `secure_zero`, `Secret<N>`.
- `json_helpers`: extraction, missing keys, escape behaviour.

Run locally with:

```pwsh
msbuild bsafe_service_tests\bsafe_service_tests.vcxproj /p:Configuration=Release /p:Platform=x64
artifacts\native\x64\Release\bsafe_service_tests.exe
```

A non-zero exit code means at least one assertion failed; the runner
prints which expectation in which test.

### Live-service integration tests (BENDOC Task 10)

`tests/BSAFE.Integration.Tests/` is an xUnit project that spawns the
just-built `bsafe_service.exe` in `--console` mode and pokes it
through the real `BSAFE.LocalControl` named pipe. The point is to
catch IPC contract drift that unit tests cannot see, because the
unit suite never serialises a request over the wire.

Pieces:

- `ServiceFixture.cs` is an xUnit collection fixture
  (`[CollectionDefinition("LiveService")]`, parallelisation
  disabled). It locates `bsafe_service.exe` via `RepoTestPaths`,
  starts it with `BSAFE_LOCAL_IPC_TRUST_MODE=off` so the test
  process (running as a non-allowlisted `testhost.exe`) is permitted
  to talk to the pipe at all, and polls for pipe readiness for up
  to 10s. If the service binary is missing the fixture records a
  `ReadinessError` and every test in the collection skips cleanly
  via `Skip.IfNot(...)` (the same opt-out shape the
  `BuildIntegrity.Tests` golden-CLI checks use).
- `Ipc/IntegrationIpcClient.cs` is a deliberately separate
  re-implementation of the line protocol from
  `bsafe_service_common/ipc_protocol.h`. We do NOT depend on
  `bsafe_ui`'s `LocalIpcClient` so that a refactor of that client
  cannot accidentally mask a wire-protocol break.
- `IpcContractTests.cs` covers the three contract surfaces a
  scrape/dashboard consumer relies on: the `metrics` verb returns
  Prometheus 0.0.4 text with the seeded counters, the `health`
  verb returns a JSON aggregate with an `overall` convenience
  field, and an unknown verb produces a structured
  `error.<domain>.<reason>` `errorCode` rather than a free-text
  rejection.

Run locally with:

```pwsh
msbuild bsafe_service\bsafe_service.vcxproj /p:Configuration=Release /p:Platform=x64
dotnet test tests\BSAFE.Integration.Tests\BSAFE.Integration.Tests.csproj -c Release
```

The CI workflow (`.github/workflows/windows-msbuild.yml`) runs this
project as its own step after the unit/build-integrity/PeBuilder
suites, so a wire contract break fails the build with a stable test
name rather than at runtime for the first user.

When you add a new IPC verb, also add a contract test here that at
minimum asserts `verb=response`, the documented `ok` value (`"0"`
or `"1"` from `make_result`), and any verb-specific field the
manager dashboard reads. This is the only place that pins the
exact wire shape independent of the C++ unit tests.

## How to add a new module

1. Pick a single concern (one mutex, one resource, one external API).
2. Add `<name>.h` and `<name>.cpp` under `bsafe_service/src/`. Keep the
   class minimal: explicit dependencies in the constructor, no globals,
   no direct registry / disk reads unless that IS the module's job.
3. Register the new files in `bsafe_service/bsafe_service.vcxproj`
   (`<ClCompile>` for the `.cpp`, `<ClInclude>` for the `.h`). If the
   module needs a new Win32 library, add it to the `<Link>` group.
4. In `service_main.cpp`, add a `module_factory()` singleton that
   composes the module's dependencies, and use it from the relevant
   verb handlers / loops.
5. Add a TEST_CASE in `bsafe_service_tests/src/main.cpp` covering at
   least the happy path and the most likely failure mode. If the new
   module needs a `.cpp` linked in (i.e. it is not header-only), add
   that to `bsafe_service_tests/bsafe_service_tests.vcxproj`.
6. Update this document's module map.

## Where things write to disk

| Path | Owner | Format |
| --- | --- | --- |
| `%ProgramData%\BSAFE\Agent\updater_state.txt` | `UpdaterStateStore` | `key=value\n` lines, atomic replace. |
| `%ProgramData%\BSAFE\Agent\command_dedup.txt` | `CommandDedupStore` | One id per line, FIFO order, atomic replace. |
| `%ProgramData%\BSAFE\Agent\audit_log.jsonl` | `append_audit_log` | One JSON line per event. |
| `%ProgramData%\BSAFE\Agent\agent_events.jsonl` | `service_main::append_agent_ui_event` | One JSON line per event, consumed by the agent UI. |
| `%ProgramData%\BSAFE\LiveGuard\<sid>\<hash>\` | `LiveGuardStore` | `meta.json`, `scratch.bsb`, optional `pending.bsb`. Restore copies live on the file as `:BSAFE.LiveGuard`. |
| `HKLM\SOFTWARE\bsafe\Config\*` | `registry_settings` | Operator-controlled configuration values. |

## Explorer self-service recover (Phase 1)

See [SHELL_SELF_SERVICE_RECOVER_PLAN.md](./SHELL_SELF_SERVICE_RECOVER_PLAN.md).
Phase 1 lands `RecoverAuthz` / `RecoverPathMap` / `RecoverJobQueue` /
`RecoverPolicy` and the local IPC verb `recover_self_probe` (policy
default off; still Admin/SYSTEM pipe trust). Phase 2 adds list/browse/get
workers and the Authenticated-Users verb split.

## LiveGuard (Phase 2)

See [LIVEGUARD_PLAN.md](./LIVEGUARD_PLAN.md). Previous saves live on the
file as `:BSAFE.LiveGuard` / `.N`. ProgramData holds `meta.json`, `scratch.bsb`
(last seen live bytes), and optional `pending.bsb`. Keep-N is not stored off
the file. Modules: `LiveGuardPolicy` / `LiveGuardIo` /
`LiveGuardStore` / `LiveGuardEngine` / `LiveGuardWatch` /
`LiveGuardFilterClient` (`bsafe_liveguard.sys` when the WDK build is present).
IPC: `liveguard_status|list|get_config|configure|capture|purge|track|untrack`
(Admin/SYSTEM or `bsafe_liveguard.exe` + AccessCheck). Enabled when LiveGuard
MSI is installed or `LiveGuardEnabled=1`; force off with `LiveGuardForceOff=1`.
Does **not** write into the backup repository; Flashback remains the repo
previous-versions path.

## Naming conventions

- New code uses `bsafe::service::ModuleName` for module classes and
  `bsafe::service::log` / `bsafe::service::manager` etc. for sub-
  namespaces.
- Functions on extracted modules use `PascalCase` for top-level public
  methods and `snake_case` for legacy compatibility wrappers in
  `service_main.cpp`. New code should call the `PascalCase` form
  directly.
- Constants that are part of the wire protocol stay in `service_main.cpp`
  next to the verb handlers that emit them, so a change to the wire
  format is visible alongside the code that produces it.
