// Copyright (C) BSAFE Software
//
// HealthRegistry: a small in-process aggregator for named health
// checks. Producers register a check function returning
// {Status::kOk | kDegraded | kDown} + a brief message; consumers call
// Snapshot() to get the current view and overall worst-state.
//
// Why this exists. BENDOC Task 9 wants a /healthz-equivalent that
// reports "is the agent healthy" with more nuance than "Windows
// service is Running and pipe responds." Different subsystems have
// different signals: the ManagerHealthMonitor knows if the manager
// connection is in degraded state, the BackupSlotService knows if a
// backup is stuck, the UpdaterService knows if auto-update has been
// failing for hours. A central registry lets each one publish its
// own check and the IPC `health` verb aggregates them.
//
// Design notes.
//   * Checks are pull-based (we call the producer's lambda at scrape
//     time, not push-based with cached state). This avoids stale
//     reads when the underlying state changes between scrapes; the
//     producer is responsible for making its check function cheap.
//   * The overall status is the WORST of all individual checks; a
//     single Down forces the whole aggregate to Down. This matches
//     common Kubernetes liveness/readiness semantics.
//   * Registration takes a name and a producer lambda; re-registering
//     the same name replaces the previous producer (idempotent on
//     module re-init).

#pragma once

#include <algorithm>
#include <functional>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <utility>
#include <vector>

namespace bsafe::observability {

enum class HealthStatus { kOk, kDegraded, kDown };

inline const char* HealthStatusText(HealthStatus s) {
  switch (s) {
    case HealthStatus::kOk: return "ok";
    case HealthStatus::kDegraded: return "degraded";
    case HealthStatus::kDown: return "down";
  }
  return "unknown";
}

struct HealthCheckResult {
  HealthStatus status = HealthStatus::kOk;
  std::string message;  // brief, human-readable, no PII
};

class HealthRegistry {
 public:
  using CheckFn = std::function<HealthCheckResult()>;

  // Registers (or replaces) a named check. The function will be
  // invoked at every Snapshot(); keep it side-effect free and fast.
  void Register(const std::string& name, CheckFn fn) {
    if (name.empty() || !fn) return;
    std::unique_lock lock(mtx_);
    checks_[name] = std::move(fn);
  }

  // Removes a check (no-op if it never existed). Tests use this to
  // isolate a fresh registry per case without recreating the object.
  void Unregister(const std::string& name) {
    std::unique_lock lock(mtx_);
    checks_.erase(name);
  }

  struct NamedResult {
    std::string name;
    HealthCheckResult result;
  };

  struct Snapshot {
    HealthStatus overall = HealthStatus::kOk;
    std::vector<NamedResult> checks;  // sorted by name
  };

  // Evaluates every registered check. Catches exceptions thrown by
  // a producer and reports the check as Down with the exception
  // message; one buggy producer must not poison the whole aggregate.
  Snapshot Evaluate() const {
    std::vector<std::pair<std::string, CheckFn>> copies;
    {
      std::shared_lock lock(mtx_);
      copies.reserve(checks_.size());
      for (const auto& kv : checks_) copies.emplace_back(kv.first, kv.second);
    }
    std::sort(copies.begin(), copies.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });

    Snapshot s;
    s.checks.reserve(copies.size());
    for (auto& [name, fn] : copies) {
      HealthCheckResult r;
      try {
        r = fn();
      } catch (const std::exception& e) {
        r.status = HealthStatus::kDown;
        r.message = std::string("check threw: ") + e.what();
      } catch (...) {
        r.status = HealthStatus::kDown;
        r.message = "check threw non-std exception";
      }
      if (r.status > s.overall) s.overall = r.status;
      s.checks.push_back({name, std::move(r)});
    }
    return s;
  }

  // Process-wide default registry used by service_main.
  static HealthRegistry& Default() {
    static HealthRegistry r;
    return r;
  }

 private:
  mutable std::shared_mutex mtx_;
  std::map<std::string, CheckFn> checks_;
};

}  // namespace bsafe::observability
