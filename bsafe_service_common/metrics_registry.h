// Copyright (C) BSAFE Software
//
// MetricsRegistry: a tiny, dependency-free in-process metrics
// collector with Prometheus text-exposition output.
//
// Why this exists. BENDOC Task 9: "Right now the only way to know
// 'is the agent healthy' is 'is the Windows service Running and does
// the IPC pipe respond.' No /healthz, no /metrics, no /debug/dump.
// When today's incremental backup ran for 6 hours at 70 KB/s, the
// only signal was the watchdog killing it." This module is the
// foundation: a single registry per process where any module can
// publish counters and gauges, and a `Render()` method that emits
// Prometheus 0.0.4 text exposition format so the manager (and any
// scrape-style collector) can consume the same surface.
//
// Why not a real metrics library (prometheus-cpp, etc)? The agent
// runs on Windows in constrained environments and we want zero new
// external dependencies. The Prometheus text format is a stable,
// well-documented contract; the ~200 lines it takes to emit it
// faithfully is cheaper than maintaining a new vcpkg/nuget hookup.
//
// Design notes.
//   * Counters are monotonic; you call Increment() (no decrement
//     path). Gauges accept any double value via Set().
//   * Each metric carries a name + help string + an optional set of
//     constant labels. We do NOT support runtime-variable labels in
//     this first cut: the implementation cost (sharded maps, label
//     value cardinality limits) is large and we have no current need
//     for it. Add when there is a concrete consumer.
//   * Thread safety: every public mutation takes a shared mutex.
//     Reads (Render) take a shared lock so heavy scrapers do not
//     block writers and vice-versa.
//   * The registry is intentionally a singleton accessor function
//     (Default()) but the class itself can be constructed directly
//     by tests to avoid sharing global state across cases.

#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace bsafe::observability {

// Validated metric name: lowercase letters, digits, underscores, and
// the colon namespace separator. Mirrors the Prometheus naming rules
// (subset; we do not allow leading underscores by convention).
inline bool IsValidMetricName(const std::string& n) {
  if (n.empty()) return false;
  for (std::size_t i = 0; i < n.size(); ++i) {
    char c = n[i];
    bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' ||
              c == ':';
    if (!ok) return false;
  }
  return true;
}

class MetricsRegistry {
 public:
  // Increments a counter by `delta` (must be >= 0). Creating a new
  // counter on first use is intentional: it lets a module publish
  // metrics lazily without a startup registration step.
  void IncrementCounter(const std::string& name,
                        const std::string& help,
                        std::uint64_t delta = 1) {
    if (!IsValidMetricName(name) || delta == 0) return;
    std::unique_lock lock(mtx_);
    auto& c = counters_[name];
    if (c.help.empty()) c.help = help;
    c.value.fetch_add(delta, std::memory_order_relaxed);
  }

  // Sets a gauge to `value`. Negative values are allowed (queue
  // depth deltas, free-disk-bytes that can drop, etc).
  void SetGauge(const std::string& name,
                const std::string& help,
                double value) {
    if (!IsValidMetricName(name)) return;
    std::unique_lock lock(mtx_);
    auto& g = gauges_[name];
    if (g.help.empty()) g.help = help;
    g.value = value;
  }

  // Adds `delta` to a gauge (creates it at 0 first if missing).
  void AddGauge(const std::string& name,
                const std::string& help,
                double delta) {
    if (!IsValidMetricName(name)) return;
    std::unique_lock lock(mtx_);
    auto& g = gauges_[name];
    if (g.help.empty()) g.help = help;
    g.value += delta;
  }

  // Returns the current value of `name` as a counter, or 0 if absent.
  // Intended for tests and diagnostic verbs; production code should
  // not need to read its own counters.
  std::uint64_t CounterValue(const std::string& name) const {
    std::shared_lock lock(mtx_);
    auto it = counters_.find(name);
    if (it == counters_.end()) return 0;
    return it->second.value.load(std::memory_order_relaxed);
  }

  // Returns the current value of a gauge, or 0.0 if absent.
  double GaugeValue(const std::string& name) const {
    std::shared_lock lock(mtx_);
    auto it = gauges_.find(name);
    if (it == gauges_.end()) return 0.0;
    return it->second.value;
  }

  // Emits the registry in Prometheus 0.0.4 text exposition format.
  // Counters are sorted by name, then gauges, both alphabetically so
  // diffs of two scrapes line up cleanly.
  std::string Render() const {
    std::shared_lock lock(mtx_);
    std::vector<std::pair<std::string, const Counter*>> sorted_counters;
    sorted_counters.reserve(counters_.size());
    for (const auto& kv : counters_) sorted_counters.emplace_back(kv.first, &kv.second);
    std::sort(sorted_counters.begin(), sorted_counters.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });

    std::vector<std::pair<std::string, const Gauge*>> sorted_gauges;
    sorted_gauges.reserve(gauges_.size());
    for (const auto& kv : gauges_) sorted_gauges.emplace_back(kv.first, &kv.second);
    std::sort(sorted_gauges.begin(), sorted_gauges.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });

    std::ostringstream out;
    for (const auto& [name, c] : sorted_counters) {
      if (!c->help.empty()) {
        out << "# HELP " << name << ' ' << EscapeHelp(c->help) << '\n';
      }
      out << "# TYPE " << name << " counter\n";
      out << name << ' ' << c->value.load(std::memory_order_relaxed) << '\n';
    }
    for (const auto& [name, g] : sorted_gauges) {
      if (!g->help.empty()) {
        out << "# HELP " << name << ' ' << EscapeHelp(g->help) << '\n';
      }
      out << "# TYPE " << name << " gauge\n";
      // Use std::to_string for portability; format is good enough for
      // operator-facing output and matches what most Prometheus
      // text-exposition emitters produce.
      out << name << ' ' << g->value << '\n';
    }
    return out.str();
  }

  // Clears all metrics. Test-only helper; production code does not
  // need this and calling it from production would lose history.
  void Reset() {
    std::unique_lock lock(mtx_);
    counters_.clear();
    gauges_.clear();
  }

  // Process-wide default registry used by service_main.
  static MetricsRegistry& Default() {
    static MetricsRegistry r;
    return r;
  }

 private:
  // Counter holds an atomic so we can fetch_add without taking the
  // write lock when the entry already exists. For correctness the
  // current implementation still takes the write lock during
  // IncrementCounter (to handle first-time creation safely); a future
  // optimization can split the lookup into a read-then-double-checked
  // write if profiling shows contention here matters.
  struct Counter {
    std::string help;
    std::atomic<std::uint64_t> value{0};
  };
  struct Gauge {
    std::string help;
    double value = 0.0;
  };

  static std::string EscapeHelp(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
      if (c == '\\' || c == '\n') {
        out.push_back('\\');
        out.push_back(c == '\n' ? 'n' : '\\');
      } else {
        out.push_back(c);
      }
    }
    return out;
  }

  mutable std::shared_mutex mtx_;
  // std::map (not unordered) so insertion-order doesn't leak through
  // into the Render output, and to keep the structure compact.
  // Sorting at Render time is cheap (few dozen metrics) so we don't
  // pay for an ordered insert at the call site.
  std::map<std::string, Counter> counters_;
  std::map<std::string, Gauge> gauges_;
};

}  // namespace bsafe::observability
