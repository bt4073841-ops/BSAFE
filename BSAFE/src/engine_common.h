#pragma once

#include "bsafe_common.h"

#include <chrono>
#include <deque>
#include <string>

namespace Engine {

struct Progress {
  uint64_t current = 0;
  uint64_t total = 0;
};

// Reporter: unified progress interface for embedding into a GUI/service.
// Keep this minimal and stable; add new optional methods over time.
struct Reporter {
  virtual ~Reporter() = default;
  virtual void Progress(uint64_t current, uint64_t total) = 0;
  virtual void Phase(const std::string& name, uint64_t current, uint64_t total) = 0;
  // Optional: if an engine can compute rates/ETA, it can call this.
  virtual void Stats(uint64_t avgBytesPerSec, uint64_t winBytesPerSec, uint64_t etaSeconds, uint64_t elapsedSeconds) {
    (void)avgBytesPerSec; (void)winBytesPerSec; (void)etaSeconds; (void)elapsedSeconds;
  }
};

struct NullReporter final : Reporter {
  void Progress(uint64_t, uint64_t) override {}
  void Phase(const std::string&, uint64_t, uint64_t) override {}
  void Stats(uint64_t, uint64_t, uint64_t, uint64_t) override {}
};

// Helper for computing avg and windowed throughput and ETA.
struct RateEstimator {
  using clock = std::chrono::steady_clock;
  clock::time_point t0 = clock::now();
  clock::time_point lastStats = t0;
  std::deque<std::pair<clock::time_point, uint64_t>> samples;
  std::chrono::seconds window{5};

  // Returns true when it's time to emit stats (about once per second).
  bool MaybeCompute(uint64_t currentBytes, uint64_t totalBytes,
                    uint64_t& outAvgBps, uint64_t& outWinBps,
                    uint64_t& outEtaSec, uint64_t& outElapsedSec)
  {
    const auto now = clock::now();
    if (now - lastStats < std::chrono::seconds(1)) return false;
    const double elapsed = std::chrono::duration<double>(now - t0).count();
    outElapsedSec = (uint64_t)elapsed;
    outAvgBps = (elapsed > 0.0) ? (uint64_t)((double)currentBytes / elapsed) : 0;

    samples.emplace_back(now, currentBytes);
    while (!samples.empty() && (now - samples.front().first) > window) samples.pop_front();

    outWinBps = outAvgBps;
    if (samples.size() >= 2) {
      const auto dt = std::chrono::duration<double>(samples.back().first - samples.front().first).count();
      const uint64_t db = samples.back().second - samples.front().second;
      if (dt > 0.0) outWinBps = (uint64_t)((double)db / dt);
    }

    outEtaSec = (outWinBps > 0 && totalBytes > currentBytes) ? (uint64_t)((totalBytes - currentBytes) / outWinBps) : 0;
    lastStats = now;
    return true;
  }
};

inline void CheckCancelled() {
  if (g_cancel.load()) throw std::runtime_error("Cancelled");
}

} // namespace Engine

