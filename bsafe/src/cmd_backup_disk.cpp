#include "cmd_backup_disk.h"

#include "backup_internal.h"
#include "bsafe_format.h"
#include "bsafe_preflight.h"
#include "bsafe_common.h"
#include "bsafe_crypto.h"
#include "bsafe_format.h"
#include "bsafe_log.h"
#include "bsafe_machine_inventory.h"
#include "bsafe_machine_output.h"
#include "bsafe_net.h"
#include "bsafe_recovery.h"
#include "bsafe_repo.h"
#include "cmd_gc.h"
#include "bsafe_rescue.h"
#include "disk_enum.h"
#include "ntfs_usedblocks.h"

#include <algorithm>
#include <fstream>
#include <iostream>
#include <regex>
#include <sstream>
#include <unordered_map>
#include <vector>

static std::wstring safe_name(std::wstring s) {
  return SanitizeFilenameComponent(std::move(s));
}

static std::wstring volume_display_name(const std::wstring& volumePath) {
  std::wstring path = volumePath;
  if (path.empty()) return L"";
  if (path.back() != L'\\') path += L'\\';
  DWORD required = 0;
  (void)GetVolumePathNamesForVolumeNameW(path.c_str(), nullptr, 0, &required);
  if (required > 0) {
    std::vector<wchar_t> buf((size_t)required + 1, 0);
    if (GetVolumePathNamesForVolumeNameW(path.c_str(), buf.data(), (DWORD)buf.size(), &required) && buf[0]) {
      std::wstring mount(buf.data());
      if (mount.size() >= 2 && mount[1] == L':') return mount.substr(0, 2);
      return mount;
    }
  }
  return volumePath;
}

static uint64_t get_disk_length_bytes(HANDLE hDisk) {
  GET_LENGTH_INFORMATION gli{};
  DWORD br = 0;
  if (!DeviceIoControl(hDisk, IOCTL_DISK_GET_LENGTH_INFO, nullptr, 0, &gli, sizeof(gli), &br, nullptr)) {
    DWORD e = GetLastError();
    throw std::runtime_error("IOCTL_DISK_GET_LENGTH_INFO failed: " + narrow(winerr(e)));
  }
  return (uint64_t)gli.Length.QuadPart;
}

static uint32_t read_abs(HANDLE h, uint64_t off, uint8_t* buf, uint32_t len) {
  LARGE_INTEGER li{};
  li.QuadPart = (LONGLONG)off;
  if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN)) {
    DWORD e = GetLastError();
    throw std::runtime_error("SetFilePointerEx failed: " + narrow(winerr(e)));
  }
  DWORD got = 0;
  if (!ReadFile(h, buf, len, &got, nullptr)) {
    DWORD e = GetLastError();
    throw std::runtime_error("ReadFile failed at offset " + std::to_string(off) + ": " + narrow(winerr(e)));
  }
  if (got == 0)
    throw std::runtime_error("ReadFile returned 0 bytes at offset " + std::to_string(off));
  return (uint32_t)got;
}

static fs::path backup_diskmeta_manifest(const fs::path& repoRoot,
                                        uint32_t diskIndex,
                                        const std::wstring& machine,
                                        const std::wstring& ts,
                                        uint32_t chunkKiB,
                                        uint32_t packMiB,
                                        bool useCompression,
                                        const std::array<uint8_t, 32>* encryptionKey,
                                        bool useRescue,
                                        RescueStats* rescueStats,
                                        bool telemetryOutput)
{
  const uint32_t chunkSize = chunkKiB * 1024u;
  const uint64_t packMaxBytes = (uint64_t)packMiB * 1024ull * 1024ull;

  RepoLock lock(repoRoot);
  PackStore store(repoRoot, packMaxBytes, useCompression, encryptionKey);
  store.SetLightweight(true);

  std::wstring diskPath = L"\\\\.\\PhysicalDrive" + std::to_wstring(diskIndex);
  UniqueHandle h(CreateFileW(diskPath.c_str(), GENERIC_READ,
    FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!h) {
    DWORD e = GetLastError();
    throw std::runtime_error("Open disk failed: " + narrow(diskPath) + " : " + narrow(winerr(e)));
  }

  uint64_t diskBytes = get_disk_length_bytes(h.get());
  const uint64_t metaSpan = 1024ull * 1024ull;

  fs::path manifestFileName = (machine + L"-disk" + std::to_wstring(diskIndex) + L"-meta-" + ts + L".bsm");
  fs::path finalManifestPath = RepoManifestsDir(repoRoot) / manifestFileName;
  AtomicManifest manifest(finalManifestPath, RepoManifestsTempDir(repoRoot), false, false);

  {
    std::ostringstream meta;
    meta << "{\"meta\":{\"ver\":4,"
         << "\"machine\":\"" << narrow(machine) << "\","
         << "\"volume\":\"" << "disk" << diskIndex << "-meta\","
         << "\"device\":\"" << narrow(diskPath) << "\","
         << "\"fs\":\"RAW\","
         << "\"mode\":\"disk_meta\","
         << "\"chunk\":" << chunkSize << ","
         << "\"size\":" << diskBytes << ","
         << "\"pack_mib\":" << packMiB << ","
         << "\"ts\":\"" << narrow(ts) << "\"}}\n";
    manifest.write_line(meta.str());
  }
  std::string machineInfo = BuildMachineInfoJsonLine();
  if (!machineInfo.empty()) manifest.write_line(machineInfo);

  std::vector<uint8_t> buf(chunkSize);

  auto backup_range = [&](uint64_t baseOff, uint64_t length) {
    uint64_t off = baseOff;
    if (baseOff > UINT64_MAX - length) throw std::runtime_error("Backup range overflow");
    uint64_t end = baseOff + length;
    while (off < end) {
      if (g_cancel.load()) throw std::runtime_error("Cancelled");
      uint32_t toRead = chunkSize;
      uint64_t remain = end - off;
      if (remain < toRead) toRead = (uint32_t)remain;

      uint32_t actualRead;
      if (useRescue) {
        read_with_rescue(h.get(), off, buf.data(), toRead, true, rescueStats);
        actualRead = toRead;
      } else {
        actualRead = read_abs(h.get(), off, buf.data(), toRead);
      }

      auto sha = sha256_bytes(buf.data(), actualRead);
      bool storedNew = false;
      store.Put(sha, buf.data(), actualRead, &storedNew);

      std::string hex = hex_encode(sha.data(), sha.size());
      std::ostringstream line;
      line << "{\"off\":" << off << ",\"len\":" << actualRead << ",\"sha\":\"" << hex << "\"}\n";
      manifest.write_line(line.str());

      off += actualRead;
      if (telemetryOutput && length > 0)
        Machine::progress(telemetryOutput, off - baseOff, length);
    }
  };

  if (telemetryOutput) Machine::phase(telemetryOutput, "disk_meta_read", 0, 0);
  backup_range(0, (diskBytes < metaSpan ? diskBytes : metaSpan));
  if (diskBytes > metaSpan) {
    uint64_t tailStart = (diskBytes > metaSpan) ? (diskBytes - metaSpan) : 0;
    backup_range(tailStart, metaSpan);
  }

  // Audit W5.1 / W11.1: Flush pack/index BEFORE committing the manifest so
  // the committed manifest can never reference pack bytes that are still
  // buffered in the OS cache (lightweight PackStore otherwise only flushes
  // in its destructor, which runs after manifest.commit()). The
  // commit(&store) overload bakes this ordering in by construction.
  manifest.commit(&store);
  NoteCommittedManifestForGc(repoRoot, finalManifestPath);
  return manifestFileName;
}

static fs::path backup_partition_manifest(const fs::path& repoRoot,
                                         uint32_t diskIndex,
                                         const PartitionInfo& part,
                                         const std::wstring& machine,
                                         const std::wstring& ts,
                                         uint32_t chunkKiB,
                                         uint32_t packMiB,
                                         bool useCompression,
                                         const std::array<uint8_t, 32>* encryptionKey,
                                         bool useRescue,
                                         RescueStats* rescueStats,
                                         bool telemetryOutput)
{
  CheckRepoFreeSpace(repoRoot, part.length, telemetryOutput);

  const uint32_t chunkSize = chunkKiB * 1024u;
  const uint64_t packMaxBytes = (uint64_t)packMiB * 1024ull * 1024ull;

  RepoLock lock(repoRoot);
  PackStore store(repoRoot, packMaxBytes, useCompression, encryptionKey);
  store.SetLightweight(true);

  std::wstring diskPath = L"\\\\.\\PhysicalDrive" + std::to_wstring(diskIndex);
  UniqueHandle h(CreateFileW(diskPath.c_str(), GENERIC_READ,
    FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!h) {
    DWORD e = GetLastError();
    throw std::runtime_error("Open disk failed: " + narrow(diskPath) + " : " + narrow(winerr(e)));
  }

  std::wstring label = L"disk" + std::to_wstring(diskIndex) + L"-part" + std::to_wstring(part.number);
  fs::path manifestFileName = (machine + L"-" + label + L"-" + ts + L".bsm");
  fs::path finalManifestPath = RepoManifestsDir(repoRoot) / manifestFileName;
  AtomicManifest manifest(finalManifestPath, RepoManifestsTempDir(repoRoot), false, false);

  {
    std::ostringstream meta;
    meta << "{\"meta\":{\"ver\":4,"
         << "\"machine\":\"" << narrow(machine) << "\","
         << "\"volume\":\"" << narrow(label) << "\","
         << "\"device\":\"" << narrow(diskPath) << "\","
         << "\"fs\":\"RAW\","
         << "\"mode\":\"raw_partition\","
         << "\"chunk\":" << chunkSize << ","
         << "\"size\":" << (unsigned long long)part.length << ","
         << "\"disk_off\":" << (unsigned long long)part.startOffset << ","
         << "\"pack_mib\":" << packMiB << ","
         << "\"ts\":\"" << narrow(ts) << "\"}}\n";
    manifest.write_line(meta.str());
  }
  std::string machineInfo = BuildMachineInfoJsonLine();
  if (!machineInfo.empty()) manifest.write_line(machineInfo);

  std::vector<uint8_t> buf(chunkSize);
  uint64_t rel = 0;
  uint64_t remaining = part.length;

  if (telemetryOutput) Machine::phase(telemetryOutput, "disk_raw", 0, 0);

  while (remaining > 0) {
    if (g_cancel.load()) throw std::runtime_error("Cancelled");
    uint32_t toRead = chunkSize;
    if (remaining < toRead) toRead = (uint32_t)remaining;

    uint32_t actualRead;
    if (useRescue) {
      read_with_rescue(h.get(), part.startOffset + rel, buf.data(), toRead, true, rescueStats);
      actualRead = toRead;
    } else {
      actualRead = read_abs(h.get(), part.startOffset + rel, buf.data(), toRead);
    }

    auto sha = sha256_bytes(buf.data(), actualRead);
    bool storedNew = false;
    store.Put(sha, buf.data(), actualRead, &storedNew);

    std::string hex = hex_encode(sha.data(), sha.size());
    std::ostringstream line;
    line << "{\"off\":" << (unsigned long long)rel << ",\"len\":" << actualRead << ",\"sha\":\"" << hex << "\"}\n";
    manifest.write_line(line.str());

    rel += actualRead;
    remaining -= actualRead;
    if (telemetryOutput && part.length > 0) Machine::progress(telemetryOutput, rel, part.length);
  }

  // Audit W5.1 / W11.1: see backup_diskmeta_manifest for rationale.
  manifest.commit(&store);
  NoteCommittedManifestForGc(repoRoot, finalManifestPath);
  return manifestFileName;
}

// Back up a raw extent (e.g. a volume's disk extent) without VSS. Used for --raw disk backup.
static fs::path backup_volume_raw_manifest(const fs::path& repoRoot,
                                            uint32_t diskIndex,
                                            uint64_t startOffset,
                                            uint64_t length,
                                            const std::wstring& label,
                                            const std::wstring& machine,
                                            const std::wstring& ts,
                                            uint32_t chunkKiB,
                                            uint32_t packMiB,
                                            bool useCompression,
                                            const std::array<uint8_t, 32>* encryptionKey,
                                            bool useRescue,
                                            RescueStats* rescueStats,
                                            bool telemetryOutput)
{
  CheckRepoFreeSpace(repoRoot, length, telemetryOutput);

  const uint32_t chunkSize = chunkKiB * 1024u;
  const uint64_t packMaxBytes = (uint64_t)packMiB * 1024ull * 1024ull;

  RepoLock lock(repoRoot);
  PackStore store(repoRoot, packMaxBytes, useCompression, encryptionKey);
  store.SetLightweight(true);

  std::wstring diskPath = L"\\\\.\\PhysicalDrive" + std::to_wstring(diskIndex);
  UniqueHandle h(CreateFileW(diskPath.c_str(), GENERIC_READ,
    FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!h) {
    DWORD e = GetLastError();
    throw std::runtime_error("Open disk failed: " + narrow(diskPath) + " : " + narrow(winerr(e)));
  }

  fs::path manifestFileName = (machine + L"-" + label + L"-" + ts + L".bsm");
  fs::path finalManifestPath = RepoManifestsDir(repoRoot) / manifestFileName;
  AtomicManifest manifest(finalManifestPath, RepoManifestsTempDir(repoRoot), false, false);

  if (telemetryOutput) Machine::phase(telemetryOutput, "disk_raw_volume", 0, 0);

  {
    std::ostringstream meta;
    meta << "{\"meta\":{\"ver\":4,"
         << "\"machine\":\"" << narrow(machine) << "\","
         << "\"volume\":\"" << narrow(label) << "\","
         << "\"device\":\"" << narrow(diskPath) << "\","
         << "\"fs\":\"RAW\","
         << "\"mode\":\"raw_volume\","
         << "\"chunk\":" << chunkSize << ","
         << "\"size\":" << (unsigned long long)length << ","
         << "\"disk_off\":" << (unsigned long long)startOffset << ","
         << "\"pack_mib\":" << packMiB << ","
         << "\"ts\":\"" << narrow(ts) << "\"}}\n";
    manifest.write_line(meta.str());
  }
  std::string machineInfo = BuildMachineInfoJsonLine();
  if (!machineInfo.empty()) manifest.write_line(machineInfo);

  std::vector<uint8_t> buf(chunkSize);

  // Audit W5.5: For sparse-aware sources (sparse VHDX-backed snapshots, etc.)
  // try to query allocated ranges first so we can skip large holes instead of
  // reading them as zeros. If the FSCTL is unsupported (typical for a
  // \\.\PhysicalDriveN handle on a normal NTFS-formatted disk), we fall back
  // to a single covering range. The dedup pipeline already collapses repeated
  // all-zero chunks, so the fallback is correct, just less efficient.
  std::vector<AllocatedRange> ranges;
  bool sparseAware = QueryAllocatedRangesOnHandle(h.get(), startOffset, length, ranges);
  if (!sparseAware || ranges.empty()) {
    ranges.clear();
    ranges.push_back({startOffset, length});
    if (sparseAware) {
      Log::Info("backup", "Raw volume backup: handle reports zero allocated ranges; backing up linear range as a safety fallback.");
    }
  } else {
    uint64_t allocated = 0;
    for (const auto& r : ranges) allocated += r.length;
    Log::Info("backup", "Raw volume backup: FSCTL_QUERY_ALLOCATED_RANGES reports " +
              std::to_string(ranges.size()) + " allocated ranges, " +
              std::to_string(allocated) + "/" + std::to_string(length) + " bytes; sparse holes will be skipped.");
  }

  uint64_t doneBytes = 0;
  for (const auto& rng : ranges) {
    if (rng.offset < startOffset || rng.offset + rng.length > startOffset + length) {
      throw std::runtime_error("FSCTL_QUERY_ALLOCATED_RANGES returned out-of-bounds range");
    }
    uint64_t rngRel = rng.offset - startOffset;  // offset *within* the manifest stream
    uint64_t rngRemain = rng.length;
    uint64_t cur = rng.offset;

    while (rngRemain > 0) {
      if (g_cancel.load()) throw std::runtime_error("Cancelled");
      uint32_t toRead = chunkSize;
      if (rngRemain < toRead) toRead = (uint32_t)rngRemain;

      uint32_t actualRead;
      if (useRescue) {
        read_with_rescue(h.get(), cur, buf.data(), toRead, true, rescueStats);
        actualRead = toRead;
      } else {
        actualRead = read_abs(h.get(), cur, buf.data(), toRead);
      }

      auto sha = sha256_bytes(buf.data(), actualRead);
      bool storedNew = false;
      store.Put(sha, buf.data(), actualRead, &storedNew);

      std::string hex = hex_encode(sha.data(), sha.size());
      std::ostringstream line;
      line << "{\"off\":" << (unsigned long long)rngRel << ",\"len\":" << actualRead << ",\"sha\":\"" << hex << "\"}\n";
      manifest.write_line(line.str());

      rngRel += actualRead;
      cur += actualRead;
      rngRemain -= actualRead;
      doneBytes += actualRead;
      if (telemetryOutput && length > 0) Machine::progress(telemetryOutput, doneBytes, length);
    }
  }

  // Audit W5.1 / W11.1: see backup_diskmeta_manifest for rationale.
  manifest.commit(&store);
  NoteCommittedManifestForGc(repoRoot, finalManifestPath);
  return manifestFileName;
}

static bool extent_covers_partition(uint64_t vStart, uint64_t vLen, const PartitionInfo& p) {
  uint64_t vEnd = vStart + vLen;
  uint64_t pEnd = p.startOffset + p.length;
  if (vEnd <= p.startOffset || pEnd <= vStart) return false;
  uint64_t ovStart = (vStart > p.startOffset) ? vStart : p.startOffset;
  uint64_t ovEnd = (vEnd < pEnd) ? vEnd : pEnd;
  uint64_t ov = (ovEnd > ovStart) ? (ovEnd - ovStart) : 0;
  return (p.length > 0) && (ov * 10 >= p.length * 9);
}

static std::string extent_key(uint64_t start, uint64_t len) {
  return std::to_string(start) + ":" + std::to_string(len);
}

static std::wstring windows_os_drive_letter() {
  wchar_t wd[MAX_PATH] = {};
  DWORD n = GetWindowsDirectoryW(wd, (UINT)std::size(wd));
  if (n < 2) return L"";
  std::wstring out(wd);
  if (out.size() >= 2 && out[1] == L':') return out.substr(0, 2);
  return L"";
}

static std::string role_for_extent(uint64_t start, uint64_t len, const DiskLayout& layout) {
  for (const auto& p : layout.parts) {
    if (extent_covers_partition(start, len, p)) {
      return PartitionGptRoleEnglish(p);
    }
  }
  return {};
}

static bool is_static_incremental_role(const std::string& role) {
  return role == "ESP" || role == "MSR" || role == "Recovery";
}

// Quick change detector for static partitions: SHA-256 of first 256 KiB + last 256 KiB + length (LE).
static constexpr uint64_t kExtentFpSlice = 256ull * 1024ull;

static std::string extent_content_fingerprint(HANDLE hDisk, uint64_t startOff, uint64_t length) {
  if (!hDisk || hDisk == INVALID_HANDLE_VALUE || length == 0) return {};
  try {
    uint64_t headLen = (length < kExtentFpSlice) ? length : kExtentFpSlice;
    std::vector<uint8_t> buf;
    buf.resize((size_t)headLen);
    read_abs(hDisk, startOff, buf.data(), (uint32_t)headLen);
    if (length > headLen) {
      uint64_t tailLen = std::min(kExtentFpSlice, length - headLen);
      uint64_t tailOff = startOff + length - tailLen;
      size_t o = buf.size();
      buf.resize(o + (size_t)tailLen);
      read_abs(hDisk, tailOff, buf.data() + o, (uint32_t)tailLen);
    }
    for (int i = 0; i < 8; ++i) buf.push_back((uint8_t)((length >> (8 * i)) & 0xff));
    auto sha = sha256_bytes(buf.data(), buf.size());
    return hex_encode(sha.data(), sha.size());
  } catch (...) {
    return {};
  }
}

struct PreviousExtentEntry {
  std::string manifest;
  std::string role;
  std::string fingerprint;
};

static bool try_reuse_static_incremental(const Args& args,
                                        const std::string& role,
                                        uint64_t start,
                                        uint64_t len,
                                        HANDLE hDisk,
                                        const fs::path& repoRoot,
                                        const std::unordered_map<std::string, PreviousExtentEntry>& prev,
                                        fs::path& outManifest,
                                        std::string& outFingerprint,
                                        bool quiet) {
  outFingerprint.clear();
  if (args.fullBackup || !is_static_incremental_role(role)) return false;
  auto pit = prev.find(extent_key(start, len));
  if (pit == prev.end() || pit->second.fingerprint.empty()) return false;
  if (!hDisk || hDisk == INVALID_HANDLE_VALUE) return false;
  std::string cur = extent_content_fingerprint(hDisk, start, len);
  if (cur.empty() || cur != pit->second.fingerprint) return false;
  fs::path prevSafe = fs::path(pit->second.manifest).filename();
  if (prevSafe.empty() || prevSafe.extension() != L".bsm") return false;
  std::error_code ecPrev;
  fs::path prevManifestPath = RepoManifestsDir(repoRoot) / prevSafe;
  if (!fs::exists(prevManifestPath, ecPrev)) return false;
  outManifest = prevSafe;
  outFingerprint = pit->second.fingerprint;
  if (!quiet) {
    std::cout << "[BSAFE] Reusing previous manifest for " << role << " partition (content unchanged): " << narrow(prevSafe.wstring()) << "\n";
  }
  return true;
}

static std::unordered_map<std::string, PreviousExtentEntry> load_previous_disk_extent_map(
  const fs::path& repoRoot, const std::wstring& machine, uint32_t disk, const std::wstring& currentTs)
{
  std::unordered_map<std::string, PreviousExtentEntry> out;
  fs::path disksDir = RepoDisksDir(repoRoot);
  std::error_code ec;
  if (!fs::exists(disksDir, ec)) return out;

  const std::wstring prefix = machine + L"-disk" + std::to_wstring(disk) + L"-";
  fs::path latestPrev;
  std::wstring latestTs;
  for (const auto& de : fs::directory_iterator(disksDir, ec)) {
    if (ec || !de.is_regular_file()) continue;
    fs::path p = de.path();
    if (p.extension() != L".bdm") continue;
    std::wstring fn = p.filename().wstring();
    if (fn.size() <= prefix.size() + 4) continue;
    if (fn.rfind(prefix, 0) != 0) continue;
    std::wstring ts = fn.substr(prefix.size(), fn.size() - prefix.size() - 4);
    if (ts.empty() || ts >= currentTs) continue;
    if (latestTs.empty() || ts > latestTs) {
      latestTs = ts;
      latestPrev = p;
    }
  }
  if (latestPrev.empty()) return out;

  std::ifstream f(latestPrev, std::ios::binary);
  std::string txt((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  std::regex entryRg(
    "\"start\"\\s*:\\s*([0-9]+)\\s*,\\s*"
    "\"length\"\\s*:\\s*([0-9]+)\\s*,\\s*"
    "(?:\"partition_role\"\\s*:\\s*\"([^\"]*)\"\\s*,\\s*)?"
    "(?:\"extent_fingerprint\"\\s*:\\s*\"([^\"]*)\"\\s*,\\s*)?"
    "\"manifest\"\\s*:\\s*\"([^\"]*)\"");
  auto it = std::sregex_iterator(txt.begin(), txt.end(), entryRg);
  auto end = std::sregex_iterator();
  for (; it != end; ++it) {
    uint64_t start = 0;
    uint64_t len = 0;
    try {
      start = std::stoull((*it)[1].str());
      len = std::stoull((*it)[2].str());
    } catch (...) {
      continue;
    }
    PreviousExtentEntry pe;
    pe.role = (*it)[3].str();
    pe.fingerprint = (*it)[4].str();
    pe.manifest = (*it)[5].str();
    out[extent_key(start, len)] = std::move(pe);
  }
  return out;
}

int cmd_backup_disk(const Args& args) {
  ConnectIfRequested(args);
  InstallConsoleCancelHandler();

  if (!args.hasDisk) throw std::runtime_error("backup disk requires --disk");
  if (args.repo.empty()) throw std::runtime_error(kRepoRequiredMsg);

  fs::path repoRoot(args.repo);
  ensure_dir(repoRoot);

  // Disk backups must honor encryption at rest just like volume backups.
  // If the repo is already encrypted, require --password and encrypt all disk/partition manifests too.
  // Audit W5.4: refuse to create a new plaintext disk-backup repo only when the operator made NO
  // encryption choice at all. Explicit --no-encrypt (args.cpp now sets allowPlaintextRepo) and
  // saved plans with encrypt=false (cmd_backup re-propagates allowPlaintextRepo) are honored
  // without an additional confirmation flag.
  if (!args.encrypt && !IsRepoEncrypted(repoRoot) && !args.allowPlaintextRepo && IsNewRepo(repoRoot)) {
    throw std::runtime_error(
        "Refusing to create a new plaintext repo. From v1.1, BSAFE creates encrypted repos "
        "by default so customer disk images are protected at rest on the destination. To "
        "proceed, either: (a) pass --encrypt --password env:VAR (or file:path/stdin), "
        "(b) pass --no-encrypt to explicitly choose plaintext, or "
        "(c) pass --allow-plaintext to acknowledge that you really do want plaintext storage.");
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
      if (!args.telemetryOutput) std::cerr << kPasswordCliWarn << "\n";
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
    // See cmd_backup.cpp: bridge the resolved (possibly Credential Manager)
    // password to the encrypted-database key path so disk-image backups that
    // rely on a stored password can commit the <latest>/disk manifest pointer
    // in bsafe.bse instead of failing at the end.
    Recovery::SetRepoPasswordSourceForBst(passwordSource);
    Log::Info("backup", "Chunk payloads will be stored encrypted.");
  }

  // Preflight before any raw disk access.
  {
    if (args.telemetryOutput) Machine::phase(true, "preflight", 0, 0);
    Preflight::CoexistMode mode = Preflight::ParseCoexistMode(args.coexist);
    Log::Info("backup", std::string("Preflight coexist mode: ") + Preflight::CoexistModeName(mode));
    Preflight::Report pf = Preflight::RunQuick(args, L"", true, args.diskIndex);
    Preflight::EmitMachineKeys(pf, args.telemetryOutput);
    if (!args.telemetryOutput) {
      std::cout << "[BSAFE] Preflight: safe=" << (pf.safeForBackup ? "YES" : "NO")
                << " risk=" << pf.risk << " coexist=" << args.coexist << "\n";
    }
    for (const auto& w : pf.warnings) {
      Log::Warn("preflight", w);
      if (!args.telemetryOutput) std::cout << "WARNING: " << w << "\n";
    }
    for (const auto& f : pf.fatals) {
      Log::Error("preflight", f);
      if (!args.telemetryOutput) std::cout << "ERROR: " << f << "\n";
    }
    Preflight::EnforceOrThrow(pf, mode);
  }

  const uint32_t disk = args.diskIndex;
  DiskLayout layout = ReadDiskLayout(disk);
  auto vols = EnumerateVolumesOnDisk(disk);

  // Pre-count volumes that will actually be backed up.
  struct VolInfo { std::wstring path; uint64_t start; uint64_t len; std::wstring displayName; };
  std::vector<VolInfo> validVols;
  for (const auto& v : vols) {
    uint64_t s = 0, l = 0;
    if (!GetVolumeDiskExtent(v, disk, s, l)) continue;
    validVols.push_back({v, s, l, volume_display_name(v)});
  }
  int volCount = (int)validVols.size();

  if (args.telemetryOutput) {
    std::cout << "DISK_INFO\t" << volCount << "\n";
    std::cout.flush();
  } else {
    std::cout << "[BSAFE] Disk backup: " << volCount << " volume(s) on PhysicalDrive" << disk << "\n";
  }

  std::wstring ts = iso_utc_now();
  std::wstring machine = get_machine_name();
  std::wstring osDrive = windows_os_drive_letter();
  auto previousExtentMap = load_previous_disk_extent_map(repoRoot, machine, disk, ts);

  if (args.telemetryOutput) Machine::phase(true, "disk_meta", 0, 0);
  if (!args.telemetryOutput)
    std::cout << "[BSAFE] Backing up disk metadata (MBR/GPT)...\n";

  RescueStats diskRescueStats{};
  fs::path diskMetaManifest = backup_diskmeta_manifest(repoRoot, disk, machine, ts, args.chunkKiB, args.packMiB, !args.noCompress, encryptionKeyPtr, args.rescueBackup, &diskRescueStats,
                                                       args.telemetryOutput);

  fs::path disksDir = RepoDisksDir(repoRoot);
  ensure_dir(disksDir);

  fs::path diskManifest = disksDir / (machine + L"-disk" + std::to_wstring(disk) + L"-" + ts + L".bdm");
  fs::path diskManifestTmp = disksDir / (machine + L"-disk" + std::to_wstring(disk) + L"-" + ts + L".bdm.tmp");
  std::ofstream dm(diskManifestTmp, std::ios::binary | std::ios::trunc);
  if (!dm) throw std::runtime_error("Failed to open disk manifest for write: " + narrow(diskManifestTmp.wstring()));

  dm << "{\n";
  dm << "  \"ver\": 2,\n";
  dm << "  \"machine\": \"" << narrow(machine) << "\",\n";
  dm << "  \"ts\": \"" << narrow(ts) << "\",\n";
  dm << "  \"disk_index\": " << disk << ",\n";
  dm << "  \"is_gpt\": " << (layout.isGpt ? "true" : "false") << ",\n";
  dm << "  \"sector_size\": " << layout.sectorSize << ",\n";
  dm << "  \"diskmeta_manifest\": \"" << narrow(diskMetaManifest.wstring()) << "\",\n";
  dm << "  \"volumes\": [\n";

  std::wstring diskPathForFp = L"\\\\.\\PhysicalDrive" + std::to_wstring(disk);
  UniqueHandle hDiskFp(CreateFileW(diskPathForFp.c_str(), GENERIC_READ,
    FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  HANDLE hDiskForFp = (hDiskFp && hDiskFp.get() != INVALID_HANDLE_VALUE) ? hDiskFp.get() : nullptr;

  bool first = true;
  struct Covered { uint64_t start; uint64_t len; };
  std::vector<Covered> covered;
  int volIndex = 0;

  for (const auto& vi : validVols) {
    if (g_cancel.load()) throw std::runtime_error("Cancelled");
    const auto& v = vi.path;
    uint64_t start = vi.start, len = vi.len;
    covered.push_back({start, len});
    volIndex++;

    std::string volLabel = narrow(vi.displayName);
    if (args.telemetryOutput) {
      std::cout << "DISK_VOL\t" << volIndex << "\t" << volCount << "\t" << volLabel << "\n";
      std::cout.flush();
    } else {
      std::cout << "[BSAFE] Volume " << volIndex << "/" << volCount << ": " << volLabel << "\n";
    }

    std::wstring fsW;
    uint64_t total = 0;
    std::string fsName = "UNKNOWN";
    if (GetVolumeInfo(v, fsW, total)) fsName = narrow(fsW);
    std::string partitionRole = role_for_extent(start, len, layout);
    if (!osDrive.empty()) {
      std::wstring volDisp = vi.displayName;
      if (volDisp.size() >= 2 && volDisp[1] == L':' && _wcsicmp(volDisp.substr(0, 2).c_str(), osDrive.c_str()) == 0) {
        partitionRole = "OS";
      }
    }

    std::wstring label = safe_name(v);

    fs::path volManifest;
    std::string extentFp;
    bool reusedPrevious = try_reuse_static_incremental(args, partitionRole, start, len, hDiskForFp, repoRoot, previousExtentMap, volManifest, extentFp, args.telemetryOutput);
    if (!reusedPrevious) {
      if (args.rawDiskBackup) {
        volManifest = backup_volume_raw_manifest(repoRoot, disk, start, len, label, machine, ts, args.chunkKiB, args.packMiB, !args.noCompress, encryptionKeyPtr, args.rescueBackup, &diskRescueStats,
                                                 args.telemetryOutput);
      } else {
        // Audit C3 follow-up: whole-disk backup is the orchestrator;
        // it loops over volumes and partitions and emits exactly one
        // terminal RESULT line at the outer cmd_backup level. Per
        // volume we publish a VOLUME_RESULT marker so operators can
        // still see progress in the raw stream without breaking the
        // documented "RESULT is the final line" invariant.
        int rc = backup_one_volume_internal(args, v, label, &ts, &machine, false, &volManifest, nullptr,
                                            /*suppressFinalResultLine=*/true);
        if (rc != 0) throw std::runtime_error("Volume backup failed for " + narrow(v));
      }
      if (is_static_incremental_role(partitionRole) && hDiskForFp)
        extentFp = extent_content_fingerprint(hDiskForFp, start, len);
    }

    if (!first) dm << ",\n";
    first = false;

    dm << "    {\n";
    dm << "      \"volume\": \"" << narrow(v) << "\",\n";
    dm << "      \"fs\": \"" << fsName << "\",\n";
    dm << "      \"start\": " << (unsigned long long)start << ",\n";
    dm << "      \"length\": " << (unsigned long long)len << ",\n";
    dm << "      \"partition_role\": \"" << partitionRole << "\",\n";
    if (!extentFp.empty())
      dm << "      \"extent_fingerprint\": \"" << extentFp << "\",\n";
    dm << "      \"manifest\": \"" << narrow(volManifest.wstring()) << "\"\n";
    dm << "    }";
  }

  for (const auto& p : layout.parts) {
    if (g_cancel.load()) throw std::runtime_error("Cancelled");
    if (p.length == 0) continue;

    bool isCovered = false;
    for (const auto& ex : covered) {
      if (extent_covers_partition(ex.start, ex.len, p)) { isCovered = true; break; }
    }
    if (isCovered) continue;

    std::string partitionRole = PartitionGptRoleEnglish(p);
    fs::path pm;
    std::string extentFp;
    bool reusedPrevious = try_reuse_static_incremental(args, partitionRole, p.startOffset, p.length, hDiskForFp, repoRoot, previousExtentMap, pm, extentFp, args.telemetryOutput);
    if (!reusedPrevious) {
      pm = backup_partition_manifest(repoRoot, disk, p, machine, ts, args.chunkKiB, args.packMiB, !args.noCompress, encryptionKeyPtr, args.rescueBackup, &diskRescueStats,
                                     args.telemetryOutput);
      if (is_static_incremental_role(partitionRole) && hDiskForFp)
        extentFp = extent_content_fingerprint(hDiskForFp, p.startOffset, p.length);
    }

    if (!first) dm << ",\n";
    first = false;

    std::wstring label = L"disk" + std::to_wstring(disk) + L"-part" + std::to_wstring(p.number);

    dm << "    {\n";
    dm << "      \"volume\": \"" << narrow(label) << "\",\n";
    dm << "      \"fs\": \"RAW\",\n";
    dm << "      \"start\": " << (unsigned long long)p.startOffset << ",\n";
    dm << "      \"length\": " << (unsigned long long)p.length << ",\n";
    dm << "      \"partition_role\": \"" << partitionRole << "\",\n";
    if (!extentFp.empty())
      dm << "      \"extent_fingerprint\": \"" << extentFp << "\",\n";
    dm << "      \"manifest\": \"" << narrow(pm.wstring()) << "\"\n";
    dm << "    }";
  }

  dm << "\n  ]\n";
  dm << "}\n";
  dm.flush();
  dm.close();

  if (!MoveFileExW(diskManifestTmp.c_str(), diskManifest.c_str(),
                   MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    DWORD e = GetLastError();
    throw std::runtime_error("Failed to commit disk manifest: " + narrow(winerr(e)));
  }

  if (args.rescueBackup && diskRescueStats.badBytes > 0) {
    report_rescue_stats(diskRescueStats, args.telemetryOutput);
    write_rescue_ranges_file(repoRoot, diskManifest.filename(), diskRescueStats, args.telemetryOutput);
  }

  std::wcout << L"Disk manifest: " << diskManifest.wstring() << L"\n";

  return 0;
}
