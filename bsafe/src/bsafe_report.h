#pragma once
#include "bsafe_common.h"
#include <cstdint>
#include <string>
#include <vector>

// Per-run report. After every major operation (backup, restore, verify, gc,
// repack) a RunReport is written to:
//   1. JSON file in repo/reports/
//   2. Windows Application Event Log (source "BSAFE")
//   3. bsafe.bst <last_run> summary
//   4. Synchronous HTTP POST to configured Manager (if URL + Connection Key set)

struct RunReport {
  std::string operation;        // "backup", "restore", "verify", "gc", "repack"
  std::string result;           // "success", "warning", "failure"
  std::string machine;
  std::string volume;
  std::string planName;
  std::string planType;
  std::string manifest;
  std::string mode;
  std::string startedUtc;       // ISO 8601 UTC
  std::string finishedUtc;
  uint64_t durationSeconds = 0;
  uint64_t bytesProcessed = 0;
  uint64_t chunksNew = 0;
  uint64_t chunksReused = 0;
  uint64_t chunksOk = 0;
  uint64_t chunksBad = 0;
  uint64_t itemsDeleted = 0;
  uint64_t itemsKept = 0;
  std::string errorMessage;
  std::vector<std::string> warnings;
};

namespace Report {

// SECURITY (D5): wire protocol version that this agent build speaks to the
// manager. Bump on any breaking change to register/heartbeat/command JSON or
// WS frame semantics. The manager rejects requests outside its own supported
// [min, current] range with HTTP 426 Upgrade Required, so an out-of-date
// agent fails loudly instead of silently sending mis-shaped payloads.
constexpr int kAgentProtocolVersion = 1;

// Serialize a report to JSON.
std::string ToJson(const RunReport& r);

// Parse a JSON report.
RunReport FromJson(const std::string& json);

// Submit a report to all destinations (JSON file, Event Log, bsafe.bst, HTTP).
// repoRoot may be empty (Event Log and HTTP still written).
void Submit(const fs::path& repoRoot, const RunReport& r);

// Load reports from repo/reports/. Newest first. maxCount 0 = unlimited.
std::vector<RunReport> LoadReports(const fs::path& repoRoot, size_t maxCount = 0);

// Keep at most maxKeep report files.
void PruneReports(const fs::path& repoRoot, size_t maxKeep = 100);

// Read/write last_run summary in bsafe.bst.
bool ReadLastRunFromBst(const fs::path& repoRoot, RunReport& out);

// Update ONLY the bsafe.bst <last_run> summary (no JSON report, Event Log,
// HTTP push, or email). Used by the service to record a truthful outcome for a
// backup child it had to terminate (watchdog kill), which the engine itself
// never got to write because it was force-killed mid-run. Without this the
// repo's own last-run record keeps showing the previous successful run.
bool WriteLastRunOnly(const fs::path& repoRoot, const RunReport& r);

// Server config stored in bsafe.bst <server> section.
struct ServerConfig {
  std::string url;     // e.g. https://dashboard:8443
  std::string apiKey;
  bool skipCertVerify = false; // --dont-verify-cert: skip TLS certificate validation
  // SECURITY (D1): per-agent token issued by the manager on enrollment.
  // Stored in HKLM (DPAPI-protected AgentToken) and sent as X-Agent-Token on
  // every subsequent /api/* request so the manager can authenticate that the
  // request really came from the previously-enrolled agent for this machine.
  std::string agentToken;
  // Transient first-enrollment secret. It is never persisted.
  std::string pairingSecret;
};

// Legacy no-op: agent tokens are persisted to HKLM via set-server / heartbeat.
bool SaveAgentToken(const fs::path& repoRoot, const std::string& token);

bool ReadServerConfig(const fs::path& repoRoot, ServerConfig& out);
bool WriteServerConfig(const fs::path& repoRoot, const ServerConfig& cfg);
bool ClearServerConfig(const fs::path& repoRoot);

// Machine-level Manager URL, API key, TLS skip flag, and agent token from
// HKLM\SOFTWARE\bsafe\Config (canonical read path for all agent HTTP).
bool ReadMachineServerConfig(ServerConfig& out);

// Merge HKLM machine config with optional per-repo bsafe.bst <server> URL.
bool ReadEffectiveServerConfig(const fs::path& repoRoot, ServerConfig& out);

// Trim trailing slashes and upgrade http:// to https:// (Manager is HTTPS-only).
std::string NormalizeManagerUrl(std::string url);

// POST /api/report synchronously. Returns true on HTTP 200. Used by Submit
// and by the service when a backup child was killed before it could push.
bool PushRunReportHttp(const fs::path& repoRoot, const RunReport& r);

// Test connection to a dashboard server and register this agent.
// Returns true if the server responded successfully.
// On success, serverVersion is filled with the server's version string.
// On failure, errorMsg describes what went wrong.
struct RegisterResult {
  bool ok = false;
  std::string serverVersion;
  std::string agentToken;
  std::string errorMsg;
};
RegisterResult TestAndRegister(const ServerConfig& cfg, const std::string& repoPath,
                               const std::string& planName = "default",
                               const std::string& planType = "incremental");

// Remove an agent registration from dashboard server.
// Returns true when server confirms success.
// On failure, errorMsg contains context.
bool UnregisterAgent(const ServerConfig& cfg, const std::string& repoPath,
                     const std::string& machine, const std::string& planName,
                     std::string& errorMsg);

// Live activity notification sent to dashboard server at operation start/end.
// status: "running", "success", "failure", "cancelled"
struct ActivityEvent {
  std::string operation;      // "backup", "restore", "verify", "gc", "repack"
  std::string status;         // "running", "success", "failure", "cancelled"
  std::string machine;
  std::string volume;
  std::string planName;
  std::string planType;
  std::string phase;          // current phase (e.g. "snapshot", "backup_data")
  std::string timestampUtc;   // ISO 8601 UTC
  uint64_t bytesProcessed = 0;
  int progressPct = -1;       // -1 = unknown
  std::string errorMessage;
};

// Push a live activity event to the dashboard server (synchronous POST).
// Reads server config from HKLM and/or bsafe.bst.
void PushActivity(const fs::path& repoRoot, const ActivityEvent& ev);

// Push a live activity event using explicit server config (for use when
// repoRoot is not readily available but config is already loaded).
void PushActivityDirect(const ServerConfig& cfg, const ActivityEvent& ev);

// Remote command from dashboard server.
struct RemoteCmd {
  std::string id;
  std::string command;   // backup, verify, gc, repack, status, diag
  std::string args;      // extra args
  std::string planName;  // target plan
};

// Poll the server for pending commands for this machine.
// Returns a list of pending commands (may be empty).
std::vector<RemoteCmd> PollCommands(const ServerConfig& cfg, const std::string& machine,
                                    const std::string& planName = "");

// Acknowledge a command (marks it as running on the server). The machine name
// must be provided so the manager can confirm the call comes from the agent
// the command was queued for (D1).
void AckCommand(const ServerConfig& cfg, const std::string& machine, const std::string& cmdId);

// Report command result back to the server. The machine name must be
// provided so the manager can authenticate the call (D1).
void ReportCommandResult(const ServerConfig& cfg, const std::string& machine,
                         const std::string& cmdId,
                         const std::string& status, const std::string& message);

} // namespace Report
