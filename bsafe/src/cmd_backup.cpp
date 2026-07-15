#include "cmd_backup.h"

#include "backup_internal.h"
#include "backup_state.h"
#include "cmd_backup_disk.h"
#include "engine_backup.h"

#include "bsafe_common.h"
#include "bsafe_pause.h"
#include "bsafe_compress.h"
#include "bsafe_crypto.h"
#include "bsafe_log.h"
#include "bsafe_machine_output.h"
#include "bsafe_recovery.h"
#include "bsafe_repo.h"
#include "bsafe_format.h"
#include "bsafe_pe_drivers_capture.h"
#include "bsafe_machine_inventory.h"
#include "bsafe_net.h"
#include "bsafe_vss.h"
#include "bsafe_preflight.h"
#include "bsafe_rescue.h"
#include "bsafe_volume_id.h"
#include "bsafe_settings.h"
#include "bsafe_report.h"
#include "disk_enum.h"
#include "ntfs_usedblocks.h"
#include "ntfs_usn.h"
#include "bsafe_bitmap.h"
#include "bsafe_catalog.h"
#include "bsafe_manifest_chain.h"
#include "cmd_gc.h"

#include <array>
#include <atomic>
#include <condition_variable>
#include <algorithm>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <queue>
#include <sstream>
#include <thread>
#include <vector>
#include <chrono>
#include <cwctype>
#include <deque>
#include <set>
#include <unordered_map>

#include <objbase.h>

static const unsigned kBackupWorkers = 4;
static const size_t kBackupWriteQueueMax = 32;
static constexpr const char kWarnPersistExcludes[] = "Could not persist backup excludes to bsafe.bst";
static constexpr const char kVssDelSetAfterBackup[] = "vss: post-backup snapshot delete failed: ";
static constexpr const char kVssDelResumedAfterBackup[] = "vss: post-backup resumed snapshot delete failed: ";
static constexpr const char kMachineDetailsCaptureFail[] = "machine details: capture failed";
static constexpr const char kMachineDetailsSaveFail[] = "machine details: save to repo failed";

// Atomically updates the repository's <latest> pointer with one retry.
// Throws std::runtime_error on persistent failure so callers cannot accidentally
// commit a snapshot while leaving <latest> stale (a class of corruption that
// would silently send restores to a previous snapshot).
//
// E5 (interaction with A1): callers must only invoke this AFTER a fully sealed
// manifest.commit() and ensure_manifest_index_consistency(). The function
// also refuses to publish if cancellation has been signalled in the small
// window between manifest.commit() and the latest-pointer write. Even though
// such a manifest is technically complete (sealed and indexed), refusing to
// publish it on cancel preserves the user-visible invariant "an interrupted
// backup never changes which snapshot a restore would pick by default". A1
// already promotes a failed pointer write into an exception instead of a
// silent success+stale-pointer; this guard adds the symmetric protection
// against deliberate cancellation racing the publish step.
static void commit_latest_pointer_or_throw(const fs::path& repoRoot, const fs::path& manifestFileName) {
  if (g_cancel.load()) {
    Log::Warn("backup", "Skipping <latest> publish for " + narrow(manifestFileName.wstring()) +
                         " because cancellation was requested before the pointer was updated.");
    throw std::runtime_error("Cancelled");
  }
  if (WriteLatestPointerAtomic(repoRoot, manifestFileName)) return;
  // Brief retry to ride out a transient AV / network share lock.
  ::Sleep(250);
  if (g_cancel.load()) {
    Log::Warn("backup", "Skipping <latest> publish retry for " + narrow(manifestFileName.wstring()) +
                         " because cancellation was requested.");
    throw std::runtime_error("Cancelled");
  }
  if (WriteLatestPointerAtomic(repoRoot, manifestFileName)) {
    Log::Warn("backup", "Latest-pointer write succeeded on retry for " + narrow(manifestFileName.wstring()));
    return;
  }
  Log::Error("backup", "Failed to update <latest> pointer to " + narrow(manifestFileName.wstring()) +
                       " after retry; snapshot is committed but not yet the default for restore.");
  throw std::runtime_error("Failed to update repository <latest> pointer to " +
                           narrow(manifestFileName.wstring()) +
                           " (snapshot file is committed; rerun backup or run 'bsafe repair' to refresh the pointer)");
}

struct BackupChunkTask {
  uint64_t offset = 0;
  uint32_t length = 0;
};

struct CompletedBackupChunk {
  size_t taskIndex = 0;
  uint64_t offset = 0;
  uint32_t length = 0;
  std::array<uint8_t, 32> sha{};
  std::vector<uint8_t> data;
  bool reuseFromPack = false;  // when true, chunk is in pack; read via reuseLoc, no volume read
  ChunkLoc reuseLoc{};
};

static std::wstring ensure_trailing_slash(std::wstring s) {
  if (!s.empty() && s.back() != L'\\') s.push_back(L'\\');
  return s;
}

static bool starts_with(const std::wstring& s, const std::wstring& prefix) {
  return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}
static bool ends_with(const std::wstring& s, const std::wstring& suffix) {
  return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

// Resolve a path to its volume root (e.g. C:\Users\Ben\OneDrive -> C:). Returns empty on failure.
static std::wstring resolve_path_to_volume(const std::wstring& path) {
  if (path.size() < 2) return {};
  std::wstring full = path;
  if (full.back() != L'\\') full += L'\\';
  wchar_t volBuf[MAX_PATH] = {};
  if (!GetVolumePathNameW(full.c_str(), volBuf, (DWORD)std::size(volBuf))) return {};
  std::wstring volRoot(volBuf);
  while (!volRoot.empty() && (volRoot.back() == L'\\' || volRoot.back() == L'/')) volRoot.pop_back();
  if (volRoot.size() >= 2 && volRoot[1] == L':') return volRoot.substr(0, 2);  // "C:"
  return {};
}

// Return paths to standard cloud-sync folders under the current user profile that exist.
static std::vector<std::wstring> get_cloud_sync_folder_paths() {
  std::vector<std::wstring> out;
  wchar_t profile[MAX_PATH] = {};
  if (GetEnvironmentVariableW(L"USERPROFILE", profile, (DWORD)std::size(profile)) == 0) return out;
  std::wstring base(profile);
  if (base.empty() || (base.back() != L'\\' && base.back() != L'/')) base += L'\\';
  struct Named { const wchar_t* name; } named[] = {
    { L"OneDrive" },
    { L"Dropbox" },
    { L"Box" },
    { L"Google Drive" },
    { L"iCloud Drive" },
    { L"iCloudDrive" },
  };
  for (const auto& n : named) {
    std::wstring p = base + n.name;
    DWORD att = GetFileAttributesW(p.c_str());
    if (att != INVALID_FILE_ATTRIBUTES && (att & FILE_ATTRIBUTE_DIRECTORY)) out.push_back(p);
  }
  // OneDrive - CompanyName (e.g. OneDrive - Contoso)
  try {
    for (const auto& e : fs::directory_iterator(base)) {
      if (!e.is_directory()) continue;
      std::wstring name = e.path().filename().wstring();
      if (name.size() > 8 && name.compare(0, 8, L"OneDrive ") == 0 && name != L"OneDrive") out.push_back(e.path().wstring());
    }
  } catch (...) {}
  return out;
}

// Build the ordered set of volumes to back up: primary volume + volumes from includePaths + cloud folders.
static std::vector<std::wstring> build_backup_volumes(const Args& args) {
  std::set<std::wstring> seen;
  std::vector<std::wstring> ordered;
  auto add = [&](const std::wstring& vol) {
    if (vol.size() < 2 || vol[1] != L':') return;  // require "X:" form
    std::wstring v = vol.substr(0, 2);
    if (seen.find(v) != seen.end()) return;
    seen.insert(v);
    ordered.push_back(v);
  };
  if (!args.volume.empty()) {
    std::wstring vol = args.volume;
    for (size_t pos = 0; pos < vol.size(); ) {
      size_t comma = vol.find(L',', pos);
      std::wstring part = (comma == std::wstring::npos) ? vol.substr(pos) : vol.substr(pos, comma - pos);
      pos = (comma == std::wstring::npos) ? vol.size() : comma + 1;
      while (!part.empty() && (part.front() == L' ' || part.front() == L'\t')) part.erase(0, 1);
      while (!part.empty() && (part.back() == L' ' || part.back() == L'\t')) part.pop_back();
      if (!part.empty()) add(part);
    }
  }
  for (const auto& p : args.includePaths) {
    std::wstring v = resolve_path_to_volume(p);
    if (!v.empty()) add(v);
    else Log::Warn("backup", "Could not resolve volume for include-path: " + narrow(p));
  }
  if (args.includeCloudFolders) {
    for (const auto& p : get_cloud_sync_folder_paths()) {
      std::wstring v = resolve_path_to_volume(p);
      if (!v.empty()) add(v);
    }
  }
  return ordered;
}

static GUID kVssProviderMicrosoft() {
  // Microsoft Software Shadow Copy provider 1.0
  return GUID{ 0xb5946137, 0x7b9f, 0x4925, { 0xaf, 0x80, 0x51, 0xab, 0xd6, 0x0b, 0x20, 0xd5 } };
}
static GUID kVssProviderStorageCraft() {
  // StorageCraft Volume Snapshot Software Provider (common id)
  return GUID{ 0x24602736, 0xbed9, 0x4619, { 0x91, 0xb0, 0x24, 0x34, 0x47, 0xc6, 0x40, 0x9c } };
}

static bool provider_present_by_id(const std::vector<VssProviderInfo>& prov, const GUID& id) {
  for (const auto& p : prov) if (IsEqualGUID(p.id, id)) return true;
  return false;
}

static GUID parse_vss_provider_id(const std::string& s) {
  std::string v = s;
  for (char& c : v) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
  if (v == "auto" || v.empty()) return GUID_NULL;
  if (v == "microsoft") return kVssProviderMicrosoft();
  if (v == "storagecraft") return kVssProviderStorageCraft();
  if (v == "prefer-storagecraft" || v == "prefer_storagecraft") {
    auto prov = VssListProvidersBestEffort();
    if (provider_present_by_id(prov, kVssProviderStorageCraft())) return kVssProviderStorageCraft();
    if (provider_present_by_id(prov, kVssProviderMicrosoft())) return kVssProviderMicrosoft();
    return GUID_NULL;
  }
  if (v == "prefer-microsoft" || v == "prefer_microsoft") {
    // Always force Microsoft for prefer-microsoft.
    // If provider enumeration fails, falling back to GUID_NULL would let VSS auto-pick
    // a third-party provider that can hang at DoSnapshotSet on some systems.
    return kVssProviderMicrosoft();
  }
  std::wstring ws = widen(s);
  GUID g = GUID_NULL;
  HRESULT hr = CLSIDFromString(ws.c_str(), &g);
  if (FAILED(hr)) throw std::runtime_error("Invalid --vss-provider (use auto|microsoft|storagecraft|prefer-storagecraft|prefer-microsoft|{GUID}): " + s);
  return g;
}

static UniqueHandle open_snapshot_raw_volume(const std::wstring& snapshotDeviceNoSlash) {
  UniqueHandle h(CreateFileW(
    snapshotDeviceNoSlash.c_str(),
    GENERIC_READ,
    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
    nullptr,
    OPEN_EXISTING,
    FILE_ATTRIBUTE_NORMAL,
    nullptr
  ));
  return h;
}

static uint64_t get_raw_volume_length_bytes(HANDLE hVolume) {
  GET_LENGTH_INFORMATION gli{};
  DWORD br = 0;
  if (!DeviceIoControl(hVolume, IOCTL_DISK_GET_LENGTH_INFO, nullptr, 0, &gli, sizeof(gli), &br, nullptr)) {
    DWORD e = GetLastError();
    throw std::runtime_error("IOCTL_DISK_GET_LENGTH_INFO failed: " + narrow(winerr(e)));
  }
  return (uint64_t)gli.Length.QuadPart;
}

// Find the most recent manifest (by file mtime) for the same volume. Used when the
// latest pointer in bsafe.bst is missing or points to a different volume.
static bool find_latest_manifest_for_volume(const fs::path& repoRoot, const std::wstring& volumeLabelForName, fs::path& outPath) {
  const std::wstring want = CanonicalVolumeIdForCompare(volumeLabelForName);
  fs::path manifestsDir = RepoManifestsDir(repoRoot);
  fs::path best;
  auto bestTime = fs::file_time_type::min();
  std::error_code ec;
  for (const auto& e : fs::directory_iterator(manifestsDir, ec)) {
    if (ec) break;
    if (!e.is_regular_file()) continue;
    std::wstring ext = e.path().extension().wstring();
    for (auto& c : ext) c = (wchar_t)std::towlower((wint_t)(unsigned char)c);
    if (ext != L".bsm") continue;
    try {
      ManifestMeta m = ReadManifestMeta(e.path());
      if (CanonicalVolumeIdForCompareU8(m.volume) != want) continue;
      auto t = fs::last_write_time(e.path(), ec);
      if (ec) continue;
      if (!best.empty() && t <= bestTime) continue;
      bestTime = t;
      best = e.path();
    } catch (const std::exception& ex) {
      Log::Warn("backup", "Skipping manifest (failed to read): " + narrow(e.path().wstring()) + " - " + ex.what());
      continue;
    } catch (...) {
      Log::Warn("backup", "Skipping manifest (failed to read): " + narrow(e.path().wstring()));
      continue;
    }
  }
  if (best.empty()) return false;
  outPath = best;
  return true;
}

struct PrevManifestDecision {
  bool incremental = false;
  bool deltaManifest = false;
  fs::path prevManifestPath;  // path to the previous manifest (for bitmap XOR)
  std::unordered_map<uint64_t, ManifestEntry> prevByOffset;
  uint32_t chunkSize = 0;
  std::wstring parentFileName;
  uint32_t chainDepth = 0;
};

static PrevManifestDecision decide_prev_manifest_and_delta(const Args& args,
                                                           bool resume,
                                                           const fs::path& repoRoot,
                                                           const std::wstring& volumeLabelForName,
                                                           uint32_t cluster,
                                                           uint32_t currentChunkSize)
{
  PrevManifestDecision d{};
  d.chunkSize = currentChunkSize;

  if (args.fullBackup) {
    Log::Info("backup", "Incremental: disabled by --full");
    return d;
  }
  if (resume) {
    Log::Info("backup", "Incremental: disabled while resuming an incomplete run");
    return d;
  }

  fs::path prevPath;
  bool havePrev = false;
  fs::path latestPath;
  if (ReadLatestPointer(repoRoot, latestPath)) {
    if (!file_exists(latestPath)) {
      Log::Warn("backup", "Incremental: latest pointer exists but file is missing: " + narrow(latestPath.wstring()));
    } else {
      try {
        ManifestMeta latestMeta = ReadManifestMeta(latestPath);
        const std::wstring want = CanonicalVolumeIdForCompare(volumeLabelForName);
        const std::wstring got = CanonicalVolumeIdForCompareU8(latestMeta.volume);
        if (got == want) {
          prevPath = latestPath;
          havePrev = true;
          Log::Info("backup", "Incremental: using latest pointer: " + narrow(prevPath.filename().wstring()));
        } else {
          Log::Info("backup", "Incremental: latest points to different volume (latest=" + latestMeta.volume +
                             " want=" + narrow(volumeLabelForName) + "); scanning for newest manifest for this volume");
        }
      } catch (const std::exception& e) {
        Log::Warn("backup", std::string("Incremental: failed to read latest manifest meta: ") + e.what());
      }
    }
  } else {
    Log::Info("backup", "Incremental: no latest pointer found; scanning for newest manifest for this volume");
  }

  if (!havePrev) {
    if (find_latest_manifest_for_volume(repoRoot, volumeLabelForName, prevPath)) {
      havePrev = true;
      Log::Info("backup", "Incremental: newest matching manifest: " + narrow(prevPath.filename().wstring()));
    } else {
      Log::Info("backup", "Incremental: no previous manifest found for this volume; doing full backup");
      return d;
    }
  }

  try {
    ManifestMeta prevMeta = ReadManifestMeta(prevPath);
    uint32_t prevChunk = prevMeta.chunk;
    if (prevChunk > 0 && (prevChunk % cluster) == 0) {
      std::vector<ManifestEntry> prevEnts;
      ReadManifestEntries(prevPath, prevEnts);
      d.prevByOffset.reserve(prevEnts.size());
      for (const auto& e : prevEnts) d.prevByOffset[e.off] = e;
      d.incremental = true;
      d.chunkSize = prevChunk;
      d.prevManifestPath = prevPath;
      Log::Info("backup", "Incremental: using previous manifest " + narrow(prevPath.filename().wstring()) + " (" + std::to_string(d.prevByOffset.size()) + " chunks). Unchanged chunks will not be written to pack.");

      if (args.deltaBackup) {
        d.deltaManifest = true;
        d.parentFileName = prevPath.filename().wstring();
        d.chainDepth = prevMeta.chainDepth + 1;
        Log::Info("backup", "Delta mode: writing delta manifest parent=" + narrow(d.parentFileName) + " depth=" + std::to_string(d.chainDepth));
      }
    } else {
      Log::Info("backup", "Incremental: previous manifest chunk size not aligned with volume cluster; doing full backup. prev_chunk=" +
                         std::to_string(prevChunk) + " cluster=" + std::to_string(cluster));
    }
  } catch (const std::exception& e) {
    Log::Warn("backup", std::string("Incremental: could not load previous manifest: ") + e.what());
  }

  if (args.deltaBackup && !d.deltaManifest) {
    Log::Warn("backup", "Delta mode requested but no previous manifest is usable. Falling back to full manifest this run.");
  }

  return d;
}

static void ensure_manifest_index_consistency(const fs::path& repoRoot, const fs::path& manifestPath) {
  std::vector<ManifestEntry> entries;
  ReadManifestEntries(manifestPath, entries);
  IndexReader idx(repoRoot);

  uint64_t missing = 0;
  std::string firstMissingSha;
  for (const auto& e : entries) {
    ChunkLoc loc{};
    if (!idx.TryGet(e.sha, loc)) {
      missing++;
      if (firstMissingSha.empty()) firstMissingSha = hex_encode(e.sha.data(), e.sha.size());
    }
  }

  if (missing != 0) {
    throw std::runtime_error(
      "Post-backup consistency check failed: manifest references " + std::to_string(missing) +
      " chunk(s) missing from index. first_missing_sha=" + firstMissingSha);
  }
}

static void read_manifest_entries_resolved(const fs::path& repoRoot,
                                          const fs::path& manifestPath,
                                          std::vector<ManifestEntry>& out)
{
  auto chain = ManifestChain::Resolve(repoRoot, manifestPath);
  out = std::move(chain.resolvedEntriesByOffset);
}

static NtfsExtentInfo ntfs_query_volume_data_only(const std::wstring& volumeRootPath) {
  auto strip_trailing_slash = [](std::wstring s) {
    while (!s.empty() && (s.back() == L'\\' || s.back() == L'/')) s.pop_back();
    return s;
  };
  const std::wstring noSlash = strip_trailing_slash(volumeRootPath);

  UniqueHandle h(CreateFileW(noSlash.c_str(), GENERIC_READ,
    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
    FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!h) {
    h.reset(CreateFileW(volumeRootPath.c_str(), GENERIC_READ,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
      FILE_FLAG_BACKUP_SEMANTICS, nullptr));
  }
  if (!h) {
    DWORD e = GetLastError();
    throw std::runtime_error("Open NTFS volume root failed: " + narrow(winerr(e)));
  }

  NTFS_VOLUME_DATA_BUFFER ntfs{};
  DWORD br = 0;
  if (!DeviceIoControl(h.get(), FSCTL_GET_NTFS_VOLUME_DATA, nullptr, 0, &ntfs, sizeof(ntfs), &br, nullptr)) {
    DWORD e = GetLastError();
    throw std::runtime_error("FSCTL_GET_NTFS_VOLUME_DATA failed: " + narrow(winerr(e)));
  }

  NtfsExtentInfo info{};
  info.bytesPerCluster = ntfs.BytesPerCluster;
  info.volumeBytes = (uint64_t)ntfs.TotalClusters.QuadPart * (uint64_t)ntfs.BytesPerCluster;
  return info;
}

static std::wstring volume_root_to_device_for_usn(const std::wstring& volumeRoot) {
  std::wstring v = volumeRoot;
  while (!v.empty() && (v.back() == L'\\' || v.back() == L'/')) v.pop_back();
  if (v.size() >= 2 && v[1] == L':') {
    // "C:" or "C:\" -> "\\.\C:"
    return std::wstring(L"\\\\.\\") + v.substr(0, 2);
  }
  // Assume a volume GUID path ("\\?\Volume{GUID}") is already a device name usable for CreateFile.
  return v;
}

static void merge_extents_inplace(std::vector<std::pair<uint64_t, uint64_t>>& extents) {
  // extents are (off, len) in bytes. Merge overlaps and adjacency.
  if (extents.empty()) return;
  std::sort(extents.begin(), extents.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  size_t w = 0;
  for (size_t i = 0; i < extents.size(); ++i) {
    auto [off, len] = extents[i];
    if (len == 0) continue;
    if (w == 0) {
      extents[w++] = {off, len};
      continue;
    }
    auto& prev = extents[w - 1];
    const uint64_t prevEnd = prev.first + prev.second;
    const uint64_t end = off + len;
    if (off <= prevEnd) {
      if (end > prevEnd) prev.second = end - prev.first;
    } else if (off == prevEnd) {
      prev.second += len;
    } else {
      extents[w++] = {off, len};
    }
  }
  extents.resize(w);
}

static void run_gc_after_backup_if_requested(const Args& args) {
  if (!args.gcAfter) return;

  fs::path repoRoot(args.repo);
  if (repoRoot.empty()) return;

  // Retention is repo-scoped. Only an explicit CLI --keep-days overrides;
  // plan-loaded keepDays must not shrink retention below other plans' windows.
  uint32_t keepDays = 90;
  bool keepLatest = true;
  if (args.keepDaysExplicit) {
    keepDays = args.keepDays;
    keepLatest = args.keepLatest;
  } else {
    Recovery::ReadEffectiveRepoRetention(repoRoot, keepDays, keepLatest);
  }
  try {
    GcOptions opts;
    // After a successful backup we never want to leave any volume empty.
    // Even if config says keepDays=1 and the new snapshot is older than 1 day
    // (clock skew), the last-snapshot guard inside RunGc will pin it.
    opts.allowEmptyRepo = false;
    // Always do a full pack sweep after backup so crash-orphan packs from a
    // prior interrupted run are reclaimed, not deferred to a daily early-out skip.
    opts.forceFullSweep = true;
    RunGc(repoRoot, keepDays, keepLatest, args.telemetryOutput, opts);
  } catch (const std::exception& e) {
    Log::Warn("gc", std::string("GC after backup failed: ") + e.what());
  }
}

// Best-effort ESP/MSR images into repo/boot for restore --boot.
static void capture_boot_partitions_to_repo(const fs::path& repoRoot, const std::wstring& volume) {
  try {
    std::wstring volRoot = volume;
    if (volRoot.size() == 2 && volRoot[1] == L':') volRoot += L"\\";

    uint32_t diskIndex = 0;
    if (!GetDiskIndexForVolume(volRoot, diskIndex)) {
      Log::Info("backup", "boot: no disk for volume " + narrow(volume));
      return;
    }

    fs::path bootDir = RepoBootDir(repoRoot);
    ensure_dir(bootDir);

    static const uint64_t kSectorSize = 512;
    static const uint64_t kEspMaxBytes = 204800ULL * kSectorSize;   // 100 MB
    static const uint64_t kMsrMaxBytes = 32768ULL * kSectorSize;    // 16 MB

    uint64_t espOff = 0, espLen = 0;
    if (FindEspPartition(diskIndex, espOff, espLen)) {
      uint64_t espRead = (espLen > kEspMaxBytes) ? kEspMaxBytes : espLen;
      std::vector<uint8_t> espBuf;
      if (ReadDiskRegion(diskIndex, espOff, espRead, espBuf)) {
        fs::path espPath = bootDir / "esp.img";
        fs::path espTmp = bootDir / "esp.img.tmp";
        {
          UniqueHandle h(CreateFileW(espTmp.c_str(), GENERIC_WRITE, 0, nullptr,
            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
          if (h) {
            write_all(h.get(), espBuf.data(), (uint32_t)espBuf.size());
            flush_handle(h.get());
          }
        }
        MoveFileExW(espTmp.c_str(), espPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
        Log::Info("backup", "boot: ESP saved " + std::to_string(espBuf.size()) + " bytes");
      }
    } else {
      Log::Info("backup", "boot: no ESP on disk " + std::to_string(diskIndex));
    }

    uint64_t msrOff = 0, msrLen = 0;
    if (FindMsrPartition(diskIndex, msrOff, msrLen)) {
      uint64_t msrRead = (msrLen > kMsrMaxBytes) ? kMsrMaxBytes : msrLen;
      std::vector<uint8_t> msrBuf;
      if (ReadDiskRegion(diskIndex, msrOff, msrRead, msrBuf)) {
        fs::path msrPath = bootDir / "msr.img";
        fs::path msrTmp = bootDir / "msr.img.tmp";
        {
          UniqueHandle h(CreateFileW(msrTmp.c_str(), GENERIC_WRITE, 0, nullptr,
            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
          if (h) {
            write_all(h.get(), msrBuf.data(), (uint32_t)msrBuf.size());
            flush_handle(h.get());
          }
        }
        MoveFileExW(msrTmp.c_str(), msrPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
        Log::Info("backup", "boot: MSR saved " + std::to_string(msrBuf.size()) + " bytes");
      }
    }
  } catch (const std::exception& ex) {
    Log::Warn("backup", std::string("boot: ") + ex.what());
  }
}

static void capture_pe_drivers_if_requested(const fs::path& repoRoot, const Args& run) {
  if (!run.capturePeDrivers) return;
  Log::Info("backup", "pe-drivers: exporting (may take a while)");
  CapturePeDriversToRepo(repoRoot);
}

static void save_details_after_backup_if_requested(const Args& args, const fs::path& repoRoot) {
  if (args.noDetails) return;
  Recovery::MachineDetails d;
  if (!Recovery::CaptureMachineDetails(d, true)) {
    Log::Warn("backup", kMachineDetailsCaptureFail);
    return;
  }
  if (!Recovery::SaveDetailsToRepo(repoRoot, d, "backing_up")) {
    Log::Warn("backup", kMachineDetailsSaveFail);
    return;
  }
  Log::Info("backup", "Saved details to " + narrow(Recovery::RepoDatabasePath(repoRoot).wstring()));
}

// Binary search: does [off, off+len) overlap any range in sorted, merged extents?
static bool overlaps_changed_extent(uint64_t off, uint32_t len,
                                    const std::vector<std::pair<uint64_t,uint64_t>>& extents) {
  if (extents.empty()) return false;
  const uint64_t end = off + (uint64_t)len;
  // Find first extent whose end (e.first + e.second) is > off.
  auto it = std::lower_bound(extents.begin(), extents.end(), off,
    [](const std::pair<uint64_t,uint64_t>& e, uint64_t val) {
      return e.first + e.second <= val;
    });
  // If that extent starts before our end, they overlap.
  return (it != extents.end() && it->first < end);
}

struct BackupExcludeRule {
  int id = 0;
  std::wstring pattern; // normalized path pattern, rooted (starts with '\')
  bool prefix = false;  // true => pattern is prefix, false => exact path
};

struct ActiveExcludeMatcher {
  std::wstring pattern; // normalized path pattern, rooted (starts with '\')
  bool prefix = false;  // true => pattern is prefix, false => exact path
};

static const std::vector<BackupExcludeRule>& backup_exclude_rules() {
  static const std::vector<BackupExcludeRule> kRules = {
    {1, L"\\pagefile.sys", false},
    {2, L"\\hiberfil.sys", false},
    {3, L"\\swapfile.sys", false},
    {4, L"\\dumpstack.log.tmp", false},
    {5, L"\\windows\\temp\\", true},
    {6, L"\\$recycle.bin\\", true},
    {7, L"\\windows\\softwaredistribution\\download\\", true},
    {8, L"\\system volume information\\", true},
  };
  return kRules;
}

static std::wstring normalize_catalog_path(std::wstring s) {
  if (s.empty() || s[0] != L'\\') s = L"\\" + s;
  for (auto& c : s) {
    if (c == L'/') c = L'\\';
    c = (wchar_t)std::towlower((wint_t)c);
  }
  return s;
}

static std::string trim_copy(const std::string& s) {
  size_t b = 0;
  while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) b++;
  size_t e = s.size();
  while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) e--;
  return s.substr(b, e - b);
}

static ActiveExcludeMatcher matcher_from_path_spec(const std::string& spec, const std::wstring& backupVolumeLabel) {
  std::string raw = trim_copy(spec);
  if (raw.empty()) throw std::runtime_error("Invalid --exclude path: empty value");

  std::wstring w = widen(raw);
  for (auto& c : w) {
    if (c == L'/') c = L'\\';
    c = (wchar_t)std::towlower((wint_t)c);
  }

  std::wstring vol = backupVolumeLabel;
  if (vol.size() >= 2 && vol[1] == L':') vol = vol.substr(0, 2);
  for (auto& c : vol) c = (wchar_t)std::towlower((wint_t)c);

  if (w.size() >= 2 && w[1] == L':') {
    std::wstring pathVol = w.substr(0, 2);
    if (pathVol != vol) {
      throw std::runtime_error("Exclude path volume does not match backup volume: " + spec +
                               " (backup volume is " + narrow(backupVolumeLabel) + ")");
    }
    w = w.substr(2); // keep rooted path part
  }

  bool prefix = false;
  if (!w.empty() && w.back() == L'*') {
    prefix = true;
    w.pop_back();
  }
  if (!w.empty() && w.back() == L'\\') {
    prefix = true;
  }

  if (w.empty() || w[0] != L'\\') w = L"\\" + w;
  if (prefix && !w.empty() && w.back() != L'\\') w.push_back(L'\\');

  ActiveExcludeMatcher m{};
  m.pattern = w;
  m.prefix = prefix;
  return m;
}

static uint64_t sum_extent_bytes(const std::vector<std::pair<uint64_t,uint64_t>>& extents) {
  uint64_t n = 0;
  for (const auto& ex : extents) {
    if (UINT64_MAX - n < ex.second) return UINT64_MAX;
    n += ex.second;
  }
  return n;
}

static void subtract_extents_inplace(std::vector<std::pair<uint64_t,uint64_t>>& base,
                                     const std::vector<std::pair<uint64_t,uint64_t>>& cuts)
{
  if (base.empty() || cuts.empty()) return;
  merge_extents_inplace(base);
  std::vector<std::pair<uint64_t,uint64_t>> c = cuts;
  merge_extents_inplace(c);

  std::vector<std::pair<uint64_t,uint64_t>> out;
  out.reserve(base.size());
  size_t j = 0;
  for (const auto& b : base) {
    uint64_t cur = b.first;
    const uint64_t end = b.first + b.second;
    while (j < c.size() && (c[j].first + c[j].second) <= cur) j++;
    size_t k = j;
    while (k < c.size() && c[k].first < end) {
      const uint64_t cStart = c[k].first;
      const uint64_t cEnd = c[k].first + c[k].second;
      if (cStart > cur) out.push_back({ cur, cStart - cur });
      if (cEnd >= end) { cur = end; break; }
      if (cEnd > cur) cur = cEnd;
      k++;
    }
    if (cur < end) out.push_back({ cur, end - cur });
  }
  base.swap(out);
}

static std::set<int> selected_exclude_rule_ids(const Args& args) {
  std::set<int> ids;
  if (args.noTransientBackup) {
    for (const auto& r : backup_exclude_rules()) ids.insert(r.id);
  }
  for (int id : args.excludeIds) ids.insert(id);
  if (ids.empty()) return ids;
  for (int id : ids) {
    bool found = false;
    for (const auto& r : backup_exclude_rules()) if (r.id == id) { found = true; break; }
    if (!found) throw std::runtime_error("Unknown --exclude id: " + std::to_string(id));
  }
  return ids;
}

static std::vector<ActiveExcludeMatcher> build_active_excludes(const Args& args, const std::wstring& backupVolumeLabel) {
  std::vector<ActiveExcludeMatcher> out;
  const std::set<int> ids = selected_exclude_rule_ids(args);
  out.reserve(ids.size() + args.excludePathSpecs.size());

  for (int id : ids) {
    for (const auto& r : backup_exclude_rules()) {
      if (r.id != id) continue;
      ActiveExcludeMatcher m{};
      m.pattern = r.pattern;
      m.prefix = r.prefix;
      out.push_back(std::move(m));
      break;
    }
  }

  for (const auto& s : args.excludePathSpecs) out.push_back(matcher_from_path_spec(s, backupVolumeLabel));
  return out;
}

static bool path_matches_exclude_rule(const std::wstring& pathNorm, const ActiveExcludeMatcher& r) {
  if (r.prefix) {
    if (pathNorm.size() < r.pattern.size()) return false;
    return pathNorm.compare(0, r.pattern.size(), r.pattern) == 0;
  }
  return pathNorm == r.pattern;
}

static void apply_catalog_based_exclusions(const std::wstring& snapshotDevicePath,
                                           const std::vector<ActiveExcludeMatcher>& selectedRules,
                                           std::vector<std::pair<uint64_t,uint64_t>>& extents)
{
  if (selectedRules.empty() || extents.empty()) return;

  FileCatalog cat;
  if (!BuildFileCatalog(snapshotDevicePath, cat)) {
    throw std::runtime_error("Could not build NTFS catalog for exclusions. Retry without --no-transient/--exclude or check snapshot access.");
  }
  std::unordered_map<uint64_t, std::wstring> paths;
  ResolveCatalogPaths(cat, paths);

  std::vector<std::pair<uint64_t,uint64_t>> excludedExtents;
  excludedExtents.reserve(8192);
  uint64_t excludedFiles = 0;

  for (const auto& e : cat.entries) {
    if (e.isDirectory || e.extents.empty()) continue;
    auto pit = paths.find(e.mftRecord);
    if (pit == paths.end()) continue;
    const std::wstring p = normalize_catalog_path(pit->second);

    bool matched = false;
    for (const auto& rule : selectedRules) {
      if (path_matches_exclude_rule(p, rule)) { matched = true; break; }
    }
    if (!matched) continue;
    excludedFiles++;
    for (const auto& ex : e.extents) excludedExtents.push_back(ex);
  }

  if (excludedExtents.empty()) {
    Log::Info("backup", "Exclusions: no matching file extents found.");
    return;
  }

  merge_extents_inplace(excludedExtents);
  const uint64_t before = sum_extent_bytes(extents);
  const uint64_t excluded = sum_extent_bytes(excludedExtents);
  subtract_extents_inplace(extents, excludedExtents);
  const uint64_t after = sum_extent_bytes(extents);
  const uint64_t removed = (before >= after) ? (before - after) : 0;

  Log::Info("backup", "Exclusions applied rules=" + std::to_string((unsigned long long)selectedRules.size()) +
                      " matched_files=" + std::to_string(excludedFiles) +
                      " candidate_excluded_bytes=" + std::to_string((unsigned long long)excluded) +
                      " removed_bytes=" + std::to_string((unsigned long long)removed));
}

static void run_parallel_backup(const std::wstring& devicePath,
                               const std::vector<BackupChunkTask>& tasks,
                               PackStore& store,
                               AtomicManifest& manifest,
                               Sha256Stream& stream,
                               uint64_t& bytesReadTotal,
                               uint64_t& storedNewCount,
                               uint64_t& chunksSkippedUnchanged,
                               uint64_t& smbRecoveryEventsOut,  // Phase 3: number of SMB drops we recovered from in this run
                               const std::unordered_map<uint64_t, ManifestEntry>* prevByOffset,
                               bool deltaManifest,
                               const fs::path& repoRoot,
                               const std::array<uint8_t, 32>* encryptionKey,  // null if repo not encrypted
                               bool telemetryOutput,
                               Engine::Reporter* reporter,
                               const std::vector<std::pair<uint64_t,uint64_t>>* usnChangedExtents = nullptr,
                               const IndexReader* idxForReuse = nullptr,
                               const Args* pauseArgs = nullptr)
{
  smbRecoveryEventsOut = 0;
  if (tasks.empty()) return;

  using clock = std::chrono::steady_clock;
  const auto t0 = clock::now();
  auto lastStats = t0;
  std::deque<std::pair<clock::time_point, uint64_t>> samples;

  uint64_t totalBytesForProgress = 0;
  for (const auto& t : tasks) totalBytesForProgress += t.length;

  std::mutex writeMutex;
  std::condition_variable writeCv;
  std::queue<CompletedBackupChunk> writeQueue;
  std::atomic<bool> taskEnd{false};
  std::exception_ptr workerEx;
  std::atomic<int> workersRunning{(int)kBackupWorkers};

  std::mutex taskMutex;
  std::condition_variable taskCv;
  std::queue<size_t> taskQueue;
  for (size_t i = 0; i < tasks.size(); ++i) taskQueue.push(i);

  const uint64_t progressStep = 256ull * 1024ull * 1024ull;

  // No pack handles are opened here any more. Seal is computed post-write from
  // manifest entries (seal v2), so reused chunks never need to be read back.
  uint64_t skippedCount = 0;
  // Phase 3 (W12.3): checkpoint state for SMB recovery. The writer records
  // `done` bytes and the manifest's durable byte position at the same
  // moments PackStore takes its own checkpoint. On SmbHandleDeadError, the
  // recovery path rewinds done / manifest / nextTaskIndex / taskQueue back
  // to these values.
  uint64_t doneAtCheckpoint = 0;
  uint64_t manifestBytesAtCheckpoint = 0;
  // Counts how many times the writer caught SmbHandleDeadError and recovered;
  // surfaced at the end of the run for the operator report.
  uint64_t smbRecoveryEvents = 0;
  auto writerThread = [&]() {
    uint64_t nextTaskIndex = 0;
    std::map<size_t, CompletedBackupChunk> pending;
    uint64_t done = 0;
    const uint8_t* encKey = encryptionKey ? encryptionKey->data() : nullptr;
    auto lastHeartbeat = clock::now();
    uint64_t lastHeartbeatDone = 0;
    try {
      while (nextTaskIndex < tasks.size()) {
        if (pauseArgs) Pause::CheckPause(*pauseArgs);
        if (g_cancel.load()) throw std::runtime_error("Cancelled");
        uint64_t prevDone = done;
        CompletedBackupChunk item;
        bool got = false;
        {
          std::unique_lock<std::mutex> lock(writeMutex);
          while (writeQueue.empty() && !workerEx) {
            if (workersRunning.load() == 0) break;
            writeCv.wait_for(lock, std::chrono::milliseconds(250));
            if (pauseArgs) Pause::CheckPause(*pauseArgs);
            if (g_cancel.load()) throw std::runtime_error("Cancelled");
            auto now = clock::now();
            if (std::chrono::duration_cast<std::chrono::seconds>(now - lastHeartbeat).count() >= 30) {
              // INFO (not only WARN) so default JSON logs show progress when readers are slow to
              // produce the first chunk (large ReadFile from snapshot, cold disk, or queue backpressure).
              Log::Info("backup", "Parallel backup waiting on readers: done=" +
                        std::to_string(done) + "/" + std::to_string(totalBytesForProgress) +
                        " tasks=" + std::to_string(nextTaskIndex) + "/" + std::to_string(tasks.size()) +
                        " workers=" + std::to_string(workersRunning.load()) +
                        " queueEmpty=" + std::to_string(writeQueue.empty()));
              lastHeartbeat = now;
            }
          }
          if (workerEx) std::rethrow_exception(workerEx);
          if (!writeQueue.empty()) {
            item = std::move(writeQueue.front());
            writeQueue.pop();
            got = true;
          }
        }
        if (got) {
          writeCv.notify_all();
          lastHeartbeat = clock::now();
        }
        if (!got) continue;

        if (item.taskIndex != nextTaskIndex) {
          pending.emplace(item.taskIndex, std::move(item));
          continue;
        }

        // Phase 3: process one task. Factored as a lambda so both the
        // primary path (item just popped from writeQueue) and the
        // pending-drain loop below funnel through the same SmbHandleDeadError
        // recovery handler.
        auto process_one = [&](CompletedBackupChunk& c) -> bool {
          bool skipPut = c.reuseFromPack;
          if (!skipPut && prevByOffset) {
            auto pit = prevByOffset->find(c.offset);
            if (pit != prevByOffset->end() && pit->second.len == c.length && pit->second.sha == c.sha)
              skipPut = true;
          }
          if (skipPut) skippedCount++;
          bool storedNew = false;
          // Tell PackStore which task this chunk belongs to so its post-flush
          // checkpoint captures the right rewind point if SMB later dies.
          store.NotePutTaskIndex(c.taskIndex);
          uint64_t prevFlushedTask = store.LastFlushedTaskIndex();
          if (!skipPut) {
            auto putStart = clock::now();
            store.Put(c.sha, c.data.data(), c.length, &storedNew);
            auto putMs = std::chrono::duration_cast<std::chrono::milliseconds>(clock::now() - putStart).count();
            if (putMs > 10000) {
              Log::Warn("backup", "PackStore::Put took " + std::to_string(putMs) + "ms for chunk " +
                        std::to_string(c.length) + " bytes at task " + std::to_string(c.taskIndex));
            }
            if (storedNew) storedNewCount++;
          }
          bytesReadTotal += c.length;
          (void)encKey;

          if (!(deltaManifest && skipPut)) {
            std::ostringstream line;
            line << "{\"off\":" << c.offset << ",\"len\":" << c.length << ",\"sha\":\""
                 << hex_encode(c.sha.data(), c.sha.size()) << "\"}\n";
            manifest.write_line(line.str());
          }
          done += c.length;

          // Phase 3 checkpoint: if PackStore's periodic flush fired during
          // this Put, the pack+index for THIS chunk are now durable. Flush
          // the manifest line we just wrote and snapshot the rewind state
          // so a future SMB drop unwinds to this exact task boundary.
          if (store.LastFlushedTaskIndex() > prevFlushedTask) {
            manifest.flush();
            doneAtCheckpoint = done;
            manifestBytesAtCheckpoint = manifest.durable_bytes();
          }
          return true;
        };

        // Phase 3: wrap one-task-processing + pending drain in an SMB
        // recovery handler. On SmbHandleDeadError we discard the in-flight
        // writeQueue/pending/taskQueue state, rewind to the last
        // checkpoint, and re-push tasks for workers to redo. The current
        // `item` is dropped (its work is in the rewound range and will be
        // redone by a worker).
        try {
          (void)process_one(item);
          nextTaskIndex++;

          while (true) {
            auto it = pending.find(nextTaskIndex);
            if (it == pending.end()) break;
            CompletedBackupChunk c = std::move(it->second);
            pending.erase(it);
            (void)process_one(c);
            nextTaskIndex++;
          }
        } catch (const SmbHandleDeadError& smbex) {
          ++smbRecoveryEvents;
          Log::Warn("backup", std::string("SMB session drop detected (") + smbex.what() +
                    "); attempting in-process recovery (event #" + std::to_string(smbRecoveryEvents) + ")");
          store.RecoverFromSmbDrop();
          manifest.RecoverFromSmbDrop(manifestBytesAtCheckpoint);
          uint64_t resumeTaskIndex =
              store.LastFlushedPackId() == 0 ? 0 : (store.LastFlushedTaskIndex() + 1);
          nextTaskIndex = resumeTaskIndex;
          done = doneAtCheckpoint;
          // Drop any in-flight worker outputs; the rewound range will be
          // redone from scratch. Pending entries for the rewound range are
          // also stale (their pack data was rolled back). Late-arriving
          // stale items will be re-pended by the writer's primary loop and
          // garbage-collected at exit.
          {
            std::lock_guard<std::mutex> wlock(writeMutex);
            while (!writeQueue.empty()) writeQueue.pop();
          }
          pending.clear();
          // Re-queue every task from resumeTaskIndex to the end of the work.
          // Workers will discover them and redo them. Tasks they may currently
          // be processing in (resumeTaskIndex, oldNextTaskIndex] will produce
          // duplicate outputs (dedup'd by PackStore::Put map lookup); harmless.
          {
            std::lock_guard<std::mutex> tlock(taskMutex);
            while (!taskQueue.empty()) taskQueue.pop();
            for (size_t i = resumeTaskIndex; i < tasks.size(); ++i)
              taskQueue.push(i);
          }
          taskCv.notify_all();
          Log::Warn("backup", "SMB recovery complete; resuming from task " + std::to_string(resumeTaskIndex) +
                    " (of " + std::to_string(tasks.size()) + ")");
          // Rewind telemetry so the service watchdog/UI see the checkpointed
          // byte position, not the pre-drop peak we were at when SMB died.
          if (reporter) {
            reporter->Progress(done, totalBytesForProgress);
          } else if (telemetryOutput) {
            Machine::progress(true, done, totalBytesForProgress);
          }
          continue;
        }

        {
          auto hbNow = clock::now();
          auto hbSec = std::chrono::duration_cast<std::chrono::seconds>(hbNow - lastHeartbeat).count();
          if (hbSec >= 60 || (done > 0 && done != lastHeartbeatDone && hbSec >= 30)) {
            Log::Info("backup", "Heartbeat: done=" + std::to_string(done / (1024ull * 1024ull)) + "MiB/" +
                      std::to_string(totalBytesForProgress / (1024ull * 1024ull)) + "MiB tasks=" +
                      std::to_string(nextTaskIndex) + "/" + std::to_string(tasks.size()) +
                      " pending=" + std::to_string(pending.size()) +
                      " workers=" + std::to_string(workersRunning.load()));
            lastHeartbeat = hbNow;
            lastHeartbeatDone = done;
          }
        }

        if (reporter) {
          reporter->Progress(done, totalBytesForProgress);
          const auto now = clock::now();
          if (now - lastStats >= std::chrono::seconds(1)) {
            const double elapsed = std::chrono::duration<double>(now - t0).count();
            const uint64_t avgBps = (elapsed > 0.0) ? (uint64_t)((double)done / elapsed) : 0;

            samples.emplace_back(now, done);
            const auto window = std::chrono::seconds(5);
            while (!samples.empty() && (now - samples.front().first) > window) samples.pop_front();
            uint64_t winBps = avgBps;
            if (samples.size() >= 2) {
              const auto dt = std::chrono::duration<double>(samples.back().first - samples.front().first).count();
              const uint64_t db = samples.back().second - samples.front().second;
              if (dt > 0.0) winBps = (uint64_t)((double)db / dt);
            }

            const uint64_t eta = (winBps > 0 && totalBytesForProgress > done) ? (uint64_t)((totalBytesForProgress - done) / winBps) : 0;
            reporter->Stats(avgBps, winBps, eta, (uint64_t)elapsed);
            lastStats = now;
          }
        } else if (telemetryOutput) {
          Machine::progress(true, done, totalBytesForProgress);
          const auto now = clock::now();
          if (now - lastStats >= std::chrono::seconds(1)) {
            const double elapsed = std::chrono::duration<double>(now - t0).count();
            const uint64_t avgBps = (elapsed > 0.0) ? (uint64_t)((double)done / elapsed) : 0;

            samples.emplace_back(now, done);
            const auto window = std::chrono::seconds(5);
            while (!samples.empty() && (now - samples.front().first) > window) samples.pop_front();
            uint64_t winBps = avgBps;
            if (samples.size() >= 2) {
              const auto dt = std::chrono::duration<double>(samples.back().first - samples.front().first).count();
              const uint64_t db = samples.back().second - samples.front().second;
              if (dt > 0.0) winBps = (uint64_t)((double)db / dt);
            }

            const uint64_t eta = (winBps > 0 && totalBytesForProgress > done) ? (uint64_t)((totalBytesForProgress - done) / winBps) : 0;
            Machine::stats2(true, avgBps, winBps, eta, (uint64_t)elapsed);
            lastStats = now;
          }
        } else if ((done / progressStep) != (prevDone / progressStep)) {
          Log::Info("backup", "Progress: " + std::to_string(done / (1024ull * 1024ull)) + " MiB of used data");
          std::cout << "Progress: " << (done / (1024ull * 1024ull)) << " MiB of used data\n" << std::flush;
        }
      }
    } catch (...) {
      std::lock_guard<std::mutex> lock(writeMutex);
      if (!workerEx) workerEx = std::current_exception();
    }
    writeCv.notify_all();
  };

  // USN acceleration: when usnChangedExtents is provided, chunks that do not
  // overlap any changed extent and whose offset+length match the previous manifest
  // can be reused without reading from the snapshot device. The writer will read
  // the chunk payload from the repo pack (fast sequential I/O) for stream sealing.
  const bool usnAccel = (usnChangedExtents != nullptr && idxForReuse != nullptr && prevByOffset != nullptr);

  auto worker = [&](std::vector<UniqueHandle>* handles) {
    struct Dec {
      std::atomic<int>* c;
      ~Dec() { c->fetch_sub(1); }
    } dec{ &workersRunning };
    try {
      for (;;) {
        size_t idx = 0;
        bool got = false;
        {
          std::unique_lock<std::mutex> lock(taskMutex);
          while (taskQueue.empty() && !taskEnd.load()) {
            taskCv.wait_for(lock, std::chrono::milliseconds(250));
            if (pauseArgs) Pause::CheckPause(*pauseArgs);
            if (g_cancel.load()) throw std::runtime_error("Cancelled");
          }
          if (taskEnd.load() && taskQueue.empty()) break;
          if (!taskQueue.empty()) {
            idx = taskQueue.front();
            taskQueue.pop();
            got = true;
          }
        }
        if (!got) continue;
        if (pauseArgs) Pause::CheckPause(*pauseArgs);
        if (g_cancel.load()) throw std::runtime_error("Cancelled");

        const BackupChunkTask& t = tasks[idx];
        CompletedBackupChunk comp;
        comp.taskIndex = idx;
        comp.offset = t.offset;
        comp.length = t.length;

        // USN-accelerated reuse: if this chunk does not overlap any changed extent
        // and the previous manifest has a matching entry, reuse its SHA and read
        // from the pack in the writer thread instead of reading the snapshot device.
        if (usnAccel && !overlaps_changed_extent(t.offset, t.length, *usnChangedExtents)) {
          auto prevIt = prevByOffset->find(t.offset);
          if (prevIt != prevByOffset->end() && prevIt->second.len == t.length) {
            ChunkLoc loc{};
            if (idxForReuse->TryGet(prevIt->second.sha, loc)) {
              comp.sha = prevIt->second.sha;
              comp.reuseFromPack = true;
              comp.reuseLoc = loc;
              // No data buffer needed; writer reads from pack.
              {
                std::unique_lock<std::mutex> lock(writeMutex);
                while (writeQueue.size() >= kBackupWriteQueueMax && !workerEx) {
                  writeCv.wait_for(lock, std::chrono::milliseconds(250));
                  if (pauseArgs) Pause::CheckPause(*pauseArgs);
                  if (g_cancel.load()) throw std::runtime_error("Cancelled");
                }
                if (workerEx) break;
                writeQueue.push(std::move(comp));
              }
              writeCv.notify_all();
              continue;
            }
          }
        }

        // Normal path: read from snapshot and hash.
        HANDLE h = handles->empty() ? nullptr : (*handles)[0].get();
        if (!h) throw std::runtime_error("Backup worker has no handle");

        LARGE_INTEGER li{};
        li.QuadPart = (LONGLONG)t.offset;
        if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN)) {
          DWORD e = GetLastError();
          throw std::runtime_error("SetFilePointerEx failed: " + narrow(winerr(e)));
        }
        std::vector<uint8_t> buf(t.length);
        DWORD gotBytes = 0;
        auto readStart = clock::now();
        BOOL readOk = ReadFile(h, buf.data(), t.length, &gotBytes, nullptr);
        auto readMs = std::chrono::duration_cast<std::chrono::milliseconds>(clock::now() - readStart).count();
        if (readMs > 10000) {
          Log::Warn("backup", "Snapshot ReadFile took " + std::to_string(readMs) + "ms for " +
                    std::to_string(t.length) + " bytes at offset " + std::to_string(t.offset));
        }
        if (!readOk || gotBytes != t.length) {
          DWORD e = GetLastError();
          throw std::runtime_error("ReadFile failed at offset " + std::to_string(t.offset) + ": " + narrow(winerr(e)));
        }

        comp.length = (uint32_t)gotBytes;
        comp.sha = sha256_bytes(buf.data(), comp.length);
        comp.data = std::move(buf);

        {
          std::unique_lock<std::mutex> lock(writeMutex);
          while (writeQueue.size() >= kBackupWriteQueueMax && !workerEx) {
            writeCv.wait_for(lock, std::chrono::milliseconds(250));
            if (pauseArgs) Pause::CheckPause(*pauseArgs);
            if (g_cancel.load()) throw std::runtime_error("Cancelled");
          }
          if (workerEx) break;
          writeQueue.push(std::move(comp));
        }
        writeCv.notify_all();
      }
    } catch (...) {
      std::lock_guard<std::mutex> lock(writeMutex);
      if (!workerEx) workerEx = std::current_exception();
    }
    writeCv.notify_all();
  };

  std::vector<std::vector<UniqueHandle>> workerHandles(kBackupWorkers);
  for (unsigned i = 0; i < kBackupWorkers; ++i) {
    UniqueHandle h(CreateFileW(devicePath.c_str(), GENERIC_READ,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!h) {
      DWORD e = GetLastError();
      throw std::runtime_error("CreateFile snapshot for worker failed: " + narrow(winerr(e)));
    }
    workerHandles[i].push_back(std::move(h));
  }

  struct JoinThreads {
    std::thread* writer_ = nullptr;
    std::vector<std::thread>* workers_ = nullptr;
    void join_all() {
      if (workers_) for (auto& w : *workers_) if (w.joinable()) w.join();
      if (writer_ && writer_->joinable()) writer_->join();
      writer_ = nullptr;
      workers_ = nullptr;
    }
    ~JoinThreads() { join_all(); }
  } joinGuard;

  std::thread writer;
  std::vector<std::thread> workers;
  joinGuard.writer_ = &writer;
  joinGuard.workers_ = &workers;
  workers.reserve(kBackupWorkers);

  writer = std::thread(writerThread);
  for (unsigned i = 0; i < kBackupWorkers; ++i)
    workers.emplace_back(worker, &workerHandles[i]);

  taskEnd.store(true);
  taskCv.notify_all();
  joinGuard.join_all();

  if (workerEx) std::rethrow_exception(workerEx);
  chunksSkippedUnchanged = skippedCount;
  smbRecoveryEventsOut = smbRecoveryEvents;
}

static void write_manifest_meta(AtomicManifest& manifest,
                               const std::wstring& machine,
                               const std::wstring& volumeId,
                               const std::wstring& devicePath,
                               uint32_t chunkSize,
                               uint64_t totalBytes,
                               uint32_t packMiB,
                               const std::wstring& ts,
                               const std::string& fsName,
                               const std::string& mode,
                               const std::wstring* parentManifestFileName = nullptr,
                               uint32_t chainDepth = 0)
{
  std::ostringstream meta;
  meta << "{\"meta\":{\"ver\":3,"
       << "\"machine\":\"" << narrow(machine) << "\","
       << "\"volume\":\"" << narrow(volumeId) << "\","
       << "\"device\":\"" << narrow(devicePath) << "\","
       << "\"fs\":\"" << fsName << "\","
       << "\"mode\":\"" << mode << "\","
       << "\"chunk\":" << chunkSize << ","
       << "\"size\":" << totalBytes << ","
       << "\"pack_mib\":" << packMiB << ","
       << "\"ts\":\"" << narrow(ts) << "\"";
  if (parentManifestFileName && !parentManifestFileName->empty()) {
    meta << ",\"parent\":\"" << narrow(*parentManifestFileName) << "\"";
    meta << ",\"chain_depth\":" << chainDepth;
  }
  meta << "}}\n";
  manifest.write_line(meta.str());
  std::string machineInfo = BuildMachineInfoJsonLine();
  if (!machineInfo.empty()) manifest.write_line(machineInfo);
}

// Fixed overhead reserved for manifest file, index updates, and other repo metadata.
static constexpr uint64_t kRepoSpaceOverheadBytes = 256ull * 1024ull * 1024ull; // 256 MiB

void CheckRepoFreeSpace(const fs::path& repoRoot, uint64_t estimatedDataBytes, bool telemetryOutput) {
  uint64_t freeBytes = 0, totalBytes = 0;
  if (!Recovery::GetVolumeSpaceForPath(repoRoot, freeBytes, totalBytes)) {
    Log::Warn("backup", "Space check: could not query free space on repo volume; skipping check.");
    return;
  }
  const uint64_t overhead = kRepoSpaceOverheadBytes;
  const uint64_t required = (estimatedDataBytes <= UINT64_MAX - overhead) ? estimatedDataBytes + overhead : UINT64_MAX;
  Log::Info("backup", "Space check: estimated=" + FormatSizeBytes(estimatedDataBytes) +
            " overhead=" + FormatSizeBytes(overhead) +
            " required=" + FormatSizeBytes(required) +
            " free=" + FormatSizeBytes(freeBytes));
  if (freeBytes >= required) return;
  const std::string msg =
      "Insufficient free space on backup destination: " +
      FormatSizeBytes(freeBytes) + " available at \"" + narrow(repoRoot.wstring()) + "\", " +
      "but this backup requires at least " + FormatSizeBytes(required) +
      " (" + FormatSizeBytes(estimatedDataBytes) + " estimated data + " +
      FormatSizeBytes(overhead) + " overhead). " +
      "Actual usage is typically lower due to compression and deduplication.";
  if (telemetryOutput) Machine::key(true, "SPACE_CHECK_FAILED", "1");
  throw std::runtime_error(msg);
}

int backup_one_volume_internal(const Args& args,
                              const std::wstring& volumeRoot,
                              const std::wstring& volumeLabelForName,
                              const std::wstring* runTs,
                              const std::wstring* runMachine,
                              bool updateLatest,
                              fs::path* outManifest,
                              Engine::Reporter* reporter,
                              bool suppressFinalResultLine)
{
  if (args.chunkKiB == 0 || (args.chunkKiB % 4) != 0) throw std::runtime_error("--chunk-kib must be multiple of 4");
  if (args.packMiB < 128) throw std::runtime_error("--pack-mib must be >= 128");

  uint32_t chunkSize = args.chunkKiB * 1024u;
  uint64_t packMaxBytes = (uint64_t)args.packMiB * 1024ull * 1024ull;

  InstallConsoleCancelHandler();

  // Preflight: detect snapshot boot, redirectors, and redirected targets before creating snapshots or reading blocks.
  Preflight::Report pf{};
  Preflight::CoexistMode coexistMode = Preflight::CoexistMode::Strict;
  {
    if (reporter) reporter->Phase("preflight", 0, 0);
    else if (args.telemetryOutput) Machine::phase(true, "preflight", 0, 0);

    coexistMode = Preflight::ParseCoexistMode(args.coexist);
    Log::Info("backup", std::string("Preflight coexist mode: ") + Preflight::CoexistModeName(coexistMode));

    pf = Preflight::RunQuick(args, volumeRoot, false, 0);
    Preflight::EmitMachineKeys(pf, args.telemetryOutput);

    if (!reporter && !args.telemetryOutput) {
      std::cout << "[BSAFE] Preflight: safe=" << (pf.safeForBackup ? "YES" : "NO")
                << " risk=" << pf.risk << " coexist=" << args.coexist << "\n";
    }

    for (const auto& w : pf.warnings) {
      Log::Warn("preflight", w);
      if (!reporter && !args.telemetryOutput) std::cout << "WARNING: " << w << "\n";
    }
    for (const auto& f : pf.fatals) {
      Log::Error("preflight", f);
      if (!reporter && !args.telemetryOutput) std::cout << "ERROR: " << f << "\n";
    }

    if (args.vssNoWriters && (pf.adDetected || pf.sqlDetected)) {
      Preflight::CoexistMode cm = Preflight::ParseCoexistMode(args.coexist);
      if (cm != Preflight::CoexistMode::Force) {
        throw std::runtime_error("--vss-no-writers is not allowed when AD/SQL is detected unless you explicitly use --coexist force. "
                                 "Crash-consistent snapshots are not safe for these workloads.");
      }
      Log::Warn("preflight", "FORCE: proceeding with --vss-no-writers even though AD/SQL was detected. This can corrupt AD/SQL and is not recommended.");
    }

    if (args.vssAutoFallbackNoWriters && (pf.adDetected || pf.sqlDetected)) {
      // We keep auto fallback enabled by default, but we refuse to apply it automatically on sensitive workloads.
      // The actual fallback code path checks pf.adDetected/pf.sqlDetected again before retrying.
      Log::Info("preflight", "Auto fallback to no-writers is enabled, but will not be applied automatically when AD/SQL are detected.");
    }

    Preflight::EnforceOrThrow(pf, coexistMode);
  }

  VssComInit com;

  fs::path repoRoot(args.repo);
  if (!Recovery::ConnectUncRepoIfNeeded(repoRoot)) {
    throw std::runtime_error(
        "Cannot access repo path (UNC requires credentials). In GUI: Manage > Destinations > Edit > username and password > Save. Or CLI: bsafe.exe add-destination --name <label> --repo <path> then bsafe.exe add-user --name <label> --user <user> [--pass <pass>] (see help).");
  }
  ensure_dir(repoRoot);

  // Determine filesystem name for volume
  std::wstring fsW;
  uint64_t fsTotal = 0;
  std::string fsName = "UNKNOWN";
  if (GetVolumeInfo(volumeRoot, fsW, fsTotal)) fsName = narrow(fsW);
  Log::Info("backup", "Volume filesystem: " + fsName);
  const std::vector<ActiveExcludeMatcher> activeExcludes = build_active_excludes(args, volumeLabelForName);

  std::wstring ts = runTs ? *runTs : iso_utc_now();
  std::wstring machine = runMachine ? *runMachine : get_machine_name();

  std::wstring safeVol = SanitizeFilenameComponent(volumeLabelForName);

  const fs::path tmpDir = RepoManifestsTempDir(repoRoot);
  ensure_dir(tmpDir);  // Required before SaveBackupStateAtomic or directory_iterator(incomplete)
  fs::path manifestFileName = (machine + L"-" + safeVol + L"-" + ts + L".bsm");
  fs::path finalManifestPath = RepoManifestsDir(repoRoot) / manifestFileName;
  fs::path statePath = tmpDir / (manifestFileName.wstring() + L".state");

  BackupState st{};
  bool resume = false;

  // If requested, resume the newest incomplete attempt for this machine + volume by reusing its manifest filename.
  if (args.resumeBackup && !runTs && !runMachine) {
    const std::wstring wantPrefix = machine + L"-" + safeVol + L"-";
    const std::wstring wantSuffix = L".bsm.state";
    fs::path bestState;
    fs::file_time_type bestTime{};
    bool have = false;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(tmpDir, ec)) {
      if (ec) break;
      if (!e.is_regular_file()) continue;
      const std::wstring name = e.path().filename().wstring();
      if (!starts_with(name, wantPrefix)) continue;
      if (!ends_with(name, wantSuffix)) continue;
      std::error_code tec;
      auto t = fs::last_write_time(e.path(), tec);
      if (tec) continue;
      if (!have || t > bestTime) {
        bestState = e.path();
        bestTime = t;
        have = true;
      }
    }
    if (have) {
      // Derive final manifest filename by stripping ".state"
      std::wstring fname = bestState.filename().wstring();
      fname.resize(fname.size() - std::wstring(L".state").size());
      manifestFileName = fs::path(fname);
      finalManifestPath = RepoManifestsDir(repoRoot) / manifestFileName;
      statePath = bestState;
      Log::Info("backup", "Resuming incomplete backup: " + narrow(manifestFileName.wstring()));
    } else {
      Log::Info("backup", "Resume requested but no matching .state found; starting new backup.");
    }
  }

  if (outManifest) *outManifest = manifestFileName;
  resume = args.resumeBackup ? LoadBackupState(statePath, st) : false;

  std::wstring devicePath;
  UniqueHandle hRaw;
  bool createdSnapshotThisRun = false;
  std::unique_ptr<VssSnapshot> snap;

  if (args.noVss && args.resumeBackup) {
    Log::Warn("backup", "--no-vss does not support --resume; ignoring resume.");
    resume = false;
    st = BackupState{};
  }

  if (resume) {
    // Try to reopen the original snapshot. If the process was killed (not graceful Ctrl+C),
    // Windows auto-deletes the snapshot when the COM handle is released.
    if (!st.snapshotDevice.empty() && !st.snapshotSetId.empty()) {
      devicePath = st.snapshotDevice;
      while (!devicePath.empty() && (devicePath.back() == L'\\' || devicePath.back() == L'/')) devicePath.pop_back();
      Log::Info("backup", "Attempting to reopen original snapshot: " + narrow(devicePath));
      hRaw = open_snapshot_raw_volume(devicePath);
    }

    if (!hRaw) {
      // Original snapshot is gone (process killed, reboot, VSS cleanup, etc.).
      // Discard the incomplete attempt and start fresh. Chunks already stored in the
      // pack are still indexed and will be deduplicated, so no I/O is wasted.
      // This avoids mixing data from two different snapshots in one manifest, which
      // could produce a volume image that is not point-in-time consistent.
      Log::Warn("backup", "Original snapshot not accessible. Discarding incomplete attempt and starting fresh backup.");
      if (!reporter && !args.telemetryOutput) std::cout << "[BSAFE] Original snapshot lost. Starting fresh (existing chunks are reused via dedup).\n" << std::flush;

      // Remove the stale state file and temp manifest so AtomicManifest starts clean.
      {
        std::error_code ec;
        fs::remove(statePath, ec);
        // Remove any temp manifest files for this attempt.
        for (const auto& e : fs::directory_iterator(tmpDir, ec)) {
          if (ec) break;
          std::wstring fn = e.path().filename().wstring();
          if (fn.find(manifestFileName.wstring()) == 0 && fn.find(L".tmp.") != std::wstring::npos) {
            std::error_code ec2;
            fs::remove(e.path(), ec2);
          }
        }
      }

      // Reset resume state so a fresh manifest header is written below.
      resume = false;
      st = BackupState{};

      // Generate a fresh manifest filename with the current timestamp.
      ts = iso_utc_now();
      manifestFileName = (machine + L"-" + safeVol + L"-" + ts + L".bsm");
      finalManifestPath = RepoManifestsDir(repoRoot) / manifestFileName;
      statePath = tmpDir / (manifestFileName.wstring() + L".state");
    } else {
      Log::Info("backup", "Reopened original snapshot device successfully.");
    }
  }

  auto do_live_read = [&]() {
    if (reporter) reporter->Phase("open_volume", 0, 0);
    else if (args.telemetryOutput) Machine::phase(true, "open_volume", 0, 0);
    Log::Info("backup", "Opening volume for live read (USB/removable; VSS not used)...");
    if (!reporter && !args.telemetryOutput) std::cout << "[BSAFE] Reading volume live (USB/removable mode).\n" << std::flush;
    devicePath = volume_root_to_device_for_usn(volumeRoot);
    while (!devicePath.empty() && (devicePath.back() == L'\\' || devicePath.back() == L'/')) devicePath.pop_back();
    hRaw = open_snapshot_raw_volume(devicePath);
    if (!hRaw) {
      DWORD e = GetLastError();
      throw std::runtime_error("CreateFile volume failed: " + narrow(winerr(e)) +
        ". Ensure the volume is accessible and not in use by another process.");
    }
    Log::Info("backup", "Volume device: " + narrow(devicePath));
  };

  if (!resume && !hRaw && args.noVss) {
    Log::Info("backup", "Skipping VSS (--no-vss); opening volume for live read...");
    do_live_read();
  } else if (!resume && !hRaw) {
    // Skip VSS entirely for drive types that VSS will never accept. Trying
    // anyway just spends 5-10s in the VSS pipeline only to bail out with
    // VSS_E_VOLUME_NOT_SUPPORTED_BY_PROVIDER, which the operator then sees
    // as a scary "VSS failed" line. Drive-type detection is free and
    // deterministic, so prefer it over the reactive fallback.
    std::wstring rootForType = ensure_trailing_slash(volumeRoot);
    UINT dt = GetDriveTypeW(rootForType.c_str());
    const char* skipReason = nullptr;
    switch (dt) {
      case DRIVE_REMOVABLE: skipReason = "removable drive (USB/SD)"; break;
      case DRIVE_CDROM:     skipReason = "CD/DVD drive";             break;
      case DRIVE_RAMDISK:   skipReason = "RAM disk";                 break;
      case DRIVE_REMOTE:    skipReason = "network drive";            break;
      default: break;  // DRIVE_FIXED, DRIVE_UNKNOWN, DRIVE_NO_ROOT_DIR: try VSS
    }
    if (skipReason) {
      Log::Info("backup", std::string("VSS not supported on ") + skipReason +
                          "; using direct volume read instead of a shadow copy.");
      do_live_read();
    }
  }

  if (!resume && !hRaw) {
    if (reporter) reporter->Phase("snapshot", 0, 0);
    else if (args.telemetryOutput) Machine::phase(true, "snapshot", 0, 0);

    try { VssDeleteAllSnapshotsOnVolume(volumeRoot); }
    catch (const std::exception& e) { Log::Warn("vss", std::string("Pre-cleanup of old snapshots failed: ") + e.what()); }

    Log::Info("backup", "Creating VSS snapshot...");
    if (!reporter && !args.telemetryOutput) std::cout << "[BSAFE] Creating VSS snapshot (this may take a moment)...\n" << std::flush;
    // Writer status checks call into VSS writer status APIs which are not required for snapshot creation
    // and have been observed to hang or crash on some systems. Snapshot creation itself is still validated
    // by HRESULTs and IVssAsync QueryStatus().
    GUID provider = parse_vss_provider_id(args.vssProvider);
    if (provider != GUID_NULL) Log::Info("vss", "Using explicit VSS provider for snapshot set");

    const bool wantNoWriters = args.vssNoWriters;
    const uint32_t firstAttemptTimeoutSec =
        (!wantNoWriters && args.vssAutoFallbackNoWriters && args.vssTimeoutSec > 0)
            ? (std::min)(args.vssTimeoutSec, 180u)
            : args.vssTimeoutSec;
    try {
      snap.reset(new VssSnapshot(volumeRoot, VssWriterPolicy::Ignore, 1, firstAttemptTimeoutSec, provider, wantNoWriters));
    } catch (const std::exception& ex) {
      const std::string msg = ex.what();
      // Both VSS_E_VOLUME_NOT_SUPPORTED (0x8004230c) and
      // VSS_E_VOLUME_NOT_SUPPORTED_BY_PROVIDER (0x8004230e) mean "the volume
      // simply cannot be snapshotted"; the difference is whether ANY provider
      // can do it (0x8004230c) or just the one we selected (0x8004230e).
      // Either way the right answer is direct read, not a hard failure.
      const bool volumeNotSupported = (msg.find("AddToSnapshotSet") != std::string::npos) &&
          (msg.find("0x8004230c") != std::string::npos ||
           msg.find("0x8004230e") != std::string::npos ||
           msg.find("VSS_E_VOLUME_NOT_SUPPORTED") != std::string::npos);
      const bool gatherTimeout = (msg.find("GatherWriterMetadata timed out") != std::string::npos);
      const bool snapshotTimeout = (msg.find("DoSnapshotSet timed out") != std::string::npos);
      const bool canFallbackNoWriters = (!wantNoWriters && args.vssAutoFallbackNoWriters &&
                                        (gatherTimeout || snapshotTimeout) &&
                                        !pf.adDetected && !pf.sqlDetected);
      if (volumeNotSupported) {
        // Not an error: the provider just told us the volume type is outside
        // VSS's supported set (a USB stick, exFAT partition, raw container
        // that GetDriveTypeW reported as DRIVE_FIXED, etc.). The upfront
        // drive-type check above catches the common cases; this is the
        // backstop. Log as INFO and use clear "not supported, using direct
        // read" wording so the operator does not chase a phantom failure.
        Log::Info("backup", "VSS not supported on this volume (provider returned "
                            "VSS_E_VOLUME_NOT_SUPPORTED_BY_PROVIDER). Using direct volume read instead of a shadow copy.");
        if (!reporter && !args.telemetryOutput) std::cout << "[BSAFE] VSS not supported on this volume. Reading volume directly.\n" << std::flush;
        devicePath = volume_root_to_device_for_usn(volumeRoot);
        while (!devicePath.empty() && (devicePath.back() == L'\\' || devicePath.back() == L'/')) devicePath.pop_back();
        hRaw = open_snapshot_raw_volume(devicePath);
        if (!hRaw) {
          DWORD e = GetLastError();
          throw std::runtime_error("CreateFile volume failed (VSS fallback): " + narrow(winerr(e)) +
            ". Ensure the volume is accessible and not in use by another process.");
        }
        Log::Info("backup", "Volume device: " + narrow(devicePath));
      } else if (canFallbackNoWriters) {
        const char* timeoutStage = gatherTimeout ? "GatherWriterMetadata" : "DoSnapshotSet";
        Log::Warn("vss", std::string(timeoutStage) + " timed out. Retrying snapshot creation in no-writers mode with Microsoft provider (crash-consistent).");
        if (!reporter && !args.telemetryOutput) {
          std::cout << "WARNING: VSS timed out during " << timeoutStage
                    << ". Retrying snapshot with no-writers mode (crash-consistent).\n" << std::flush;
        }
        GUID ms = kVssProviderMicrosoft();
        snap.reset(new VssSnapshot(volumeRoot, VssWriterPolicy::Ignore, 1, args.vssTimeoutSec, ms, true));
      } else {
        throw;
      }
    }
    if (snap) {
      if (args.resumeBackup) {
        snap->KeepSnapshotOnDestruct(true);
      }
      createdSnapshotThisRun = true;
      devicePath = snap->SnapshotDevice();
      while (!devicePath.empty() && (devicePath.back() == L'\\' || devicePath.back() == L'/')) devicePath.pop_back();

      Log::Info("backup", "Snapshot device: " + narrow(devicePath));
      if (!args.telemetryOutput && !reporter) std::cout << "Snapshot device: [" << narrow(devicePath) << "]\n";

      if (reporter) reporter->Phase("open_snapshot", 0, 0);
      else if (args.telemetryOutput) Machine::phase(true, "open_snapshot", 0, 0);
      Log::Info("backup", "Opening snapshot volume for read...");
      hRaw = open_snapshot_raw_volume(devicePath);
      if (!hRaw) {
        DWORD e = GetLastError();
        throw std::runtime_error("CreateFile snapshot volume failed: " + narrow(winerr(e)));
      }

      if (args.resumeBackup) {
        st.extentIndex = 0;
        st.extentOffset = 0;
        st.snapshotDevice = devicePath;
        st.snapshotSetId = snap->SnapshotSetId();
        st.snapshotId = snap->SnapshotId();
        SaveBackupStateAtomic(statePath, st);
      }
    }
  }

  // Only lock and mutate the repo after snapshot creation/open succeeded.
  if (reporter) reporter->Phase("repo_lock", 0, 0);
  else if (args.telemetryOutput) Machine::phase(true, "repo_lock", 0, 0);
  Log::Info("backup", "Acquiring repo lock...");
  RepoLock lock(repoRoot);
  // Audit W5.4: New repos must be encrypted by default. The guard fires only when the operator
  // made NO encryption choice at all (no --encrypt, no --no-encrypt, no saved plan with
  // encrypt=false) AND the destination has no committed payload yet. Explicit operator opt-outs
  // -- CLI --no-encrypt (which now sets allowPlaintextRepo, see args.cpp) and saved plans with
  // encrypt=false (see cmd_backup.cpp:run.allowPlaintextRepo below and main.cpp's plan
  // resolution) -- are honored without an additional confirmation flag. Existing repos
  // (encrypted or plaintext) are unaffected.
  if (!args.encrypt && !IsRepoEncrypted(repoRoot) && !args.allowPlaintextRepo && IsNewRepo(repoRoot)) {
    throw std::runtime_error(
        "Refusing to create a new plaintext repo. From v1.1, BSAFE creates encrypted repos "
        "by default so customer data is protected at rest on the destination. To proceed, "
        "either: (a) pass --encrypt --password env:VAR (or file:path/stdin) to create an "
        "encrypted repo (recommended), (b) pass --no-encrypt to explicitly choose plaintext, "
        "or (c) pass --allow-plaintext to acknowledge that you really do want plaintext "
        "storage at this location.");
  }
  DecryptionKeyGuard keyGuard;
  const std::array<uint8_t, 32>* encryptionKeyPtr = nullptr;
  if (args.encrypt || IsRepoEncrypted(repoRoot)) {
    std::string passwordSource = args.passwordSource;
    bool passwordFromCredentialManager = false;
    if (passwordSource.empty()) {
      std::wstring storedPass;
      if (Recovery::GetRepoEncryptPassword(repoRoot.wstring(), storedPass) && !storedPass.empty()) {
        passwordSource = narrow(storedPass);
        passwordFromCredentialManager = true;
        SecureZeroMemory(storedPass.data(), storedPass.size() * sizeof(wchar_t));
        Log::Info("backup", "Using encryption password from Windows Credential Manager.");
      }
    }
    if (!passwordFromCredentialManager && !passwordSource.empty() && PasswordSourceIsLiteral(passwordSource)) {
      Log::Warn("backup", kPasswordCliWarn);
      if (!args.telemetryOutput && !reporter) std::cerr << kPasswordCliWarn << "\n";
    }
    RepoEncryptionParams ep{};
    if (!IsRepoEncrypted(repoRoot)) {
      fill_random(ep.salt.data(), ep.salt.size());
      ep.iterations = kRepoEncryptionPBKDF2IterationsDefault;
      CreateRepoEncrypted(repoRoot, ep);
      Log::Info("backup", "Created encrypted repo (repo.encrypted).");
    } else {
      if (!ReadRepoEncryptionParams(repoRoot, ep)) throw std::runtime_error("Repo encryption marker missing, invalid, or unsupported");
    }
    DeriveKeyFromPassword(passwordSource, ep.salt.data(), ep.salt.size(), ep.iterations, keyGuard);
    encryptionKeyPtr = &keyGuard.key;
    // Audit (encrypted scheduled backup fails at <latest> commit): chunk
    // encryption resolves the password from Windows Credential Manager when
    // --password is absent (the normal headless/scheduled setup), but the
    // encrypted repo database (bsafe.bse, which holds the <latest> pointer)
    // derives its key from a SEPARATE process-global that main() only seeds
    // from the raw --password CLI flag. Without bridging them, a backup
    // launched with a stored password writes every encrypted chunk fine and
    // then throws "Failed to update repository <latest> pointer" because
    // derive_repo_key_for_bse() has no password. Propagate the resolved
    // source (literal CredMan secret or the original spec) so the bse write
    // at commit time uses the same key. GetPasswordFromSource() treats the
    // resolved value as a literal, exactly as DeriveKeyFromPassword did above.
    Recovery::SetRepoPasswordSourceForBst(passwordSource);
    Log::Info("backup", "Chunk payloads will be stored encrypted.");
  }
  Log::Info("backup", "Opening pack store (index and pack)...");
  PackStore store(repoRoot, packMaxBytes, !args.noCompress, encryptionKeyPtr, args.telemetryOutput);
  store.SetVerifyOnReuse(args.verifyOnReuse);
  if (reporter) reporter->Phase("pack_store", 0, 0);
  else if (args.telemetryOutput) Machine::phase(true, "pack_store", 0, 0);

  AtomicManifest manifest(finalManifestPath, tmpDir, resume, args.resumeBackup);


  // NTFS: used blocks only
  if (_stricmp(fsName.c_str(), "NTFS") == 0) {
    std::wstring snapshotRoot = ensure_trailing_slash(devicePath);

    std::vector<std::pair<uint64_t,uint64_t>> extents;
    extents.reserve(4096);
    NtfsExtentInfo info = ntfs_query_volume_data_only(snapshotRoot);

    if (info.bytesPerCluster == 0) throw std::runtime_error("NTFS bytesPerCluster was 0");
    uint32_t cluster = info.bytesPerCluster;
    if ((chunkSize % cluster) != 0) {
      chunkSize = (chunkSize / cluster) * cluster;
      if (chunkSize == 0) chunkSize = cluster;
    }

    PrevManifestDecision prevDecision = decide_prev_manifest_and_delta(args, resume, repoRoot, volumeLabelForName, cluster, chunkSize);
    const bool incremental = prevDecision.incremental;
    const bool deltaManifest = prevDecision.deltaManifest;
    const std::unordered_map<uint64_t, ManifestEntry>* pPrevByOffset = incremental ? &prevDecision.prevByOffset : nullptr;
    const std::wstring parentFileName = prevDecision.parentFileName;
    const uint32_t chainDepth = prevDecision.chainDepth;
    if (prevDecision.chunkSize != 0) chunkSize = prevDecision.chunkSize;

    if (!resume) {
      const std::string mode = deltaManifest ? kManifestModeNtfsUsedBlocksDelta : kManifestModeNtfsUsedBlocks;
      write_manifest_meta(manifest, machine, volumeLabelForName, devicePath, chunkSize, info.volumeBytes,
                          args.packMiB, ts, fsName, mode,
                          deltaManifest ? &parentFileName : nullptr, chainDepth);
    }

    bool usedUsn = false;
    NtfsUsn::UsnRepoState usnNew{};
    bool haveUsnNew = false;
    uint64_t usnChangedFileIds = 0;
    uint64_t usnExtentBytes = 0;
    // USN-accelerated read skipping for full-manifest incrementals: the sorted,
    // merged byte ranges of files that changed since last backup. Workers skip
    // snapshot reads for chunks that fall outside these ranges.
    std::vector<std::pair<uint64_t,uint64_t>> usnAccelExtents;
    bool usnAccelActive = false;
    std::string usnScanMode = "full_scan";
    std::string usnBaseline = "n/a";

    // Automatically query USN journal for any incremental backup (not just --usn --delta).
    // Two uses:
    //   (a) --usn --delta: only scan changed extents, write delta manifest (existing behavior)
    //   (b) any incremental: skip snapshot reads for unchanged chunks (USN-accelerated reuse)
    const bool wantUsnDelta = (args.usnBackup && deltaManifest && !resume);
    const bool wantUsnAccel = (incremental && !resume && !wantUsnDelta);

    if (wantUsnDelta || wantUsnAccel) {
      std::wstring liveVolDev = volume_root_to_device_for_usn(volumeRoot);
      uint64_t jId = 0, nextUsn = 0;
      if (NtfsUsn::QueryJournal(liveVolDev, jId, nextUsn)) {
        usnNew.journalId = jId;
        usnNew.nextUsn = nextUsn;
        haveUsnNew = true;

        NtfsUsn::UsnRepoState usnPrev{};
        const bool havePrevState = NtfsUsn::LoadRepoState(repoRoot, safeVol, usnPrev);
        if (!havePrevState) {
          usnBaseline = "missing";
          Log::Info("backup", "USN: no prior state. This run will do full used-block enumeration but will record a baseline for next time.");
        } else {
          usnBaseline = "present";
          if (usnPrev.journalId != jId) {
            usnBaseline = "journal_reset";
            Log::Info("backup", "USN: journal id changed (journal reset). prev=" + std::to_string((unsigned long long)usnPrev.journalId) +
                               " cur=" + std::to_string((unsigned long long)jId) + ". Falling back to full used-block enumeration this run.");
          } else if (usnPrev.nextUsn == nextUsn) {
            if (wantUsnDelta) {
              usedUsn = true;
              usnScanMode = "delta";
              extents.clear();
              Log::Info("backup", "USN: no changes since last baseline (next_usn unchanged). Delta manifest will contain no chunk entries.");
            } else {
              usnAccelActive = true;
              usnScanMode = "accel";
              usnAccelExtents.clear();
              Log::Info("backup", "USN: no changes since last baseline. All chunks will be reused from previous backup (fast incremental).");
            }
          } else if (usnPrev.nextUsn > nextUsn) {
            usnBaseline = "journal_reset";
            Log::Info("backup", "USN: next_usn moved backwards (journal likely reset or wrapped). prev=" + std::to_string((unsigned long long)usnPrev.nextUsn) +
                               " cur=" + std::to_string((unsigned long long)nextUsn) + ". Falling back to full used-block enumeration this run.");
          } else {
          std::vector<uint64_t> changedIds;
          if (NtfsUsn::ReadChangedFileIds(liveVolDev, jId, usnPrev.nextUsn, nextUsn, changedIds)) {
            usnChangedFileIds = (uint64_t)changedIds.size();
            const size_t kMaxChangedIds = 500000;
            if (changedIds.size() > kMaxChangedIds) {
              Log::Info("backup", "USN: too many changed file ids (" + std::to_string(changedIds.size()) + "). Falling back to full used-block enumeration.");
            } else {
              Log::Info("backup", "USN: " + std::to_string(changedIds.size()) + " changed file ids since last backup. Collecting extents on snapshot...");
              std::vector<std::pair<uint64_t,uint64_t>> collectedExtents;
              uint64_t usnSkipped = 0;
              if (NtfsUsn::CollectFileExtentsOnSnapshot(devicePath, info.bytesPerCluster, changedIds, collectedExtents, usnSkipped)) {
                // SAFETY (CRITICAL DATA-INTEGRITY): when any FRN cannot be opened on the
                // snapshot we do NOT know which clusters those files occupy. Using the
                // partial extent set in either mode (acceleration OR delta) would commit
                // an incremental that silently omits data for those files -- restore
                // through the parent chain would then serve stale bytes for the missing
                // regions. The audit specifically flagged the delta-mode case which was
                // previously NOT guarded. Fall back to full used-block enumeration in
                // BOTH modes when any FRN is inaccessible so every used cluster is read
                // fresh from the snapshot.
                const bool skipUsnAccelDueToInaccessible = (usnSkipped > 0);
                if (skipUsnAccelDueToInaccessible) {
                  Log::Warn("backup", "USN: " + std::to_string((unsigned long long)usnSkipped) +
                                      " changed file ids could not be opened on the snapshot. "
                                      "Disabling USN acceleration/delta for this run and falling back to full "
                                      "used-block enumeration to avoid silently omitting their clusters.");
                  usnAccelActive = false;
                  usnAccelExtents.clear();
                  // Leave usedUsn=false so the full-enumeration block below runs.
                } else {
                if (usnSkipped > 0)
                  Log::Info("backup", "USN: skipped " + std::to_string((unsigned long long)usnSkipped) +
                                     " inaccessible/deleted file ids (extents collected for the rest)");
                merge_extents_inplace(collectedExtents);

                const size_t kMaxUsnExtents = 200000;
                const uint64_t kMaxUsnBytesToScan = 256ull * 1024ull * 1024ull * 1024ull; // 256 GiB
                uint64_t totalBytes = 0;
                for (const auto& ex : collectedExtents) {
                  if (ex.second > UINT64_MAX - totalBytes) { totalBytes = UINT64_MAX; break; }
                  totalBytes += ex.second;
                }
                usnExtentBytes = totalBytes;

                if (collectedExtents.size() > kMaxUsnExtents || totalBytes > kMaxUsnBytesToScan) {
                  Log::Info("backup", "USN: extents too large after merge (extents=" + std::to_string(collectedExtents.size()) +
                                     " bytes=" + std::to_string((unsigned long long)totalBytes) +
                                     "). Falling back to full used-block enumeration.");
                } else if (wantUsnDelta) {
                  usedUsn = true;
                  usnScanMode = "delta";
                  usnBaseline = "present";
                  extents = std::move(collectedExtents);
                  Log::Info("backup", "USN: collected " + std::to_string(extents.size()) + " merged extents to scan (" + std::to_string((unsigned long long)totalBytes) + " bytes)");
                } else {
                  usnAccelActive = true;
                  usnScanMode = "accel";
                  usnBaseline = "present";
                  usnAccelExtents = std::move(collectedExtents);
                  Log::Info("backup", "USN accel: " + std::to_string(usnAccelExtents.size()) + " changed extents (" +
                                     std::to_string((unsigned long long)totalBytes) + " bytes). Unchanged chunks will be reused from packs.");
                }
                } // end !skipUsnAccelDueToInaccessible
              } else {
                Log::Info("backup", "USN: extent collection hit aggregate limits. Falling back to full used-block enumeration.");
              }
            }
          } else {
            Log::Info("backup", "USN: failed to read journal records. Falling back to full used-block enumeration.");
          }
          }
        }
      } else {
        usnBaseline = "journal_unavailable";
        if (wantUsnDelta) {
          Log::Warn("backup", "USN: FSCTL_QUERY_USN_JOURNAL failed. Falling back to full used-block enumeration.");
        } else {
          // Automatic USN acceleration not available; silent fallback to full read.
          Log::Info("backup", "USN accel: journal not available. All chunks will be read from snapshot.");
        }
      }
    }

    if (usnAccelActive) usnScanMode = "accel";
    else if (usedUsn) usnScanMode = "delta";
    if (args.telemetryOutput && incremental) {
      Machine::key(true, "USN_SCAN_MODE", usnScanMode);
      Machine::key(true, "USN_BASELINE", usnBaseline);
    }

    // Step 2: Bitmap XOR to complement USN. If we have a previous bitmap on disk,
    // XOR it with the current bitmap to find clusters whose allocation status changed.
    // Merge these into the USN-accelerated changed extents for extra coverage
    // (catches raw writes, defrag, journal wraps, etc.).
    if (usnAccelActive && incremental) {
      try {
        // Find the previous manifest's bitmap.
        if (!prevDecision.prevManifestPath.empty()) {
          std::wstring prevStem = prevDecision.prevManifestPath.stem().wstring();
          VolumeBitmap prevBm;
          if (LoadBitmapFromRepo(repoRoot, prevStem, prevBm)) {
            VolumeBitmap curBm;
            if (ReadVolumeBitmap(devicePath, curBm)) {
              std::vector<std::pair<uint64_t,uint64_t>> bitmapChanges;
              BitmapXorChangedExtents(prevBm, curBm, bitmapChanges);
              if (!bitmapChanges.empty()) {
                usnAccelExtents.insert(usnAccelExtents.end(), bitmapChanges.begin(), bitmapChanges.end());
                // Re-sort and merge after combining USN + bitmap extents.
                std::sort(usnAccelExtents.begin(), usnAccelExtents.end());
                merge_extents_inplace(usnAccelExtents);
                Log::Info("backup", "Bitmap XOR: " + std::to_string(bitmapChanges.size()) +
                          " additional changed extents merged (total: " + std::to_string(usnAccelExtents.size()) + ")");
              } else {
                Log::Info("backup", "Bitmap XOR: no allocation changes detected.");
              }
            }
          } else {
            Log::Info("backup", "Bitmap XOR: no previous bitmap found (first run with bitmap storage).");
          }
        }
      } catch (const std::exception& ex) {
        Log::Warn("backup", std::string("USN bitmap XOR failed: ") + ex.what());
      }
    }

    if (!usedUsn) {
      Log::Info("backup", "Enumerating NTFS allocated extents...");
      if (reporter) reporter->Phase("enumerate_extents", 0, 0);
      else if (args.telemetryOutput) Machine::phase(true, "enumerate_extents", 0, 0);
      extents.clear();
      info = NtfsEnumerateAllocatedExtents(snapshotRoot, [&](uint64_t off, uint64_t len) {
        extents.push_back({off, len});
      });
    }

    // Optional exclusions for transient/junk paths. This keeps the same block-dedupe
    // architecture and simply subtracts selected file extents before chunk processing.
    if (!activeExcludes.empty()) apply_catalog_based_exclusions(devicePath, activeExcludes, extents);

    Sha256Stream stream;
    uint64_t bytesReadTotal = 0;
    uint64_t storedNewCount = 0;
    uint64_t chunksSkippedUnchanged = 0;
    const bool noChangedExtents = (usedUsn && deltaManifest && extents.empty());
    uint64_t tasksCreated = 0;

    // Check free space before starting any data transfer. Skip on resume (already in progress)
    // and when there is nothing to write (USN delta with no changed extents).
    if (!noChangedExtents && !resume) {
      CheckRepoFreeSpace(repoRoot, sum_extent_bytes(extents), args.telemetryOutput);
    }

    const bool useParallel = (!args.resumeBackup && !resume && !args.rescueBackup);
    RescueStats rescueStats{};

    if (incremental && !usnAccelActive) {
      Log::Info("backup", "Incremental: reading all used blocks and hashing; only changed chunks will be written to pack (same offset+hash as previous manifest skips write).");
    } else if (incremental && usnAccelActive) {
      Log::Info("backup", "Incremental (USN-accelerated): only chunks overlapping changed extents will be read from snapshot. Unchanged chunks are reused from packs.");
    }

    // Build an IndexReader for USN-accelerated reuse (read-only, thread-safe).
    std::unique_ptr<IndexReader> idxForReuse;
    if (usnAccelActive && incremental) {
      idxForReuse = std::make_unique<IndexReader>(repoRoot);
    }

    if (useParallel) {
      store.SetTelemetryDataPhase("backup_data_parallel");
      if (reporter) reporter->Phase("backup_data_parallel", 0, 0);
      else if (args.telemetryOutput) Machine::phase(true, "backup_data_parallel", 0, 0);
      if (noChangedExtents) {
        Log::Info("backup", "USN: no changed extents. Delta manifest will contain no chunk entries.");
      } else {
      std::vector<BackupChunkTask> tasks;
      for (const auto& ex : extents) {
        uint64_t exOff = ex.first;
        uint64_t exLen = ex.second;
        uint64_t exDone = 0;
        while (exDone < exLen) {
          uint32_t toRead = chunkSize;
          uint64_t remain = exLen - exDone;
          if (remain < toRead) toRead = (uint32_t)remain;
          if (exOff > UINT64_MAX - exDone) throw std::runtime_error("Extent offset overflow");
          tasks.push_back({ exOff + exDone, toRead });
          exDone += toRead;
        }
      }
      tasksCreated = (uint64_t)tasks.size();
      if (tasks.empty()) {
        if (usedUsn && deltaManifest) {
          Log::Info("backup", "USN: no changed extents. Delta manifest will contain no chunk entries.");
        } else {
          Log::Warn("backup", "No backup tasks from " + std::to_string(extents.size()) + " extents (volume may be empty or extent enumeration failed)");
          throw std::runtime_error("No data to backup: extent list produced zero tasks");
        }
      }
      if (!tasks.empty()) {
        Log::Info("backup", "Starting parallel backup: " + std::to_string(extents.size()) + " extents, " + std::to_string(tasks.size()) + " tasks");
        uint64_t smbRecoveryEvents = 0;
        run_parallel_backup(devicePath, tasks, store, manifest, stream, bytesReadTotal, storedNewCount, chunksSkippedUnchanged, smbRecoveryEvents, pPrevByOffset, deltaManifest, repoRoot, encryptionKeyPtr, args.telemetryOutput, reporter,
                            usnAccelActive ? &usnAccelExtents : nullptr,
                            usnAccelActive ? idxForReuse.get() : nullptr,
                            &args);
        if (smbRecoveryEvents > 0) {
          // Phase 3: surface the count so the operator and the run report
          // both reflect that the backup completed despite intermittent SMB
          // session drops.
          Log::Warn("backup", "SMB session recovered mid-run " + std::to_string(smbRecoveryEvents) +
                              " time(s); backup completed.");
        }
      }
      }
    } else {
      const char* seqPhase = args.rescueBackup ? "backup_data_rescue" : "backup_data_sequential";
      store.SetTelemetryDataPhase(seqPhase);
      if (reporter) reporter->Phase(seqPhase, 0, 0);
      else if (args.telemetryOutput) Machine::phase(true, seqPhase, 0, 0);
      std::vector<uint8_t> buf(chunkSize);
      uint64_t totalBytesForProgress = 0;
      for (const auto& ex : extents) totalBytesForProgress += ex.second;

      if (totalBytesForProgress == 0) {
        if (noChangedExtents) {
          Log::Info("backup", "USN: no changed extents. Delta manifest will contain no chunk entries.");
          // Skip data phase.
        } else {
        Log::Warn("backup", "No data to backup (used blocks total is 0)");
        throw std::runtime_error("No data to backup: used blocks total is 0");
        }
      }

      uint64_t done = 0;
      if (resume) {
        if (st.extentIndex > extents.size()) throw std::runtime_error("Resume extentIndex beyond extent list");
        for (uint32_t i = 0; i < st.extentIndex; ++i) done += extents[i].second;
        done += st.extentOffset;
        if (done > totalBytesForProgress) throw std::runtime_error("Resume offset beyond used blocks total");
      }
      Engine::RateEstimator rate;
      uint32_t exIndex = 0;
      for (const auto& ex : extents) {
        if (exIndex < st.extentIndex) { exIndex++; continue; }

        uint64_t exOff = ex.first;
        uint64_t exLen = ex.second;
        uint64_t exDone = (exIndex == st.extentIndex) ? st.extentOffset : 0;

        while (exDone < exLen) {
          Pause::CheckPause(args);
          if (g_cancel.load()) throw std::runtime_error("Cancelled");

          uint32_t toRead = chunkSize;
          uint64_t remain = exLen - exDone;
          if (remain < toRead) toRead = (uint32_t)remain;

          if (exOff > UINT64_MAX - exDone) throw std::runtime_error("Extent offset overflow");
          uint64_t curOff = exOff + exDone;

          // USN-accelerated reuse in sequential path: skip snapshot read for unchanged chunks.
          // Seal v2 (computed post-write from manifest entries) means we no longer need to
          // read the chunk back from the pack here just to feed a stream hash. On encrypted
          // UNC repos that pack read + AES-GCM decrypt per chunk was the primary cause of
          // incremental backups taking many hours.
          bool seqReused = false;
          if (usnAccelActive && idxForReuse && pPrevByOffset &&
              !overlaps_changed_extent(curOff, toRead, usnAccelExtents)) {
            auto prevIt = pPrevByOffset->find(curOff);
            if (prevIt != pPrevByOffset->end() && prevIt->second.len == toRead) {
              ChunkLoc loc{};
              if (idxForReuse->TryGet(prevIt->second.sha, loc)) {
                bytesReadTotal += toRead;
                chunksSkippedUnchanged++;
                std::string hex = hex_encode(prevIt->second.sha.data(), prevIt->second.sha.size());
                if (!(deltaManifest)) {
                  std::ostringstream line;
                  line << "{\"off\":" << curOff << ",\"len\":" << toRead << ",\"sha\":\"" << hex << "\"}\n";
                  manifest.write_line(line.str());
                }
                seqReused = true;
              }
            }
          }

          if (!seqReused) {
          read_with_rescue(hRaw.get(), curOff, buf.data(), toRead, args.rescueBackup, &rescueStats);
          uint32_t got = toRead;

          bytesReadTotal += got;
          stream.Update(buf.data(), got);

          auto sha = sha256_bytes(buf.data(), got);
          bool storedNew = false;
          bool skipPut = false;
          if (pPrevByOffset) {
            auto it = pPrevByOffset->find(curOff);
            if (it != pPrevByOffset->end() && it->second.len == got && it->second.sha == sha)
              skipPut = true;
          }
          if (skipPut) chunksSkippedUnchanged++;
          if (!skipPut) {
            store.Put(sha, buf.data(), got, &storedNew);
            if (storedNew) storedNewCount++;
          }

          std::string hex = hex_encode(sha.data(), sha.size());
          if (!(deltaManifest && skipPut)) {
            std::ostringstream line;
            line << "{\"off\":" << curOff << ",\"len\":" << got << ",\"sha\":\"" << hex << "\"}\n";
            manifest.write_line(line.str());
          }
          } // !seqReused

          exDone += toRead;
          st.extentIndex = exIndex;
          st.extentOffset = exDone;
          if ((st.extentOffset % (64ull*1024ull*1024ull)) < toRead) {
            SaveBackupStateAtomic(statePath, st);
          }
          done += toRead;

          if (reporter) {
            reporter->Progress(done, totalBytesForProgress);
            uint64_t avg=0, win=0, eta=0, el=0;
            if (rate.MaybeCompute(done, totalBytesForProgress, avg, win, eta, el)) reporter->Stats(avg, win, eta, el);
          } else if (args.telemetryOutput) {
            Machine::progress(true, done, totalBytesForProgress);
          } else {
            const uint64_t step = 256ull * 1024ull * 1024ull;
            if ((done / step) != ((done - toRead) / step)) {
              Log::Info("backup", "Progress: " + std::to_string(done / (1024ull*1024ull)) + " MiB of used data");
              std::cout << "Progress: " << (done / (1024ull*1024ull)) << " MiB of used data\n" << std::flush;
            }
          }
        }
        exIndex++;
      }
    }

    if (args.rescueBackup) {
      report_rescue_stats(rescueStats, args.telemetryOutput);
      write_rescue_ranges_file(repoRoot, manifestFileName, rescueStats, args.telemetryOutput);
    }

    if (deltaManifest) {
      Log::Warn("backup", "Delta manifest: skipping stream seal line (seal is supported on synthetic fulls and full manifests).");
    } else {
      if (reporter) reporter->Phase("seal", 0, 0);
      else if (args.telemetryOutput) Machine::phase(true, "seal", 0, 0);
      // Seal v2: deterministic SHA-256 over manifest entries (off|len|sha). Works
      // identically for the fast path and the resume path; never reads packs or
      // decrypts. Verify recomputes from manifest entries (see ReadManifestSeal /
      // ComputeManifestSealV2 in bsafe_format.cpp).
      manifest.flush();
      std::vector<ManifestEntry> ents;
      ReadManifestEntries(manifest.tmp_path(), ents);
      (void)stream; // legacy stream is unused now; kept as a local for blast-radius minimal patch.
      manifest.write_line(BuildManifestSealV2Line(ents));
    }

    if (reporter) reporter->Phase("commit", 0, 0);
    else if (args.telemetryOutput) Machine::phase(true, "commit", 0, 0);
    store.Finalize();
    // Safety guard: ensure every manifest SHA resolves in index before publishing manifest.
    ensure_manifest_index_consistency(repoRoot, manifest.tmp_path());
    manifest.commit();
    if (!reporter && args.telemetryOutput) Machine::phase(true, "finalize", 0, 0);
    if (updateLatest) commit_latest_pointer_or_throw(repoRoot, finalManifestPath.filename());

    // Optional: synthetic full generation to cap delta chain length for I/O cost.
    //
    // Deep chains remain restorable (ManifestChain has no default depth cap), but
    // resolve cost grows with depth. When --delta is used without an explicit
    // --synthetic-full-every, apply a cadence so chains self-cap. An explicit
    // --synthetic-full-every always wins; pass a large N to keep long chains.
    const uint32_t kDefaultSyntheticFullEvery = 64;
    const uint32_t effSyntheticFullEvery =
        args.syntheticFullEvery != 0 ? args.syntheticFullEvery
                                     : (deltaManifest ? kDefaultSyntheticFullEvery : 0u);
    if (deltaManifest && effSyntheticFullEvery != 0 && (chainDepth % effSyntheticFullEvery) == 0) {
      Log::Info("backup", "Synthetic full: chainDepth=" + std::to_string(chainDepth) +
                          " syntheticFullEvery=" + std::to_string(effSyntheticFullEvery) +
                          (args.syntheticFullEvery == 0 ? " (default)" : ""));

      std::vector<ManifestEntry> fullEntries;
      read_manifest_entries_resolved(repoRoot, finalManifestPath, fullEntries);
      if (fullEntries.empty()) {
        Log::Warn("backup", "Synthetic full: resolved entry set is empty; skipping synthetic full generation");
      } else {
        std::wstring synthTs = iso_utc_now();
        std::wstring synthName = (machine + L"-" + safeVol + L"-" + synthTs + L"-synth.bsm");
        fs::path synthPath = RepoManifestsDir(repoRoot) / synthName;

        AtomicManifest synth(synthPath, tmpDir, false, false);
        write_manifest_meta(synth, machine, volumeLabelForName, devicePath, chunkSize, info.volumeBytes,
                            args.packMiB, synthTs, fsName, kManifestModeNtfsUsedBlocksSynth);

        for (const auto& e : fullEntries) {
          std::ostringstream line;
          line << "{\"off\":" << e.off << ",\"len\":" << e.len
               << ",\"sha\":\"" << hex_encode(e.sha.data(), e.sha.size()) << "\"}\n";
          synth.write_line(line.str());
        }

        // Synthetic full seal v2: deterministic over manifest entries; no pack reads.
        synth.flush();
        synth.write_line(BuildManifestSealV2Line(fullEntries));

        ensure_manifest_index_consistency(repoRoot, synth.tmp_path());
        synth.commit();

        Log::Info("backup", "Synthetic full written: " + narrow(synthPath.wstring()));
        if (updateLatest) commit_latest_pointer_or_throw(repoRoot, synthPath.filename());
        if (outManifest) *outManifest = synthPath.filename();
      }
    }

    // Always save USN baseline after successful backup so the next incremental
    // can use USN-accelerated read skipping (automatic, no --usn flag needed).
    if (haveUsnNew) {
      try {
        NtfsUsn::SaveRepoStateAtomic(repoRoot, safeVol, usnNew);
        Log::Info("backup", "USN: saved baseline journal_id=" + std::to_string((unsigned long long)usnNew.journalId) +
                           " next_usn=" + std::to_string((unsigned long long)usnNew.nextUsn));
      } catch (const std::exception& ex) {
        Log::Warn("backup", std::string("USN: failed to save state: ") + ex.what());
      }
    }

    // Save allocation bitmap for next incremental's bitmap XOR and for granular recovery.
    {
      std::wstring manifestStem = fs::path(manifestFileName).stem().wstring();
      try {
        VolumeBitmap bm;
        if (ReadVolumeBitmap(devicePath, bm)) {
          SaveBitmapToRepo(repoRoot, manifestStem, bm);
        } else {
          Log::Warn("backup", "Could not read volume bitmap (bitmap storage skipped).");
        }
      } catch (const std::exception& ex) {
        Log::Warn("backup", std::string("Bitmap cache save failed: ") + ex.what());
      }

      // Build and save MFT file catalog for granular recovery (browse/get --file).
      try {
        FileCatalog cat;
        if (BuildFileCatalog(devicePath, cat)) {
          SaveCatalogToRepo(repoRoot, manifestStem, cat);
          // If a synthetic full was generated, the BDM/latest pointer now
          // references the synthetic manifest.  Copy the catalog so browse
          // can find it under either name.
          if (outManifest && *outManifest != manifestFileName) {
            std::wstring synthStem = outManifest->stem().wstring();
            if (synthStem != manifestStem) {
              try { SaveCatalogToRepo(repoRoot, synthStem, cat); }
              catch (...) { Log::Warn("backup", "Catalog copy failed (synthetic full)"); }
            }
          }
        } else {
          Log::Warn("backup", "Could not build MFT catalog (catalog storage skipped).");
          if (args.telemetryOutput && !reporter) Machine::key(true, "CATALOG_SAVED", "no");
        }
      } catch (const std::exception& ex) {
        Log::Warn("backup", std::string("Catalog save failed: ") + ex.what());
        if (args.telemetryOutput && !reporter) Machine::key(true, "CATALOG_SAVED", "no");
      }
    }

    if (args.telemetryOutput && !reporter) {
      Machine::key(true, "DELTA", deltaManifest ? "yes" : "no");
      Machine::key(true, "INCREMENTAL", incremental ? "yes" : "no");
      if (deltaManifest && !parentFileName.empty()) Machine::key(true, "PARENT", narrow(parentFileName));
      if (deltaManifest) Machine::key(true, "CHAIN_DEPTH", (uint64_t)chainDepth);
      Machine::key(true, "EXTENTS_SCANNED", (uint64_t)extents.size());
      Machine::key(true, "TASKS_CREATED", tasksCreated);
      Machine::key(true, "BYTES_READ", bytesReadTotal);
      Machine::key(true, "CHUNKS_NEW_WRITTEN", storedNewCount);
      Machine::key(true, "CHUNKS_UNCHANGED", chunksSkippedUnchanged);
      Machine::key(true, "USN_USED", usedUsn ? "yes" : "no");
      Machine::key(true, "USN_ACCEL", usnAccelActive ? "yes" : "no");
      if (args.usnBackup || usnAccelActive) {
        Machine::key(true, "USN_CHANGED_FILE_IDS", usnChangedFileIds);
        Machine::key(true, "USN_EXTENT_BYTES", usnExtentBytes);
      }
    }

    // Cleanup resume artifacts on success.
    {
      std::error_code ec;
      fs::remove(statePath, ec);
    }

    // Cleanup snapshot on success.
    if (createdSnapshotThisRun && snap && args.resumeBackup) {
      try { snap->DeleteNow(); }
      catch (const std::exception& e) { Log::Warn("vss", std::string(kVssDelSetAfterBackup) + e.what()); }
    } else if (resume && args.resumeBackup && !st.snapshotSetId.empty()) {
      try { VssDeleteSnapshotSet(st.snapshotSetId); }
      catch (const std::exception& e) { Log::Warn("vss", std::string(kVssDelResumedAfterBackup) + e.what()); }
    }

    if (incremental && chunksSkippedUnchanged > 0) {
      Log::Info("backup", "Backup complete. Manifest: " + narrow(finalManifestPath.wstring()) + " bytes read (used blocks): " + std::to_string(bytesReadTotal) + " chunks unchanged (no write, no duplication): " + std::to_string(chunksSkippedUnchanged) + " new chunks written: " + std::to_string(storedNewCount));
    } else {
      Log::Info("backup", "Backup complete. Manifest: " + narrow(finalManifestPath.wstring()) + " bytes read (used blocks): " + std::to_string(bytesReadTotal) + " new chunks: " + std::to_string(storedNewCount));
    }
    if (!reporter && args.telemetryOutput) {
      // Audit C3 follow-up: when an outer orchestrator (multi-volume
      // or whole-disk) drives us, it emits the consolidated final
      // RESULT. We just publish a per-volume marker so operators can
      // see progress in the raw stream; the MANIFEST/BYTES/NEW_CHUNKS
      // keys still flow either way so downstream consumers do not
      // lose information.
      if (suppressFinalResultLine) {
        Machine::key(true, "VOLUME_RESULT", narrow(volumeLabelForName) + "\tOK");
      } else {
        Machine::result_ok(true);
      }
      Machine::key(true, "MANIFEST", narrow(finalManifestPath.filename().wstring()));
      Machine::key(true, "BYTES", bytesReadTotal);
      Machine::key(true, "NEW_CHUNKS", storedNewCount);
    } else if (!reporter) {
      std::cout << "Backup complete.\nManifest: " << narrow(finalManifestPath.wstring()) << "\n";
    }
    return 0;
  }

  // Non-NTFS: raw full read (EFI/FAT/MSR/unknown; typically small)
  if (!activeExcludes.empty()) {
    Log::Warn("backup", "Exclusion rules were requested but filesystem is not NTFS. Exclusions are only applied to NTFS volume backup mode.");
  }
  uint64_t totalBytes = get_raw_volume_length_bytes(hRaw.get());

  // Check free space before starting data transfer. Skip on resume (already in progress).
  if (!resume) {
    CheckRepoFreeSpace(repoRoot, totalBytes, args.telemetryOutput);
  }

  const char* rawPhase = args.rescueBackup ? "backup_data_rescue" : "backup_data_raw_full";
  store.SetTelemetryDataPhase(rawPhase);
  if (reporter) reporter->Phase(rawPhase, 0, totalBytes);
  else if (args.telemetryOutput) Machine::phase(true, rawPhase, 0, totalBytes);

  if (!resume) {
    write_manifest_meta(manifest, machine, volumeLabelForName, devicePath, chunkSize, totalBytes,
                        args.packMiB, ts, fsName, "raw_full");
  }

  // Audit W5.5: Try FSCTL_QUERY_ALLOCATED_RANGES first so sparse-aware sources
  // (sparse VHDX-backed snapshots, sparse virtual volumes, etc.) can skip large
  // holes instead of streaming gigabytes of zeros into the dedup pipeline. For
  // ordinary FAT/exFAT/MSR partitions this FSCTL is unsupported and we fall
  // back to a single covering range; the dedup path then collapses repeated
  // all-zero chunks, so behavior is unchanged.
  std::vector<AllocatedRange> rawRanges;
  bool rawSparseAware = QueryAllocatedRangesOnHandle(hRaw.get(), 0, totalBytes, rawRanges);
  if (!rawSparseAware || rawRanges.empty()) {
    rawRanges.clear();
    rawRanges.push_back({0, totalBytes});
    if (rawSparseAware) {
      Log::Info("backup", "raw_full: handle reports zero allocated ranges; backing up linear range as a safety fallback.");
    }
  } else {
    uint64_t allocated = 0;
    for (const auto& r : rawRanges) allocated += r.length;
    Log::Info("backup", "raw_full: FSCTL_QUERY_ALLOCATED_RANGES reports " +
              std::to_string(rawRanges.size()) + " allocated ranges, " +
              std::to_string(allocated) + "/" + std::to_string(totalBytes) +
              " bytes; sparse holes will be skipped.");
  }

  std::vector<BackupChunkTask> tasks;
  for (const auto& rng : rawRanges) {
    uint64_t cur = rng.offset;
    uint64_t remain = rng.length;
    while (remain > 0) {
      DWORD toRead = chunkSize;
      if (remain < toRead) toRead = (DWORD)remain;
      tasks.push_back({ cur, toRead });
      cur += toRead;
      remain -= toRead;
    }
  }

  Sha256Stream stream;
  uint64_t bytesReadTotal = 0;
  uint64_t storedNewCount = 0;
  uint64_t chunksSkippedDummy = 0;
  const bool useParallelRaw = (!args.resumeBackup && !resume && !args.rescueBackup);
  RescueStats rescueStatsRaw{};
  if (useParallelRaw) {
    uint64_t smbRecoveryEventsRaw = 0;
    run_parallel_backup(devicePath, tasks, store, manifest, stream, bytesReadTotal, storedNewCount, chunksSkippedDummy, smbRecoveryEventsRaw, nullptr, false, repoRoot, encryptionKeyPtr, args.telemetryOutput, reporter, nullptr, nullptr, &args);
    if (smbRecoveryEventsRaw > 0) {
      Log::Warn("backup", "SMB session recovered mid-run " + std::to_string(smbRecoveryEventsRaw) +
                          " time(s); raw backup completed.");
    }
  } else {
    // Sequential read so we can persist a resume cursor (extentOffset = byte offset into the volume).
    using clock = std::chrono::steady_clock;
    const auto t0 = clock::now();
    auto lastStats = t0;

    uint64_t offset0 = resume ? st.extentOffset : 0;
    if (offset0 > totalBytes) throw std::runtime_error("Resume offset beyond volume size");
    std::vector<uint8_t> buf(chunkSize);
    uint64_t done = offset0;
    for (uint64_t curOff = offset0; curOff < totalBytes; ) {
      if (g_cancel.load()) throw std::runtime_error("Cancelled");
      uint32_t toRead = chunkSize;
      uint64_t remain = totalBytes - curOff;
      if (remain < toRead) toRead = (uint32_t)remain;

      read_with_rescue(hRaw.get(), curOff, buf.data(), toRead, args.rescueBackup, &rescueStatsRaw);
      uint32_t got = toRead;

      bytesReadTotal += got;
      stream.Update(buf.data(), got);

      auto sha = sha256_bytes(buf.data(), got);
      bool storedNew = false;
      store.Put(sha, buf.data(), got, &storedNew);
      if (storedNew) storedNewCount++;

      std::string hex = hex_encode(sha.data(), sha.size());
      std::ostringstream line;
      line << "{\"off\":" << curOff << ",\"len\":" << got << ",\"sha\":\"" << hex << "\"}\n";
      manifest.write_line(line.str());

      curOff += got;
      st.extentIndex = 0;
      st.extentOffset = curOff;
      if ((st.extentOffset % (64ull*1024ull*1024ull)) < got) SaveBackupStateAtomic(statePath, st);

      done = curOff;
      if (reporter) {
        reporter->Progress(done, totalBytes);
        const auto now = clock::now();
        if (now - lastStats >= std::chrono::seconds(1)) {
          const double elapsed = std::chrono::duration<double>(now - t0).count();
          const uint64_t bps = (elapsed > 0.0) ? (uint64_t)((double)done / elapsed) : 0;
          const uint64_t eta = (bps > 0 && totalBytes > done) ? (uint64_t)((totalBytes - done) / bps) : 0;
          reporter->Stats(bps, bps, eta, (uint64_t)elapsed);
          lastStats = now;
        }
      } else if (!args.telemetryOutput) {
        const uint64_t step = 256ull * 1024ull * 1024ull;
        if ((done / step) != ((done - got) / step)) {
          Log::Info("backup", "Progress: " + std::to_string(done / (1024ull*1024ull)) + " MiB of used data");
          std::cout << "Progress: " << (done / (1024ull*1024ull)) << " MiB of used data\n" << std::flush;
        }
      } else {
        Machine::progress(true, done, totalBytes);
        const auto now = clock::now();
        if (now - lastStats >= std::chrono::seconds(1)) {
          const double elapsed = std::chrono::duration<double>(now - t0).count();
          const uint64_t bps = (elapsed > 0.0) ? (uint64_t)((double)done / elapsed) : 0;
          const uint64_t eta = (bps > 0 && totalBytes > done) ? (uint64_t)((totalBytes - done) / bps) : 0;
          Machine::stats2(true, bps, bps, eta, (uint64_t)elapsed);
          lastStats = now;
        }
      }
    }
  }

  if (args.rescueBackup) {
    report_rescue_stats(rescueStatsRaw, args.telemetryOutput);
    write_rescue_ranges_file(repoRoot, manifestFileName, rescueStatsRaw, args.telemetryOutput);
  }

  // Seal v2 (raw full): deterministic SHA-256 over manifest entries. No pack reads.
  // Works identically for fast and resume paths.
  manifest.flush();
  {
    std::vector<ManifestEntry> ents;
    ReadManifestEntries(manifest.tmp_path(), ents);
    (void)stream; // unused; left so other code paths in this function still compile.
    manifest.write_line(BuildManifestSealV2Line(ents));
  }

  store.Finalize();
  // Safety guard: ensure every manifest SHA resolves in index before publishing manifest.
  ensure_manifest_index_consistency(repoRoot, manifest.tmp_path());
  manifest.commit();
  if (updateLatest) commit_latest_pointer_or_throw(repoRoot, finalManifestPath.filename());

  {
    std::error_code ec;
    fs::remove(statePath, ec);
  }
  if (createdSnapshotThisRun && snap && args.resumeBackup) {
    try { snap->DeleteNow(); }
    catch (const std::exception& e) { Log::Warn("vss", std::string(kVssDelSetAfterBackup) + e.what()); }
  } else if (resume && args.resumeBackup && !st.snapshotSetId.empty()) {
    try { VssDeleteSnapshotSet(st.snapshotSetId); }
    catch (const std::exception& e) { Log::Warn("vss", std::string(kVssDelResumedAfterBackup) + e.what()); }
  }

  Log::Info("backup", "Backup complete. Manifest: " + narrow(finalManifestPath.wstring()) + " bytes read: " + std::to_string(bytesReadTotal) + " new chunks: " + std::to_string(storedNewCount));
  if (!reporter && args.telemetryOutput) {
    // Audit C3 follow-up (raw / FAT / EFI / MSR path): same shape as
    // the NTFS branch above. When an orchestrator suppresses the
    // terminal RESULT, emit a per-volume marker instead.
    if (suppressFinalResultLine) {
      Machine::key(true, "VOLUME_RESULT", narrow(volumeLabelForName) + "\tOK");
    } else {
      Machine::result_ok(true);
    }
    Machine::key(true, "MANIFEST", narrow(finalManifestPath.filename().wstring()));
    Machine::key(true, "BYTES", bytesReadTotal);
    Machine::key(true, "NEW_CHUNKS", storedNewCount);
  } else if (!reporter) {
    std::cout << "Backup complete.\nManifest: " << narrow(finalManifestPath.wstring()) << "\n";
  }
  return 0;
}

int cmd_backup(const Args& args) {
  Args run = args;
  if (!run.planName.empty() && !run.repo.empty()) {
    Recovery::BackupPlan p;
    if (Recovery::GetPlanFromRepo(fs::path(run.repo), run.planName, p)) {
      if (!p.repoPath.empty()) run.repo = p.repoPath;
      if (!p.volume.empty()) run.volume = p.volume;
      run.keepDays = p.keepDays;
      run.keepLatest = p.keepLatest;
      // Do not set keepDaysExplicit: that flag means the operator passed
      // --keep-days on the CLI. Plan Keep Days still sync into bsafe.bst;
      // gc-after must use ReadEffectiveRepoRetention (longest plan window).
      // Plan Keep Days is a retention policy: apply it after every successful plan backup
      // so Agent/Manager schedules enforce retention without a separate gc step.
      run.gcAfter = true;
      run.planType = p.type;
      run.encrypt = p.encrypt;
      // Plan encrypt=false is an explicit operator choice in Agent/Manager UI; same intent as CLI --allow-plaintext for new repos.
      if (!p.encrypt) run.allowPlaintextRepo = true;
      run.hasDisk = p.hasDisk;
      run.diskIndex = p.diskIndex;
      run.diskIndices = Recovery::GetPlanDiskIndices(p);
      if (run.hasDisk && run.diskIndices.empty()) run.diskIndices.push_back(run.diskIndex);
      if (!run.transientSettingSpecified) {
        run.includeTransient = p.includeTransient;
        run.noTransientBackup = !p.includeTransient;
      }
    }
  }

  ConnectIfRequested(run);
  if (run.repo.empty()) {
    Log::Error("backup", "--repo is required");
    return 2;
  }

  // Persisted exclude policy: load custom exclude ids/paths from bsafe.bst
  // when the user did not pass any on the CLI, so successive incrementals
  // carry forward the policy. --no-transient is now the default; only
  // --include-transient explicitly disables it.
  const bool customExcludesProvided = !run.excludeIds.empty() || !run.excludePathSpecs.empty();
  if (!customExcludesProvided && !run.includeTransient) {
    Recovery::BackupExcludePolicy persisted{};
    if (Recovery::ReadBackupExcludeFromBst(fs::path(run.repo), persisted)) {
      if (!persisted.excludeIds.empty() || !persisted.excludePaths.empty()) {
        run.excludeIds = persisted.excludeIds;
        run.excludePathSpecs = persisted.excludePaths;
        Log::Info("backup", "Loaded custom backup exclusion policy from bsafe.bst for this run.");
      }
    }
  }

  std::vector<std::wstring> backupVolumes = build_backup_volumes(run);
  if (!run.hasDisk && backupVolumes.empty()) {
    Log::Error("backup", "Backup requires at least one source: --volume, --include-path, or --include-cloud-folders.");
    return 2;
  }
  if (!run.hasDisk && backupVolumes.size() == 1) run.volume = backupVolumes[0];
  if (!run.hasDisk && backupVolumes.size() > 1) {
    std::string volList;
    for (size_t i = 0; i < backupVolumes.size(); ++i) { if (i) volList += ","; volList += narrow(backupVolumes[i]); }
    Log::Info("backup", "Multi-volume backup: " + volList);
  }

  Log::Info("backup", "Starting backup repo=" + narrow(run.repo) + (run.volume.empty() && backupVolumes.empty() ? "" : " volume=" + (backupVolumes.empty() ? narrow(run.volume) : narrow(backupVolumes[0])))
                      + (run.planName.empty() ? "" : " plan=" + run.planName));

  save_details_after_backup_if_requested(run, fs::path(run.repo));

  if (!run.pauseToken.empty() && !Pause::InitPause(run.pauseToken)) {
    Log::Warn("backup", "Pause token provided but could not open pause events; pause/resume will be unavailable.");
  }

  RunReport report;
  report.operation = "backup";
  report.machine = get_stable_machine_id();
  if (run.hasDisk) {
    std::string diskVol;
    const auto disks = run.diskIndices.empty() ? std::vector<uint32_t>{run.diskIndex} : run.diskIndices;
    for (size_t i = 0; i < disks.size(); ++i) {
      if (i) diskVol += ",";
      diskVol += "disk:" + std::to_string(disks[i]);
    }
    report.volume = diskVol;
  } else if (backupVolumes.empty()) {
    report.volume = narrow(run.volume);
  } else {
    std::string v;
    for (size_t i = 0; i < backupVolumes.size(); ++i) { if (i) v += ","; v += narrow(backupVolumes[i]); }
    report.volume = v;
  }
  report.planName = run.planName;
  report.planType = run.planType;
  report.startedUtc = narrow(iso_utc_now());
  auto t0 = std::chrono::steady_clock::now();

  // Notify dashboard: backup starting
  {
    Report::ActivityEvent ae;
    ae.operation = "backup";
    ae.status = "running";
    ae.machine = report.machine;
    ae.volume = report.volume;
    ae.planName = report.planName;
    ae.planType = report.planType;
    ae.timestampUtc = report.startedUtc;
    Report::PushActivity(fs::path(run.repo), ae);
  }

  try {
    int rc = 0;
    if (run.hasDisk) {
      std::vector<uint32_t> disks = run.diskIndices;
      if (disks.empty()) disks.push_back(run.diskIndex);
      size_t disksSucceeded = 0;
      std::vector<uint32_t> failedDisks;
      if (run.telemetryOutput && disks.size() > 1) {
        std::cout << "DISK_PHYS\t" << disks.size() << "\n";
        std::cout.flush();
      }
      for (size_t di = 0; di < disks.size(); ++di) {
        if (g_cancel.load()) throw std::runtime_error("Cancelled");
        Args diskRun = run;
        diskRun.diskIndex = disks[di];
        if (run.telemetryOutput && disks.size() > 1) {
          std::cout << "DISK_PHYS_IDX\t" << (di + 1) << "\t" << disks.size() << "\t" << disks[di] << "\n";
          std::cout.flush();
        } else if (!run.telemetryOutput && disks.size() > 1) {
          std::cout << "[BSAFE] Disk " << (di + 1) << "/" << disks.size() << ": PhysicalDrive" << disks[di] << "\n";
        }
        const int diskRc = cmd_backup_disk(diskRun);
        if (diskRc != 0) {
          rc = diskRc;
          failedDisks.push_back(disks[di]);
        } else {
          ++disksSucceeded;
        }
      }
      if (rc != 0 && disksSucceeded > 0) {
        Recovery::UpdateBackupStateInBst(fs::path(run.repo), "partial");
        std::string failedList;
        for (size_t i = 0; i < failedDisks.size(); ++i) {
          if (i) failedList += ",";
          failedList += "disk:" + std::to_string(failedDisks[i]);
        }
        const std::string partialMsg =
            "Multi-disk backup partially completed: " + std::to_string(disksSucceeded) + " of " +
            std::to_string(disks.size()) + " disk(s) committed; failed: " + failedList;
        Log::Warn("backup", partialMsg);
        if (report.errorMessage.empty()) report.errorMessage = partialMsg;
      }
      if (rc == 0) {
        Recovery::BackupExcludePolicy pol{};
        pol.noTransient = run.noTransientBackup;
        pol.excludeIds = run.excludeIds;
        pol.excludePaths = run.excludePathSpecs;
        if (!Recovery::UpdateBackupExcludeInBst(fs::path(run.repo), pol)) {
          Log::Warn("backup", kWarnPersistExcludes);
        }
        Recovery::UpdateBackupStateInBst(fs::path(run.repo), "complete");
        std::wstring bootVol = L"C:";
        if (run.volume.size() >= 2 && run.volume[1] == L':' && run.volume.find(L"disk:") == std::wstring::npos)
          bootVol = run.volume.substr(0, 2);
        capture_boot_partitions_to_repo(fs::path(run.repo), bootVol);
        capture_pe_drivers_if_requested(fs::path(run.repo), run);
        run_gc_after_backup_if_requested(run);
        // Audit C3 follow-up: cmd_backup_disk now suppresses per-volume
        // terminal RESULT lines (each volume publishes VOLUME_RESULT
        // instead). We emit the single terminal RESULT here so disk
        // backups have the same one-line-final-outcome shape as
        // single-volume backups. Failure path emits RESULT\tFAIL via
        // the outer catch (cmd_backup_disk throws on volume failure).
        if (run.telemetryOutput) Machine::result_ok(true);
      }
    } else if (backupVolumes.size() == 1) {
      std::wstring volumeRoot = run.volume;
      if (volumeRoot.size() == 2 && volumeRoot[1] == L':') volumeRoot += L"\\";
      rc = backup_one_volume_internal(run, volumeRoot, run.volume, nullptr, nullptr, true, nullptr, nullptr);
      if (rc == 0) {
        Recovery::BackupExcludePolicy pol{};
        pol.noTransient = run.noTransientBackup;
        pol.excludeIds = run.excludeIds;
        pol.excludePaths = run.excludePathSpecs;
        if (!Recovery::UpdateBackupExcludeInBst(fs::path(run.repo), pol)) {
          Log::Warn("backup", kWarnPersistExcludes);
        }
        Recovery::UpdateBackupStateInBst(fs::path(run.repo), "complete");
        capture_boot_partitions_to_repo(fs::path(run.repo), run.volume);
        capture_pe_drivers_if_requested(fs::path(run.repo), run);
        run_gc_after_backup_if_requested(run);
      }
    } else {
      size_t volumesSucceeded = 0;
      std::vector<std::wstring> failedVolumes;
      for (size_t i = 0; i < backupVolumes.size(); ++i) {
        const std::wstring& vol = backupVolumes[i];
        run.volume = vol;
        std::wstring volumeRoot = vol;
        if (volumeRoot.size() == 2 && volumeRoot[1] == L':') volumeRoot += L"\\";
        Log::Info("backup", "Backing up volume " + narrow(vol) + " (" + std::to_string(i + 1) + "/" + std::to_string(backupVolumes.size()) + ")");
        // Audit C3 follow-up: suppress per-volume terminal RESULT
        // lines (the per-volume helper still emits an informational
        // VOLUME_RESULT marker). We aggregate into one final RESULT
        // below so the protocol still has the documented "last line
        // is the outcome" invariant even when multiple volumes
        // partially succeed.
        int vrc = backup_one_volume_internal(run, volumeRoot, vol, nullptr, nullptr, true, nullptr, nullptr,
                                             /*suppressFinalResultLine=*/true);
        if (vrc != 0) {
          rc = vrc;
          failedVolumes.push_back(vol);
        } else {
          ++volumesSucceeded;
        }
        if (vrc == 0 && i == 0) capture_boot_partitions_to_repo(fs::path(run.repo), vol);
      }
      if (rc == 0) {
        Recovery::BackupExcludePolicy pol{};
        pol.noTransient = run.noTransientBackup;
        pol.excludeIds = run.excludeIds;
        pol.excludePaths = run.excludePathSpecs;
        if (!Recovery::UpdateBackupExcludeInBst(fs::path(run.repo), pol)) {
          Log::Warn("backup", kWarnPersistExcludes);
        }
        Recovery::UpdateBackupStateInBst(fs::path(run.repo), "complete");
        capture_pe_drivers_if_requested(fs::path(run.repo), run);
        run_gc_after_backup_if_requested(run);
      } else if (volumesSucceeded > 0) {
        Recovery::UpdateBackupStateInBst(fs::path(run.repo), "partial");
        std::string failedList;
        for (size_t i = 0; i < failedVolumes.size(); ++i) {
          if (i) failedList += ",";
          failedList += narrow(failedVolumes[i]);
        }
        const std::string partialMsg =
            "Multi-volume backup partially completed: " + std::to_string(volumesSucceeded) + " of " +
            std::to_string(backupVolumes.size()) + " volume(s) committed; failed volume(s): " + failedList;
        Log::Warn("backup", partialMsg);
        if (report.errorMessage.empty()) report.errorMessage = partialMsg;
      }

      // Consolidated terminal RESULT for the whole multi-volume run.
      // Three cases (volume internals that throw never reach here;
      // they propagate to the outer catch which emits FAIL):
      //   * all volumes returned 0      -> RESULT\tOK
      //   * some 0 and some non-zero   -> RESULT\tPARTIAL with the
      //                                   failed volume list as detail
      //   * all volumes returned non-0 -> RESULT\tFAIL with the same
      //                                   detail; legacy code emitted
      //                                   nothing here, so a fully
      //                                   failed multi-volume run was
      //                                   protocol-silent. Fix it now
      //                                   so consumers see a deterministic
      //                                   terminal line in every case.
      if (run.telemetryOutput) {
        if (rc == 0) {
          Machine::result_ok(true);
        } else {
          std::string failedList;
          for (size_t i = 0; i < failedVolumes.size(); ++i) {
            if (i) failedList += ",";
            failedList += narrow(failedVolumes[i]);
          }
          const std::string detail = "succeeded=" + std::to_string(volumesSucceeded) +
                                     " failed=" + std::to_string(failedVolumes.size()) +
                                     " total=" + std::to_string(backupVolumes.size()) +
                                     " failed_volumes=" + failedList;
          if (volumesSucceeded > 0) {
            Machine::result_partial(true, "multi_volume_partial", detail);
          } else {
            Machine::result_fail(true,
                                 "Multi-volume backup failed: " + detail);
          }
        }
      }
    }

    auto t1 = std::chrono::steady_clock::now();
    report.finishedUtc = narrow(iso_utc_now());
    report.durationSeconds = (uint64_t)std::chrono::duration_cast<std::chrono::seconds>(t1 - t0).count();
    report.result = (rc == 0) ? "success" : "failure";
    if (rc != 0 && report.errorMessage.empty()) {
      report.errorMessage = "Backup failed before all requested volumes completed.";
    }

    // Phase 4 (W12.4): throughput regression alert. When the current
    // successful run is much slower than the rolling median of recent
    // successful runs against the same repo, attach a warning so the
    // operator can investigate before it turns into the next failure
    // (NAS scrub, antivirus on the share, NIC offload, congested link).
    if (rc == 0 && report.bytesProcessed > 0 && report.durationSeconds >= 30) {
      try {
        const auto recent = Report::LoadReports(fs::path(run.repo), 30);
        std::vector<double> mbps;
        mbps.reserve(recent.size());
        for (const auto& r : recent) {
          if (r.operation != "backup" || r.result != "success") continue;
          if (r.bytesProcessed == 0 || r.durationSeconds < 30) continue;
          mbps.push_back((double)r.bytesProcessed / (1024.0 * 1024.0) / (double)r.durationSeconds);
        }
        if (mbps.size() >= 3) {
          std::sort(mbps.begin(), mbps.end());
          double p50 = mbps[mbps.size() / 2];
          double current = (double)report.bytesProcessed / (1024.0 * 1024.0) / (double)report.durationSeconds;
          if (p50 > 0.5 && current < p50 / 5.0) {
            char buf[256];
            snprintf(buf, sizeof(buf),
                     "Backup throughput regression: %.2f MB/s this run vs %.2f MB/s rolling P50 "
                     "of %zu prior runs. Check NAS load, antivirus on the share, NIC offload, "
                     "and link health.",
                     current, p50, mbps.size());
            std::string w = buf;
            Log::Warn("backup", w);
            report.warnings.push_back(std::move(w));
          }
        }
      } catch (...) {
        // Never let throughput analytics block report submission.
      }
    }

    Report::Submit(fs::path(run.repo), report);

    // Notify dashboard: backup finished
    {
      Report::ActivityEvent ae;
      ae.operation = "backup";
      ae.status = report.result;
      ae.machine = report.machine;
      ae.volume = report.volume;
      ae.planName = report.planName;
      ae.planType = report.planType;
      ae.bytesProcessed = report.bytesProcessed;
      ae.timestampUtc = report.finishedUtc;
      Report::PushActivity(fs::path(run.repo), ae);
    }
    Pause::CleanupPause();
    return rc;

  } catch (const std::exception& ex) {
    Pause::CleanupPause();
    std::string msg = ex.what();
    const bool cancelled = (msg == "Cancelled" || g_cancel.load());
    Log::Error("backup", std::string(cancelled ? "Backup cancelled" : "Backup failed: ") + msg);
    std::cerr << (cancelled ? "CANCELLED" : "ERROR") << ": " << msg << "\n";
    if (run.telemetryOutput) Machine::result_fail(true, msg.c_str());

    auto t1 = std::chrono::steady_clock::now();
    report.finishedUtc = narrow(iso_utc_now());
    report.durationSeconds = (uint64_t)std::chrono::duration_cast<std::chrono::seconds>(t1 - t0).count();
    report.result = cancelled ? "cancelled" : "failure";

    // Phase 1: enrich the report with an SMB-specific hint when the failure
    // was a session/handle-dead error. The bare "WriteFile failed: An
    // unexpected network error occurred." text in earlier reports gave
    // operators no clue which share dropped, how long the backup had been
    // running, or where to look on the NAS side.
    if (auto* smb = dynamic_cast<const SmbHandleDeadError*>(&ex)) {
      uint64_t mins = report.durationSeconds / 60;
      msg += "\nSMB session to the repo share dropped after " + std::to_string(mins) +
             " min of writes (win32 err=" + std::to_string(smb->winerr()) +
             "). Retries on the existing file handle could not recover. Check NAS-side "
             "SMB idle/session timeouts, antivirus on the share, NIC offload (try "
             "disabling RSC/LSO/Chimney), and SMB credential lifetime. To extend the "
             "retry window past the default 30 minutes, set BSAFE_IO_RETRY_MINUTES.";
    }
    report.errorMessage = msg;
    Report::Submit(fs::path(run.repo), report);

    // Notify dashboard: backup failed/cancelled
    {
      Report::ActivityEvent ae;
      ae.operation = "backup";
      ae.status = cancelled ? "cancelled" : "failure";
      ae.machine = report.machine;
      ae.volume = report.volume;
      ae.planName = report.planName;
      ae.planType = report.planType;
      ae.errorMessage = msg;
      ae.timestampUtc = report.finishedUtc;
      Report::PushActivity(fs::path(run.repo), ae);
    }
    return 2;
  }
}
