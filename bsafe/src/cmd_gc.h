#pragma once
#include "args.h"
#include "bsafe_common.h"

#include <functional>

struct GcOptions {
  bool dryRun = false;            // when true: enumerate planned deletions, do not delete or rewrite index
  bool allowEmptyRepo = false;    // when true: bypass the "never delete the last surviving snapshot per volume" guard
  bool forceFullSweep = false;    // skip early-out; rebuild live set / scan packs
  bool emitResult = true;         // false when nested under backup --gc-after (backup owns RESULT)
  bool skipOrphanSweep = false;   // after a successful backup, skip the daily index orphan scan
  const char* telemetryPhase = "gc";

  // Optional cooperative-cancel hook. RunGc polls this at safe points (between
  // files during the big scans and in the index-rewrite loop). When it returns
  // true, GC aborts cleanly BEFORE the atomic index swap so the repo is never
  // left half-pruned; the RepoLock is released on unwind. This lets a caller
  // (or the service) stop a wedged retention run without a hard TerminateProcess
  // that would otherwise leave repo.lock / bsafe.bst.lock orphaned.
  std::function<bool()> shouldCancel;
};

// Core GC logic (retention + pack cleanup). Used by cmd_gc and by backup --gc-after.
// keepDays is internally clamped to >= 1 to defend against 0-valued repo XML.
//
// When telemetryOutput is true, RunGc emits PHASE / PROGRESS lines for every
// stage (gc_scan, gc_liveset, gc_index, gc_packs, gc_manifests, gc_finalize)
// plus a throttled progress heartbeat during the long index/pack loops. This is
// what makes retention observable to the service watchdog and the UI: without
// it a long GC on a slow share looks identical to a dead process.
int RunGc(const fs::path& repoRoot, uint32_t keepDays, bool keepLatest, bool telemetryOutput,
          const GcOptions& opts = GcOptions{});

// Fold a just-committed .bsm into repo/gc/gc_refs.bsb. Caller must hold
// RepoLock (backup already does at commit). If the cache is missing and
// other snapshots already exist, this is a no-op; RunGc seeds the full
// keep set once so later backups only add the new snapshot.
void NoteCommittedManifestForGc(const fs::path& repoRoot, const fs::path& manifestPath);

int cmd_gc(const Args& args);
