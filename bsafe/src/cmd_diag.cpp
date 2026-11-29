#include "cmd_diag.h"

#include "bsafe_common.h"
#include "bsafe_log.h"
#include "bsafe_machine_output.h"
#include "bsafe_net.h"
#include "bsafe_vss.h"
#include "backup_state.h"
#include "bsafe_format.h"
#include "bsafe_preflight.h"
#include "engine_restore.h"
#include "repo_cleanup.h"
#include "bsafe_recovery.h"
#include "bsafe_repo.h"
#include "bsafe_crypto.h"
#include "bsafe_settings.h"
#include "engine_verify.h"
#include "image_writer.h"
#include "bsafe_manifest_chain.h"

#include <iostream>
#include <fstream>
#include <cstring>
#include <set>
#include <vector>

static int diag_vss(const Args& args) {
  // Default to C: if not provided
  std::wstring vol = args.volume.empty() ? L"C:" : args.volume;
  std::wstring volumeRoot = vol + L"\\";
  const bool mo = args.telemetryOutput;

  if (!mo) {
    std::cout << "DIAG VSS\n";
    std::cout << "volume\t" << narrow(vol) << "\n";
  } else {
    Machine::key(true, "DIAG", "vss");
    Machine::key(true, "VOLUME", narrow(vol));
  }

  // Pre-flight: check service state, privileges, writer availability
  VssDiagInfo info = GatherVssDiagInfo();
  if (!mo) {
    std::cout << "elevated\t" << (info.elevated ? "yes" : "no") << "\n";
    std::cout << "scm_accessible\t" << (info.scmAccessible ? "yes" : "no") << "\n";
    std::cout << "service_found\t" << (info.serviceFound ? "yes" : "no") << "\n";
    if (info.serviceFound) {
      std::cout << "service_name\t" << info.serviceName << "\n";
      std::cout << "service_state\t" << info.serviceState << "\n";
    }
    std::cout << "writer_count\t" << info.writerCount << "\n";
    if (info.writerFailCount > 0) {
      std::cout << "writer_failures\t" << info.writerFailCount << "\n";
      std::cout << info.writerReport;
    }
    if (!info.elevated) {
      std::cout << "warning\tNot running elevated. VSS snapshot creation requires Administrator privileges.\n";
    }
    if (info.serviceFound && info.serviceState != "RUNNING") {
      std::cout << "warning\tVSS service is " << info.serviceState << ". It should be RUNNING or set to Manual (auto-start on demand).\n";
    }
  } else {
    Machine::key(true, "ELEVATED", info.elevated ? "1" : "0");
    Machine::key(true, "SCM_ACCESSIBLE", info.scmAccessible ? "1" : "0");
    Machine::key(true, "SERVICE_FOUND", info.serviceFound ? "1" : "0");
    if (info.serviceFound) {
      Machine::key(true, "SERVICE_NAME", info.serviceName);
      Machine::key(true, "SERVICE_STATE", info.serviceState);
    }
    Machine::key(true, "WRITER_COUNT", (uint64_t)info.writerCount);
    Machine::key(true, "WRITER_FAIL_COUNT", (uint64_t)info.writerFailCount);
  }

  // End to end test using the same codepath as backup (uses Warn so writer issues are reported).
  if (!mo) std::cout << "action\tcreate_and_delete_snapshot\n";
  VssSnapshot snap(volumeRoot, VssWriterPolicy::Warn, 1, args.vssTimeoutSec, GUID_NULL, false);
  std::wstring dev = snap.SnapshotDevice();

  if (!mo) {
    std::cout << "snapshot_device\t" << narrow(dev) << "\n";
    std::cout << "snapshot_set_id\t" << narrow(snap.SnapshotSetId()) << "\n";
    std::cout << "snapshot_id\t" << narrow(snap.SnapshotId()) << "\n";
    std::cout << "result\tOK\n";
  } else {
    Machine::key(true, "SNAPSHOT_DEVICE", narrow(dev));
    Machine::key(true, "SNAPSHOT_SET_ID", narrow(snap.SnapshotSetId()));
    Machine::key(true, "SNAPSHOT_ID", narrow(snap.SnapshotId()));
    Machine::result_ok(true);
  }

  // Destructor deletes snapshot unless KeepSnapshotOnDestruct was set, which we do not set here.
  return 0;
}

static int diag_selftest(const Args& args) {
  // Lightweight local self-test: no VSS, no admin required.
  const bool mo = args.telemetryOutput;
  if (!mo) std::cout << "DIAG SELFTEST\n";
  else Machine::key(true, "DIAG", "selftest");

  fs::path root = fs::temp_directory_path() / (L"bsafe_selftest_" + std::to_wstring(GetCurrentProcessId()));
  std::error_code ec;
  fs::remove_all(root, ec);
  ensure_dir(root);

  auto cleanup_guard = [&]() {
    std::error_code ec2;
    fs::remove_all(root, ec2);
  };

  try {
    // 1) ManifestUsedBytes on a tiny manifest
    fs::path man = root / "t.bsm";
    {
      std::ofstream f(man, std::ios::binary | std::ios::trunc);
      if (!f) throw std::runtime_error("selftest: open manifest failed");
      f << "{\"meta\":{\"ver\":3,\"machine\":\"T\",\"volume\":\"C:\",\"device\":\"X\",\"fs\":\"NTFS\",\"mode\":\"t\",\"chunk\":4096,\"size\":16384,\"pack_mib\":2048,\"ts\":\"0\"}}\n";
      f << "{\"off\":0,\"len\":4096,\"sha\":\"0000000000000000000000000000000000000000000000000000000000000000\"}\n";
      f << "{\"off\":8192,\"len\":1024,\"sha\":\"1111111111111111111111111111111111111111111111111111111111111111\"}\n";
      f.flush();
    }
    uint64_t used = Engine::ManifestUsedBytes(man);
    if (used != 8192ull + 1024ull) throw std::runtime_error("selftest: ManifestUsedBytes mismatch");

    // 2) BackupState Save/Load roundtrip
    fs::path stp = root / "s.bsm.state";
    BackupState st{};
    st.extentIndex = 7;
    st.extentOffset = 12345;
    st.snapshotDevice = L"\\\\?\\GLOBALROOT\\Device\\HarddiskVolumeShadowCopy999";
    st.snapshotSetId = L"{00000000-0000-0000-0000-000000000000}";
    st.snapshotId = L"{11111111-1111-1111-1111-111111111111}";
    SaveBackupStateAtomic(stp, st);
    BackupState st2{};
    if (!LoadBackupState(stp, st2)) throw std::runtime_error("selftest: LoadBackupState failed");
    if (st2.extentIndex != st.extentIndex || st2.extentOffset != st.extentOffset || st2.snapshotDevice != st.snapshotDevice
        || st2.snapshotSetId != st.snapshotSetId || st2.snapshotId != st.snapshotId) {
      throw std::runtime_error("selftest: BackupState roundtrip mismatch");
    }

    // 3) repo_cleanup orphan temp detection
    fs::path inc = root / "manifests" / "incomplete";
    ensure_dir(inc);
    fs::path orphan = inc / "T-C-0.bsm.state.tmp";
    {
      std::ofstream f(orphan, std::ios::binary | std::ios::trunc);
      f << "extentIndex=0\n";
    }
    auto scanned = ScanIncompleteAttempts(inc);
    auto plan = PlanStaleIncompleteCleanup(root, scanned);
    bool found = false;
    for (const auto& a : plan) {
      if (a.path.filename() == orphan.filename()) { found = true; break; }
    }
    if (!found) throw std::runtime_error("selftest: orphan temp not planned for cleanup");

    // 4) repo.lock parse safety (multi-process guard)
    {
      fs::path repo = root / "repo";
      ensure_dir(repo);
      fs::path lock = repo / "repo.lock";
      std::ofstream f(lock, std::ios::binary | std::ios::trunc);
      f << "garbage\n";
      f.flush();
      RepoLockInfo li = ReadRepoLockInfo(repo);
      if (!li.present) throw std::runtime_error("selftest: repo.lock should be present");
      if (li.parsed) throw std::runtime_error("selftest: repo.lock should not parse");
    }

    // 5) End-to-end tiny repo: PackStore -> verify -> restore (exercise threading queues)
    {
      fs::path repo = root / "tinyrepo";
      ensure_dir(repo / "manifests");
      ensure_dir(repo / "packs");
      ensure_dir(repo / "manifests" / "incomplete");

      // Put one 4KiB chunk
      const uint32_t chunkLen = 4096;
      std::vector<uint8_t> data(chunkLen);
      for (uint32_t i = 0; i < chunkLen; ++i) data[i] = (uint8_t)(i & 0xFF);
      auto sha = sha256_bytes(data.data(), chunkLen);
      bool storedNew = false;
      fs::path manifest = repo / "manifests" / "T-C-0.bsm";
      {
        // Regression guard:
        // finalize store before committing manifest, then verify immediately.
        PackStore store(repo, 8ull * 1024ull * 1024ull, false /* no compression */);
        (void)store.Put(sha, data.data(), chunkLen, &storedNew);

        AtomicManifest am(manifest, repo / "manifests" / "incomplete", false, false);
        am.write_line("{\"meta\":{\"ver\":3,\"machine\":\"T\",\"volume\":\"C:\",\"device\":\"X\",\"fs\":\"NTFS\",\"mode\":\"t\",\"chunk\":4096,\"size\":4096,\"pack_mib\":8,\"ts\":\"0\"}}\n");
        am.write_line("{\"off\":0,\"len\":4096,\"sha\":\"" + hex_encode(sha.data(), sha.size()) + "\"}\n");
        store.Finalize();
        am.commit();
      }
      if (!storedNew) throw std::runtime_error("selftest: expected new chunk to be stored");

      struct NullRep final : Engine::Reporter {
        void Progress(uint64_t, uint64_t) override {}
        void Phase(const std::string&, uint64_t, uint64_t) override {}
      } rep;

      Engine::VerifyOptions vo{};
      vo.repoRoot = repo;
      vo.manifestPath = manifest;
      vo.checkSeal = false;
      vo.progressEvery = 0;
      vo.quick = true;
      Engine::VerifyResult vrQuick = Engine::VerifyManifest(vo, &rep);
      if (vrQuick.bad != 0 || vrQuick.ok != 1) throw std::runtime_error("selftest: tiny quick verify failed");

      vo.quick = false;
      Engine::VerifyResult vr = Engine::VerifyManifest(vo, &rep);
      if (vr.bad != 0 || vr.ok != 1) throw std::runtime_error("selftest: tiny verify failed");

      // Restore into an in-memory writer
      struct MemWriter final : IImageWriter {
        std::vector<uint8_t> buf;
        void Create(const ImageWriterConfig& cfg) override {
          buf.assign((size_t)cfg.sizeBytes, 0);
        }
        void WriteAt(uint64_t off, const uint8_t* data, uint32_t len) override {
          if (off > (uint64_t)buf.size() || off + len > (uint64_t)buf.size()) throw std::runtime_error("MemWriter: OOB write");
          std::memcpy(buf.data() + (size_t)off, data, len);
        }
        void Read(uint64_t logicalOff, uint8_t* out, uint32_t len) override {
          if (logicalOff > (uint64_t)buf.size() || logicalOff + len > (uint64_t)buf.size()) throw std::runtime_error("MemWriter: OOB read");
          std::memcpy(out, buf.data() + (size_t)logicalOff, len);
        }
        void Finalize() override {}
      } mw;
      ImageWriterConfig cfg{};
      cfg.format = ImageFormat::Raw;
      cfg.outPath = repo / "out.img";
      cfg.sizeBytes = 4096;
      mw.Create(cfg);

      Engine::RestoreManifestOptions ro{};
      ro.repoRoot = repo;
      ro.manifestPath = manifest;
      ro.baseOffset = 0;
      ro.progressEveryBytes = 0;
      auto rr = Engine::RestoreManifestIntoWriter(ro, mw, &rep);
      (void)rr;
      if (mw.buf.size() != data.size() || mw.buf != data) throw std::runtime_error("selftest: tiny restore data mismatch");
    }

    if (!mo) std::cout << "result\tOK\n";
    else Machine::result_ok(true);
    cleanup_guard();
    return 0;
  } catch (...) {
    cleanup_guard();
    throw;
  }
}

static int diag_audit(const Args& args) {
  // Readiness checklist (machine-readable)
  const bool mo = args.telemetryOutput;
  if (!mo) std::cout << "DIAG AUDIT\n";
  else Machine::key(true, "DIAG", "audit");

  int pass = 0, fail = 0;
  auto check = [&](const std::string& name, bool ok, const std::string& detail = "") {
    if (ok) pass++; else fail++;
    if (!mo) {
      std::cout << (ok ? "PASS" : "FAIL") << "\t" << name;
      if (!detail.empty()) std::cout << "\t" << detail;
      std::cout << "\n";
    } else {
      Machine::line(true, ok ? "AUDIT_PASS" : "AUDIT_FAIL", name + (detail.empty() ? "" : "\t" + detail));
    }
  };

  // 1. Protocol version
  check("protocol_version", true, "PROTO 2");

  // 2. Elevated privileges
  VssDiagInfo info = GatherVssDiagInfo();
  check("elevated", info.elevated, info.elevated ? "running as Administrator" : "not elevated; VSS requires admin");

  // 3. VSS service
  check("vss_service_found", info.serviceFound, info.serviceFound ? info.serviceName : "VSS service not found");
  if (info.serviceFound) {
    check("vss_service_running", info.serviceState == "RUNNING", info.serviceState);
  }

  // 4. Repo checks (if --repo provided)
  if (!args.repo.empty()) {
    fs::path repoRoot(args.repo);
    bool repoExists = fs::exists(repoRoot);
    check("repo_exists", repoExists, narrow(repoRoot.wstring()));

    if (repoExists) {
      check("index_exists", fs::exists(RepoIndexPath(repoRoot)));
      check("packs_dir_exists", fs::exists(RepoPacksDir(repoRoot)));
      check("manifests_dir_exists", fs::exists(RepoManifestsDir(repoRoot)));
      check("incomplete_dir_exists", fs::exists(RepoManifestsTempDir(repoRoot)));

      RepoLockInfo lock = ReadRepoLockInfo(repoRoot);
      check("repo_not_locked", !lock.present || !lock.running,
            lock.present ? ("locked by pid " + std::to_string(lock.pid) + (lock.running ? " (running)" : " (stale)")) : "no lock");

      // Check for unknown directories in repo/ data dir
      std::error_code ec;
      const std::set<std::wstring> knownDirs = { L"packs", L"manifests", L"disks", L"gc", L"repack_tmp", L"logs", L"boot", L"reports" };
      fs::path dataDir = RepoDataDir(repoRoot);
      for (const auto& entry : fs::directory_iterator(dataDir, ec)) {
        if (ec) break;
        if (!entry.is_directory()) continue;
        std::wstring name = entry.path().filename().wstring();
        bool known = knownDirs.count(name) > 0 || name.find(L"repack_bak_") == 0;
        if (!known) {
          check("known_directory", false, "unknown directory: " + narrow(name));
        }
      }

      RepackTmpState repack = ScanRepackTmpState(repoRoot);
      if (repack.present) {
        check("repack_tmp_clean", false, repack.ready ? "READY (run repack to complete)" : "incomplete (safe to delete)");
      } else {
        check("repack_tmp_clean", true);
      }
    }
  }

  // 5. Resume capability
  check("resume_snapshot_consistent", true, "discard-and-restart when snapshot lost");

  // 6. Snapshot/redirect coexistence preflight (deep)
  {
    Preflight::Report pf = Preflight::RunDeep(args, L"", true, 0);
    check("preflight_safe_for_backup", pf.safeForBackup, "risk=" + pf.risk);
    if (pf.snapshotBootDetected) check("preflight_snapshot_boot", false, "snapshot boot or overlay detected");
    else check("preflight_snapshot_boot", true);
    if (pf.redirectorFiltersPresent) check("preflight_redirector_filters", false, "snapshot or redirector filter present");
    else check("preflight_redirector_filters", true);
    if (pf.adDetected) check("preflight_ad_detected", true, "NTDS present");
    if (pf.sqlDetected) check("preflight_sql_detected", true, "SQL services present");
    // Emit additional machine keys for GUI integration
    Preflight::EmitMachineKeys(pf, args.telemetryOutput);
    if (!mo) {
      std::cout << "preflight_safe\t" << (pf.safeForBackup ? "YES" : "NO") << "\n";
      std::cout << "preflight_risk\t" << pf.risk << "\n";
    }
  }

  // Summary
  if (!mo) {
    std::cout << "summary\tpass=" << pass << " fail=" << fail << "\n";
    std::cout << "result\t" << (fail == 0 ? "OK" : "ISSUES") << "\n";
  } else {
    Machine::key(true, "AUDIT_PASS_COUNT", (uint64_t)pass);
    Machine::key(true, "AUDIT_FAIL_COUNT", (uint64_t)fail);
    if (fail == 0) Machine::result_ok(true);
    else Machine::result_fail(true, "audit_issues=" + std::to_string(fail));
  }
  return (fail == 0) ? 0 : 1;
}

static int diag_rebuild_index(const Args& args) {
  const bool mo = args.telemetryOutput;
  if (!mo) std::cout << "DIAG REBUILD-INDEX\n";
  else Machine::key(true, "DIAG", "rebuild-index");

  if (args.repo.empty()) throw std::runtime_error(std::string(kRepoRequiredMsg) + " for diag rebuild-index");

  fs::path repoRoot(args.repo);
  if (!fs::exists(repoRoot)) throw std::runtime_error("Repo does not exist: " + narrow(repoRoot.wstring()));

  fs::path indexPath = RepoIndexPath(repoRoot);
  fs::path packsDir = RepoPacksDir(repoRoot);
  fs::path manifestsDir = RepoManifestsDir(repoRoot);

  if (!fs::exists(packsDir)) throw std::runtime_error("Packs directory not found: " + narrow(packsDir.wstring()));
  if (!fs::exists(manifestsDir)) throw std::runtime_error("Manifests directory not found: " + narrow(manifestsDir.wstring()));

  // -- Local SHA key type for hash maps --
  struct ShaKey {
    std::array<uint8_t,32> b{};
    bool operator==(const ShaKey& o) const noexcept { return b == o.b; }
  };
  struct ShaKeyHash {
    size_t operator()(const ShaKey& k) const noexcept {
      uint64_t h = 0;
      memcpy(&h, k.b.data(), sizeof(h));
      return (size_t)h;
    }
  };

  // ----- 1. Scan all manifests to collect needed SHAs -----
  std::unordered_map<ShaKey, uint32_t, ShaKeyHash> needed; // sha -> uncompressed length
  std::unordered_map<uint32_t, uint64_t> sizeFreq;          // chunk size -> count
  uint64_t totalManifests = 0;

  if (!mo) std::cout << "Scanning manifests...\n";

  std::error_code ec;
  for (const auto& entry : fs::directory_iterator(manifestsDir, ec)) {
    if (!entry.is_regular_file()) continue;
    auto ext = entry.path().extension().wstring();
    if (ext != L".bsm") continue;
    try {
      std::vector<ManifestEntry> entries;
      ReadManifestEntries(entry.path(), entries);
      for (const auto& e : entries) {
        ShaKey key{};
        key.b = e.sha;
        needed.emplace(key, e.len);
        sizeFreq[e.len]++;
      }
      totalManifests++;
    } catch (const std::exception& ex) {
      Log::Warn("rebuild-index", "Skipping manifest " + narrow(entry.path().filename().wstring()) + ": " + ex.what());
    }
  }

  if (needed.empty()) {
    if (!mo) std::cout << "No manifest entries found. Nothing to rebuild.\n";
    else Machine::result_ok(true);
    return 0;
  }

  // Sort known sizes by frequency (most common first)
  std::vector<uint32_t> sizeList;
  for (const auto& [sz, cnt] : sizeFreq) sizeList.push_back(sz);
  std::sort(sizeList.begin(), sizeList.end(), [&](uint32_t a, uint32_t b) {
    return sizeFreq[a] > sizeFreq[b];
  });

  if (!mo) {
    std::cout << "Manifests scanned: " << totalManifests << "\n";
    std::cout << "Unique chunks needed: " << needed.size() << "\n";
    std::cout << "Distinct chunk sizes: " << sizeList.size() << "\n";
    for (auto s : sizeList)
      std::cout << "  " << s << " bytes (" << sizeFreq[s] << " chunks)\n";
  }

  // ----- 2. Detect if existing index was V2 (compression) -----
  bool wasV2 = false;
  if (fs::exists(indexPath)) {
    UniqueHandle h(CreateFileW(indexPath.c_str(), GENERIC_READ, FILE_SHARE_READ,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (h) {
      uint32_t magic = 0;
      DWORD got = 0;
      if (ReadFile(h.get(), &magic, sizeof(magic), &got, nullptr) && got == sizeof(magic)) {
        wasV2 = (magic == kIndexFileMagicV2);
      }
    }
  }

  if (wasV2 && !mo) {
    std::cout << "NOTE: Existing index was V2 (compression support). Compressed chunks cannot be\n"
                 "  recovered by scanning packs, because compressed chunk boundaries are unknown.\n"
                 "  Uncompressed chunks will still be recovered. Compressed chunks will be reported\n"
                 "  as missing.\n";
  }

  // ----- 3. Backup existing index -----
  if (fs::exists(indexPath)) {
    fs::path bakPath = indexPath;
    bakPath += L".rebuild_bak";
    std::error_code ec2;
    fs::copy_file(indexPath, bakPath, fs::copy_options::overwrite_existing, ec2);
    if (!ec2) {
      if (!mo) std::cout << "Existing index backed up to " << narrow(bakPath.wstring()) << "\n";
    } else {
      Log::Warn("rebuild-index", "Could not backup index: " + ec2.message());
    }
  }

  // ----- 4. Enumerate pack files -----
  struct PackInfo {
    uint32_t id = 0;
    fs::path path;
  };
  std::vector<PackInfo> packs;

  for (const auto& entry : fs::directory_iterator(packsDir, ec)) {
    if (!entry.is_regular_file()) continue;
    auto name = entry.path().filename().wstring();
    if (name.size() != 13 || name.substr(6) != L".bspack") continue;
    uint32_t id = 0;
    try { id = (uint32_t)std::stoul(name.substr(0, 6)); }
    catch (...) { continue; }
    packs.push_back({id, entry.path()});
  }
  std::sort(packs.begin(), packs.end(), [](const PackInfo& a, const PackInfo& b) { return a.id < b.id; });

  if (!mo) std::cout << "Pack files found: " << packs.size() << "\nScanning packs...\n";

  // ----- 5. Scan packs sequentially -----
  struct FoundChunk {
    uint32_t packId = 0;
    uint64_t offset = 0;
    uint32_t length = 0;
  };
  std::unordered_map<ShaKey, FoundChunk, ShaKeyHash> foundMap;

  for (const auto& pack : packs) {
    uint64_t fileSize = 0;
    {
      std::error_code ec3;
      fileSize = (uint64_t)fs::file_size(pack.path, ec3);
      if (ec3 || fileSize == 0) continue;
    }

    // Determine payload size from trailer
    uint64_t payloadSize = fileSize;
    PackTrailer trailer{};
    if (ReadPackTrailer(pack.path, trailer)) {
      payloadSize = trailer.payloadBytes;
    } else if (fileSize > sizeof(PackTrailer)) {
      // No valid trailer: pack might be unsealed (crash during write).
      // Payload is entire file (no trailer).
      payloadSize = fileSize;
    }

    if (payloadSize == 0) continue;

    UniqueHandle hPack(CreateFileW(pack.path.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                   nullptr, OPEN_EXISTING,
                                   FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!hPack) {
      Log::Warn("rebuild-index", "Cannot open pack " + narrow(pack.path.wstring()));
      continue;
    }

    uint64_t offset = 0;
    uint64_t chunksInPack = 0;
    uint64_t skippedInPack = 0;

    while (offset < payloadSize) {
      bool matched = false;

      for (uint32_t tryLen : sizeList) {
        if (offset + tryLen > payloadSize) continue;

        // Read tryLen bytes
        std::vector<uint8_t> buf(tryLen);
        LARGE_INTEGER li{};
        li.QuadPart = (LONGLONG)offset;
        if (!SetFilePointerEx(hPack.get(), li, nullptr, FILE_BEGIN)) break;
        DWORD got = 0;
        if (!ReadFile(hPack.get(), buf.data(), tryLen, &got, nullptr) || got != tryLen) break;

        auto sha = sha256_bytes(buf.data(), tryLen);
        ShaKey key{};
        key.b = sha;

        // Check if this SHA is one we need
        auto itNeeded = needed.find(key);
        if (itNeeded != needed.end()) {
          if (foundMap.count(key) == 0) {
            foundMap[key] = {pack.id, offset, tryLen};
          }
          offset += tryLen;
          matched = true;
          chunksInPack++;
          break;
        }
      }

      if (!matched) {
        // Could be an orphaned chunk (from a deleted manifest), a compressed chunk,
        // or corruption. Advance by the most common chunk size to try to resync.
        // If only one known size and repo is uncompressed, this correctly skips orphans.
        uint32_t advance = sizeList[0];
        if (offset + advance > payloadSize) break; // remaining data is partial/trailer
        offset += advance;
        skippedInPack++;
      }
    }

    if (!mo && (chunksInPack > 0 || skippedInPack > 0)) {
      std::cout << "  Pack " << pack.id << ": " << chunksInPack << " chunks recovered";
      if (skippedInPack > 0) std::cout << ", " << skippedInPack << " unknown blocks skipped";
      std::cout << "\n";
    }
  }

  // ----- 6. Write new index -----
  if (!mo) std::cout << "Writing new index...\n";

  // Delete old index and create fresh
  {
    std::error_code ec4;
    fs::remove(indexPath, ec4); // ignore error if not present
  }

  UniqueHandle hIndex(CreateFileW(indexPath.c_str(), GENERIC_WRITE, 0,
                                  nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!hIndex) {
    DWORD e = GetLastError();
    throw std::runtime_error("Failed to create new index: " + narrow(winerr(e)));
  }

  // Write V2 header (future-proof, supports storedLength field)
  {
    const uint32_t header[2] = { kIndexFileMagicV2, 1u };
    write_all(hIndex.get(), header, sizeof(header));
  }

  uint64_t recordsWritten = 0;
  for (const auto& [sha, fc] : foundMap) {
    IndexRecordV2 rec{};
    rec.magic = kIndexMagic;
    memcpy(rec.sha, sha.b.data(), 32);
    rec.packId = fc.packId;
    rec.offset = fc.offset;
    rec.length = fc.length;
    rec.storedLength = fc.length; // uncompressed: stored == uncompressed
    rec.crc = crc32(reinterpret_cast<const uint8_t*>(&rec), sizeof(IndexRecordV2) - sizeof(uint32_t));
    write_all(hIndex.get(), &rec, sizeof(rec));
    recordsWritten++;
  }

  flush_handle(hIndex.get());

  // ----- 7. Report results -----
  uint64_t missing = 0;
  for (const auto& [sha, len] : needed) {
    if (foundMap.count(sha) == 0) missing++;
  }

  if (!mo) {
    std::cout << "Index rebuilt: " << recordsWritten << " records written\n";
    std::cout << "Chunks recovered: " << foundMap.size() << " / " << needed.size() << "\n";
    if (missing > 0) {
      std::cout << "WARNING: " << missing << " chunks referenced by manifests were NOT found in any pack.\n";
      std::cout << "  These may be compressed chunks (not recoverable by scan) or in missing pack files.\n";
      std::cout << "  Use 'restore --best-effort' to restore what is available, zero-filling gaps.\n";
    }
    std::cout << "result\t" << (missing == 0 ? "OK" : "PARTIAL") << "\n";
  } else {
    Machine::key(true, "INDEX_RECORDS", std::to_string(recordsWritten));
    Machine::key(true, "CHUNKS_RECOVERED", std::to_string(foundMap.size()));
    Machine::key(true, "CHUNKS_NEEDED", std::to_string(needed.size()));
    Machine::key(true, "CHUNKS_MISSING", std::to_string(missing));
    if (missing == 0) Machine::result_ok(true);
    else Machine::result_fail(true, "partial_recovery chunks_missing=" + std::to_string(missing));
  }

  return (missing == 0) ? 0 : 1;
}

static int diag_repo(const Args& args) {
  ConnectIfRequested(args);
  const bool mo = args.telemetryOutput;

  fs::path repoRoot(args.repo);
  if (repoRoot.empty()) throw std::runtime_error(kRepoRequiredMsg);

  if (!mo) {
    std::cout << "DIAG REPO\n";
    std::cout << "repo\t" << narrow(repoRoot.wstring()) << "\n";
  } else {
    Machine::key(true, "DIAG", "repo");
    Machine::key(true, "REPO", narrow(repoRoot.wstring()));
  }

  fs::path manDir = RepoManifestsDir(repoRoot);
  if (!fs::exists(manDir)) throw std::runtime_error("Repo manifests dir not found: " + narrow(manDir.wstring()));

  IndexReader idx(repoRoot);

  uint64_t manifestCount = 0;
  uint64_t entryCount = 0;
  uint64_t missingChunks = 0;
  std::string firstMissingSha;
  uint64_t manifestsWithParent = 0;
  uint64_t missingParentManifests = 0;
  uint64_t parentLoops = 0;
  std::string firstMissingParent;
  std::set<uint32_t> referencedPacks;

  for (const auto& de : fs::directory_iterator(manDir)) {
    if (!de.is_regular_file()) continue;
    fs::path p = de.path();
    if (p.extension() != L".bsm") continue;
    manifestCount++;

    // Delta-chain parent checks (best-effort).
    try {
      ManifestMeta mm = ReadManifestMeta(p);
      if (!mm.parent.empty()) {
        manifestsWithParent++;
        try {
          auto ch = ManifestChain::Resolve(repoRoot, p);
          (void)ch;
        } catch (const std::exception& ex) {
          const std::string w = ex.what() ? ex.what() : "";
          if (w.find("missing parent manifest") != std::string::npos) {
            missingParentManifests++;
            if (firstMissingParent.empty()) firstMissingParent = narrow(widen(mm.parent));
          } else if (w.find("parent loop") != std::string::npos) {
            parentLoops++;
          } else if (w.find("depth limit exceeded") != std::string::npos) {
            parentLoops++;
          }
        }
      }
    } catch (...) {}

    std::vector<ManifestEntry> entries;
    ReadManifestEntries(p, entries);
    entryCount += entries.size();

    for (const auto& e : entries) {
      ChunkLoc loc{};
      if (!idx.TryGet(e.sha, loc)) {
        missingChunks++;
        if (firstMissingSha.empty()) firstMissingSha = hex_encode(e.sha.data(), e.sha.size());
      } else {
        referencedPacks.insert(loc.packId);
      }
    }
  }

  uint64_t missingPacks = 0;
  std::string firstMissingPack;
  for (uint32_t pid : referencedPacks) {
    fs::path pp = PackPath(repoRoot, pid);
    if (!fs::exists(pp)) {
      missingPacks++;
      if (firstMissingPack.empty()) firstMissingPack = narrow(pp.filename().wstring());
    }
  }

  if (!mo) {
    std::cout << "manifests\t" << manifestCount << "\n";
    std::cout << "entries\t" << entryCount << "\n";
    std::cout << "missing_chunks\t" << missingChunks << "\n";
    if (!firstMissingSha.empty()) std::cout << "first_missing_sha\t" << firstMissingSha << "\n";
    std::cout << "manifests_with_parent\t" << manifestsWithParent << "\n";
    std::cout << "missing_parent_manifests\t" << missingParentManifests << "\n";
    if (!firstMissingParent.empty()) std::cout << "first_missing_parent\t" << firstMissingParent << "\n";
    std::cout << "parent_loops\t" << parentLoops << "\n";
    std::cout << "referenced_packs\t" << referencedPacks.size() << "\n";
    std::cout << "missing_packs\t" << missingPacks << "\n";
    if (!firstMissingPack.empty()) std::cout << "first_missing_pack\t" << firstMissingPack << "\n";
    std::cout << "result\t" << ((missingChunks == 0 && missingPacks == 0 && missingParentManifests == 0 && parentLoops == 0) ? "OK" : "FAIL") << "\n";
  } else {
    Machine::key(true, "MANIFESTS", manifestCount);
    Machine::key(true, "ENTRIES", entryCount);
    Machine::key(true, "MISSING_CHUNKS", missingChunks);
    if (!firstMissingSha.empty()) Machine::key(true, "FIRST_MISSING_SHA", firstMissingSha);
    Machine::key(true, "MANIFESTS_WITH_PARENT", manifestsWithParent);
    Machine::key(true, "MISSING_PARENT_MANIFESTS", missingParentManifests);
    if (!firstMissingParent.empty()) Machine::key(true, "FIRST_MISSING_PARENT", firstMissingParent);
    Machine::key(true, "PARENT_LOOPS", parentLoops);
    Machine::key(true, "REFERENCED_PACKS", (uint64_t)referencedPacks.size());
    Machine::key(true, "MISSING_PACKS", missingPacks);
    if (!firstMissingPack.empty()) Machine::key(true, "FIRST_MISSING_PACK", firstMissingPack);
    if (missingChunks == 0 && missingPacks == 0 && missingParentManifests == 0 && parentLoops == 0) Machine::result_ok(true);
    else Machine::result_fail(true, "repo_inconsistent");
  }

  return (missingChunks == 0 && missingPacks == 0 && missingParentManifests == 0 && parentLoops == 0) ? 0 : 3;
}

static int diag_config(const Args& args) {
  ConnectIfRequested(args);
  const bool mo = args.telemetryOutput;

  if (!mo) {
    std::cout << "DIAG CONFIG\n";
  } else {
    Machine::key(true, "DIAG", "config");
  }

  // Registry config (optional)
  Settings::Config cfg{};
  const bool haveCfg = Settings::LoadConfig(cfg);
  if (!mo) {
    std::cout << "registry_root\t" << narrow(Settings::GetRegistryRoot()) << "\n";
    std::cout << "registry_config_present\t" << (haveCfg ? "yes" : "no") << "\n";
    if (haveCfg) {
      std::cout << "default_repo\t" << (cfg.defaultRepo.empty() ? "-" : narrow(cfg.defaultRepo)) << "\n";
      std::cout << "default_chunk_kib\t" << cfg.defaultChunkKiB << "\n";
      std::cout << "default_pack_mib\t" << cfg.defaultPackMiB << "\n";
      std::cout << "log_level\t" << cfg.logLevel << "\n";
      std::cout << "log_rotation_mb\t" << cfg.logRotationMB << "\n";
      std::cout << "log_backup_count\t" << cfg.logBackupCount << "\n";
    }
  } else {
    Machine::key(true, "REGISTRY_ROOT", narrow(Settings::GetRegistryRoot()));
    Machine::key(true, "REGISTRY_CONFIG_PRESENT", haveCfg ? "1" : "0");
    if (haveCfg) {
      if (!cfg.defaultRepo.empty()) Machine::key(true, "DEFAULT_REPO", narrow(cfg.defaultRepo));
      Machine::key(true, "DEFAULT_CHUNK_KIB", (uint64_t)cfg.defaultChunkKiB);
      Machine::key(true, "DEFAULT_PACK_MIB", (uint64_t)cfg.defaultPackMiB);
      Machine::key(true, "LOG_LEVEL", (uint64_t)cfg.logLevel);
      Machine::key(true, "LOG_ROTATION_MB", (uint64_t)cfg.logRotationMB);
      Machine::key(true, "LOG_BACKUP_COUNT", (uint64_t)cfg.logBackupCount);
    }
  }

  // Repo-specific settings (optional)
  if (!args.repo.empty()) {
    fs::path repoRoot(args.repo);
    const bool encrypted = IsRepoEncrypted(repoRoot);
    uint32_t bstKeepDays = 0;
    bool bstKeepLatest = true;
    const bool haveRetention = Recovery::ReadRetentionFromBst(repoRoot, bstKeepDays, bstKeepLatest);

    // Effective retention as used by gc/repack when args.keepDaysExplicit is false.
    uint32_t effKeepDays = args.keepDays;
    bool effKeepLatest = args.keepLatest;
    std::string srcDays = "default";
    std::string srcLatest = "default";
    if (args.keepDaysExplicit) {
      srcDays = "args";
      srcLatest = "args";
    } else {
      Recovery::ReadEffectiveRepoRetention(repoRoot, effKeepDays, effKeepLatest);
      if (haveRetention) {
        srcDays = "bst";
        srcLatest = "bst";
      } else {
        std::vector<Recovery::BackupPlan> plans;
        if (Recovery::ListPlansFromRepo(repoRoot, plans) && !plans.empty()) {
          srcDays = "plan";
          srcLatest = "plan";
        }
      }
    }

    if (!mo) {
      std::cout << "repo\t" << narrow(repoRoot.wstring()) << "\n";
      std::cout << "repo_encrypted\t" << (encrypted ? "yes" : "no") << "\n";
      std::cout << "retention_bst_present\t" << (haveRetention ? "yes" : "no") << "\n";
      if (haveRetention) {
        std::cout << "retention_bst_keep_days\t" << bstKeepDays << "\n";
        std::cout << "retention_bst_keep_latest\t" << (bstKeepLatest ? "yes" : "no") << "\n";
      }
      std::cout << "retention_effective_keep_days\t" << effKeepDays << "\n";
      std::cout << "retention_effective_keep_days_source\t" << srcDays << "\n";
      std::cout << "retention_effective_keep_latest\t" << (effKeepLatest ? "yes" : "no") << "\n";
      std::cout << "retention_effective_keep_latest_source\t" << srcLatest << "\n";
    } else {
      Machine::key(true, "REPO", narrow(repoRoot.wstring()));
      Machine::key(true, "REPO_ENCRYPTED", encrypted ? "1" : "0");
      Machine::key(true, "RETENTION_BST_PRESENT", haveRetention ? "1" : "0");
      if (haveRetention) {
        Machine::key(true, "RETENTION_BST_KEEP_DAYS", (uint64_t)bstKeepDays);
        Machine::key(true, "RETENTION_BST_KEEP_LATEST", bstKeepLatest ? "1" : "0");
      }
      Machine::key(true, "RETENTION_EFFECTIVE_KEEP_DAYS", (uint64_t)effKeepDays);
      Machine::key(true, "RETENTION_EFFECTIVE_KEEP_DAYS_SOURCE", srcDays);
      Machine::key(true, "RETENTION_EFFECTIVE_KEEP_LATEST", effKeepLatest ? "1" : "0");
      Machine::key(true, "RETENTION_EFFECTIVE_KEEP_LATEST_SOURCE", srcLatest);
    }
  }

  if (mo) Machine::result_ok(true);
  return 0;
}

int cmd_diag(const Args& args) {
  try {
    ConnectIfRequested(args);

    if (args.subcmd.empty() || args.help) {
      std::cerr <<
R"(DIAG

USAGE:
  bsafe.exe diag vss [--volume C:] [--machine]
  bsafe.exe diag selftest [--machine]
  bsafe.exe diag config [--repo <path>] [--machine]
  bsafe.exe diag repo --repo <path> [--machine]
  bsafe.exe diag audit [--repo <path>] [--machine]
  bsafe.exe diag rebuild-index --repo <path> [--machine]

SUBCOMMANDS:
  vss            End to end VSS snapshot create and delete test (requires admin)
  selftest       Lightweight internal self-test (no VSS, no admin)
  config         Effective settings (registry defaults + repo settings where applicable)
  repo           Repo consistency check (manifests -> index -> packs)
  audit          Readiness checklist (checks privileges, VSS, repo health)
  rebuild-index  Reconstruct index.bsi from manifests and pack files

)";
      return args.help ? 0 : 1;
    }

    if (args.subcmd == "vss") return diag_vss(args);
    if (args.subcmd == "selftest") return diag_selftest(args);
    if (args.subcmd == "config") return diag_config(args);
    if (args.subcmd == "repo") return diag_repo(args);
    if (args.subcmd == "audit") return diag_audit(args);
    if (args.subcmd == "rebuild-index") return diag_rebuild_index(args);

    throw std::runtime_error("Unknown diag subcommand: " + args.subcmd);
  } catch (const std::exception& ex) {
    Log::Error("diag", ex.what());
    if (args.telemetryOutput) Machine::result_fail(true, ex.what());
    else std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}

