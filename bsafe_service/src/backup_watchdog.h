// Copyright (C) BSAFE Software
//
// BackupProgressWatchdog: the no-progress / snapshot-stall kill policy used
// by every scheduled or manual `bsafe backup` run.
//
// Background. There are two failure modes the service watchdog has to catch:
//   1. The VSS snapshot phase deadlocks (some writers misbehave) and we
//      never reach the data phase. Kill at ~8 min and retry with
//      --vss-no-writers.
//   2. The backup is actually streaming but the data phase has not made any
//      forward progress for a long time (typically a wedged SMB connection).
//      Kill at ~60 min.
// A pure wall-clock ceiling is also enforced by BsafeCore::RunBsafeStream
// (24h) so a truly runaway child cannot block the service forever.
//
// The previous design open-coded all three thresholds plus the per-run state
// (startTick, lastProgressTick, lastProgressBytes, reachedDataPhase, two
// "triggered" bools) inside two identical lambdas in service_main.cpp. That
// duplication is why this audit cycle found that the no-progress threshold
// existed in one place but not the other. The new design has one state
// machine, owned by an instance whose lifetime exactly matches the child
// process run.

#pragma once

#include <windows.h>  // ULONGLONG

#include <chrono>
#include <cstdint>

namespace bsafe::service {

struct WatchdogConfig {
  // Hard ceiling on a single bsafe.exe backup run. Enforced by
  // BsafeCore::RunBsafeStream's own timeout argument; exposed here so the
  // caller can pass it through without duplicating the constant.
  std::chrono::milliseconds absolute_timeout{std::chrono::hours{24}};

  // Kill if we haven't transitioned to the data phase within this window.
  // Applied only when `enable_snapshot_stall` is true (the first attempt).
  std::chrono::milliseconds snapshot_phase_stall{std::chrono::minutes{8}};

  // After the data phase has started, kill if PROGRESS has not advanced for
  // this long. Tolerates slow but real backups (cold SMB, big pack flushes).
  std::chrono::milliseconds no_progress_kill{std::chrono::minutes{60}};
};

struct WatchdogDecision {
  bool kill = false;
  bool snapshot_stall_triggered = false;
  bool progress_stall_triggered = false;
};

class BackupProgressWatchdog {
 public:
  explicit BackupProgressWatchdog(WatchdogConfig cfg = {},
                                  bool enable_snapshot_stall = true)
      : cfg_(cfg),
        enable_snapshot_stall_(enable_snapshot_stall),
        start_tick_(GetTickCount64()),
        last_progress_tick_(start_tick_) {}

  // Called from RunBsafeStream's per-telemetry-line callback. `current_bytes`
  // is mt.currentBytes; `in_data_phase` is the result of
  // is_backup_data_phase(mt.phase). Updates the last-progress markers if
  // bytes advanced and latches reached_data_phase_ once we have entered it.
  void on_progress(std::uint64_t current_bytes, bool in_data_phase) {
    if (in_data_phase) reached_data_phase_ = true;
    if (current_bytes > last_progress_bytes_) {
      last_progress_bytes_ = current_bytes;
      last_progress_tick_ = GetTickCount64();
    }
  }

  // Called from RunBsafeStream's periodic poll. Returns whether the child
  // should be killed and, if so, which trigger fired. Latches both triggers
  // so the caller can inspect them after RunBsafeStream returns.
  WatchdogDecision check() {
    WatchdogDecision d;
    const ULONGLONG now = GetTickCount64();
    // chrono::milliseconds::count() returns int64_t; convert to the unsigned
    // tick domain after clamping negatives (shouldn't happen with our
    // defaults, but defensive against a future caller passing a negative
    // duration by mistake).
    const ULONGLONG snapshot_thresh =
        cfg_.snapshot_phase_stall.count() < 0 ? 0
            : static_cast<ULONGLONG>(cfg_.snapshot_phase_stall.count());
    const ULONGLONG no_progress_thresh =
        cfg_.no_progress_kill.count() < 0 ? 0
            : static_cast<ULONGLONG>(cfg_.no_progress_kill.count());
    if (enable_snapshot_stall_ && !reached_data_phase_ &&
        ms_since(start_tick_, now) >= snapshot_thresh) {
      snapshot_stall_triggered_ = true;
      d.kill = true;
      d.snapshot_stall_triggered = true;
      return d;
    }
    if (reached_data_phase_ &&
        ms_since(last_progress_tick_, now) >= no_progress_thresh) {
      progress_stall_triggered_ = true;
      d.kill = true;
      d.progress_stall_triggered = true;
      return d;
    }
    return d;
  }

  // Post-run accessors. Useful for the caller's audit log line and for
  // distinguishing "child exited with 130 due to user cancel" from "child
  // exited with 130 because we killed it for stalling."
  bool snapshot_stall_triggered() const noexcept { return snapshot_stall_triggered_; }
  bool progress_stall_triggered() const noexcept { return progress_stall_triggered_; }

  std::chrono::milliseconds absolute_timeout() const noexcept {
    return cfg_.absolute_timeout;
  }
  std::chrono::milliseconds no_progress_threshold() const noexcept {
    return cfg_.no_progress_kill;
  }

 private:
  static ULONGLONG ms_since(ULONGLONG since_tick, ULONGLONG now_tick) {
    // GetTickCount64 is monotonic on Windows; subtraction is safe but we
    // still clamp the underflow case to 0 to be defensive against time
    // adjustment surprises.
    return (now_tick >= since_tick) ? (now_tick - since_tick) : 0;
  }

  WatchdogConfig cfg_;
  bool enable_snapshot_stall_;
  ULONGLONG start_tick_;
  ULONGLONG last_progress_tick_;
  std::uint64_t last_progress_bytes_ = 0;
  bool reached_data_phase_ = false;
  bool snapshot_stall_triggered_ = false;
  bool progress_stall_triggered_ = false;
};

}  // namespace bsafe::service
