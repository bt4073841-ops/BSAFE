#include "bsafe_rescue.h"
#include "bsafe_common.h"
#include "bsafe_format.h"
#include "bsafe_log.h"
#include "bsafe_machine_output.h"

#include <windows.h>

#include <cstring>
#include <fstream>
#include <stdexcept>

static void record_bad_range(RescueStats& s, uint64_t off, uint32_t len) {
  if (len == 0) return;
  s.badBytes += len;
  s.badSectors += (len + 511u) / 512u;
  if (s.hasLast && off == s.lastBadEnd) {
    s.lastBadEnd = off + len;
    if (!s.ranges.empty()) {
      auto& last = s.ranges.back();
      last.second = (uint32_t)(s.lastBadEnd - last.first);
    }
  } else {
    s.badRanges++;
    s.hasLast = true;
    s.lastBadEnd = off + len;
    s.ranges.emplace_back(off, len);
  }
}

void read_with_rescue(HANDLE h, uint64_t offset, uint8_t* buf, uint32_t len,
                      bool rescue, RescueStats* stats) {
  LARGE_INTEGER li{};
  li.QuadPart = (LONGLONG)offset;
  if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN)) {
    DWORD e = GetLastError();
    throw std::runtime_error("SetFilePointerEx failed: " + narrow(winerr(e)));
  }

  DWORD got = 0;
  if (ReadFile(h, buf, len, &got, nullptr) && got == len) {
    return;
  }

  if (!rescue) {
    DWORD e = GetLastError();
    throw std::runtime_error("ReadFile failed at offset " + std::to_string(offset) + ": " + narrow(winerr(e)));
  }

  if (!stats) throw std::runtime_error("Rescue stats missing");

  std::memset(buf, 0, len);
  uint32_t done = 0;
  while (done < len) {
    uint64_t curOff = offset + done;
    uint32_t remain = len - done;
    uint32_t block = kRescueBlockSize;
    if ((curOff % kRescueBlockSize) != 0) block = 512;
    if (remain < block) block = remain;

    LARGE_INTEGER li2{};
    li2.QuadPart = (LONGLONG)curOff;
    if (!SetFilePointerEx(h, li2, nullptr, FILE_BEGIN)) {
      DWORD e = GetLastError();
      throw std::runtime_error("SetFilePointerEx failed: " + narrow(winerr(e)));
    }

    bool readOk = false;
    for (int attempt = 0; attempt < kRescueRetries && !readOk; ++attempt) {
      if (attempt > 0) Sleep((DWORD)kRescueRetryDelayMs);
      DWORD got2 = 0;
      if (ReadFile(h, buf + done, block, &got2, nullptr) && got2 == block) {
        readOk = true;
        break;
      }
    }

    if (!readOk) {
      std::memset(buf + done, 0, block);
      record_bad_range(*stats, curOff, block);
    }
    done += block;
  }
}

void report_rescue_stats(const RescueStats& s, bool telemetryOutput) {
  if (s.badBytes == 0) return;
  std::string msg = "Rescue mode: zero-filled unreadable data. "
    "ranges=" + std::to_string(s.badRanges) +
    " sectors=" + std::to_string(s.badSectors) +
    " bytes=" + std::to_string(s.badBytes);
  Log::Warn("backup", msg);
  if (telemetryOutput) {
    Machine::key(true, "RESCUE_BAD_RANGES", s.badRanges);
    Machine::key(true, "RESCUE_BAD_SECTORS", s.badSectors);
    Machine::key(true, "RESCUE_BAD_BYTES", s.badBytes);
  } else {
    std::cout << "WARNING: " << msg << "\n";
  }
}

void write_rescue_ranges_file(const fs::path& repoRoot,
                              const fs::path& manifestFileName,
                              const RescueStats& s,
                              bool telemetryOutput) {
  if (s.ranges.empty()) return;
  fs::path outPath = RepoManifestsDir(repoRoot) / (manifestFileName.wstring() + L".bad.txt");
  try {
    std::ofstream f(outPath, std::ios::binary | std::ios::trunc);
    if (!f) throw std::runtime_error("open failed");
    f << "# offset length (bytes)\n";
    for (const auto& r : s.ranges) {
      f << r.first << " " << r.second << "\n";
    }
    f.flush();
    Log::Warn("backup", "Rescue unreadable ranges saved: " + narrow(outPath.wstring()));
    if (telemetryOutput) {
      Machine::key(true, "RESCUE_BAD_RANGES_FILE", narrow(outPath.wstring()));
    } else {
      std::cout << "Rescue unreadable ranges saved: " << narrow(outPath.wstring()) << "\n";
    }
  } catch (const std::exception& ex) {
    Log::Warn("backup", "Failed to write rescue ranges file: " + std::string(ex.what()));
  }
}
