#include "bsafe_pause.h"
#include "args.h"
#include "bsafe_common.h"
#include "bsafe_machine_output.h"

#include <windows.h>
#include <string>

namespace Pause {

static HANDLE g_hPauseRequested = nullptr;
static HANDLE g_hResumeRequested = nullptr;
static HANDLE g_hWeArePaused = nullptr;

static std::wstring event_name(const std::string& token, const char* suffix) {
  std::string s = "BSAFE_Pause_";
  s += suffix;
  s += "_";
  s += token;
  return widen(s);
}

bool InitPause(const std::string& token) {
  if (token.empty()) return true;
  CleanupPause();
  const DWORD access = EVENT_MODIFY_STATE | SYNCHRONIZE;
  g_hPauseRequested = OpenEventW(access, FALSE, event_name(token, "PauseRequested").c_str());
  g_hResumeRequested = OpenEventW(access, FALSE, event_name(token, "ResumeRequested").c_str());
  g_hWeArePaused = OpenEventW(access, FALSE, event_name(token, "WeArePaused").c_str());
  if (!g_hPauseRequested || !g_hResumeRequested || !g_hWeArePaused) {
    CleanupPause();
    return false;
  }
  return true;
}

void CleanupPause() {
  if (g_hPauseRequested) { CloseHandle(g_hPauseRequested); g_hPauseRequested = nullptr; }
  if (g_hResumeRequested) { CloseHandle(g_hResumeRequested); g_hResumeRequested = nullptr; }
  if (g_hWeArePaused) { CloseHandle(g_hWeArePaused); g_hWeArePaused = nullptr; }
}

void CheckPause(const Args& args) {
  if (args.pauseToken.empty() || !g_hPauseRequested || !g_hResumeRequested || !g_hWeArePaused)
    return;
  if (WaitForSingleObject(g_hPauseRequested, 0) != WAIT_OBJECT_0)
    return;
  if (args.telemetryOutput) Machine::phase(true, "paused", 0, 0);
  SetEvent(g_hWeArePaused);
  WaitForSingleObject(g_hResumeRequested, INFINITE);
  ResetEvent(g_hResumeRequested);
  ResetEvent(g_hPauseRequested);
  ResetEvent(g_hWeArePaused);
  if (args.telemetryOutput) Machine::phase(true, "resumed", 0, 0);
}

}  // namespace Pause
