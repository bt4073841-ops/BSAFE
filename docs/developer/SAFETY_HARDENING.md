# BSAFE Safety Hardening Reference

This document describes the strict-by-default behavior changes introduced
during the BSAFE safety hardening pass, the explicit opt-out flags or
config keys that restore the older permissive behavior, and the upgrade
order required for fleets that already have managers and agents talking
to each other.

If you are upgrading from a release older than the hardening pass, read
"Upgrade Order" first. Skipping it will not corrupt data, but it can
take agents offline until the manager is upgraded.

## Upgrade Order (manager first, then agents)

Several changes are wire-protocol changes. The manager is backward
compatible with older agents; older managers are NOT backward compatible
with new agents because the agent now sends headers and JSON fields the
old manager rejects.

1. Upgrade `bsafe_manager` everywhere first. Old agents will keep
   reporting normally with the new manager.
2. Upgrade the agent (`bsafe.exe` + `bsafe_service`) on each machine.
3. (Optional) After all agents are upgraded, raise the manager's minimum
   accepted protocol version (`kProtocolVersionMin` in
   `bsafe_manager/src/main.cpp`) so older agents are rejected explicitly
   instead of silently downgraded.

If you upgrade an agent before the manager, the agent will fail
registration and heartbeats with HTTP 426 ("Unsupported protocol
version"). Roll back the agent or upgrade the manager and the agent
catches up automatically.

## Backup Engine (Phase A)

### A1: Atomic `<latest>` pointer commit, hard fail on persistent error

`commit_latest_pointer_or_throw()` retries once with a 250 ms delay,
then throws if `bsafe.bst` cannot be updated. The snapshot manifest is
already on disk at that point, but it is not the default for restore
until you re-run the backup or run `bsafe repair`.

Before: a failed pointer write was logged and silently ignored, so the
next restore would unknowingly use the previous snapshot.

There is no opt-out. If your repo is on slow or flaky network storage,
expect the occasional retry-success log line; treat persistent failures
as a real I/O problem.

### A2: USN-accelerated incremental falls back on skip

When the USN journal returns `usnSkipped > 0`, the backup runs full
read of the affected clusters instead of trusting the USN snapshot.
Previously the affected ranges could be silently omitted from the
incremental.

There is no opt-out. The performance cost only applies to clusters
the journal could not describe.

### A3: Repository writer lock with PID + start-time + heartbeat

`bsafe.bst` and `bsafe.bse` writers acquire `RepoLock` (a file-based
mutex) before mutating. The lock file records the holder's PID and
process start time and is heartbeat-touched while held, so a crashed
holder is detected reliably even when its PID has been reused.

There is no opt-out. If you have an external tool that mutates the
repo, run it after `bsafe.exe` finishes or coordinate via the same
lock.

### A4: Optional re-hash on dedup reuse

Set `verify_on_reuse=1` in `bsafe.bst` (under `<settings>`) to make the
backup engine re-hash chunks before reusing them from a pack. This
catches silent pack corruption at the cost of read I/O.

Default: off. Recommended for repos on consumer-grade storage or
network shares with no end-to-end checksums.

## Retention / Garbage Collection (Phase B)

### B1: `keepLatest` counts manifests by filename

Previously `keepLatest=N` could count the same manifest twice if its
key was a full path in one place and a filename in another. The new
code normalizes every key to the manifest filename. There is no opt-out
and no behavior change for correctly configured repos; this only
prevents accidental over-deletion.

### B2: `keepDays >= 1` clamp

`gc` and `repack` reject `--keep-days 0` (and `UpdateRetentionInBst`
clamps the persisted value). The minimum effective retention is 1 day.

To run an emergency cleanup that is more aggressive than 1 day, do not
set `keep-days`. Use `keep-latest` plus the explicit
`--allow-empty-repo` (B3) instead.

### B3: Never delete the last snapshot

Even with the most aggressive policy (`--keep-latest 0` and a tiny
`--keep-days`), `gc` and `repack` refuse to delete the last surviving
manifest in the repo unless you pass `--allow-empty-repo`. This guards
against typos in retention policies wiping out a working backup chain.

Opt-out: `--allow-empty-repo` (CLI only; not exposed in the manager UI
because no production workflow needs it).

### B4: GC repoints `<latest>` when it deletes the current latest

If `gc` removes the manifest that `bsafe.bst` currently points to as
`<latest>`, it now updates `<latest>` to the newest surviving manifest
in the same chain (or clears it if the repo is empty after
`--allow-empty-repo`). Previously `<latest>` could be left dangling.

There is no opt-out.

### B5: Crash-safe deletion order in GC

`gc` builds the live set of pack/manifest references first, atomically
swaps the index, deletes obsolete `.bsm` files, and finally deletes
obsolete `.bspack` files. A crash between any two steps leaves the
repo in a recoverable state (some orphaned files at worst, never a
manifest pointing at a deleted pack).

There is no opt-out.

### B6: `gc --dry-run`

Add `--dry-run` to `gc` to print the planned deletions without
touching anything. The manager UI's "Run GC" button now exposes a
"Preview" action that runs `gc --dry-run` first.

## Restore (Phase C)

### C1: Manifest parent-chain traversal guard

When walking a delta manifest's parent chain, every reference is
validated to be a plain filename inside `manifests/`. Path separators,
`.`, `..`, drive letters, and absolute paths are rejected. This
applies to:

- Windows backup engine chain merge
- Windows .bdm restore
- Linux `bsafe-recovery` (regression test:
  `bsafe-recovery-c1-traversal-guard`)

There is no opt-out. A malicious or corrupted manifest is the only
input that triggers this.

### C2: Per-chunk SHA verification on restore (default ON)

Every chunk read from a pack is hashed and compared to the manifest's
declared SHA before being written to the output. A mismatch aborts the
restore.

Default: on. Pass `--no-verify-chunks` to skip verification. Only do
this if you have already verified the repo with `bsafe verify` and you
are willing to trade integrity for throughput on a known-good archive.

### C3: Strict-by-default partial restore

Any unresolved cluster (missing chunk, gap in chain, etc.) now causes
restore to exit non-zero. The exit code distinguishes "I/O failure"
from "snapshot incomplete" so monitoring can alert appropriately.

Default: strict. Pass `--allow-partial` to revert to the old
best-effort behavior, which fills the gap with zeros and exits zero.

### C4: `--no-repo-side-effects` for read-only restore environments

WinPE and Linux recovery environments default to
`--no-repo-side-effects`, which suppresses report writes, `bsafe.bst`
mutations, and any other state changes against the source repo. This
makes restore safe on truly read-only media (CD-ROM, write-protected
USB, immutable cloud storage).

To force the legacy behavior on the desktop agent (where reports are
useful), pass `--allow-repo-side-effects`. The recovery binaries
intentionally do not expose this opt-in.

### C5: VHDX overwrite requires `--force`

`bsafe restore-vhdx` (and equivalents) now refuse to overwrite an
existing target file. Pass `--force` to overwrite, or use a path that
does not yet exist (the engine uses `CREATE_NEW` semantics in that
case).

### C6: Linux golden test asserts repo is unchanged after restore

`bsafe-recovery-restore-golden` snapshots the entire fixture repo
before and after `restore` and fails if any byte differs. This catches
any code path that accidentally writes a report or mutates `bsafe.bst`
during recovery.

## Agent / Manager Protocol (Phase D)

### D1: REST `/api/*` agent endpoints require `X-Machine` + enrolled credentials

After enrollment, agent-originated REST requests to protected Manager
routes MUST include `X-Machine: <stable GUID>` and a valid
`X-Agent-Token` (or a one-shot `X-Pairing-Secret` during re-enrollment
recovery). Mismatches are rejected with HTTP 401.

Bootstrap routes (`POST /api/register`, `POST /api/heartbeat`, WebSocket
first connect) may enroll without a stored token when pairing policy
allows. `GET /api/status` requires only `X-Api-Key`.

There is no opt-out for enrolled machines. To re-enroll after rotating
the token, run `bsafe set-server` again on the agent (or present a fresh
pairing secret from the Manager admin UI).

### D2: Empty user scope means "no access"

Non-admin users with empty `scopeMachines` and empty `scopeGroups` now
see no machines. To grant a user access to all machines, set
`scopeMachines` to `["*"]` explicitly.

This breaks the older convention where "no scope" meant "see
everything". After upgrading the manager, audit each non-admin user's
scope and add `"*"` where appropriate.

### D3: TLS certificate verification for the Manager

**Registry (supported in all builds):** `ManagerSkipCertVerify=1`
(`HKLM\SOFTWARE\bsafe\Config`, REG_DWORD) tells agent HTTP clients
(report push, activity, heartbeat, command poll, WebSocket upgrade) to
skip TLS certificate validation for the Manager URL. This is the
supported operator control for self-signed or private-CA Manager
certificates (common on internal networks). Set via Agent Manage tab or
`bsafe set-server --dont-verify-cert`.

**Per-repo bsafe.bst (release builds):** `<skip_cert_verify>` inside
`<server>` is ignored in release builds unless compiled with
`-DBSAFE_DEV_TLS_BYPASS=1`. Do not rely on repo-level skip flags for
Manager TLS in production; use the registry DWORD instead.

License-server TLS bypass (`--dont-verify-cert` on `license-activate`
/ `license-refresh`) is a separate dev-build gate; see `cmd_license.cpp`.

### D4: No silent agent token rotation on header mismatch

If an agent presents a wrong `X-Agent-Token`, the manager returns 401
and does NOT rotate the stored token to the presented one. To rotate,
either (a) the admin clears the token in the manager UI and the next
enrollment installs a fresh one, or (b) the agent presents a valid
enrollment proof during `bsafe set-server`.

### D5: Explicit protocol version negotiation

Agents send `X-Protocol-Version: 1` on all Manager HTTP calls and include
`protocol_version` in JSON bodies for register, heartbeat, and WebSocket
hello frames. The manager validates JSON `protocol_version` on
`POST /api/register` and `POST /api/heartbeat` (and on WebSocket upgrade)
against `[kProtocolVersionMin, kProtocolVersionCurrent]` and responds
with HTTP 426 when out of range.

`/api/report`, `/api/activity`, and command ack/result bodies do not
carry `protocol_version`; they rely on the header for observability only.
The manager does not reject those routes based on protocol version today.

To accept older agents during a rolling upgrade, lower
`kProtocolVersionMin` in `bsafe_manager/src/main.cpp`.

### D6: Stable per-machine identity (DPAPI-protected GUID)

The agent now uses a DPAPI-encrypted GUID stored in
`HKLM\SOFTWARE\bsafe\Config\MachineIdProtected` as its canonical
machine ID for `X-Machine`, register, heartbeat, and command polling.
The NetBIOS name continues to be sent as `label` for display purposes.

The GUID is generated on first run and persists across hostname
changes, VM clones (different SIDs), and re-imaging that preserves
the registry. To force a fresh identity (for example, during VM
template provisioning), delete both
`MachineIdProtected` and `MachineIdPlain` from the registry before
the next agent start.

### D7: Agent refuses duplicate command IDs

The agent persists in-flight command IDs in
`%PROGRAMDATA%\bsafe\cmd_dedup.txt` (capped at the most recent
~10000 IDs) and refuses to execute any command whose ID is already in
the cache. The duplicate is acknowledged with a `completed` result
that explicitly states the command was deduplicated. This makes
"resend last command" buttons in the manager UI safe.

### D8: JSON-aware secret masking

Secret redaction is now a token-walking JSON parser that masks the
entire value of any key matching the secret-field allowlist
(`token`, `password`, `secret`, `api_key`, ...). It correctly handles
nested objects, arrays, escapes, and numeric values.

There is no opt-out. To add a new secret field, edit
`kSecretFieldNames` in `bsafe_manager/src/main.cpp`.

## Manager / Dashboard Resiliency (Phase E)

### E1: Stuck-command timeout (default 30 minutes)

Commands that have been in the `running` state for more than 30
minutes AND whose agent has not sent a heartbeat in the last 90
seconds are automatically marked `failed` and a `command_timeout`
event is broadcast to the dashboard. The threshold is hard-coded at
hardening time; raise it in `bsafe_manager/src/main.cpp` if you have
legitimately long-running commands.

### E2: Dashboard `resync` on outbox overflow

If the manager's per-dashboard-client outbox exceeds the high-water
mark (256 messages), it discards the backlog and sends a single
`{"type":"resync", "reason":"outbox_overflow", "current_seq":N}`
frame instead of dropping the WebSocket connection. The dashboard JS
treats this as a hint to do a full `/api/*` refresh and re-anchor
its sequence cursor.

### E3: Dashboard event sequence numbers + delta-since-seq on reconnect

Every broadcast carries a monotonic `seq` field. On reconnect, the
dashboard sends `{"type":"resume", "last_seq":N}` and the manager
replays everything newer than N from a 2048-event ring buffer
(filtered by the user's machine scope). If N is older than the
oldest entry in the ring, the manager replies with
`{"type":"resume_failed", "reason":"out_of_window"}` and the
dashboard falls back to a full refresh.

### E4: Recovery Media UI confirms shutdown / restart

The toolbar shut down and restart icons in the WinPE recovery UI
now show a Yes/No confirmation dialog that warns the user about
in-flight restores. There is no opt-out.

The `BSAFE_RECOVERY_MEDIA` preprocessor define correctly gates every
PE-only file (`MainWindow.RecoveryMediaUi.cs`,
`MainWindow.RecoveryDriversUi.cs`, `MainWindow.RecoveryNetworkUi.cs`,
`RecoveryEnvironment.cs`, `PeUncConnection.cs`, the recovery branches
in shared files, and the `RecoveryMedia\` content items). Non-PE
builds exclude all of this at the preprocessor level.

### E5: Service stop never publishes `<latest>` for a partial snapshot

`SERVICE_CONTROL_STOP` sets `g_stopping`, which causes
`RunBsafeStream`'s cancel callback to fire and `TerminateProcess()`
the bsafe.exe child. Combined with A1's atomic pointer commit and
the new in-process cancel guard inside
`commit_latest_pointer_or_throw()`, no service stop scenario can
publish a partial snapshot as the default for restore. See the
inline comment in `bsafe_service/src/service_main.cpp` for the
detailed invariant.

## Deferred architectural items (security review 2026-04)

Three findings from the spring 2026 security review require multi-component
protocol changes and were intentionally deferred from the in-cycle fixes.
They are tracked here so they are not lost in code search results.

### P1: Manager-issued attestation token for agent identity

Today an agent proves itself to the manager with a long-lived API key
stored in the registry. Anyone who can read `HKLM\Software\bsafe\Config`
on the agent box (local admin, backup, malware) can lift that key and
impersonate the agent from any network. The fix is to add a short-lived,
manager-signed attestation token bound to a per-machine key pair the
agent generates on first run and stores in DPAPI / the TPM, then have the
manager validate the token signature on every call.

Why deferred: requires a wire-protocol change in both directions, a new
public-key registration handshake, and a fleet rollover (agent first or
manager first will leave one side rejecting the other). Plan a single
release window for this.

### P7: Manifest signing for backup snapshots

`bsafe.bst` and the per-snapshot manifests are currently integrity-checked
with SHA-256 only. An attacker with write access to the repo (NAS, S3
bucket, fileshare) can rewrite a manifest and the agent will happily
restore the modified content. The fix is to sign each manifest with the
license/manager-issued private key and validate the signature during
restore. Recovery media must ship the public key it was built with.

Why deferred: requires a key-management story for offline recovery media,
backward-compat handling for repos created by older agents, and a
documented rotation procedure.

### T3: Signed remote commands

The manager sends remote commands to the agent over an authenticated TLS
channel, but the command payload itself is not signed. A bug or malicious
write in the command queue (or a future change that exposes the queue
over a less-trusted channel) could invoke `restore`, `clear-cache`, or
service install/remove on every agent at once. The fix is to require each
command to carry a manager signature over `(target_machine_id, nonce,
command_kind, args_hash, expires_at)` and have the agent reject unsigned
or expired commands.

Why deferred: needs a new key-distribution channel between manager and
agent (P1's attestation infra is the natural fit) and a rolling policy
for the agent: warn-only first, then enforce.

## Tests

The Linux recovery suite (`ctest --test-dir build`) now includes:

- `bsafe-recovery-c1-traversal-guard` (C1)
- `bsafe-recovery-restore-golden` extended snapshot (C6)

The C# build-integrity suite
(`tests/BSAFE.BuildIntegrity.Tests/BsafeStrictDefaultsTests.cs`)
covers B1, B2, B3, C2, C3, and C5 by exercising the Release
`bsafe.exe` against the in-tree fixture repo.

D1, D2, D5, and D7 require a running manager and are exercised by the
inline asserts in `bsafe_manager/src/main.cpp` plus the manual smoke
checklist in `docs/developer/ops/RUNTIME_SMOKE_CHECKLIST.html`.
