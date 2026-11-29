// Copyright (C) BSAFE Software
//
// Watcher: minifilter save events when bsafe_liveguard.sys is loaded, else
// ReadDirectoryChangesW on parents of tracked files. Filter events capture
// immediately. RDCW keeps a 500ms debounce so one Word temp+replace is one
// copy when the filter is not loaded. A slow fallback sweep covers misses.

#pragma once

namespace bsafe::service {

// Start once from service main. Safe to call repeatedly (no-op if running).
void StartLiveGuardWatcher();
void StopLiveGuardWatcher();

}  // namespace bsafe::service
