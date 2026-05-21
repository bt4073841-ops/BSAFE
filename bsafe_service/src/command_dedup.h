// Copyright (C) BSAFE Software
//
// CommandDedupStore: two-phase deduplication for remote (Manager-issued)
// command deliveries.
//
// Background. The Manager retries command deliveries on network blips. The
// agent must:
//   1. Reject a duplicate of a command that is currently executing locally
//      (so the Manager retry does not spawn a second worker for the same
//      delivery), and
//   2. Reject a delivery whose result has already been posted back to the
//      Manager (so a re-delivery is not run again),
//   3. BUT not poison future deliveries if a worker crashes before posting
//      a result (so the operator can simply reissue the command).
//
// Two-phase design:
//   * inflight_ is in-memory only. Cleared on service restart.
//   * completed_ is persisted to a file (one id per line, bounded by `keep`).
//
// A new delivery first checks completed_ (if present -> rejected), then
// inflight_ (if present -> rejected), then is added to inflight_. After the
// worker posts a result it promotes the id from inflight_ to completed_;
// after a worker fails before posting it just releases the inflight_ entry.

#pragma once

#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>

#include "../../bsafe_service_common/state_store.h"

namespace bsafe::service {

enum class DedupReserveResult {
  // Caller proceeds; this is the first time we have seen the id.
  kAcceptedNew,
  // An earlier delivery is still executing in this process. Caller should
  // tell the Manager "duplicate (inflight)" and not run.
  kRejectedInflight,
  // We already posted a result for this id. Caller should tell the Manager
  // "duplicate (completed)" and not run.
  kRejectedCompleted,
  // Empty cmdId; no dedup possible. Caller proceeds (best-effort).
  kMissingId,
};

class CommandDedupStore {
 public:
  // Legacy constructor (BENDOC Task 3 pre-spike). `persist_path` is
  // the file used for the persistent completed_ set (created lazily
  // on first promote). `keep` bounds the persisted set (oldest
  // evicted FIFO).
  //
  // Internally this now constructs a FilePerLineStateStore rooted at
  // `persist_path.parent_path()` and routes the set through it under
  // a setName derived from `persist_path.stem()`. Behaviour matches
  // the legacy path-based store exactly; new callers should prefer
  // the StateStore-based constructor below so the SQLite-backed
  // implementation drops in without touching them.
  explicit CommandDedupStore(std::filesystem::path persist_path,
                             std::size_t keep = 1024);

  // BENDOC Task 3 spike constructor. `store` is an arbitrary backing
  // state store (FilePerLineStateStore today, SqliteStateStore in a
  // future commit). `setName` is the named set inside that store
  // (e.g. "cmd_dedup"). `keep` bounds the persisted set FIFO.
  CommandDedupStore(StateStore& store, std::string setName,
                    std::size_t keep = 1024);

  CommandDedupStore(const CommandDedupStore&) = delete;
  CommandDedupStore& operator=(const CommandDedupStore&) = delete;

  // Phase 1: reserve an inflight slot for `cmdId`. See enum docs above.
  DedupReserveResult try_reserve_inflight(const std::string& cmdId);

  // Phase 2 (success): move the id from inflight_ to the persistent
  // completed_ set. Idempotent for already-completed ids.
  void promote_to_completed(const std::string& cmdId);

  // Phase 2 (failure): drop the inflight reservation without persisting,
  // so the operator can reissue the command if they choose.
  void release_inflight(const std::string& cmdId);

  // Diagnostics / tests.
  bool is_inflight(const std::string& cmdId) const;
  bool is_completed(const std::string& cmdId) const;
  std::size_t completed_count() const;
  std::size_t inflight_count() const;

 private:
  // load_locked is logically a const, idempotent operation (it populates
  // a one-time snapshot of the backing StateStore into the in-memory
  // caches). Mark the corresponding fields `mutable` so const observers
  // can also trigger the load, which keeps is_completed() / is_inflight()
  // truthful for an operator that calls them before the first
  // try_reserve_inflight (e.g. a diagnostic IPC verb after a service
  // restart).
  void load_locked() const;

  // BENDOC Task 3 spike: the dedup logic no longer touches the filesystem
  // directly. `store_` owns persistence (via the StateStore interface).
  // `owned_store_` is non-null only when we synthesised a backing store
  // from the legacy path-based constructor.
  std::unique_ptr<StateStore> owned_store_;
  StateStore* store_;
  std::string set_name_;
  std::size_t keep_;
  mutable std::mutex mtx_;
  mutable std::unordered_set<std::string> completed_;
  mutable std::deque<std::string> order_;  // FIFO mirror of completed_ for eviction
  std::unordered_set<std::string> inflight_;
  mutable bool loaded_ = false;
};

// RAII guard for a single inflight reservation. Owns a copy of the id and a
// pointer to the store. On destruction, promotes the id to completed_ if
// mark_complete() was called, otherwise releases it.
//
// Typical use in a command worker:
//
//   auto res = store.try_reserve_inflight(cmdId);
//   if (res != DedupReserveResult::kAcceptedNew && res != kMissingId) {
//     /* tell manager "duplicate" and bail */
//   }
//   CommandDedupGuard guard(store, cmdId);
//   /* ... run command, post result ... */
//   guard.mark_complete();
//
class CommandDedupGuard {
 public:
  CommandDedupGuard() noexcept = default;

  // Adopt an already-reserved inflight slot.
  CommandDedupGuard(CommandDedupStore& store, std::string cmdId) noexcept
      : store_(&store), id_(std::move(cmdId)) {}

  ~CommandDedupGuard() { resolve_(); }

  CommandDedupGuard(const CommandDedupGuard&) = delete;
  CommandDedupGuard& operator=(const CommandDedupGuard&) = delete;

  CommandDedupGuard(CommandDedupGuard&& o) noexcept
      : store_(o.store_), id_(std::move(o.id_)), complete_(o.complete_) {
    o.store_ = nullptr;
    o.complete_ = false;
  }
  CommandDedupGuard& operator=(CommandDedupGuard&& o) noexcept {
    if (this != &o) {
      resolve_();
      store_ = o.store_;
      id_ = std::move(o.id_);
      complete_ = o.complete_;
      o.store_ = nullptr;
      o.complete_ = false;
    }
    return *this;
  }

  // Mark the command as completed so destruction promotes rather than
  // releases. Idempotent.
  void mark_complete() noexcept { complete_ = true; }

  bool owns() const noexcept { return store_ != nullptr && !id_.empty(); }

 private:
  void resolve_() noexcept {
    if (!store_ || id_.empty()) return;
    if (complete_) {
      store_->promote_to_completed(id_);
    } else {
      store_->release_inflight(id_);
    }
    store_ = nullptr;
    id_.clear();
    complete_ = false;
  }

  CommandDedupStore* store_ = nullptr;
  std::string id_;
  bool complete_ = false;
};

}  // namespace bsafe::service
