// Copyright (C) BSAFE Software
//
// See command_dedup.h for design notes.

#include "command_dedup.h"

#include <utility>

namespace bsafe::service {

namespace fs = std::filesystem;

namespace {

// Pick a reasonable set name from a legacy persist path. cmd_dedup
// historically lives at a path whose stem is something like
// "cmd_dedup"; we re-use that as the set name so the on-disk file
// the StateStore writes (set_name + ".txt") collides with the legacy
// file's basename. The StateStore implementation appends ".txt"
// itself, so we strip any trailing extension here to avoid producing
// "cmd_dedup.txt.txt".
std::string set_name_from_legacy_path(const fs::path& p) {
  std::wstring stem = p.stem().wstring();
  if (stem.empty()) return "cmd_dedup";
  std::string s;
  s.reserve(stem.size());
  for (wchar_t wc : stem) {
    if (wc < 0x80) s.push_back(static_cast<char>(wc));
  }
  if (s.empty()) return "cmd_dedup";
  return s;
}

}  // namespace

CommandDedupStore::CommandDedupStore(fs::path persist_path, std::size_t keep)
    : owned_store_(std::make_unique<FilePerLineStateStore>(persist_path.parent_path())),
      store_(owned_store_.get()),
      set_name_(set_name_from_legacy_path(persist_path)),
      keep_(keep) {}

CommandDedupStore::CommandDedupStore(StateStore& store, std::string setName,
                                     std::size_t keep)
    : owned_store_(nullptr),
      store_(&store),
      set_name_(std::move(setName)),
      keep_(keep) {}

DedupReserveResult CommandDedupStore::try_reserve_inflight(const std::string& cmdId) {
  if (cmdId.empty()) return DedupReserveResult::kMissingId;
  std::lock_guard<std::mutex> lock(mtx_);
  load_locked();
  if (completed_.count(cmdId)) return DedupReserveResult::kRejectedCompleted;
  if (inflight_.count(cmdId)) return DedupReserveResult::kRejectedInflight;
  inflight_.insert(cmdId);
  return DedupReserveResult::kAcceptedNew;
}

void CommandDedupStore::promote_to_completed(const std::string& cmdId) {
  if (cmdId.empty()) return;
  std::lock_guard<std::mutex> lock(mtx_);
  load_locked();
  inflight_.erase(cmdId);
  if (completed_.insert(cmdId).second) {
    order_.push_back(cmdId);
    // Mirror the FIFO eviction in our in-memory caches; the backing
    // StateStore also enforces the same bound on its persisted copy.
    while (order_.size() > keep_) {
      completed_.erase(order_.front());
      order_.pop_front();
    }
    // Persist through the StateStore. add_to_set_bounded is
    // idempotent on already-present values; the StateStore owns the
    // atomic-write contract.
    store_->add_to_set_bounded(set_name_, cmdId, keep_);
  }
}

void CommandDedupStore::release_inflight(const std::string& cmdId) {
  if (cmdId.empty()) return;
  std::lock_guard<std::mutex> lock(mtx_);
  inflight_.erase(cmdId);
}

bool CommandDedupStore::is_inflight(const std::string& cmdId) const {
  std::lock_guard<std::mutex> lock(mtx_);
  // inflight_ is process-local so it never needs the StateStore.
  return inflight_.count(cmdId) != 0;
}

bool CommandDedupStore::is_completed(const std::string& cmdId) const {
  std::lock_guard<std::mutex> lock(mtx_);
  // BUG FIX (caught by bsafe_service_tests): without the lazy load
  // a fresh instance reads as "no completed ids" even when the
  // persistent file says otherwise. Always materialize the snapshot
  // before answering the question.
  load_locked();
  return completed_.count(cmdId) != 0;
}

std::size_t CommandDedupStore::completed_count() const {
  std::lock_guard<std::mutex> lock(mtx_);
  load_locked();
  return completed_.size();
}

std::size_t CommandDedupStore::inflight_count() const {
  std::lock_guard<std::mutex> lock(mtx_);
  return inflight_.size();
}

void CommandDedupStore::load_locked() const {
  if (loaded_) return;
  loaded_ = true;
  const auto persisted = store_->load_set(set_name_);
  for (const auto& id : persisted) {
    if (id.empty()) continue;
    if (completed_.insert(id).second) order_.push_back(id);
    while (order_.size() > keep_) {
      completed_.erase(order_.front());
      order_.pop_front();
    }
  }
}

}  // namespace bsafe::service
