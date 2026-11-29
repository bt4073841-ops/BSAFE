#include "cmd_repack.h"

#include "bsafe_common.h"
#include "bsafe_compress.h"
#include "bsafe_crypto.h"
#include "bsafe_log.h"
#include "bsafe_machine_output.h"
#include "bsafe_net.h"
#include "bsafe_format.h"
#include "bsafe_manifest_chain.h"
#include "bsafe_recovery.h"
#include "bsafe_repo.h"
#include "bsafe_report.h"
#include "cmd_escrow_helpers.h"

#include <fstream>
#include <iostream>
#include <unordered_set>
#include <unordered_map>
#include <vector>

struct ShaKey {
  std::array<uint8_t,32> b{};
  bool operator==(const ShaKey& o) const noexcept { return b == o.b; }
};

// Write a small journal file describing where we are in the swap so a crashed
// repack can be diagnosed (and, in future, auto-recovered) by reading a single
// file instead of guessing from filesystem state. Best-effort: a failed write
// to the journal is logged but not fatal.
static void write_swap_journal(const fs::path& repoRoot, const std::string& phase,
                               const fs::path& stageRoot, const fs::path& bakRoot) {
  fs::path j = RepoDataDir(repoRoot) / L"repack_swap_journal.txt";
  std::error_code ec;
  fs::path tmp = j;
  tmp += L".tmp";
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f.good()) {
      Log::Warn("repack", "Could not write swap journal at " + narrow(tmp.wstring()));
      return;
    }
    f << "phase=" << phase << "\n"
      << "stage=" << narrow(stageRoot.wstring()) << "\n"
      << "backup=" << narrow(bakRoot.wstring()) << "\n"
      << "ts=" << narrow(iso_utc_now()) << "\n";
    f.flush();
  }
  if (!MoveFileExW(tmp.c_str(), j.c_str(),
                   MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    Log::Warn("repack", "Could not move swap journal into place: " +
                            std::to_string(GetLastError()));
    fs::remove(tmp, ec);
  }
}

static void clear_swap_journal(const fs::path& repoRoot) {
  std::error_code ec;
  fs::remove(RepoDataDir(repoRoot) / L"repack_swap_journal.txt", ec);
}

static bool atomic_rename_through(const fs::path& from, const fs::path& to,
                                   std::string& errOut) {
  if (!MoveFileExW(from.c_str(), to.c_str(),
                   MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    errOut = "MoveFileEx(" + narrow(from.wstring()) + " -> " + narrow(to.wstring()) +
             ") failed: " + std::to_string(GetLastError());
    return false;
  }
  return true;
}

static void CompleteRepackSwap(const fs::path& repoRoot, const fs::path& stageRoot) {
  fs::path stagePacks = stageRoot / "packs";
  fs::path stageIndex = stageRoot / "index.bsi";
  fs::path stageChk   = stageRoot / "index.bsi.chk";
  fs::path ready      = stageRoot / "READY";

  if (!fs::exists(ready) || !fs::exists(stagePacks) || !fs::exists(stageIndex)) {
    throw std::runtime_error("repack_tmp is missing READY/packs/index.bsi; cannot complete swap");
  }

  // CRITICAL (audit eng #4): refuse to start a new swap if a previous swap
  // journal still exists. A leftover journal means an earlier repack crashed
  // mid-swap and the repo state is unknown -- starting another swap on top
  // would lose the forensic information needed for manual recovery.
  fs::path swapJournal = RepoDataDir(repoRoot) / L"repack_swap_journal.txt";
  if (fs::exists(swapJournal)) {
    throw std::runtime_error(
        "Found leftover repack swap journal at " + narrow(swapJournal.wstring()) +
        ". A previous repack crashed mid-swap. Inspect the repo and the latest "
        "repack_bak_* directory under repo/, restore packs/index.bsi from the "
        "backup if the live ones are missing/inconsistent, then delete the "
        "swap journal before retrying.");
  }

  fs::path oldPacks = RepoPacksDir(repoRoot);
  fs::path oldIndex = RepoIndexPath(repoRoot);
  fs::path oldChk   = RepoIndexChkPath(repoRoot);

  // Create backup dir
  std::wstring tsw = iso_utc_now();
  fs::path bakRoot = RepoDataDir(repoRoot) / (L"repack_bak_" + tsw);
  ensure_dir(bakRoot);

  fs::path bakPacks = bakRoot / "packs";
  fs::path bakIndex = bakRoot / "index.bsi";
  fs::path bakChk   = bakRoot / "index.bsi.chk";

  // STEP 1: write journal so a crash from this point on can be diagnosed.
  write_swap_journal(repoRoot, "started", stageRoot, bakRoot);

  // STEP 2: move OLD state into the backup directory. We do this FIRST so
  // that the repo never has a moment where the new packs are live but the
  // old packs are also present and shadowing them. Use atomic-per-file
  // moves with write-through to flush metadata to disk.
  std::string moveErr;
  write_swap_journal(repoRoot, "moving_old_to_backup", stageRoot, bakRoot);
  if (fs::exists(oldPacks) && !atomic_rename_through(oldPacks, bakPacks, moveErr))
    throw std::runtime_error("Repack swap aborted while backing up old packs: " + moveErr +
                              ". Journal at " + narrow(swapJournal.wstring()) +
                              " kept for forensic recovery.");
  if (fs::exists(oldIndex) && !atomic_rename_through(oldIndex, bakIndex, moveErr))
    throw std::runtime_error("Repack swap aborted while backing up old index: " + moveErr +
                              ". Journal at " + narrow(swapJournal.wstring()) +
                              " kept for forensic recovery.");
  if (fs::exists(oldChk) && !atomic_rename_through(oldChk, bakChk, moveErr))
    throw std::runtime_error("Repack swap aborted while backing up old index.chk: " + moveErr +
                              ". Journal at " + narrow(swapJournal.wstring()) +
                              " kept for forensic recovery.");

  // STEP 3: move staged into place. If any of these fail, the repo is in
  // a half-state (some staged files in place, others not). The journal +
  // backup dir let the operator complete the swap manually.
  write_swap_journal(repoRoot, "moving_staged_into_place", stageRoot, bakRoot);
  if (!atomic_rename_through(stagePacks, oldPacks, moveErr))
    throw std::runtime_error("Repack swap aborted while installing new packs: " + moveErr +
                              ". Repo packs may be missing; restore from " +
                              narrow(bakPacks.wstring()));
  if (!atomic_rename_through(stageIndex, oldIndex, moveErr))
    throw std::runtime_error("Repack swap aborted while installing new index: " + moveErr +
                              ". Repo index may be missing; restore from " +
                              narrow(bakIndex.wstring()));
  if (fs::exists(stageChk) && !atomic_rename_through(stageChk, oldChk, moveErr)) {
    // .chk is best-effort: a missing chk is a self-healing condition on the
    // next index load (it will be regenerated). Warn but do not fail.
    Log::Warn("repack", "Could not install new index.chk: " + moveErr +
                          " (will be regenerated on next index load)");
  }

  // STEP 4: clean up staging and remove the journal in that order. If we
  // crash between remove_all(stageRoot) and clear_swap_journal, on next
  // start the journal still exists but the swap is actually complete; the
  // operator can confirm by checking that repo/packs and repo/index.bsi
  // match the new sizes and delete the journal manually.
  write_swap_journal(repoRoot, "cleaning_up", stageRoot, bakRoot);
  std::error_code ec;
  fs::remove_all(stageRoot, ec);
  clear_swap_journal(repoRoot);

  Log::Info("repack", "Swap complete. Backup: " + narrow(bakRoot.wstring()));
  std::cout << "Swap complete. Backup: " << narrow(bakRoot.wstring()) << "\n";
}


struct ShaHash {
  size_t operator()(const ShaKey& k) const noexcept {
    const uint64_t* p = reinterpret_cast<const uint64_t*>(k.b.data());
    size_t h = 1469598103934665603ull;
    for (int i = 0; i < 4; ++i) { h ^= (size_t)p[i]; h *= 1099511628211ull; }
    return h;
  }
};

static std::string slurp_text(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  if (!f) throw std::runtime_error("Failed to open: " + narrow(p.wstring()));
  std::ostringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

static void collect_disk_manifest_refs(const fs::path& diskManifestPath,
                                      std::vector<fs::path>& outManifests,
                                      fs::path& outDiskMeta)
{
  std::string txt = slurp_text(diskManifestPath);

  // Audit (C3, data loss): this previously used std::regex with a `[^"]*`
  // pattern, which silently truncates any value containing an escaped quote
  // (e.g. a volume label like `Backup of "C:"`). A truncated match drops
  // referenced manifests from the keep set, so repack omits their chunks from
  // the staged packs and then CompleteRepackSwap replaces the live packs with
  // the incomplete set -- silent data loss for those disk-backup references.
  // cmd_gc.cpp already moved to the JSON-aware finder (audit W5.6); mirror it
  // here so repack and GC agree on what a disk manifest references.
  std::string dm = JsonStringFindFirst(txt, "diskmeta_manifest");
  if (!dm.empty()) outDiskMeta = fs::path(widen(dm));

  for (const auto& v : JsonStringFindAll(txt, "manifest")) {
    if (!v.empty()) outManifests.push_back(fs::path(widen(v)));
  }
}

static void collect_keep_manifests(const fs::path& repoRoot, uint32_t keepDays, bool keepLatest,
                                  std::unordered_set<std::wstring>& keepSet)
{
  // SAFETY (B2): clamp inside the collector to defend against config / API callers
  // that hand us 0; otherwise cutoff == now and every manifest is dropped.
  if (keepDays == 0) keepDays = 1;
  fs::path manDir = RepoManifestsDir(repoRoot);
  std::time_t now = std::time(nullptr);
  std::time_t cutoff = now - (std::time_t)keepDays * 24 * 60 * 60;

  // SAFETY (B1): keepSet keys must be FILENAMES (matching p.filename().wstring()
  // used everywhere else). The previous code inserted the full path returned by
  // ReadLatestPointer, which silently broke keepLatest.
  if (keepLatest) {
    fs::path latest;
    if (ReadLatestPointer(repoRoot, latest)) keepSet.insert(latest.filename().wstring());
  }

  // Track every .bsm for the last-snapshot-per-volume guard (B3). Repack does not
  // delete aged manifests, but it rewrites packs/index to the keep set only. If a
  // volume's every snapshot falls outside keepDays and is omitted here, those
  // .bsm files would remain on disk with no live chunks -- a silent restore break.
  // Match cmd_gc.cpp: never drop the newest surviving snapshot for any volume.
  struct ManStamp {
    std::wstring filename;
    std::wstring volume;
    std::time_t when = 0;
  };
  std::vector<ManStamp> allManifests;

  for (const auto& de : fs::directory_iterator(manDir)) {
    if (!de.is_regular_file()) continue;
    fs::path p = de.path();
    if (p.extension() != ".bsm") continue;

    ManifestMeta m = ReadManifestMeta(p);
    std::tm tm{};
    std::time_t when = 0;
    if (ParseIsoTimestamp(m.ts, tm)) when = TimeUtcFromTm(tm);
    else when = TimeTFromFileTime(fs::last_write_time(p));

    if (when >= cutoff) keepSet.insert(p.filename().wstring());

    ManStamp ms;
    ms.filename = p.filename().wstring();
    ms.volume = widen(m.volume);
    ms.when = when;
    allManifests.push_back(std::move(ms));
  }

  // Disk backups reference volume manifests and optional diskmeta manifests.
  // Keep those references as roots so repack preserves all required chunks.
  fs::path disksDir = RepoDisksDir(repoRoot);
  if (fs::exists(disksDir)) {
    for (const auto& de : fs::directory_iterator(disksDir)) {
      if (!de.is_regular_file()) continue;
      fs::path p = de.path();
      if (p.extension() != ".bdm") continue;
      auto ftime = fs::last_write_time(p);
      if (TimeTFromFileTime(ftime) < cutoff) continue;
      std::vector<fs::path> refs;
      fs::path diskMeta;
      collect_disk_manifest_refs(p, refs, diskMeta);
      if (!diskMeta.empty()) keepSet.insert(fs::path(diskMeta).filename().wstring());
      for (const auto& r : refs) keepSet.insert(fs::path(r).filename().wstring());
    }
  }

  if (!allManifests.empty()) {
    std::unordered_map<std::wstring, const ManStamp*> newestPerVolume;
    std::unordered_map<std::wstring, bool> volumeHasKept;
    for (const auto& m : allManifests) {
      if (keepSet.find(m.filename) != keepSet.end()) volumeHasKept[m.volume] = true;
      else (void)volumeHasKept[m.volume];
      auto it = newestPerVolume.find(m.volume);
      if (it == newestPerVolume.end() || m.when > it->second->when) newestPerVolume[m.volume] = &m;
    }
    for (const auto& kv : volumeHasKept) {
      if (kv.second) continue;
      auto it = newestPerVolume.find(kv.first);
      if (it == newestPerVolume.end() || !it->second) continue;
      const std::wstring& f = it->second->filename;
      if (keepSet.insert(f).second) {
        Log::Warn("repack", "Last-snapshot guard: keeping newest manifest " + narrow(f) +
                            " for volume '" + narrow(kv.first) +
                            "' (outside retention window; chunks must stay for restore).");
      }
    }
  }
}

static void stage_dirs(const fs::path& repoRoot, fs::path& stageRoot, fs::path& stagePacks, fs::path& stageIndex) {
  stageRoot = RepoDataDir(repoRoot) / "repack_tmp";
  stagePacks = stageRoot / "packs";
  stageIndex = stageRoot / "index.bsi";
  std::error_code ec;
  fs::remove_all(stageRoot, ec);
  ensure_dir(stagePacks);
}

int cmd_repack(const Args& args) {
  RunReport report;
  report.operation = "repack";
  report.machine = get_stable_machine_id();
  report.startedUtc = narrow(iso_utc_now());
  auto t0 = std::chrono::steady_clock::now();
  std::string activityPlan = args.planName.empty() ? "default" : args.planName;

  // Notify dashboard: repack starting
  if (!args.repo.empty()) {
    activityPlan = Recovery::ResolvePrimaryPlanName(fs::path(args.repo), args.planName);
    report.planName = activityPlan;
    Report::ActivityEvent ae; ae.operation="repack"; ae.status="running";
    ae.machine=report.machine; ae.planName=activityPlan; ae.timestampUtc=report.startedUtc;
    Report::PushActivity(fs::path(args.repo), ae);
  }

  try {
    ConnectIfRequested(args);
    fs::path repoRoot(args.repo);
    if (repoRoot.empty()) throw std::runtime_error(kRepoRequiredMsg);
    activityPlan = Recovery::ResolvePrimaryPlanName(repoRoot, args.planName);
    report.planName = activityPlan;

    auto escrowUnlock = CmdEscrow::OpenUnlockIfRequested(args, repoRoot);

    RepoLock lock(repoRoot);

    uint32_t keepDays = args.keepDays;
    bool keepLatest = args.keepLatest;
    if (!args.keepDaysExplicit) {
      keepDays = 90;
      keepLatest = true;
      Recovery::ReadEffectiveRepoRetention(repoRoot, keepDays, keepLatest);
    }
    if (keepDays == 0) keepDays = 1;

    const bool markerEncrypted = IsRepoEncrypted(repoRoot);
    const bool encryptedChunks = RepoHasEncryptedChunksBestEffort(repoRoot);
    if (encryptedChunks && !markerEncrypted) {
      throw std::runtime_error("Repo appears to contain encrypted chunks but repo.encrypted marker is missing or invalid. Repo is inconsistent and cannot be safely repacked.");
    }
    if (markerEncrypted && args.passwordSource.empty() && !escrowUnlock.has_value()) {
      throw std::runtime_error(
          "Repo is encrypted but no decryption key supplied (missing --password). "
          "BSAFE does not prompt. Use --password env:VAR, --password file:path, --password stdin, or --password <literal>, "
          "or offline unlock with --recovery-escrow (--escrow-file) and --recovery-password, or the same passphrase via --password.");
    }

    // Recover unfinished repack if present
    {
      fs::path stageRoot = RepoDataDir(repoRoot) / "repack_tmp";
      fs::path ready = stageRoot / "READY";
      if (fs::exists(stageRoot)) {
        if (fs::exists(ready)) {
          Log::Info("repack", "Found unfinished repack_tmp with READY marker. Completing swap.");
          std::cout << "Found unfinished repack_tmp with READY marker. Completing swap.\n";
          CompleteRepackSwap(repoRoot, stageRoot);
        } else {
          std::error_code ec;
          fs::remove_all(stageRoot, ec);
        }
      }
    }

    // Determine which manifests to keep
    std::unordered_set<std::wstring> keepMan;
    collect_keep_manifests(repoRoot, keepDays, keepLatest, keepMan);

    // Walk parent chains: every ancestor of a kept delta must also be kept,
    // otherwise the chain is broken and the delta is unrestorable.
    // Re-run after collect_keep_manifests (which may pin last-snapshot leaves
    // via B3) so those leaves' parents are not dropped from the live chunk set.
    {
      fs::path manDir2 = RepoManifestsDir(repoRoot);
      std::vector<std::wstring> toWalk(keepMan.begin(), keepMan.end());
      for (size_t i = 0; i < toWalk.size(); ++i) {
        fs::path mp = manDir2 / fs::path(toWalk[i]);
        if (!fs::exists(mp)) continue;
        ManifestMeta m = ReadManifestMeta(mp);
        if (!m.parent.empty()) {
          // Audit (H4): keepMan keys are bare FILENAMES (collect_keep_manifests
          // inserts p.filename()), and the deletion/keep checks below compare on
          // filename. m.parent may carry path separators, so normalize to the
          // filename like cmd_gc.cpp does; otherwise an ancestor could fail to
          // match keepMan and be pruned, breaking the chain (data loss).
          std::wstring pw = fs::path(widen(m.parent)).filename().wstring();
          if (!pw.empty() && keepMan.insert(pw).second) {
            toWalk.push_back(pw);
          }
        }
      }
    }

    // Collect live chunk SHAs as the union of the OWN entries of every manifest
    // reachable from a kept manifest (kept leaf + ancestors), reading each file
    // once. This mirrors cmd_gc.cpp:
    //   * Efficiency: avoids ManifestChain::Resolve's per-leaf full chain
    //     re-walk (O(K^2) for long delta chains).
    //   * Deep chains: Resolve defaults to unlimited depth (loop detection only);
    //     this walk matches that posture so rempack of a long delta chain succeeds.
    //   * Safety: unioning own entries over the reachable set is a superset of
    //     the strictly-live set and can never drop a live chunk; ancestors were
    //     already pinned into keepMan above.
    std::unordered_set<ShaKey, ShaHash> live;
    fs::path manDir = RepoManifestsDir(repoRoot);
    uint64_t keptCount = 0;
    {
      std::unordered_set<std::wstring> seen;
      std::vector<std::wstring> stack(keepMan.begin(), keepMan.end());
      std::vector<ManifestEntry> ents;
      while (!stack.empty()) {
        std::wstring name = stack.back();
        stack.pop_back();
        if (!seen.insert(name).second) continue;
        fs::path mp = manDir / fs::path(name);
        if (!fs::exists(mp)) continue;
        keptCount++;
        ents.clear();
        ReadManifestEntries(mp, ents);
        for (const auto& e : ents) {
          ShaKey k; k.b = e.sha;
          live.insert(k);
        }
        ManifestMeta m = ReadManifestMeta(mp);
        if (!m.parent.empty()) {
          std::wstring pw = fs::path(widen(m.parent)).filename().wstring();
          if (!pw.empty() && seen.find(pw) == seen.end()) stack.push_back(pw);
        }
      }
    }

    // Stage repo
    fs::path stageRoot, stagePacks, stageIndex;
    stage_dirs(repoRoot, stageRoot, stagePacks, stageIndex);
    fs::path ready = stageRoot / "READY";

    DecryptionKeyGuard keyGuard;
    const std::array<uint8_t, 32>* encryptionKeyPtr = nullptr;
    if (!args.passwordSource.empty() && PasswordSourceIsLiteral(args.passwordSource) && IsRepoEncrypted(repoRoot)) {
      Log::Warn("repack", kPasswordCliWarn);
      if (!args.telemetryOutput) std::cerr << kPasswordCliWarn << "\n";
    }
    if (LoadDecryptionKeyIfNeeded(repoRoot, args.passwordSource, keyGuard)) encryptionKeyPtr = &keyGuard.key;

    // Use PackStore pointed at stageRoot by temporarily treating stageRoot as repo root.
    const uint64_t packMaxBytes = (uint64_t)args.packMiB * 1024ull * 1024ull;
    PackStore out(stageRoot, packMaxBytes, !args.noCompress, encryptionKeyPtr);
    IndexReader idx(repoRoot);

    // Copy each unique live chunk once
    uint64_t copied = 0;
    uint64_t bytes = 0;
    const uint8_t* decryptionKey = encryptionKeyPtr ? encryptionKeyPtr->data() : nullptr;
    for (const auto& k : live) {
      ChunkLoc loc{};
      if (!idx.TryGet(k.b, loc)) {
        throw std::runtime_error("Live chunk missing from index; cannot repack");
      }
      fs::path packPath = PackPath(repoRoot, loc.packId);
      UniqueHandle hp(CreateFileW(packPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
      if (!hp) { DWORD e = GetLastError(); throw std::runtime_error("Open pack failed: " + narrow(winerr(e))); }
      std::vector<uint8_t> buf(loc.length);
      ReadChunkPayload(hp.get(), loc, buf.data(), decryptionKey);

      bool storedNew=false;
      out.Put(k.b, buf.data(), loc.length, &storedNew);
      copied++;
      bytes += loc.length;
    }

    // out destructor seals packs and writes stage index checksum
    {
      std::ofstream f(ready, std::ios::binary | std::ios::trunc);
      f << "ready\n";
      f.flush();
    }
    // Swap staged packs/index into place (transactional)
    CompleteRepackSwap(repoRoot, stageRoot);

    Log::Info("repack", "REPACK complete keptManifests=" + std::to_string(keptCount) + " uniqueChunks=" + std::to_string(copied) + " bytesCopied=" + std::to_string(bytes));
    if (args.telemetryOutput) {
      Machine::result_ok(true);
      Machine::key(true, "keptManifests", keptCount);
      Machine::key(true, "uniqueChunks", copied);
      Machine::key(true, "bytesCopied", bytes);
    } else {
      std::cout << "REPACK complete\n";
      std::cout << "keptManifests=" << keptCount << "\n";
      std::cout << "uniqueChunks=" << copied << "\n";
      std::cout << "bytesCopied=" << bytes << "\n";
    }
    {
      auto t1 = std::chrono::steady_clock::now();
      report.finishedUtc = narrow(iso_utc_now());
      report.durationSeconds = (uint64_t)std::chrono::duration_cast<std::chrono::seconds>(t1 - t0).count();
      report.bytesProcessed = bytes;
      report.itemsKept = keptCount;
      report.result = "success";
      Report::Submit(repoRoot, report);
    }
    { Report::ActivityEvent ae; ae.operation="repack"; ae.status="success";
      ae.machine=report.machine; ae.planName=activityPlan; ae.timestampUtc=report.finishedUtc;
      ae.bytesProcessed=report.bytesProcessed;
      Report::PushActivity(repoRoot, ae); }
    return 0;

  } catch (const std::exception& ex) {
    Log::Error("repack", ex.what());
    if (args.telemetryOutput) Machine::result_fail(true, ex.what());
    {
      auto t1 = std::chrono::steady_clock::now();
      report.finishedUtc = narrow(iso_utc_now());
      report.durationSeconds = (uint64_t)std::chrono::duration_cast<std::chrono::seconds>(t1 - t0).count();
      report.result = "failure";
      report.errorMessage = ex.what();
      if (!args.repo.empty()) Report::Submit(fs::path(args.repo), report);
    }
    { Report::ActivityEvent ae; ae.operation="repack"; ae.status="failure";
      ae.machine=report.machine; ae.planName=activityPlan; ae.errorMessage=ex.what();
      ae.timestampUtc=report.finishedUtc;
      if (!args.repo.empty()) Report::PushActivity(fs::path(args.repo), ae); }
    return 2;
  }
}
