#pragma once
#include "args.h"
#include "bsafe_common.h"

// Core GC logic (retention + pack cleanup). Used by cmd_gc and by backup --gc-after.
int RunGc(const fs::path& repoRoot, uint32_t keepDays, bool keepLatest, bool telemetryOutput);

int cmd_gc(const Args& args);
