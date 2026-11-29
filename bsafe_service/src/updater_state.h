// Copyright (C) BSAFE Software
//
// UpdaterStateStore: thread-safe load/save of updater_state.txt.
//
// updater_state.txt holds the agent's pending update offer (advertised by
// the Manager or auto-discovered), the rollback package path, and the last
// failure message. It is read by the IPC `update_check` / `update_apply` /
// `update_rollback` handlers and the background update-check thread, so
// every read/modify/write must be serialized.
//
// Writes go through an atomic .tmp.PID + MoveFileExW(..., WRITE_THROUGH)
// rename so a crash mid-write leaves the previous good state intact.
//
// The store deliberately does NOT log on failure. Errors flow back to the
// caller via the `err_out` parameter so the audit log message can be
// attributed to the IPC verb / thread that triggered the write.

#pragma once

#include <filesystem>
#include <mutex>
#include <string>

namespace bsafe::service {

// Persisted shape of updater_state.txt. Every field is a plain string; the
// file format is `key=value\n` per line. Unknown keys on read are ignored
// for forward-compat with future writers.
//
// Field names use historical camelCase rather than snake_case so existing
// call sites in service_main.cpp do not need a 99-place rename today; a
// follow-up cleanup can normalize the style once Task 1 is complete.
struct UpdateState {
  std::string pendingVersion;
  std::string pendingChannel;
  std::string pendingUrl;
  std::string pendingSha256;
  std::string pendingNotes;
  std::string rollbackPackage;
  std::string lastGoodPackage;
  std::string lastFromVersion;
  std::string lastError;
  std::string lastPolicyMode;
  std::string lastScheduleUtc;
};

class UpdaterStateStore {
 public:
  explicit UpdaterStateStore(std::filesystem::path path);
  UpdaterStateStore(const UpdaterStateStore&) = delete;
  UpdaterStateStore& operator=(const UpdaterStateStore&) = delete;

  // Reads the state file into `out`. Returns true on success, false if the
  // file does not exist or could not be opened. `out` is always reset to
  // default first, so a missing file produces a clean empty state.
  bool load(UpdateState& out) const;

  // Atomically replaces the state file. Returns true on success; on failure
  // `*err_out` (if non-null) is populated with a brief human-readable reason
  // suitable for an audit log line.
  bool save(const UpdateState& s, std::string* err_out = nullptr);

 private:
  std::filesystem::path path_;
  mutable std::mutex mtx_;
};

}  // namespace bsafe::service
