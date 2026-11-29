// Copyright (C) BSAFE Software
//
// UpdateStatusTracker: thread-safe holder for the agent's self-update
// status string plus the correlation id assigned to the in-flight
// update operation.
//
// The status string is a small finite vocabulary the IPC and manager
// consume directly:
//   "idle"             startup default
//   "checking"         /api/updates/check is in flight
//   "update_available" last check reported a newer version
//   "up_to_date"       last check reported no update
//   "check_failed"     last check returned non-2xx or malformed JSON
//   "downloading"      MSI download in flight
//   "download_failed"  MSI download or hash mismatch
//   "verify_failed"    Authenticode / sha256 / signing-policy reject
//   "installing"       msiexec /i in flight
//   "install_failed"   msiexec returned non-zero
//   "health_check"     post-install IPC ping in flight
//   "health_failed"    post-install ping never succeeded
//   "applied"          installation succeeded and health probe passed
//   "rolling_back"     rollback msiexec in flight
//   "rollback_failed"  rollback msiexec returned non-zero
//   "rolled_back"      rollback installer succeeded
//
// Correlation id semantics: the FIRST writer wins. The update flow
// runs as a multi-step sequence (check -> apply -> health) and the
// IPC verbs let an operator drive it from either the agent UI or the
// manager. We want all log lines and result reports for one logical
// "update an agent" operation to share an id, so the value is sticky
// until the next service restart (or an explicit Reset()).

#pragma once

#include <mutex>
#include <string>

namespace bsafe::service {

class UpdateStatusTracker {
 public:
  void SetStatus(std::string s) {
    std::lock_guard<std::mutex> lock(mtx_);
    status_ = std::move(s);
  }

  std::string Status() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return status_;
  }

  // Sticky setter: the first non-empty assignment wins until Reset().
  // Mirrors the historical set_update_correlation() semantics so a
  // late-arriving IPC retry can't overwrite the first request's id.
  void SetCorrelation(const std::string& s) {
    std::lock_guard<std::mutex> lock(mtx_);
    if (correlation_.empty()) correlation_ = s;
  }

  std::string Correlation() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return correlation_;
  }

  // Clear both fields. Intended for tests; production code leaves the
  // tracker alone for the lifetime of the service.
  void Reset() {
    std::lock_guard<std::mutex> lock(mtx_);
    status_ = "idle";
    correlation_.clear();
  }

 private:
  mutable std::mutex mtx_;
  std::string status_ = "idle";
  std::string correlation_;
};

}  // namespace bsafe::service
