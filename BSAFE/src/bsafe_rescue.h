#pragma once

#include "bsafe_common.h"

#include <cstdint>
#include <vector>

namespace fs = std::filesystem;

// Block size for rescue reads when falling back to small reads (sector-aligned).
constexpr uint32_t kRescueBlockSize = 4096;

// Number of read retries before zero-filling a block (gives disk time to recover from transient errors).
constexpr int kRescueRetries = 3;
// Milliseconds to sleep between retries.
constexpr unsigned kRescueRetryDelayMs = 200;

struct RescueStats {
  uint64_t badBytes = 0;
  uint64_t badSectors = 0;
  uint64_t badRanges = 0;
  uint64_t lastBadEnd = 0;
  bool hasLast = false;
  std::vector<std::pair<uint64_t, uint32_t>> ranges;  // merged (offset, length) in bytes
};

// Read len bytes at offset into buf. If rescue is false, throws on any read failure.
// If rescue is true, retries each failing block up to kRescueRetries times, then zero-fills
// and records in stats (stats must be non-null when rescue is true).
void read_with_rescue(HANDLE h, uint64_t offset, uint8_t* buf, uint32_t len,
                      bool rescue, RescueStats* stats);

void report_rescue_stats(const RescueStats& s, bool telemetryOutput);

void write_rescue_ranges_file(const fs::path& repoRoot,
                              const fs::path& manifestFileName,
                              const RescueStats& s,
                              bool telemetryOutput);
