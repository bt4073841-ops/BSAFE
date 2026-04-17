#pragma once
#include "args.h"
#include "bsafe_common.h"

struct GcOptions {
  bool dryRun = false;            // when true: enumerate planned deletions, do not delete or rewrite index
  bool allowEmptyRepo = false;    // when true: bypass the "never delete the last surviving snapshot per volume" guard
};

// Core GC logic (retention + pack cleanup). Used by cmd_gc and by backup --gc-after.
// keepDays is internally clamped to >= 1 to defend against 0-valued repo XML.
int RunGc(const fs::path& repoRoot, uint32_t keepDays, bool keepLatest, bool telemetryOutput,
          const GcOptions& opts = GcOptions{});

int cmd_gc(const Args& args);
