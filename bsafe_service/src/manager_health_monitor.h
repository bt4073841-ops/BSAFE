// Copyright (C) BSAFE Software
//
// ManagerHealthMonitor: thread-safe tracker for "how is the agent's
// connection to the Manager doing right now?"
//
// The service emits two pieces of state about the Manager link:
//   * the wall-clock tick of the most recent successful heartbeat
//     (used by the UI's "manager connected since N seconds ago" indicator
//     and by the auto-reconnect logic to decide whether to back off), and
//   * the last comm error string (rate-limited, capped, shown in the UI
//     so operators can see exactly what failed instead of a generic 401).
//
// Both are touched from the agent comm thread (good case) and from the
// per-IPC verb handler (read case), so they must be serialized. The
// previous code open-coded the mutex + atomic + string at file scope; this
// class is the obvious home.

#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

namespace bsafe::service {

class ManagerHealthMonitor {
 public:
  ManagerHealthMonitor() = default;
  ManagerHealthMonitor(const ManagerHealthMonitor&) = delete;
  ManagerHealthMonitor& operator=(const ManagerHealthMonitor&) = delete;

  // Record a transport-level failure. The string is capped to 480 bytes
  // (matches the IPC envelope budget so the UI can render it without
  // truncation surprises).
  void record_comm_error(std::string msg);

  // Last recorded comm error, or empty if the link is currently healthy.
  std::string last_comm_error() const;

  // Mark a successful heartbeat: clears the last_comm_error and updates
  // the heartbeat tick. Called from the WS / HTTP poll path whenever the
  // Manager replies successfully.
  void touch_heartbeat_ok();

  // GetTickCount64() value of the most recent successful heartbeat. Zero
  // means "never seen a successful heartbeat since service start."
  std::uint64_t last_heartbeat_tick() const {
    return last_heartbeat_ok_tick_.load(std::memory_order_relaxed);
  }

 private:
  std::atomic<std::uint64_t> last_heartbeat_ok_tick_{0};
  mutable std::mutex err_mtx_;
  std::string last_comm_error_;
};

}  // namespace bsafe::service
