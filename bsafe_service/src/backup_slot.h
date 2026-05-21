// Copyright (C) BSAFE Software
//
// BackupSlot: machine-wide mutual exclusion for mutating repo operations.
//
// Background. Every code path that *writes* to a repo on this machine -
// scheduled backups, the `plan_run` IPC, `run_cli backup|gc|repack` IPC, and
// remote commands forwarded from the Manager - has to be serialized so two
// writers cannot race on packs / index / manifests. The previous design had
// `g_backupRunning` atomic + `g_backupSlotOwner` string + `g_backupSlotOwnerMtx`
// mutex sitting at file scope in service_main.cpp and four call sites all
// open-coding the CAS / lock / clear sequence. A bug in any one of them
// (which is exactly what the W6 audit found in `plan_run`) silently allowed
// concurrent writers.
//
// New design. State + invariants live in one place, behind a small class
// with three explicit member functions plus an RAII guard. Construction order
// from a free function makes the "try to reserve, then transfer ownership to
// the worker thread" pattern impossible to get wrong.

#pragma once

#include <atomic>
#include <mutex>
#include <string>

namespace bsafe::service {

class BackupSlot {
 public:
  BackupSlot() = default;
  BackupSlot(const BackupSlot&) = delete;
  BackupSlot& operator=(const BackupSlot&) = delete;

  // Try to acquire the exclusive slot for the named owner. Returns true on
  // success. On success the caller (or any worker it spawns) MUST call
  // release() exactly once, ideally via BackupSlotGuard. On failure the slot
  // is held by someone else and the caller should report that and bail.
  bool try_reserve(const std::string& owner_label);

  // Release the slot. Must only be called after a successful try_reserve().
  void release();

  // Diagnostic: current owner label, or empty string if the slot is free.
  // Used in error responses so the user knows what is blocking their request
  // (e.g. "Another scheduled:nightly backup is already in progress").
  std::string current_owner() const;

 private:
  std::atomic<bool> running_{false};
  mutable std::mutex owner_mtx_;
  std::string owner_;
};

// RAII guard. Move-only so the dispatching handler can hand ownership to the
// worker thread it spawns. Default-constructed guard owns nothing.
//
// Typical use:
//
//   if (!slot.try_reserve("scheduled:" + p.name)) { /* report busy */ }
//   BackupSlotGuard guard(slot, true);   // adopt the reservation
//   std::thread([guard = std::move(guard)]() mutable { ... }).detach();
//
class BackupSlotGuard {
 public:
  BackupSlotGuard() noexcept = default;

  // Adopt a reservation that the caller has already made on `slot`. Pass
  // `acquired=false` for "no-op guard" usage (e.g. holding a slot-less
  // placeholder in a scope that conditionally reserves).
  BackupSlotGuard(BackupSlot& slot, bool acquired) noexcept
      : slot_(acquired ? &slot : nullptr) {}

  ~BackupSlotGuard() {
    if (slot_) slot_->release();
  }

  BackupSlotGuard(const BackupSlotGuard&) = delete;
  BackupSlotGuard& operator=(const BackupSlotGuard&) = delete;

  BackupSlotGuard(BackupSlotGuard&& o) noexcept : slot_(o.slot_) {
    o.slot_ = nullptr;
  }
  BackupSlotGuard& operator=(BackupSlotGuard&& o) noexcept {
    if (this != &o) {
      if (slot_) slot_->release();
      slot_ = o.slot_;
      o.slot_ = nullptr;
    }
    return *this;
  }

  // Release the slot now instead of at destruction. Idempotent.
  void release_now() {
    if (slot_) {
      slot_->release();
      slot_ = nullptr;
    }
  }

  bool owns() const noexcept { return slot_ != nullptr; }

 private:
  BackupSlot* slot_ = nullptr;
};

}  // namespace bsafe::service
