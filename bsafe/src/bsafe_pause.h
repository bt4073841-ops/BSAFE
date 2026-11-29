#pragma once

#include <string>

struct Args;

// Pause/resume for backup when run by the service. When args.pauseToken is non-empty,
// InitPause opens the named events (service creates them before launching BSAFE).
// CheckPause() returns when not paused or after resume; if pause was requested it blocks
// until the service signals resume. Call CheckPause at safe points in the backup loop
// (same places g_cancel is checked). Emits PHASE paused / resumed when telemetryOutput.
namespace Pause {
  bool InitPause(const std::string& token);
  void CheckPause(const Args& args);
  void CleanupPause();
}
