#include "cmd_restore.h"

#include "bsafe_common.h"
#include "bsafe_recovery.h"
#include "bsafe_compress.h"
#include "bsafe_log.h"
#include "bsafe_machine_output.h"
#include "bsafe_repo.h"
#include "bsafe_net.h"
#include "bsafe_format.h"
#include "bsafe_crypto.h"
#include "image_writer.h"
#include "engine_restore.h"
#include "bsafe_report.h"
#include "bsafe_dhr.h"
#include "cmd_escrow_helpers.h"

#include <algorithm>
#include <cctype>
#include <cwchar>
#include <iostream>
#include <fstream>
#include <sstream>
#include <regex>
#include <vector>
#include <cstring>
#include <functional>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <queue>
#include <atomic>
#include <chrono>
#include <deque>

static const char kBootSectorPatchSkippedPrefix[] = "Boot sector patch skipped: ";

// SAFETY (C4): when running from recovery media (WinPE) we must not write run
// reports or mutate bsafe.bst inside the customer's repo. The repo may be
// read-only, on a network share that the user is restoring _from_, or shared
// with another machine running its own backups. WinPE creates the registry
// key HKLM\SYSTEM\CurrentControlSet\Control\MiniNT, which is the canonical
// detection signal.
static bool running_on_winpe() {
  HKEY h = nullptr;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                    L"SYSTEM\\CurrentControlSet\\Control\\MiniNT",
                    0, KEY_READ, &h) == ERROR_SUCCESS) {
    RegCloseKey(h);
    return true;
  }
  return false;
}

static bool restore_skip_repo_side_effects(const Args& args) {
  return args.noRepoSideEffects || running_on_winpe();
}

// SAFETY (C5): never silently truncate an existing output image. The user has
// to opt-in via --force. This applies only to file-style outputs: physical disk
// paths (\\.\PhysicalDriveN, \\?\GLOBALROOT, etc.) and other devices are
// passed through unchanged because they are not "files" in the FS sense.
static void enforce_output_no_overwrite_or_force(const fs::path& outPath, const Args& args) {
  if (outPath.empty()) return;
  const std::wstring s = outPath.wstring();
  if (s.compare(0, 4, L"\\\\.\\") == 0) return;        // \\.\PhysicalDriveN, \\.\X:
  if (s.compare(0, 4, L"\\\\?\\") == 0) return;        // raw NT namespace, mostly device handles
  std::error_code ec;
  if (!fs::exists(outPath, ec)) return;
  if (args.forceOverwrite) {
    Log::Warn("restore", "Overwriting existing output file (--force): " + narrow(s));
    return;
  }
  throw std::runtime_error(
      "restore: output file already exists. Refusing to overwrite to avoid clobbering "
      "an in-use VHDX/VMDK/raw image. Re-run with --force to allow overwrite. Path: " +
      narrow(s));
}

// SECURITY (C1): manifest filenames embedded in .bdm/.bsm bodies are untrusted.
// Reject anything that is not a plain filename inside manifests/. Throws on bad input.
static fs::path safe_repo_manifest_path(const fs::path& repoRoot, const std::wstring& untrustedFilename) {
  const std::wstring& s = untrustedFilename;
  bool bad = s.empty() || s.size() > 4096 || s == L"." || s == L"..";
  for (wchar_t c : s) {
    if (c == L'/' || c == L'\\' || c == L':') { bad = true; break; }
  }
  if (bad) throw std::runtime_error("restore: refusing manifest reference with invalid characters: " + narrow(s));

  fs::path manifestsDir = RepoManifestsDir(repoRoot);
  fs::path joined = manifestsDir / fs::path(s);
  std::error_code wec;
  fs::path canonJoined = fs::weakly_canonical(joined, wec);
  fs::path canonDir    = fs::weakly_canonical(manifestsDir, wec);
  if (wec) {
    throw std::runtime_error("restore: failed to resolve manifest path: " + narrow(joined.wstring()));
  }
  const std::wstring jp = canonJoined.wstring();
  const std::wstring dp = canonDir.wstring();
  if (jp.size() < dp.size() || jp.compare(0, dp.size(), dp) != 0) {
    throw std::runtime_error("restore: manifest reference escapes manifests directory: " + narrow(joined.wstring()));
  }
  return joined;
}

// Report best-effort gap summary if any chunks were missing
static void report_best_effort_gaps(const Engine::RestoreResult& r, bool machine) {
  const uint64_t totalGaps = r.chunksMissing + r.chunksPackMissing + r.chunksShaMismatch;
  if (totalGaps == 0) return;
  std::string msg = "Best-effort: " + std::to_string(totalGaps) + " chunks zero-filled ("
    + std::to_string(r.chunksMissing) + " missing from index, "
    + std::to_string(r.chunksPackMissing) + " unreadable pack, "
    + std::to_string(r.chunksShaMismatch) + " sha mismatch), "
    + std::to_string(r.bytesZeroFilled) + " bytes zeroed";
  Log::Warn("restore", msg);
  if (machine) {
    Machine::key(true, "BEST_EFFORT_GAPS", std::to_string(totalGaps));
    Machine::key(true, "BEST_EFFORT_ZERO_BYTES", std::to_string(r.bytesZeroFilled));
    Machine::key(true, "BEST_EFFORT_SHA_MISMATCH", std::to_string(r.chunksShaMismatch));
  } else {
    std::cout << "WARNING: " << msg << "\n";
  }
}

// SAFETY (C3): if best-effort/allow-partial filled gaps with zeros, we must
// still surface this with a non-zero exit so callers do not silently treat a
// hole-filled image as success. Callers map the returned value into the process
// exit code after the restore completes.
static int restore_partial_exit_code(const Engine::RestoreResult& r, const Args& args) {
  const uint64_t totalGaps = r.chunksMissing + r.chunksPackMissing + r.chunksShaMismatch;
  if (totalGaps == 0) return 0;
  if (!args.allowPartial && !args.bestEffort) {
    // Defensive: should have already thrown above; keep as a hard failure.
    return 4;
  }
  return 5;
}

// Audit C3 (BENDOC follow-up): the OK/PARTIAL/FAIL line emitted on
// telemetry MUST agree with the process exit code. The original
// implementation always emitted RESULT\tOK and relied on the exit
// code alone, which meant GUIs that only parsed telemetry saw a
// hole-filled restore as a success. emit_restore_telemetry_result
// centralises the decision so single-volume, bootable, and disk
// restore paths can all share it.
//
// Reason codes are deliberately short and machine-readable; we
// surface the chunk-gap counters as the detail payload so support
// can reconstruct the failure mode from a single log line.
static void emit_restore_telemetry_result(const Args& args,
                                          const Engine::RestoreResult& rr,
                                          const std::string& outPath) {
  if (!args.telemetryOutput) return;
  const int rc = restore_partial_exit_code(rr, args);
  if (rc == 0) {
    Machine::result_ok(true);
  } else {
    const uint64_t totalGaps =
        rr.chunksMissing + rr.chunksPackMissing + rr.chunksShaMismatch;
    std::string detail = "gaps=" + std::to_string(totalGaps) +
                         " missing=" + std::to_string(rr.chunksMissing) +
                         " pack_missing=" + std::to_string(rr.chunksPackMissing) +
                         " sha_mismatch=" + std::to_string(rr.chunksShaMismatch);
    const char* reason =
        (args.allowPartial || args.bestEffort) ? "best_effort_gaps" : "incomplete";
    Machine::result_partial(true, reason, detail);
  }
  Machine::key(true, "OUT", outPath);
}

// Multi-volume disk restore aggregates per-volume Engine::RestoreResult
// values into a single PARTIAL signal. We carry the worst gap counters
// across volumes so the emitted detail line is still actionable.
struct AggregatedRestoreResult {
  Engine::RestoreResult totals{};
  bool anyGaps = false;
};

static void merge_restore_result(AggregatedRestoreResult& agg,
                                 const Engine::RestoreResult& r) {
  agg.totals.chunksMissing += r.chunksMissing;
  agg.totals.chunksPackMissing += r.chunksPackMissing;
  agg.totals.chunksShaMismatch += r.chunksShaMismatch;
  if (r.chunksMissing || r.chunksPackMissing || r.chunksShaMismatch) {
    agg.anyGaps = true;
  }
}

static void log_dhr_result(bool telemetry, const DhrResult& dr) {
  if (dr.driversInjected > 0 || dr.ok) {
    Log::Info("restore", "DHR: injected " + std::to_string(dr.driversInjected) + " driver(s)");
    if (!telemetry) std::cout << "DHR: " << dr.driversInjected << " driver(s) injected.\n";
  } else {
    Log::Warn("restore", "DHR warnings: " + dr.message);
    std::cerr << "WARNING: DHR: " << dr.message << "\n";
  }
}

// Audit W5.2: Decide whether a 0-driver DHR result should fail the restore.
// Returns true if the restore should fail with a clear, actionable error.
static bool dhr_zero_drivers_is_fatal(const Args& args, const DhrResult& dr) {
  if (!args.dhr) return false;            // DHR was not requested
  if (args.dhrAllowNoDrivers) return false; // operator explicitly opted out
  if (dr.driversInjected > 0) return false; // at least one driver landed
  return true;
}

// Audit W5.2: Emit the loud, actionable error that explains *why* the restore
// is failing and how the operator can override it if they really know what
// they are doing. Centralised so it stays consistent across the three restore
// code paths that run DHR.
static void emit_dhr_zero_drivers_failure(bool telemetry, const DhrResult& dr) {
  const std::string msg =
      "DHR injected 0 drivers; refusing to declare restore successful. "
      "A Windows image restored to different hardware without storage drivers "
      "almost always BSODs with INACCESSIBLE_BOOT_DEVICE on first boot. "
      "DHR detail: " + (dr.message.empty() ? std::string("(no detail)") : dr.message) +
      ". To override (e.g. when restoring to identical hardware where no new "
      "drivers are needed), re-run with --allow-no-drivers.";
  Log::Error("restore", msg);
  if (telemetry) {
    Machine::result_fail(true, msg);
  } else {
    std::cerr << "ERROR: " << msg << "\n";
  }
}

#include <objbase.h>

namespace {
struct RestoreReporter final : Engine::Reporter {
  bool machine = false;
  uint64_t humanStepBytes = 512ull * 1024ull * 1024ull;
  uint64_t lastHumanStep = 0;

  void Progress(uint64_t current, uint64_t total) override {
    if (machine) {
      Machine::progress(true, current, total);
    } else {
      uint64_t step = current / humanStepBytes;
      if (step != lastHumanStep) {
        lastHumanStep = step;
        std::cout << "Restored " << (current / (1024ull * 1024ull)) << " MiB...\n";
      }
    }
  }

  void Phase(const std::string& name, uint64_t current, uint64_t total) override {
    if (machine) Machine::phase(true, name, current, total);
  }
  void Stats(uint64_t avg, uint64_t win, uint64_t eta, uint64_t elapsed) override {
    if (!machine) return;
    Machine::stats2(true, avg, win, eta, elapsed);
  }
};
} // namespace

static const uint64_t kSectorSize = 512;
static const uint64_t kFirstPartLba = 2048;
static const uint64_t kEspSectors = 204800;
static const uint64_t kMsrSectors = 32768;
static const uint64_t kEspStartLba = 2048;
static const uint64_t kMsrStartLba = 206848;
static const uint64_t kWindowsStartLba = 239616;
static const uint64_t kPreWindowsBytes = kWindowsStartLba * kSectorSize;

// Directory containing bsafe.exe; used to find boot\esp.img and boot\msr.img (vanilla Windows images).
static fs::path get_exe_dir() {
  wchar_t buf[MAX_PATH] = {};
  if (GetModuleFileNameW(nullptr, buf, (DWORD)std::size(buf)) == 0) return fs::path();
  fs::path p(buf);
  return p.remove_filename();
}

// Find boot image (ESP or MSR). Search order:
//   1. Repo boot folder: <repo>/boot/<name>  (machine's actual boot partitions, captured at backup time)
//   2. Exe boot folder:  <exe_dir>/boot/<name>  (vanilla images bundled with BSAFE)
//   3. Exe directory:    <exe_dir>/<name>
//   4. Current directory: <name>
// This means if you backed up with boot capture, restore can find the machine's own boot data.
// If running from a different machine or no boot data was captured, vanilla images are used.
static bool find_boot_image(const wchar_t* name, fs::path& out, const fs::path* repoRoot = nullptr) {
  // 1. Repo boot folder (machine's actual boot data).
  if (repoRoot && !repoRoot->empty()) {
    fs::path p = RepoBootDir(*repoRoot) / name;
    if (file_exists(p)) { out = p; return true; }
  }
  // 2-3. Exe directory boot folder, then exe directory root.
  fs::path exeDir = get_exe_dir();
  if (!exeDir.empty()) {
    fs::path p = exeDir / "boot" / name;
    if (file_exists(p)) { out = p; return true; }
    p = exeDir / name;
    if (file_exists(p)) { out = p; return true; }
  }
  // 4. Current directory.
  if (file_exists(fs::path(name))) { out = fs::path(name); return true; }
  return false;
}

static void create_guid_or_throw(GUID* outGuid, const char* what) {
  HRESULT hr = CoCreateGuid(outGuid);
  if (FAILED(hr)) throw std::runtime_error(std::string("CoCreateGuid failed (") + what + ")");
}

// Build protective MBR (LBA 0) and GPT header + partition table (LBA 1-33). Disk totalSectors = (kPreWindowsBytes + windowsPartBytes) / 512.
static void build_gpt(uint64_t totalSectors, uint8_t* mbrOut512, uint8_t* gptOut16384) {
  std::memset(mbrOut512, 0, 512);
  mbrOut512[0x1FE] = 0x55;
  mbrOut512[0x1FF] = 0xAA;
  mbrOut512[0x1C2] = 0xEE;
  mbrOut512[0x1C6] = 0x01; mbrOut512[0x1C7] = 0x00; mbrOut512[0x1C8] = 0x00; mbrOut512[0x1C9] = 0x00;
  uint32_t sizeSec = (totalSectors > 0xFFFFFFFF) ? 0xFFFFFFFF : (uint32_t)(totalSectors - 1);
  mbrOut512[0x1CA] = (sizeSec >> 0) & 0xFF; mbrOut512[0x1CB] = (sizeSec >> 8) & 0xFF;
  mbrOut512[0x1CC] = (sizeSec >> 16) & 0xFF; mbrOut512[0x1CD] = (sizeSec >> 24) & 0xFF;

  std::memset(gptOut16384, 0, 16384);
  uint8_t* hdr = gptOut16384;
  std::memcpy(hdr, "EFI PART", 8);
  *(uint32_t*)(hdr + 8) = 0x00010000;  // GPT revision 1.0 (UEFI spec requirement)
  *(uint32_t*)(hdr + 12) = 92;
  *(uint32_t*)(hdr + 16) = 0;
  *(uint64_t*)(hdr + 24) = 1;
  *(uint64_t*)(hdr + 32) = totalSectors - 1;
  *(uint64_t*)(hdr + 40) = 34;
  *(uint64_t*)(hdr + 48) = totalSectors - 34;
  create_guid_or_throw((GUID*)(hdr + 56), "GPT disk guid");
  *(uint64_t*)(hdr + 72) = 2;
  *(uint32_t*)(hdr + 80) = 128;
  *(uint32_t*)(hdr + 84) = 128;

  uint8_t* ent = gptOut16384 + 512;
  auto write_guid = [](uint8_t* p, uint32_t d1, uint16_t d2, uint16_t d3, const uint8_t* d4) {
    *(uint32_t*)(p + 0) = d1; *(uint16_t*)(p + 4) = d2; *(uint16_t*)(p + 6) = d3;
    for (int i = 0; i < 8; ++i) p[8 + i] = d4[i];
  };
  // Entry 1: ESP
  write_guid(ent, 0xC12A7328, 0xF81F, 0x11D2, (const uint8_t*)"\xBA\x4B\x00\xA0\xC9\x3E\xC9\x3B");
  create_guid_or_throw((GUID*)(ent + 16), "ESP unique guid");
  *(uint64_t*)(ent + 32) = kEspStartLba;
  *(uint64_t*)(ent + 40) = kEspStartLba + kEspSectors - 1;
  { const wchar_t* n = L"EFI System"; size_t nlen = wcslen(n); for (size_t i = 0; i < nlen; ++i) ((uint16_t*)(ent + 56))[i] = (uint16_t)n[i]; }
  ent += 128;
  // Entry 2: MSR
  write_guid(ent, 0xE3C9E316, 0x0B5C, 0x4DB8, (const uint8_t*)"\x81\x7D\xF9\x2D\xF0\x02\x15\xAE");
  create_guid_or_throw((GUID*)(ent + 16), "MSR unique guid");
  *(uint64_t*)(ent + 32) = kMsrStartLba;
  *(uint64_t*)(ent + 40) = kMsrStartLba + kMsrSectors - 1;
  ent += 128;
  // Entry 3: Windows (Basic data). End before backup GPT (last 33 sectors).
  write_guid(ent, 0xEBD0A0A2, 0xB9E5, 0x4433, (const uint8_t*)"\x87\xC0\x68\xB6\xB7\x26\x99\xC7");
  create_guid_or_throw((GUID*)(ent + 16), "Windows unique guid");
  *(uint64_t*)(ent + 32) = kWindowsStartLba;
  *(uint64_t*)(ent + 40) = totalSectors - 34;
  { const wchar_t* n = L"Basic data"; size_t nlen = wcslen(n); for (size_t i = 0; i < nlen; ++i) ((uint16_t*)(ent + 56))[i] = (uint16_t)n[i]; }
  ent += 128;

  // CRC covers the actual entries we wrote (3 entries * 128 bytes = 384 bytes), but GPT spec
  // says it covers numEntries * entrySize. With 128 entries of 128 bytes, that is 16384 bytes.
  // Since we zeroed the buffer, unused entries are 0-filled, which is correct per spec.
  // However, the entries area starts at gptOut16384+512, and 128*128=16384, so we need to
  // ensure we don't read past the buffer (buffer is 16384 total). Entries end at offset
  // 512 + 16384 = 16896 which is past the buffer. The actual partition table only uses 3
  // entries (384 bytes). Compute CRC over the entries we have in-buffer only (16384 - 512 = 15872).
  // Alternatively, declare the number of entries to match our actual count.
  // Spec fix: set numEntries to 3 (we only have 3 partition entries).
  *(uint32_t*)(hdr + 80) = 3;   // NumberOfPartitionEntries = 3 (not 128)
  *(uint32_t*)(hdr + 88) = crc32(gptOut16384 + 512, 3 * 128);
  *(uint32_t*)(hdr + 16) = crc32(hdr, 92);
}

// Write backup GPT at end of disk so Windows accepts the partition table (primary + backup required).
static void write_backup_gpt(IImageWriter& writer, uint64_t totalSectors, const uint8_t* gptPrimary16384) {
  const uint64_t entriesSectors = 32;
  std::vector<uint8_t> backupEntries(entriesSectors * kSectorSize, 0);
  memcpy(backupEntries.data(), gptPrimary16384 + 512, 3 * 128);
  writer.WriteAt((totalSectors - 33) * kSectorSize, backupEntries.data(), (uint32_t)backupEntries.size());

  uint8_t backupHeader[512];
  memset(backupHeader, 0, sizeof(backupHeader));
  memcpy(backupHeader, gptPrimary16384, 92);
  *(uint32_t*)(backupHeader + 16) = 0;
  *(uint64_t*)(backupHeader + 24) = totalSectors - 1;
  *(uint64_t*)(backupHeader + 32) = 1;
  *(uint64_t*)(backupHeader + 72) = totalSectors - 33;
  *(uint32_t*)(backupHeader + 16) = crc32(backupHeader, 92);
  writer.WriteAt((totalSectors - 1) * kSectorSize, backupHeader, 512);
}

// Build a minimal GPT disk with a single Basic Data partition. Writes protective MBR and a primary GPT
// header + 1 partition entry (no backup GPT at end). This is sufficient for Windows to mount.
static void build_gpt_single_basic_data_with_backup(uint64_t totalSectors, uint64_t partStartLba, uint64_t partSectors,
                                       const wchar_t* partName,
                                       uint8_t* mbrOut512,
                                       uint8_t* gptPrimaryOut16384,
                                       uint8_t* gptBackupEntriesOut512,
                                       uint8_t* gptBackupHeaderOut512) {
  if (totalSectors < 2048) throw std::runtime_error("Disk too small for GPT");
  if (partStartLba < 34) throw std::runtime_error("Partition start LBA is too small");
  if (partSectors == 0) throw std::runtime_error("Partition size is 0");
  if (partStartLba > UINT64_MAX - partSectors) throw std::runtime_error("Partition LBA overflow");
  uint64_t partEnd = partStartLba + partSectors - 1;
  if (partEnd >= totalSectors) throw std::runtime_error("Partition exceeds disk size");

  std::memset(mbrOut512, 0, 512);
  mbrOut512[0x1FE] = 0x55;
  mbrOut512[0x1FF] = 0xAA;
  mbrOut512[0x1C2] = 0xEE; // GPT protective
  mbrOut512[0x1C6] = 0x01; mbrOut512[0x1C7] = 0x00; mbrOut512[0x1C8] = 0x00; mbrOut512[0x1C9] = 0x00;
  uint32_t sizeSec = (totalSectors > 0xFFFFFFFF) ? 0xFFFFFFFF : (uint32_t)(totalSectors - 1);
  mbrOut512[0x1CA] = (sizeSec >> 0) & 0xFF; mbrOut512[0x1CB] = (sizeSec >> 8) & 0xFF;
  mbrOut512[0x1CC] = (sizeSec >> 16) & 0xFF; mbrOut512[0x1CD] = (sizeSec >> 24) & 0xFF;

  std::memset(gptPrimaryOut16384, 0, 16384);
  uint8_t* hdr = gptPrimaryOut16384;
  std::memcpy(hdr, "EFI PART", 8);
  *(uint32_t*)(hdr + 8) = 0x00010000;
  *(uint32_t*)(hdr + 12) = 92;
  *(uint32_t*)(hdr + 16) = 0;
  *(uint64_t*)(hdr + 24) = 1;
  *(uint64_t*)(hdr + 32) = totalSectors - 1;
  *(uint64_t*)(hdr + 40) = 3;               // FirstUsableLBA (header at 1, entries at 2)
  *(uint64_t*)(hdr + 48) = totalSectors - 3; // LastUsableLBA (reserve last 2 LBAs for backup entries+header)
  GUID diskGuid{};
  create_guid_or_throw(&diskGuid, "GPT disk guid (single)");
  memcpy(hdr + 56, &diskGuid, sizeof(GUID));
  *(uint64_t*)(hdr + 72) = 2;      // entries start at LBA 2 (offset 1024 bytes)
  *(uint32_t*)(hdr + 80) = 1;      // one entry
  *(uint32_t*)(hdr + 84) = 128;

  // Ensure partition does not overlap reserved tail.
  if (partEnd > (totalSectors - 3)) throw std::runtime_error("Partition overlaps backup GPT area");

  uint8_t* ent = gptPrimaryOut16384 + 512;
  auto write_guid = [](uint8_t* p, uint32_t d1, uint16_t d2, uint16_t d3, const uint8_t* d4) {
    *(uint32_t*)(p + 0) = d1; *(uint16_t*)(p + 4) = d2; *(uint16_t*)(p + 6) = d3;
    for (int i = 0; i < 8; ++i) p[8 + i] = d4[i];
  };
  // Basic Data partition GUID
  write_guid(ent, 0xEBD0A0A2, 0xB9E5, 0x4433, (const uint8_t*)"\x87\xC0\x68\xB6\xB7\x26\x99\xC7");
  create_guid_or_throw((GUID*)(ent + 16), "Basic data unique guid");
  *(uint64_t*)(ent + 32) = partStartLba;
  *(uint64_t*)(ent + 40) = partEnd;
  if (partName) {
    size_t nlen = wcslen(partName);
    if (nlen > 36) nlen = 36;
    for (size_t i = 0; i < nlen; ++i) ((uint16_t*)(ent + 56))[i] = (uint16_t)partName[i];
  }

  // PartitionEntryArrayCRC32 over just the bytes used (1 entry * 128 bytes).
  *(uint32_t*)(hdr + 88) = crc32(gptPrimaryOut16384 + 512, 1 * 128);
  // HeaderCRC32 computed with CRC field zeroed (it already is).
  *(uint32_t*)(hdr + 16) = crc32(hdr, 92);

  // Backup entries: one 512-byte sector holding the entry.
  std::memset(gptBackupEntriesOut512, 0, 512);
  memcpy(gptBackupEntriesOut512, gptPrimaryOut16384 + 512, 128);

  // Backup header at last LBA.
  std::memset(gptBackupHeaderOut512, 0, 512);
  memcpy(gptBackupHeaderOut512, hdr, 92);
  *(uint32_t*)(gptBackupHeaderOut512 + 16) = 0; // CRC field must be zero for recompute
  *(uint64_t*)(gptBackupHeaderOut512 + 24) = totalSectors - 1; // CurrentLBA
  *(uint64_t*)(gptBackupHeaderOut512 + 32) = 1;                // AlternateLBA
  *(uint64_t*)(gptBackupHeaderOut512 + 72) = totalSectors - 2; // PartitionEntryLBA (one sector before header)
  *(uint32_t*)(gptBackupHeaderOut512 + 16) = crc32(gptBackupHeaderOut512, 92);
}

static void patch_boot_sector_hidden_and_size(uint8_t* sec512, uint32_t hiddenSectors, uint64_t totalSectors) {
  if (!sec512) throw std::runtime_error("boot sector buffer is null");

  // NTFS signature at offset 3: "NTFS    "
  bool isNtfs = (sec512[3] == 'N' && sec512[4] == 'T' && sec512[5] == 'F' && sec512[6] == 'S');
  if (isNtfs) {
    // Hidden sectors: offset 0x1C (4 bytes, little-endian)
    *(uint32_t*)(sec512 + 0x1C) = hiddenSectors;
    // Total sectors: offset 0x28 (8 bytes, little-endian)
    *(uint64_t*)(sec512 + 0x28) = totalSectors;
    return;
  }

  // FAT32 and others not currently patched.
}

// Patch MBR and primary GPT for new disk size; read current via writer, patch, write back and write backup GPT.
static void patch_disk_gpt_for_size(IImageWriter& writer, uint64_t newSizeBytes, uint64_t oldSizeBytes) {
  const uint64_t kGptPrimarySectors = 34;
  const uint64_t kGptPrimaryBytes = kGptPrimarySectors * kSectorSize;
  const uint64_t oldTotalSectors = oldSizeBytes / kSectorSize;
  const uint64_t newTotalSectors = newSizeBytes / kSectorSize;
  if (newTotalSectors < 34) throw std::runtime_error("New disk size too small for GPT");

  std::vector<uint8_t> buf(kGptPrimaryBytes);
  writer.Read(0, buf.data(), (uint32_t)buf.size());

  uint8_t* mbr = buf.data();
  uint8_t* hdr = buf.data() + 512;
  uint8_t* entries = buf.data() + 1024;

  // MBR: protective partition size at 0x1CA (4 bytes LE)
  uint32_t sizeSec = (newTotalSectors > 0xFFFFFFFFull) ? 0xFFFFFFFFu : (uint32_t)(newTotalSectors - 1);
  mbr[0x1CA] = (sizeSec >> 0) & 0xFF;
  mbr[0x1CB] = (sizeSec >> 8) & 0xFF;
  mbr[0x1CC] = (sizeSec >> 16) & 0xFF;
  mbr[0x1CD] = (sizeSec >> 24) & 0xFF;

  // GPT primary header (offset 512): MyLBA=1, AlternateLBA=new-1, FirstUsableLBA=34, LastUsableLBA=new-34
  *(uint64_t*)(hdr + 24) = 1;
  *(uint64_t*)(hdr + 32) = newTotalSectors - 1;
  *(uint64_t*)(hdr + 40) = 34;
  *(uint64_t*)(hdr + 48) = newTotalSectors - 34;

  // Partition entries: any with EndLBA == oldTotalSectors-1 get EndLBA = newTotalSectors-1
  const uint64_t oldLastLba = oldTotalSectors - 1;
  const uint64_t newLastLba = newTotalSectors - 1;
  const uint32_t numEntries = *(uint32_t*)(hdr + 80);
  const uint32_t entrySize = *(uint32_t*)(hdr + 84);
  if (entrySize != 0 && entrySize <= 128) {
    for (uint32_t i = 0; i < numEntries && (i + 1) * entrySize <= 32 * 128; ++i) {
      uint8_t* ent = entries + i * entrySize;
      uint64_t endLba = *(uint64_t*)(ent + 40);
      if (endLba == oldLastLba)
        *(uint64_t*)(ent + 40) = newLastLba;
    }
  }

  // Recompute header CRC (bytes 16-19 zeroed) and entry array CRC
  *(uint32_t*)(hdr + 16) = 0;
  *(uint32_t*)(hdr + 88) = 0;
  uint32_t entryArraySize = numEntries * entrySize;
  if (entryArraySize > 32 * 128) entryArraySize = 32 * 128;
  *(uint32_t*)(hdr + 88) = crc32(entries, entryArraySize);
  *(uint32_t*)(hdr + 16) = crc32(hdr, 92);

  // Write patched primary back via writer (so VHDX block layout is correct)
  writer.WriteAt(0, buf.data(), (uint32_t)buf.size());

  // Backup GPT: 32 sectors of entries at LBA newTotalSectors-33 to newTotalSectors-2, header at newTotalSectors-1
  std::vector<uint8_t> backupEntries(32 * kSectorSize, 0);
  size_t copyEntries = (numEntries * entrySize <= 32 * kSectorSize) ? (numEntries * entrySize) : (32 * kSectorSize);
  memcpy(backupEntries.data(), entries, copyEntries);
  writer.WriteAt((newTotalSectors - 33) * kSectorSize, backupEntries.data(), (uint32_t)backupEntries.size());

  uint8_t backupHeader[512];
  memset(backupHeader, 0, sizeof(backupHeader));
  memcpy(backupHeader, hdr, 92);
  *(uint32_t*)(backupHeader + 16) = 0;
  *(uint64_t*)(backupHeader + 24) = newTotalSectors - 1;
  *(uint64_t*)(backupHeader + 32) = 1;
  *(uint64_t*)(backupHeader + 72) = newTotalSectors - 33;
  *(uint32_t*)(backupHeader + 16) = crc32(backupHeader, 92);
  writer.WriteAt((newTotalSectors - 1) * kSectorSize, backupHeader, 512);
}

static std::vector<uint8_t> read_manifest_span(const fs::path& repoRoot, const fs::path& manifestPath, uint64_t off, uint32_t len, const uint8_t* decryptionKey = nullptr) {
  if (len == 0) return {};
  std::vector<uint8_t> out(len, 0);

  std::vector<ManifestEntry> entries;
  ReadManifestEntries(manifestPath, entries);
  if (entries.empty()) throw std::runtime_error("Manifest has no entries");

  IndexReader index(repoRoot);

  uint64_t pos = off;
  uint32_t left = len;
  while (left > 0) {
    // Find entry covering pos (entries are sorted by off).
    const ManifestEntry* e = nullptr;
    size_t lo = 0, hi = entries.size();
    while (lo < hi) {
      size_t mid = (lo + hi) / 2;
      if (entries[mid].off <= pos) lo = mid + 1;
      else hi = mid;
    }
    if (lo == 0) throw std::runtime_error("Manifest does not cover requested offset");
    const ManifestEntry& cand = entries[lo - 1];
    if (!(pos >= cand.off && pos < cand.off + cand.len)) throw std::runtime_error("Manifest does not cover requested offset");
    e = &cand;

    ChunkLoc loc{};
    if (!index.TryGet(e->sha, loc) || loc.length != e->len) {
      throw std::runtime_error("Missing chunk for boot patch sha " + hex_encode(e->sha.data(), e->sha.size()));
    }

    UniqueHandle hPack(CreateFileW(PackPath(repoRoot, loc.packId).c_str(), GENERIC_READ,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
      FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!hPack) {
      DWORD er = GetLastError();
      throw std::runtime_error("Open pack failed for boot patch: " + narrow(winerr(er)));
    }

    std::vector<uint8_t> chunk(loc.length);
    ReadChunkPayload(hPack.get(), loc, chunk.data(), decryptionKey);

    uint64_t rel = pos - e->off;
    if (rel >= chunk.size()) throw std::runtime_error("Boot patch read out of bounds");
    uint64_t avail = chunk.size() - (size_t)rel;
    uint32_t take = (avail < left) ? (uint32_t)avail : left;
    memcpy(out.data() + (pos - off), chunk.data() + (size_t)rel, take);
    pos += take;
    left -= take;
  }
  return out;
}

// Default format when not specified: vhdx-dynamic. Any explicit --format (including raw) is used as-is (lowercased like ParseImageFormat).
static std::string resolve_restore_format(const std::string& format) {
  if (format.empty()) return "vhdx-dynamic";
  std::string t = format;
  std::transform(t.begin(), t.end(), t.begin(), [](unsigned char c) { return (char)std::tolower(c); });
  return t;
}

static std::wstring normalize_path_slashes(std::wstring s) {
  for (auto& c : s)
    if (c == L'/') c = L'\\';
  return s;
}

// Canonical extension per format. Always correct output path so extension matches the chosen format.
// Skip when path is a device path (e.g. \\.\PhysicalDrive1) for raw-to-disk.
static std::wstring resolve_restore_output_path(const std::string& effectiveFormat, std::wstring outPath) {
  outPath = normalize_path_slashes(std::move(outPath));
  outPath = StripDiskImageSuffixIfPhysicalDrive(std::move(outPath));

  // Do not append .img/.vhdx to any \\.\ device path (PhysicalDrive0.img is never valid).
  if (outPath.size() >= 4 && outPath[0] == L'\\' && outPath[1] == L'\\' && outPath[2] == L'.' && outPath[3] == L'\\')
    return StripDiskImageSuffixIfPhysicalDrive(std::move(outPath));
  if (IsPhysicalDriveDevicePath(outPath)) return outPath;

  // Catch odd encodings or prefixes after normalize (still a PhysicalDrive target).
  {
    std::wstring low = outPath;
    for (auto& c : low)
      if (c >= L'A' && c <= L'Z') c = (wchar_t)(c - L'A' + L'a');
    if (low.find(L"\\\\.\\physicaldrive") != std::wstring::npos || low.find(L"\\\\?\\physicaldrive") != std::wstring::npos)
      return StripDiskImageSuffixIfPhysicalDrive(std::move(outPath));
  }

  const wchar_t* canonicalExt = nullptr;
  if (effectiveFormat == "raw" || effectiveFormat == "img") canonicalExt = L".img";
  else if (effectiveFormat == "vhd" || effectiveFormat == "vhd-dynamic") canonicalExt = L".vhd";
  else if (effectiveFormat == "vhdx" || effectiveFormat == "vhdx-dynamic") canonicalExt = L".vhdx";
  if (!canonicalExt) return outPath;

  // MSVC std::filesystem treats \\.\PhysicalDrive0 as root + filename; replace_extension(".img") becomes
  // \\.\PhysicalDrive0.img (invalid device). Never apply image extensions to that leaf name.
  {
    const std::wstring probe = StripDiskImageSuffixIfPhysicalDrive(outPath);
    if (IsPhysicalDriveDevicePath(probe)) return probe;
    fs::path fp(outPath);
    std::wstring leaf = fp.filename().wstring();
    for (auto& c : leaf)
      if (c >= L'A' && c <= L'Z') c = (wchar_t)(c - L'A' + L'a');
    static const wchar_t pv[] = L"physicaldrive";
    constexpr size_t lpv = (sizeof(pv) / sizeof(pv[0])) - 1;
    if (leaf.size() > lpv && leaf.compare(0, lpv, pv) == 0) {
      bool digits = true;
      for (size_t i = lpv; i < leaf.size(); ++i) {
        if (leaf[i] < L'0' || leaf[i] > L'9') {
          digits = false;
          break;
        }
      }
      if (digits) return StripDiskImageSuffixIfPhysicalDrive(std::move(outPath));
    }
  }

  fs::path p(outPath);
  std::wstring ext = p.extension().wstring();
  for (auto& c : ext) if (c >= L'A' && c <= L'Z') c += (L'a' - L'A');
  std::wstring want(canonicalExt);
  for (auto& c : want) if (c >= L'A' && c <= L'Z') c += (L'a' - L'A');
  if (ext == want) return outPath;
  p.replace_extension(canonicalExt);
  return p.wstring();
}

static int do_restore_bootable_from_c(const Args& args, const fs::path& repoRoot, const fs::path& manifestPath, const uint8_t* decryptionKey) {
  if (args.outPath.empty()) throw std::runtime_error("--out is required for restore");
  if (args.outSizeBytes != 0 && args.extraFreeBytes != 0) throw std::runtime_error("--out-size and --extra-free cannot be used together");

  fs::path espPath, msrPath;
  if (!find_boot_image(L"esp.img", espPath, &repoRoot)) {
    throw std::runtime_error(
      "EFI System Partition image not found. Checked:\n"
      "  1. Repo boot folder: <repo>\\boot\\esp.img (captured at backup time)\n"
      "  2. bsafe.exe boot folder: <exe_dir>\\boot\\esp.img (vanilla image)\n"
      "Run a backup to capture boot data, or place a vanilla esp.img in the bsafe.exe boot folder.");
  }
  find_boot_image(L"msr.img", msrPath, &repoRoot);
  {
    bool fromRepo = false;
    if (!repoRoot.empty()) {
      fs::path rp = RepoBootDir(repoRoot) / "esp.img";
      fromRepo = (espPath == rp);
    }
    Log::Info("restore", std::string("ESP: ") + (fromRepo ? "repo " : "local ") + narrow(espPath.wstring()));
    if (!args.telemetryOutput) {
      std::cout << "ESP: " << (fromRepo ? "repo " : "local ") << narrow(espPath.wstring()) << "\n";
    }
  }

  ManifestMeta meta = ReadManifestMeta(manifestPath);
  uint64_t usedBytes = Engine::ManifestUsedBytes(repoRoot, manifestPath);
  uint64_t windowsBytes = meta.size;
  if (args.extraFreeBytes != 0) {
    if (windowsBytes > UINT64_MAX - args.extraFreeBytes) throw std::runtime_error("Size overflow for --extra-free");
    windowsBytes += args.extraFreeBytes;
  }

  const uint64_t kBackupGptSectors = 33;
  const uint64_t kBackupGptBytes = kBackupGptSectors * kSectorSize;
  if (usedBytes > UINT64_MAX - kPreWindowsBytes - kBackupGptBytes)
    throw std::runtime_error("Backup data extent too large (overflow)");
  if (windowsBytes > UINT64_MAX - kPreWindowsBytes - kBackupGptBytes)
    throw std::runtime_error("Volume size too large (overflow)");
  const uint64_t minTotalBytes = kPreWindowsBytes + usedBytes + kBackupGptBytes;

  uint64_t totalBytes = kPreWindowsBytes + windowsBytes + kBackupGptBytes;
  if (args.outSizeBytes != 0) {
    if (args.outSizeBytes < kPreWindowsBytes + kBackupGptBytes) throw std::runtime_error("--out-size is smaller than required boot layout");
    totalBytes = args.outSizeBytes;
    if (totalBytes < minTotalBytes) {
      throw std::runtime_error("--out-size is too small for backed-up data: need at least "
        + std::to_string(minTotalBytes) + " bytes (data uses " + std::to_string(usedBytes) + " bytes in partition); use that or larger so all data fits.");
    }
  }
  totalBytes = ((totalBytes + kSectorSize - 1) / kSectorSize) * kSectorSize;
  windowsBytes = totalBytes - kPreWindowsBytes - kBackupGptBytes;
  uint64_t totalSectors = totalBytes / kSectorSize;

  std::string formatStr = resolve_restore_format(args.format);
  std::wstring outPathToUse = resolve_restore_output_path(formatStr, args.outPath);
  ImageFormat fmt = ParseImageFormat(formatStr);
  ImageWriterConfig cfg{};
  cfg.format = fmt;
  cfg.outPath = fs::path(outPathToUse);
  cfg.sizeBytes = totalBytes;

  enforce_output_no_overwrite_or_force(cfg.outPath, args);
  std::unique_ptr<IImageWriter> writer = CreateImageWriter(fmt);
  writer->Create(cfg);

  uint8_t mbr[512];
  std::vector<uint8_t> gpt(16384);
  build_gpt(totalSectors, mbr, gpt.data());
  writer->WriteAt(0, mbr, 512);
  writer->WriteAt(512, gpt.data(), (uint32_t)gpt.size());

  UniqueHandle hEsp(CreateFileW(espPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!hEsp) throw std::runtime_error("Cannot open esp.img: " + narrow(espPath.wstring()));
  uint64_t espSize = file_size_bytes(hEsp.get());
  if (espSize == 0 || espSize > kEspSectors * kSectorSize) {
    throw std::runtime_error("esp.img is empty or larger than 100 MB. Use a vanilla Windows EFI System Partition image.");
  }
  std::vector<uint8_t> espBuf((size_t)espSize);
  read_all(hEsp.get(), espBuf.data(), (size_t)espSize);
  writer->WriteAt(kEspStartLba * kSectorSize, espBuf.data(), (uint32_t)espSize);

  if (msrPath.empty()) {
    const size_t chunk = 1024 * 1024;
    std::vector<uint8_t> zeros(chunk, 0);
    for (uint64_t off = 0; off < kMsrSectors * kSectorSize; off += chunk) {
      uint32_t len = (uint32_t)std::min((uint64_t)chunk, kMsrSectors * kSectorSize - off);
      writer->WriteAt(kMsrStartLba * kSectorSize + off, zeros.data(), len);
    }
  } else {
    UniqueHandle hMsr(CreateFileW(msrPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (hMsr) {
      uint64_t msrSize = file_size_bytes(hMsr.get());
      if (msrSize <= kMsrSectors * kSectorSize) {
        std::vector<uint8_t> msrBuf((size_t)msrSize);
        read_all(hMsr.get(), msrBuf.data(), (size_t)msrSize);
        writer->WriteAt(kMsrStartLba * kSectorSize, msrBuf.data(), (uint32_t)msrSize);
      }
    }
  }

  Log::Info("restore", "Restoring C: at offset " + std::to_string(kPreWindowsBytes));
  if (!args.telemetryOutput) std::cout << "Restoring C: at offset " << (kPreWindowsBytes / (1024 * 1024)) << " MiB...\n";
  RestoreReporter rep;
  rep.machine = args.telemetryOutput;
  Engine::RestoreManifestOptions ro{};
  ro.repoRoot = repoRoot;
  ro.manifestPath = manifestPath;
  ro.baseOffset = kPreWindowsBytes;
  ro.maxVolumeBytes = windowsBytes;
  ro.progressEveryBytes = args.telemetryOutput ? 0 : (512ull * 1024ull * 1024ull);
  ro.bestEffort = args.bestEffort;
  ro.allowPartial = args.allowPartial;
  ro.verifyChunks = !args.noVerifyChunks;
  ro.workers = args.restoreWorkers;
  ro.packOrder = args.restorePackOrder;
  ro.decryptionKey = decryptionKey;
  auto rr = Engine::RestoreManifestIntoWriter(ro, *writer, &rep);

  // Patch NTFS boot sector so the restored partition mounts and boots correctly.
  // windowsBytes is sector-aligned; HiddenSectors = partition start LBA, TotalSectors = partition size in sectors.
  try {
    std::vector<uint8_t> bs = read_manifest_span(repoRoot, manifestPath, 0, 512, decryptionKey);
    const uint64_t fsSectors = windowsBytes / kSectorSize;
    patch_boot_sector_hidden_and_size(bs.data(), (uint32_t)kWindowsStartLba, fsSectors);
    writer->WriteAt(kPreWindowsBytes, bs.data(), 512);
    if (fsSectors > 0) {
      writer->WriteAt(kPreWindowsBytes + (fsSectors - 1) * kSectorSize, bs.data(), 512);
    }
  } catch (const std::exception& ex) {
    Log::Warn("restore", std::string(kBootSectorPatchSkippedPrefix) + ex.what());
  }

  write_backup_gpt(*writer, totalSectors, gpt.data());

  writer->Finalize();
  report_best_effort_gaps(rr, args.telemetryOutput);

  if (args.dhr) {
    Log::Info("restore", "DHR: starting");
    DhrResult dr = PerformDhr(cfg.outPath.wstring(), formatStr, args.driverPaths, args.dhrForceUnsigned);
    log_dhr_result(args.telemetryOutput, dr);
    if (dhr_zero_drivers_is_fatal(args, dr)) {
      emit_dhr_zero_drivers_failure(args.telemetryOutput, dr);
      return 6;  // distinct exit code so scripts can detect "image restored but DHR failed"
    }
  }

  Log::Info("restore", "Bootable restore complete: " + narrow(cfg.outPath.wstring()));
  if (args.telemetryOutput) {
    emit_restore_telemetry_result(args, rr, narrow(cfg.outPath.wstring()));
  } else {
    std::cout << "Bootable restore complete: " << narrow(cfg.outPath.wstring()) << "\n";
  }
  return restore_partial_exit_code(rr, args);
}

struct DiskVolEntry {
  std::wstring volume;
  std::string fs;
  uint64_t start = 0;
  uint64_t length = 0;
  fs::path manifestFileName; // relative name under manifests
};

struct DiskManifestV2 {
  fs::path diskMetaManifest; // relative name under manifests
  uint64_t diskBytes = 0;    // from diskMeta meta.size
  bool isGpt = true;          // from is_gpt in BDM; default true for backward compat with old BDM
  std::vector<DiskVolEntry> vols;
};

static std::string slurp_text(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  if (!f) throw std::runtime_error("Failed to open: " + narrow(p.wstring()));
  std::ostringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

static DiskManifestV2 ReadDiskManifestV2(const fs::path& repoRoot, const fs::path& diskManifestPath) {
  DiskManifestV2 dm{};

  std::string txt = slurp_text(diskManifestPath);

  auto get_string = [&](const char* key) -> std::string {
    std::regex rg(std::string("\"") + key + "\"\\s*:\\s*\"([^\"]*)\"");
    std::smatch m;
    if (!std::regex_search(txt, m, rg)) return "";
    return m[1].str();
  };

  std::string diskmeta = get_string("diskmeta_manifest");
  if (diskmeta.empty()) throw std::runtime_error("disk manifest missing diskmeta_manifest");
  dm.diskMetaManifest = fs::path(widen(diskmeta));

  std::regex isGptRg("\"is_gpt\"\\s*:\\s*(true|false)");
  std::smatch isGptM;
  if (std::regex_search(txt, isGptM, isGptRg))
    dm.isGpt = (isGptM[1].str() == "true");

  // Parse volume objects
  // This is a pragmatic parser for our own output, not a general JSON parser.
  // Pragmatic match for cmd_backup_disk .bdm objects; optional partition_role and extent_fingerprint before manifest.
  std::regex volRg(
      "\\{\\s*\"volume\"\\s*:\\s*\"([^\"]*)\"\\s*,"
      "\\s*\"fs\"\\s*:\\s*\"([^\"]*)\"\\s*,"
      "\\s*\"start\"\\s*:\\s*([0-9]+)\\s*,"
      "\\s*\"length\"\\s*:\\s*([0-9]+)\\s*,"
      "\\s*(?:\"partition_role\"\\s*:\\s*\"([^\"]*)\"\\s*,)?"
      "\\s*(?:\"extent_fingerprint\"\\s*:\\s*\"([^\"]*)\"\\s*,)?"
      "\\s*\"manifest\"\\s*:\\s*\"([^\"]*)\"\\s*\\}");
  auto it = std::sregex_iterator(txt.begin(), txt.end(), volRg);
  auto end = std::sregex_iterator();
  for (; it != end; ++it) {
    DiskVolEntry e{};
    e.volume = widen((*it)[1].str());
    e.fs = (*it)[2].str();
    e.start = std::stoull((*it)[3].str());
    e.length = std::stoull((*it)[4].str());
    e.manifestFileName = fs::path(widen((*it)[7].str()));
    dm.vols.push_back(std::move(e));
  }

  if (dm.vols.empty()) {
    Log::Warn("restore", "disk manifest contains no volumes (mounted volumes only are captured)");
  }

  // Determine disk size from diskmeta manifest meta.size
  fs::path diskmetaPath = safe_repo_manifest_path(repoRoot, dm.diskMetaManifest.wstring());
  ManifestMeta meta = ReadManifestMeta(diskmetaPath);
  dm.diskBytes = meta.size;
  if (dm.diskBytes == 0) throw std::runtime_error("diskmeta manifest size was 0");

  return dm;
}

static int do_restore_volume(const Args& args, const fs::path& repoRoot, const fs::path& manifestPath, const uint8_t* decryptionKey) {
  if (args.outPath.empty()) throw std::runtime_error("--out is required for restore");
  if (args.outSizeBytes != 0 && args.extraFreeBytes != 0) throw std::runtime_error("--out-size and --extra-free cannot be used together");

  std::string formatStr = resolve_restore_format(args.format);
  std::wstring outPathToUse = resolve_restore_output_path(formatStr, args.outPath);
  ImageFormat fmt = ParseImageFormat(formatStr);

  ManifestMeta meta = ReadManifestMeta(manifestPath);
  uint64_t usedBytes = Engine::ManifestUsedBytes(repoRoot, manifestPath);
  uint64_t volumeBytes = meta.size;
  if (args.extraFreeBytes != 0) {
    if (volumeBytes > UINT64_MAX - args.extraFreeBytes) throw std::runtime_error("Size overflow for --extra-free");
    volumeBytes += args.extraFreeBytes;
  }

  if (args.outSizeBytes != 0) {
    if (args.outSizeBytes < usedBytes) {
      throw std::runtime_error("--out-size (" + std::to_string(args.outSizeBytes) + ") is smaller than backup data (need at least " + std::to_string(usedBytes) + " bytes)");
    }
    volumeBytes = args.outSizeBytes;
  }
  volumeBytes = ((volumeBytes + kSectorSize - 1) / kSectorSize) * kSectorSize;
  if (volumeBytes == 0)
    throw std::runtime_error("Output volume size would be 0; need at least one sector");

  uint64_t baseOffset = 0;
  uint64_t partSectors = 0;
  uint64_t diskBytes = volumeBytes;
  if (args.restoreWrapVolumeDisk) {
    const uint64_t partStartLba = 2048;
    const uint64_t partStartBytes = partStartLba * kSectorSize;
    partSectors = volumeBytes / kSectorSize;
    const uint64_t totalSectors = partStartLba + partSectors + 3;
    diskBytes = totalSectors * kSectorSize;
    baseOffset = partStartBytes;
  }

  ImageWriterConfig cfg{};
  cfg.format = fmt;
  cfg.outPath = fs::path(outPathToUse);
  cfg.sizeBytes = diskBytes;

  enforce_output_no_overwrite_or_force(cfg.outPath, args);
  std::unique_ptr<IImageWriter> writer = CreateImageWriter(fmt);
  writer->Create(cfg);

  if (args.restoreWrapVolumeDisk) {
    uint64_t wrapDiskBytes = cfg.sizeBytes;
    uint64_t totalSectors = wrapDiskBytes / kSectorSize;
    const uint64_t partStartLba = 2048;
    uint8_t mbr[512];
    std::vector<uint8_t> gptPrimary(16384);
    uint8_t gptBackupEnt[512];
    uint8_t gptBackupHdr[512];
    build_gpt_single_basic_data_with_backup(totalSectors, partStartLba, partSectors, L"Basic data",
                                           mbr, gptPrimary.data(), gptBackupEnt, gptBackupHdr);
    writer->WriteAt(0, mbr, 512);
    writer->WriteAt(512, gptPrimary.data(), (uint32_t)gptPrimary.size());
    writer->WriteAt((totalSectors - 2) * kSectorSize, gptBackupEnt, 512);
    writer->WriteAt((totalSectors - 1) * kSectorSize, gptBackupHdr, 512);
  }

  RestoreReporter rep;
  rep.machine = args.telemetryOutput;
  Engine::RestoreManifestOptions ro{};
  ro.repoRoot = repoRoot;
  ro.manifestPath = manifestPath;
  ro.baseOffset = baseOffset;
  ro.progressEveryBytes = args.telemetryOutput ? 0 : (512ull * 1024ull * 1024ull);
  ro.bestEffort = args.bestEffort;
  ro.allowPartial = args.allowPartial;
  ro.verifyChunks = !args.noVerifyChunks;
  ro.workers = args.restoreWorkers;
  ro.packOrder = args.restorePackOrder;
  ro.decryptionKey = decryptionKey;
  auto rr = Engine::RestoreManifestIntoWriter(ro, *writer, &rep);

  if (args.restoreWrapVolumeDisk) {
    try {
      std::vector<uint8_t> bs = read_manifest_span(repoRoot, manifestPath, 0, 512, decryptionKey);
      patch_boot_sector_hidden_and_size(bs.data(), (uint32_t)(baseOffset / kSectorSize), partSectors);
      writer->WriteAt(baseOffset, bs.data(), 512);
      if (partSectors > 0) {
        writer->WriteAt(baseOffset + (partSectors - 1) * kSectorSize, bs.data(), 512);
      }
    } catch (const std::exception& ex) {
      Log::Warn("restore", std::string(kBootSectorPatchSkippedPrefix) + ex.what());
    }
  } else {
    // Plain volume restore (raw volume in VHD with no partition table). Always patch boot sector
    // so HiddenSectors=0 and TotalSectors=volume size. Otherwise the backup's original HiddenSectors
    // (e.g. 239616 from a GPT disk) is wrong for this disk and NTFS shows as RAW.
    try {
      std::vector<uint8_t> bs = read_manifest_span(repoRoot, manifestPath, 0, 512, decryptionKey);
      const uint64_t fsSectors = volumeBytes / kSectorSize;
      patch_boot_sector_hidden_and_size(bs.data(), 0, fsSectors);
      writer->WriteAt(0, bs.data(), 512);
      if (fsSectors > 0) {
        writer->WriteAt((fsSectors - 1) * kSectorSize, bs.data(), 512);
      }
    } catch (const std::exception& ex) {
      Log::Warn("restore", std::string(kBootSectorPatchSkippedPrefix) + ex.what());
    }
  }

  writer->Finalize();
  report_best_effort_gaps(rr, args.telemetryOutput);

  if (args.dhr) {
    Log::Info("restore", "DHR: starting");
    DhrResult dr = PerformDhr(cfg.outPath.wstring(), formatStr, args.driverPaths, args.dhrForceUnsigned);
    log_dhr_result(args.telemetryOutput, dr);
    if (dhr_zero_drivers_is_fatal(args, dr)) {
      emit_dhr_zero_drivers_failure(args.telemetryOutput, dr);
      return 6;
    }
  }

  Log::Info("restore", "Restore complete: " + narrow(cfg.outPath.wstring()));
  if (args.telemetryOutput) {
    emit_restore_telemetry_result(args, rr, narrow(cfg.outPath.wstring()));
  } else {
    std::cout << "Restore complete: " << narrow(cfg.outPath.wstring());
    if (args.outSizeBytes != 0) std::cout << " (size " << volumeBytes << " bytes)";
    std::cout << "\n";
  }
  return restore_partial_exit_code(rr, args);
}

static int do_restore_disk(const Args& args, const fs::path& repoRoot, const fs::path& diskManifestPath, const uint8_t* decryptionKey) {
  if (args.outPath.empty()) throw std::runtime_error("--out is required for disk restore");

  std::string formatStr = resolve_restore_format(args.format);
  std::wstring outPathToUse = resolve_restore_output_path(formatStr, args.outPath);
  ImageFormat fmt = ParseImageFormat(formatStr);

  DiskManifestV2 dm = ReadDiskManifestV2(repoRoot, diskManifestPath);
  uint64_t usedBytes = 0;
  for (const auto& v : dm.vols) {
    if (v.start > UINT64_MAX - v.length) throw std::runtime_error("Volume extent overflow");
    uint64_t end = v.start + v.length;
    if (end > usedBytes) usedBytes = end;
  }
  if (dm.diskBytes > usedBytes) usedBytes = dm.diskBytes;
  uint64_t sizeBytes = dm.diskBytes;
  if (args.outSizeBytes != 0) {
    if (args.outSizeBytes < usedBytes) {
      throw std::runtime_error("--out-size (" + std::to_string(args.outSizeBytes) + ") is smaller than disk data (need at least " + std::to_string(usedBytes) + " bytes)");
    }
    sizeBytes = args.outSizeBytes;
  }
  sizeBytes = ((sizeBytes + kSectorSize - 1) / kSectorSize) * kSectorSize;
  if (sizeBytes == 0)
    throw std::runtime_error("Output disk size would be 0");

  ImageWriterConfig cfg{};
  cfg.format = fmt;
  cfg.outPath = fs::path(outPathToUse);
  cfg.sizeBytes = sizeBytes;

  enforce_output_no_overwrite_or_force(cfg.outPath, args);
  std::unique_ptr<IImageWriter> writer = CreateImageWriter(fmt);
  writer->Create(cfg);

  int partialExit = 0;
  AggregatedRestoreResult agg{};

  // Restore disk metadata first (MBR/GPT headers)
  {
    fs::path diskMetaPath = safe_repo_manifest_path(repoRoot, dm.diskMetaManifest.wstring());
    Log::Info("restore", "Restoring disk metadata");
    if (!args.telemetryOutput) std::cout << "Restoring disk metadata...\n";
    RestoreReporter rep;
    rep.machine = args.telemetryOutput;
    Engine::RestoreManifestOptions ro{};
    ro.repoRoot = repoRoot;
    ro.manifestPath = diskMetaPath;
    ro.baseOffset = 0;
    ro.progressEveryBytes = args.telemetryOutput ? 0 : (512ull * 1024ull * 1024ull);
    ro.bestEffort = args.bestEffort;
    ro.allowPartial = args.allowPartial;
    ro.verifyChunks = !args.noVerifyChunks;
    ro.workers = args.restoreWorkers;
    ro.packOrder = args.restorePackOrder;
    ro.decryptionKey = decryptionKey;
    auto rr = Engine::RestoreManifestIntoWriter(ro, *writer, &rep);
    report_best_effort_gaps(rr, args.telemetryOutput);
    merge_restore_result(agg, rr);
    if (int rc = restore_partial_exit_code(rr, args)) partialExit = rc;

    if (sizeBytes != dm.diskBytes) {
      if (dm.isGpt) {
        Log::Info("restore", "Patching GPT for new disk size");
        if (!args.telemetryOutput) std::cout << "Patching GPT for new disk size...\n";
        patch_disk_gpt_for_size(*writer, sizeBytes, dm.diskBytes);
      } else {
        Log::Warn("restore", "Disk is MBR; not patching partition table for new size (restored image is correct for original size)");
        if (!args.telemetryOutput) std::cout << "WARNING: MBR disk restored to different size; partition table not updated. Image may need manual fix or use same size.\n";
      }
    }
  }

  // Restore each volume into its disk offset
  for (const auto& v : dm.vols) {
    fs::path mp = safe_repo_manifest_path(repoRoot, v.manifestFileName.wstring());
    Log::Info("restore", "Restoring volume at offset " + std::to_string(v.start) + " : " + narrow(v.volume));
    if (!args.telemetryOutput) std::cout << "Restoring volume at offset " << v.start << " : " << narrow(v.volume) << "\n";
    RestoreReporter rep;
    rep.machine = args.telemetryOutput;
    Engine::RestoreManifestOptions ro{};
    ro.repoRoot = repoRoot;
    ro.manifestPath = mp;
    ro.baseOffset = v.start;
    ro.progressEveryBytes = args.telemetryOutput ? 0 : (512ull * 1024ull * 1024ull);
    ro.bestEffort = args.bestEffort;
    ro.allowPartial = args.allowPartial;
    ro.verifyChunks = !args.noVerifyChunks;
    ro.workers = args.restoreWorkers;
    ro.packOrder = args.restorePackOrder;
    ro.decryptionKey = decryptionKey;
    auto rr = Engine::RestoreManifestIntoWriter(ro, *writer, &rep);
    report_best_effort_gaps(rr, args.telemetryOutput);
    merge_restore_result(agg, rr);
    if (int rc = restore_partial_exit_code(rr, args)) partialExit = rc;
  }

  writer->Finalize();

  if (args.dhr) {
    Log::Info("restore", "DHR: starting");
    DhrResult dr = PerformDhr(cfg.outPath.wstring(), formatStr, args.driverPaths, args.dhrForceUnsigned);
    log_dhr_result(args.telemetryOutput, dr);
    if (dhr_zero_drivers_is_fatal(args, dr)) {
      emit_dhr_zero_drivers_failure(args.telemetryOutput, dr);
      return 6;
    }
  }

  Log::Info("restore", "Disk restore complete: " + narrow(cfg.outPath.wstring()));
  if (args.telemetryOutput) {
    // Disk restores fan out across many manifests; surface a single
    // OK/PARTIAL decision based on the aggregated gap counters so a
    // single hole-filled volume cannot masquerade as a clean disk.
    emit_restore_telemetry_result(args, agg.totals, narrow(cfg.outPath.wstring()));
  } else {
    std::cout << "Disk restore complete: " << narrow(cfg.outPath.wstring()) << "\n";
  }
  return partialExit;
}

int cmd_restore(const Args& args) {
  ConnectIfRequested(args);
  InstallConsoleCancelHandler();

  RunReport report;
  report.operation = "restore";
  report.machine = narrow(get_machine_name());
  report.volume = narrow(args.volume);
  report.startedUtc = narrow(iso_utc_now());
  auto t0 = std::chrono::steady_clock::now();

  const bool skipRepoSideEffects = restore_skip_repo_side_effects(args);
  if (skipRepoSideEffects) {
    Log::Info("restore", "Repo side effects suppressed (WinPE or --no-repo-side-effects). "
                          "Will not write run report or mutate bsafe.bst inside repo.");
  }

  // Notify dashboard: restore starting
  if (!skipRepoSideEffects) {
    Report::ActivityEvent ae;
    ae.operation = "restore";
    ae.status = "running";
    ae.machine = report.machine;
    ae.volume = report.volume;
    ae.timestampUtc = report.startedUtc;
    if (!args.repo.empty()) Report::PushActivity(fs::path(args.repo), ae);
  }

  try {
    fs::path repoRoot(args.repo);
    if (repoRoot.empty()) throw std::runtime_error(kRepoRequiredMsg);

    auto escrowUnlock = CmdEscrow::OpenUnlockIfRequested(args, repoRoot);

    const bool markerEncrypted = IsRepoEncrypted(repoRoot);
    const bool encryptedChunks = RepoHasEncryptedChunksBestEffort(repoRoot);
    if (encryptedChunks && !markerEncrypted) {
      throw std::runtime_error("Repo appears to contain encrypted chunks but repo.encrypted marker is missing or invalid. Repo is inconsistent and cannot be safely restored.");
    }

    std::string passwordSource = args.passwordSource;
    bool passwordFromCredentialManager = false;
    if (markerEncrypted && passwordSource.empty() && !escrowUnlock.has_value()) {
      std::wstring storedPass;
      if (Recovery::GetRepoEncryptPassword(repoRoot.wstring(), storedPass) && !storedPass.empty()) {
        passwordSource = narrow(storedPass);
        passwordFromCredentialManager = true;
        SecureZeroMemory(storedPass.data(), storedPass.size() * sizeof(wchar_t));
        Log::Info("restore", "Using encryption password from Windows Credential Manager.");
      }
    }

    if (markerEncrypted && passwordSource.empty() && !escrowUnlock.has_value()) {
      throw std::runtime_error(
        "Repo is encrypted but no decryption key supplied (missing --password). "
        "BSAFE does not prompt. Use --password env:VAR, --password file:path, --password stdin, or --password <literal>, "
        "or offline unlock with --recovery-escrow (--escrow-file) and --recovery-password, or the same passphrase via --password.");
    }

    if (!passwordFromCredentialManager && !passwordSource.empty() && PasswordSourceIsLiteral(passwordSource) && IsRepoEncrypted(repoRoot)) {
      Log::Warn("restore", kPasswordCliWarn);
      if (!args.telemetryOutput) std::cerr << kPasswordCliWarn << "\n";
    }

    DecryptionKeyGuard keyGuard;
    const uint8_t* decryptionKey = LoadDecryptionKeyIfNeeded(repoRoot, passwordSource, keyGuard) ? keyGuard.key.data() : nullptr;

    int rc = 0;
    if (!args.diskManifestPath.empty()) {
      // .bdm files live under <repo>/data/disks (see cmd_backup_disk, list_disk_volumes). UI passes filename only;
      // do not open relative to process CWD (WinPE would look on X:\ and fail).
      fs::path dm = RepoDisksDir(repoRoot) / fs::path(args.diskManifestPath);
      if (!fs::exists(dm))
        dm = fs::path(args.diskManifestPath);
      if (!fs::exists(dm))
        throw std::runtime_error("Disk manifest not found: " + narrow(fs::path(args.diskManifestPath).wstring()));
      rc = do_restore_disk(args, repoRoot, dm, decryptionKey);
    } else {
      fs::path manifestPath = ResolveManifestPath(repoRoot, args.manifestPath, args.at, args.useLatest);
      report.manifest = narrow(manifestPath.filename().wstring());
      if (args.bootableFromC)
        rc = do_restore_bootable_from_c(args, repoRoot, manifestPath, decryptionKey);
      else
        rc = do_restore_volume(args, repoRoot, manifestPath, decryptionKey);
    }

    auto t1 = std::chrono::steady_clock::now();
    report.finishedUtc = narrow(iso_utc_now());
    report.durationSeconds = (uint64_t)std::chrono::duration_cast<std::chrono::seconds>(t1 - t0).count();
    report.result = (rc == 0) ? "success" : "failure";
    if (!skipRepoSideEffects) {
      Report::Submit(fs::path(args.repo), report);
      Report::ActivityEvent ae; ae.operation="restore"; ae.status=report.result;
      ae.machine=report.machine; ae.volume=report.volume; ae.timestampUtc=report.finishedUtc;
      Report::PushActivity(fs::path(args.repo), ae);
    }
    return rc;

  } catch (const std::exception& ex) {
    Log::Error("restore", ex.what());
    if (args.telemetryOutput) Machine::result_fail(true, ex.what());
    else std::cerr << "ERROR: " << ex.what() << "\n";

    auto t1 = std::chrono::steady_clock::now();
    report.finishedUtc = narrow(iso_utc_now());
    report.durationSeconds = (uint64_t)std::chrono::duration_cast<std::chrono::seconds>(t1 - t0).count();
    report.result = "failure";
    report.errorMessage = ex.what();
    if (!skipRepoSideEffects) {
      Report::Submit(fs::path(args.repo), report);
      Report::ActivityEvent ae; ae.operation="restore"; ae.status="failure";
      ae.machine=report.machine; ae.volume=report.volume; ae.errorMessage=ex.what();
      ae.timestampUtc=report.finishedUtc;
      Report::PushActivity(fs::path(args.repo), ae);
    }
    return 2;
  }
}
