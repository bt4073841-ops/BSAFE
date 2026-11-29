// Copyright (C) BSAFE Software
//
// bsafe::corr - correlation-id primitives for structured logging.
//
// What this is. A tiny, header-only utility for tagging every log
// line / IPC reply / outbound HTTP body that belongs to one logical
// operation with the same opaque id. Pasting an id into a log query
// then reconstructs the timeline of an operation across the agent
// UI, the service worker thread that ran it, the CLI subprocess it
// spawned, and the manager that received the result.
//
// Why this exists. BENDOC Task 8: "I waded through service_audit.log,
// agent_events.jsonl, manager.log, plus inline Log::Warn / Log::Info /
// AppendOutput calls from a half-dozen call sites today. None of them
// share a request ID, so tracing one backup from UI click to scheduler
// tick to CLI invocation to manifest write is a manual stitching job."
// This module is the foundation: a single source of truth for the id,
// an RAII scope that pins it for the duration of one operation, and a
// `Current()` accessor that deep helpers can consult without having
// the id plumbed through every function signature.
//
// Design notes.
//   * The id is stored in thread_local storage. Every worker thread
//     that handles one operation gets its own id; threads that have
//     never had an explicit Scope return an empty string from
//     Current() so log sinks know to omit the field rather than
//     synthesize an unrelated id.
//   * The id is opaque text. We do NOT pretend it is a UUID; the
//     existing service uses `random_hex(8)` (8 chars / 32 bits) for
//     its requestId and that has worked fine for human grep, so the
//     generator here defaults to 16 hex chars (~64 bits) which still
//     fits inline in a log line and gives plenty of headroom against
//     accidental collisions in any realistic single-machine workload.
//   * Scope is non-copyable, non-movable. It is a stack-allocated RAII
//     guard; storing one in a container or returning one by value is
//     a programming error (and won't compile). It can be nested; the
//     outer scope's id is restored when the inner scope destructs.
//   * No allocations in the steady state once Current() has been
//     queried once per thread: the thread_local std::string lives
//     for the thread's lifetime.

#pragma once

#include <cstdint>
#include <random>
#include <string>
#include <utility>

namespace bsafe::corr {

namespace detail {

// Per-thread current correlation id. Empty by default. Mutated only
// via Scope (push/pop pattern below) so the lifetime is bounded to
// the construction site.
inline std::string& current_id_storage() {
  thread_local std::string id;
  return id;
}

// Thread-local PRNG used by Generate(). seed is mixed from the
// system_clock at construction and the thread id so two threads
// generating ids at the "same" time don't collide; the engine is
// std::mt19937_64 because we want fast generation in IPC accept
// loops and we don't need cryptographic strength here (the id is
// not a secret, only a correlation key).
inline std::mt19937_64& thread_rng() {
  thread_local std::mt19937_64 rng = []() {
    // seed_seq mixes the high-res clock + a thread-id hash so two
    // worker threads spinning up in the same tick don't seed to the
    // same value. We use the address of `id` below as a coarse
    // proxy for thread identity that does not require <thread>.
    std::random_device rd;
    std::seed_seq seq{rd(), rd(), rd(), rd()};
    return std::mt19937_64(seq);
  }();
  return rng;
}

}  // namespace detail

// Returns the current operation's correlation id, or "" if no Scope
// is active on this thread. Cheap (thread_local access).
inline const std::string& Current() noexcept {
  return detail::current_id_storage();
}

// Generates a new opaque correlation id (16 lowercase hex chars).
// Distinct from the historical 8-char `random_hex` so a quick grep
// can tell "Task 8 era" ids apart from older 8-char ids when both
// appear in mixed logs during the migration.
inline std::string Generate() {
  static constexpr char kHex[] = "0123456789abcdef";
  std::uint64_t v = detail::thread_rng()();
  std::string out;
  out.resize(16);
  for (int i = 15; i >= 0; --i) {
    out[i] = kHex[v & 0xF];
    v >>= 4;
  }
  return out;
}

// RAII scope: sets the current correlation id on construction and
// restores the previous value on destruction. Nest freely; the outer
// scope is fully restored when the inner one goes out of scope.
//
// Typical use at the outer boundary of an operation:
//
//   bsafe::corr::Scope scope(BsafeIpc::get(req, "requestId",
//                                          bsafe::corr::Generate()));
//   // ... every append_audit_log() below this point picks up the id ...
//
// Adopting an external id (one supplied by the IPC caller) lets the
// agent UI choose the id and have the same value appear in both the
// UI event log and the service audit log for the same click.
class Scope {
 public:
  explicit Scope(std::string id) noexcept
      : previous_(std::move(detail::current_id_storage())) {
    detail::current_id_storage() = std::move(id);
  }

  Scope() : Scope(Generate()) {}

  ~Scope() { detail::current_id_storage() = std::move(previous_); }

  Scope(const Scope&) = delete;
  Scope& operator=(const Scope&) = delete;
  Scope(Scope&&) = delete;
  Scope& operator=(Scope&&) = delete;

 private:
  std::string previous_;
};

}  // namespace bsafe::corr
