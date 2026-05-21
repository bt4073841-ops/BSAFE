// Copyright (C) BSAFE Software
//
// StateStore: the abstraction the bsafe service uses for tiny
// persistent state shapes (today: just the cmd_dedup completed-id
// ring). Lives in bsafe_service_common so future consumers
// (UpdaterState, ManagerSession scratchpads, scheduler last-fire
// minute, etc.) can sit behind the same interface.
//
// Why this exists (BENDOC Task 3). The grievance:
//
// > "I count at least: bsafe.bst, manager_state.db.jsonl,
// >  updater_state.txt, cmd_dedup.txt, agent_events.jsonl,
// >  repack_swap_journal.txt, index.bsi, users.bst, registry blobs,
// >  plus various *.bdm files. Today I had to invent
// >  atomic-rename-with-journal patterns in three places (cmd_gc,
// >  cmd_repack, updater_state) and each one is subtly different.
// >  Each one is also a re-invented wheel for transactionality."
//
// The end state in BENDOC is SQLite (WAL mode for crash safety).
// Path to get there without a giant rip-and-replace:
//
//   1. (this commit) Define StateStore as a narrow interface that
//      matches what cmd_dedup actually needs. Ship a
//      FilePerLineStateStore that preserves the on-disk format
//      cmd_dedup has used since day one (one id per line, atomic
//      rename on flush). CommandDedupStore takes a StateStore& so
//      its behaviour does not change.
//   2. (future commit) Add SqliteStateStore behind the same
//      interface. Exercise it under the existing CommandDedupStore
//      tests. When green, flip the production factory.
//   3. (future commits) Lift the next on-disk state shape
//      (UpdaterState, scheduler last-fire, etc.) behind the same
//      interface, expand the interface only as that consumer
//      actually needs it.
//
// Doing all three at once is a >1500-line diff with two distinct
// failure modes (the abstraction surface AND the SQLite integration).
// Staging it like this keeps each session reviewable and keeps the
// existing test suite green at every commit.
//
// Scope deliberately narrow. The interface today knows about NAMED
// SETS OF STRINGS with FIFO eviction. That is exactly what cmd_dedup
// stores. We do NOT yet model:
//
//   * (key, value) row stores (would unblock UpdaterState),
//   * timestamps / TTL eviction (would unblock the manager-side
//     command queue),
//   * transactions across multiple sets.
//
// Each of those will land in its own future session when a real
// caller drives it. Premature generality here would force the
// SQLite implementation to support shapes we never actually use.
//
// Threading. StateStore implementations MUST be safe to call from
// multiple threads concurrently. CommandDedupStore holds its own
// mutex around the StateStore call; we still document the contract
// here so a future implementation (e.g. a shared SQLite connection)
// gets the locking right at the layer where it matters.

#pragma once

#include <cstddef>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace bsafe::service {

class StateStore {
 public:
  virtual ~StateStore() = default;

  // Read the entire named set, preserving insertion order. Returns
  // an empty vector if the set does not exist or is empty. MUST be
  // safe to call concurrently with other StateStore methods.
  virtual std::vector<std::string> load_set(const std::string& setName) = 0;

  // Append `value` to the named set if not already present. If the
  // resulting set would exceed `maxEntries`, the oldest entries are
  // evicted FIFO. Returns true if a new entry was added (i.e. the
  // value was not already present); false if the value was already a
  // member (no write performed). MUST be safe to call concurrently
  // with other StateStore methods.
  virtual bool add_to_set_bounded(const std::string& setName,
                                  const std::string& value,
                                  std::size_t maxEntries) = 0;
};

// File-backed implementation that preserves the legacy cmd_dedup
// on-disk format (one id per line under <root>/<setName>.txt) so an
// in-place upgrade from a previous service version finds its
// persisted state intact.
//
// Atomicity: every add_to_set_bounded that mutates state writes the
// whole set to <path>.tmp.<pid> first and then MoveFileExW with
// MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH. This is the
// same pattern updater_state.cpp uses; we centralise it here so
// future consumers do not invent their own.
//
// Each (root, setName) pair caches the full set in memory after the
// first access on this process so reads are O(1) and writes are
// O(set size). 1024 entries is the cmd_dedup default; a hostile id
// avalanche cannot grow the file unboundedly because of the FIFO
// eviction the interface enforces.
class FilePerLineStateStore : public StateStore {
 public:
  explicit FilePerLineStateStore(std::filesystem::path root);

  std::vector<std::string> load_set(const std::string& setName) override;
  bool add_to_set_bounded(const std::string& setName,
                          const std::string& value,
                          std::size_t maxEntries) override;

 private:
  struct CachedSet {
    bool loaded = false;
    std::vector<std::string> order;  // FIFO insertion order
    // Note: we keep just the ordered vector; presence checks scan
    // it linearly. The legacy cmd_dedup is at most 1024 entries so
    // a linear scan is fine; if we ever raise the cap we can add a
    // companion unordered_set without changing the interface.
  };

  std::filesystem::path path_for_set(const std::string& setName) const;
  CachedSet& ensure_loaded_locked(const std::string& setName);
  void flush_locked(const std::string& setName, const CachedSet& set);

  std::filesystem::path root_;
  std::mutex mtx_;
  // Keyed by setName. We use std::map (over unordered_map) so the
  // iterator stability is documented; CommandDedupStore in practice
  // only ever talks to one set per instance.
  std::map<std::string, CachedSet> sets_;
};

}  // namespace bsafe::service
