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
//      Kill after the configured no-progress window (default 4h).
//   3. Seal/commit/pack flush on SMB can hold the byte counter flat while
//      Windows makes remote writes durable. Use a longer flush-phase window
//      (default 6h) before killing.
// A pure wall-clock ceiling is also enforced by BsafeCore::RunBsafeStream
// (default 7 days, registry-tunable) so a truly runaway child cannot block
// the service forever.

#pragma once

#include <windows.h>  // ULONGLONG

#include <chrono>
#include <cstdint>
#include <string>

namespace bsafe::service {

struct WatchdogConfig {
  // Hard ceiling on a single bsafe.exe backup run. Enforced by
  // BsafeCore::RunBsafeStream's own timeout argument; exposed here so the
  // caller can pass it through without duplicating the constant.
  std::chrono::milliseconds absolute_timeout{std::chrono::hours{168}};

  // Kill if we haven't transitioned to the data phase within this window.
  // Applied only when `enable_snapshot_stall` is true (the first attempt).
  std::chrono::milliseconds snapshot_phase_stall{std::chrono::minutes{30}};

  // After the data phase has started, kill if PROGRESS has not advanced for
  // this long. Tolerates slow but real backups (cold SMB, big pack flushes).
  std::chrono::milliseconds no_progress_kill{std::chrono::minutes{240}};

  // Seal/commit/pack_store: byte counter may not move while SMB flush runs.
  std::chrono::milliseconds flush_phase_stall{std::chrono::minutes{360}};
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
  // `activity_without_bytes` is set when STATS2 (or similar) proves the child
  // is still alive even though PROGRESS bytes are flat (slow SMB read/flush).
  void on_progress(std::uint64_t current_bytes, bool in_data_phase,
                   const std::string& phase = {},
                   bool activity_without_bytes = false) {
    if (!phase.empty()) current_phase_ = phase;
    if (in_data_phase) reached_data_phase_ = true;
    if (current_bytes != last_progress_bytes_) {
      // Accept decreases too: SMB recovery rewinds done bytes and the next
      // PROGRESS line will report a lower value than the pre-drop peak.
      last_progress_bytes_ = current_bytes;
      last_progress_tick_ = GetTickCount64();
    } else if (activity_without_bytes || is_flush_phase(current_phase_)) {
      last_progress_tick_ = GetTickCount64();
    }
  }

  // Called from RunBsafeStream's periodic poll. Returns whether the child
  // should be killed and, if so, which trigger fired. Latches both triggers
  // so the caller can inspect them after RunBsafeStream returns.
  WatchdogDecision check() {
    WatchdogDecision d;
    const ULONGLONG now = GetTickCount64();
    const ULONGLONG snapshot_thresh = ms_from_cfg(cfg_.snapshot_phase_stall);
    const ULONGLONG no_progress_thresh = ms_from_cfg(cfg_.no_progress_kill);
    const ULONGLONG flush_thresh = ms_from_cfg(cfg_.flush_phase_stall);
    // pack_store / SMB flush can legitimately run long before backup_data starts.
    // Always enforce snapshot stall (including retry runs where the service
    // disables auto-retry): a --vss-no-writers retry that still never reaches
    // the data phase must not sit until the absolute timeout.
    if (!reached_data_phase_ && !is_flush_phase(current_phase_) &&
        ms_since(start_tick_, now) >= snapshot_thresh) {
      snapshot_stall_triggered_ = true;
      d.kill = true;
      d.snapshot_stall_triggered = true;
      return d;
    }
    if (reached_data_phase_) {
      const ULONGLONG stall_thresh =
          is_flush_phase(current_phase_) ? flush_thresh : no_progress_thresh;
      if (ms_since(last_progress_tick_, now) >= stall_thresh) {
        progress_stall_triggered_ = true;
        d.kill = true;
        d.progress_stall_triggered = true;
        return d;
      }
    }
    return d;
  }

  bool snapshot_stall_triggered() const noexcept { return snapshot_stall_triggered_; }
  bool progress_stall_triggered() const noexcept { return progress_stall_triggered_; }

  std::chrono::milliseconds absolute_timeout() const noexcept {
    return cfg_.absolute_timeout;
  }
  std::chrono::milliseconds no_progress_threshold() const noexcept {
    return cfg_.no_progress_kill;
  }
  std::chrono::milliseconds flush_phase_threshold() const noexcept {
    return cfg_.flush_phase_stall;
  }
  bool last_stall_was_flush_phase() const noexcept {
    return progress_stall_triggered_ && is_flush_phase(current_phase_);
  }

 private:
  static bool is_flush_phase(const std::string& phase) {
    if (phase.empty()) return false;
    if (phase == "seal" || phase == "commit" || phase == "finalize" ||
        phase == "pack_store" || phase == "gc" || phase == "retention" ||
        phase == "index_checksum")
      return true;
    if (phase.rfind("smb_", 0) == 0) return true;
    if (phase.rfind("gc_", 0) == 0 || phase.rfind("repack_", 0) == 0) return true;
    return phase.find("flush") != std::string::npos;
  }

  static ULONGLONG ms_from_cfg(std::chrono::milliseconds ms) {
    if (ms.count() < 0) return 0;
    return static_cast<ULONGLONG>(ms.count());
  }

  static ULONGLONG ms_since(ULONGLONG since_tick, ULONGLONG now_tick) {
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
  std::string current_phase_;
};

}  // namespace bsafe::service
