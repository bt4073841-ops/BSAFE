#include "cmd_gc.h"

#include "bsafe_common.h"
#include "bsafe_crypto.h"
#include "bsafe_log.h"
#include "bsafe_machine_output.h"
#include "bsafe_net.h"
#include "bsafe_format.h"
#include "bsafe_manifest_chain.h"
#include "bsafe_recovery.h"
#include "bsafe_repo.h"
#include "bsafe_report.h"

#include <fstream>
#include <sstream>
#include <iostream>
#include <unordered_set>
#include <unordered_map>
#include <vector>

static uint32_t index_record_crc(const IndexRecord& rec) {
  return crc32(reinterpret_cast<const uint8_t*>(&rec), sizeof(IndexRecord) - sizeof(uint32_t));
}
static uint32_t index_record_v2_crc(const IndexRecordV2& rec) {
  return crc32(reinterpret_cast<const uint8_t*>(&rec), sizeof(IndexRecordV2) - sizeof(uint32_t));
}

struct ShaKey {
  std::array<uint8_t,32> b{};
  bool operator==(const ShaKey& o) const noexcept { return b == o.b; }
};
struct ShaKeyHash {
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

// Audit W5.6: previously this used std::regex with a `[^"]*` pattern, which
// silently truncated values that contained an escaped quote. A volume label
// like `Backup of "C:"` would split the manifest list and could leak
// referenced packs into GC's "garbage" set. We now use the project's
// JSON-aware string finder which honours `\"` and `\\` correctly.
static void collect_disk_manifest_refs(const fs::path& diskManifestPath,
                                      std::vector<fs::path>& outManifests,
                                      fs::path& outDiskMeta)
{
  std::string txt = slurp_text(diskManifestPath);

  std::string dm = JsonStringFindFirst(txt, "diskmeta_manifest");
  if (!dm.empty()) outDiskMeta = fs::path(widen(dm));

  for (const auto& v : JsonStringFindAll(txt, "manifest")) {
    if (!v.empty()) outManifests.push_back(fs::path(widen(v)));
  }
}

static void write_gc_log(const fs::path& repoRoot, const std::wstring& ts, const std::string& body) {
  fs::path gcDir = RepoGcDir(repoRoot);
  ensure_dir(gcDir);
  fs::path p = gcDir / (L"gc-" + ts + L".log");
  std::ofstream f(p, std::ios::binary | std::ios::trunc);
  f << body;
  f.flush();
}

// Periodic full-sweep bookkeeping for the GC early-out (efficiency). GC runs
// after every backup, but with a retention window far longer than the backup
// interval most runs have nothing to expire. We skip the expensive live-set
// rebuild + index rewrite on those runs, and use this marker to still force a
// full sweep roughly once a day so crash-orphan packs are eventually reclaimed.
static constexpr int64_t kGcFullSweepIntervalSec = 24 * 60 * 60;

static int64_t read_gc_last_full_sweep(const fs::path& repoRoot) {
  fs::path p = RepoGcDir(repoRoot) / L"gc_last_full.txt";
  std::ifstream f(p);
  if (!f) return 0;
  int64_t v = 0;
  f >> v;
  return f ? v : 0;
}
static void write_gc_last_full_sweep(const fs::path& repoRoot, int64_t whenUnix) {
  fs::path gcDir = RepoGcDir(repoRoot);
  ensure_dir(gcDir);
  fs::path p = gcDir / L"gc_last_full.txt";
  std::ofstream f(p, std::ios::trunc);
  if (f) f << whenUnix;
}

namespace {

// Telemetry + cancel surface for a single GC run. Retention used to run totally
// dark: no PHASE/PROGRESS lines, so a long GC on a slow/SMB repo was
// indistinguishable from a hung process to both the service watchdog and the
// UI (which kept showing the last, now-stale, backup ETA). This centralizes the
// "announce a phase", "beat the liveness heartbeat", and "should we stop"
// decisions so every GC stage cooperates with cancellation and the watchdog the
// same way.
struct GcTelemetry {
  bool enabled = false;                       // mirror of telemetryOutput
  const std::function<bool()>* cancel = nullptr;
  ULONGLONG lastBeatTick = 0;

  void phase(const char* name, uint64_t cur = 0, uint64_t total = 0) {
    Machine::phase(enabled, name, cur, total);
    Log::Info("gc", std::string("phase: ") + name);
    lastBeatTick = 0;  // let the next beat emit promptly after a phase change
  }

  // Throttled liveness signal. A PROGRESS line whose counter advances resets the
  // service watchdog's no-progress timer, so a GC that is genuinely working never
  // trips the stall kill, while one that truly wedges eventually does.
  void beat(uint64_t cur, uint64_t total) {
    if (!enabled) return;
    ULONGLONG now = GetTickCount64();
    if (lastBeatTick != 0 && now - lastBeatTick < 750) return;
    lastBeatTick = now;
    Machine::progress(true, cur, total);
  }

  bool cancelled() const { return cancel && *cancel && (*cancel)(); }
  void throw_if_cancelled() const {
    if (cancelled()) throw std::runtime_error("GC cancelled before index swap; repo left unchanged");
  }
};

}  // namespace

// Build the live chunk set as the union of the OWN entries of every manifest
// reachable from a kept manifest (kept leaf + all ancestors via parent), reading
// each manifest file exactly once. See the long correctness/safety note at the
// call site in RunGc for why unioning own-entries over the reachable set is a
// safe superset. Instrumented + cancellable.
static void gc_build_live_set(const fs::path& manDir,
                              const std::unordered_set<std::wstring>& keepMan,
                              std::unordered_set<ShaKey, ShaKeyHash>& live,
                              uint64_t& keptManCount,
                              GcTelemetry& tel) {
  keptManCount = 0;
  std::unordered_set<std::wstring> liveWalkSeen;
  std::vector<std::wstring> stack(keepMan.begin(), keepMan.end());
  std::vector<::ManifestEntry> ents;  // global manifest-format type (RunGc has a local ManifestEntry)
  while (!stack.empty()) {
    tel.throw_if_cancelled();
    std::wstring name = stack.back();
    stack.pop_back();
    if (!liveWalkSeen.insert(name).second) continue;
    fs::path p = manDir / fs::path(name);
    if (!fs::exists(p)) continue;
    keptManCount++;
    tel.beat(keptManCount, keepMan.size());
    ents.clear();
    ReadManifestEntries(p, ents);
    for (const auto& e : ents) {
      ShaKey k; k.b = e.sha;
      live.insert(k);
    }
    ManifestMeta m = ReadManifestMeta(p);
    if (!m.parent.empty()) {
      std::wstring pw = fs::path(widen(m.parent)).filename().wstring();
      if (!pw.empty() && liveWalkSeen.find(pw) == liveWalkSeen.end()) stack.push_back(pw);
    }
  }
}

// Rewrite index.bsi keeping only records whose SHA is live. In dry-run nothing is
// written but livePacks/keptRecs/totalRecs are still computed for the preview.
// Instrumented + cancellable: cancel is honored only up to (not during) the
// caller's atomic swap, so the repo is never left with a half-written index.
static void gc_rewrite_index(const fs::path& idxPath, const fs::path& idxTmp, bool dryRun,
                             const std::unordered_set<ShaKey, ShaKeyHash>& live,
                             std::unordered_map<uint32_t, uint64_t>& livePacks,
                             uint64_t& keptRecs, uint64_t& totalRecs,
                             GcTelemetry& tel) {
  livePacks.clear();
  keptRecs = 0;
  totalRecs = 0;

  UniqueHandle hIn(CreateFileW(idxPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!hIn) { DWORD e = GetLastError(); throw std::runtime_error("Open index failed: " + narrow(winerr(e))); }
  UniqueHandle hOut;
  if (!dryRun) {
    hOut.reset(CreateFileW(idxTmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!hOut) { DWORD e = GetLastError(); throw std::runtime_error("Create temp index failed: " + narrow(winerr(e))); }
  }

  uint32_t fileMagic = 0;
  DWORD got = 0;
  if (!ReadFile(hIn.get(), &fileMagic, sizeof(fileMagic), &got, nullptr) || got != sizeof(fileMagic))
    throw std::runtime_error("Index file empty or unreadable");

  if (fileMagic == kIndexFileMagicV2) {
    uint32_t version = 0;
    if (!ReadFile(hIn.get(), &version, sizeof(version), &got, nullptr) || got != sizeof(version))
      throw std::runtime_error("Index v2 header truncated");
    const uint32_t header[2] = { kIndexFileMagicV2, version };
    if (!dryRun) {
      DWORD bw = 0;
      if (!WriteFile(hOut.get(), header, sizeof(header), &bw, nullptr) || bw != sizeof(header))
        throw std::runtime_error("Write temp index header failed");
    }
    while (true) {
      IndexRecordV2 rec{};
      if (!ReadFile(hIn.get(), &rec, sizeof(rec), &got, nullptr)) break;
      if (got != sizeof(rec)) break;
      totalRecs++;
      if ((totalRecs & 0x3FFF) == 0) { tel.throw_if_cancelled(); tel.beat(keptRecs, totalRecs); }
      if (rec.magic != kIndexMagic) continue;
      if (index_record_v2_crc(rec) != rec.crc) continue;
      ShaKey k{};
      memcpy(k.b.data(), rec.sha, 32);
      if (live.find(k) == live.end()) continue;
      if (!dryRun) {
        DWORD bw = 0;
        if (!WriteFile(hOut.get(), &rec, sizeof(rec), &bw, nullptr) || bw != sizeof(rec))
          throw std::runtime_error("Write temp index failed");
      }
      keptRecs++;
      livePacks[rec.packId] += 1;
    }
  } else {
    IndexRecord rec{};
    rec.magic = fileMagic;
    const size_t firstRecRest = sizeof(IndexRecord) - sizeof(uint32_t);
    if (ReadFile(hIn.get(), &rec.sha, (DWORD)firstRecRest, &got, nullptr) && got == firstRecRest) {
      totalRecs++;
      if (rec.magic == kIndexMagic && index_record_crc(rec) == rec.crc) {
        ShaKey k{};
        memcpy(k.b.data(), rec.sha, 32);
        if (live.find(k) != live.end()) {
          if (!dryRun) {
            DWORD bw = 0;
            if (!WriteFile(hOut.get(), &rec, sizeof(rec), &bw, nullptr) || bw != sizeof(rec))
              throw std::runtime_error("Write temp index failed");
          }
          keptRecs++;
          livePacks[rec.packId] += 1;
        }
      }
    }
    while (true) {
      if (!ReadFile(hIn.get(), &rec, sizeof(rec), &got, nullptr)) break;
      if (got != sizeof(rec)) break;
      totalRecs++;
      if ((totalRecs & 0x3FFF) == 0) { tel.throw_if_cancelled(); tel.beat(keptRecs, totalRecs); }
      if (rec.magic != kIndexMagic) continue;
      if (index_record_crc(rec) != rec.crc) continue;
      ShaKey k{};
      memcpy(k.b.data(), rec.sha, 32);
      if (live.find(k) == live.end()) continue;
      if (!dryRun) {
        DWORD bw = 0;
        if (!WriteFile(hOut.get(), &rec, sizeof(rec), &bw, nullptr) || bw != sizeof(rec))
          throw std::runtime_error("Write temp index failed");
      }
      keptRecs++;
      livePacks[rec.packId] += 1;
    }
  }
}

int RunGc(const fs::path& repoRoot, uint32_t keepDays, bool keepLatest, bool telemetryOutput,
          const GcOptions& opts) {
  GcTelemetry tel;
  tel.enabled = telemetryOutput;
  tel.cancel = opts.shouldCancel ? &opts.shouldCancel : nullptr;
  tel.phase("gc_lock");
  RepoLock lock(repoRoot);

  // SAFETY (B2): clamp at every entry point. A 0 here would make cutoff == now, which
  // age-prunes nearly everything. CLI clamps but config XML / plans do not, and the
  // run_gc_after_backup_if_requested path calls us directly.
  if (keepDays == 0) keepDays = 1;

  fs::path manDir = RepoManifestsDir(repoRoot);
  if (!fs::exists(manDir)) throw std::runtime_error("manifests directory not found");

  std::time_t now = std::time(nullptr);
  std::time_t cutoff = now - (std::time_t)keepDays * 24 * 60 * 60;

  // keepMan keys are FILENAMES relative to manifests/. The deletion loop later
  // matches on p.filename().wstring(); inserting full paths (as the previous
  // implementation did via ReadLatestPointer) silently broke keepLatest.
  std::unordered_set<std::wstring> keepMan;
  std::unordered_set<std::wstring> keepDisk;

  // SAFETY (B1): pin the latest manifest by FILENAME, not full path.
  std::wstring currentLatestFilename;
  if (keepLatest) {
    fs::path latest;
    if (ReadLatestPointer(repoRoot, latest)) {
      currentLatestFilename = latest.filename().wstring();
      keepMan.insert(currentLatestFilename);
    }
  } else {
    fs::path latest;
    if (ReadLatestPointer(repoRoot, latest)) currentLatestFilename = latest.filename().wstring();
  }

    // Group manifests by volume so we can enforce the "never delete the last surviving
    // snapshot for a volume" guard regardless of age.
    struct ManifestEntry {
      fs::path path;
      std::wstring filename;
      std::wstring volume;
      std::time_t when = 0;
      bool keep = false;
    };
    std::vector<ManifestEntry> allManifests;

    tel.phase("gc_scan");
    uint64_t scanned = 0;
    for (const auto& de : fs::directory_iterator(manDir)) {
      if (!de.is_regular_file()) continue;
      fs::path p = de.path();
      if (p.extension() != ".bsm") continue;

      tel.throw_if_cancelled();
      tel.beat(++scanned, 0);
      ManifestMeta m = ReadManifestMeta(p);
      std::tm tm{};
      std::time_t when = 0;
      if (ParseIsoTimestamp(m.ts, tm)) when = TimeUtcFromTm(tm);
      else when = TimeTFromFileTime(fs::last_write_time(p));

      bool keep = (when >= cutoff);
      if (keep) keepMan.insert(p.filename().wstring());

      ManifestEntry me;
      me.path = p;
      me.filename = p.filename().wstring();
      me.volume = widen(m.volume);
      me.when = when;
      me.keep = keep;
      allManifests.push_back(std::move(me));
    }

    fs::path disksDir = RepoDisksDir(repoRoot);
    if (fs::exists(disksDir)) {
      for (const auto& de : fs::directory_iterator(disksDir)) {
        if (!de.is_regular_file()) continue;
        fs::path p = de.path();
        if (p.extension() != ".bdm") continue;

        auto ftime = fs::last_write_time(p);
        if (TimeTFromFileTime(ftime) < cutoff) continue;

        keepDisk.insert(p.filename().wstring());

        std::vector<fs::path> refs;
        fs::path diskMeta;
        collect_disk_manifest_refs(p, refs, diskMeta);
        // Disk manifest refs are stored as bare filenames; normalize defensively.
        if (!diskMeta.empty()) keepMan.insert(fs::path(diskMeta).filename().wstring());
        for (const auto& r : refs) keepMan.insert(fs::path(r).filename().wstring());
      }
    }

    // Walk parent chains of every kept manifest and protect all ancestors.
    // Without this, GC could delete a base manifest that a kept delta depends on,
    // breaking the chain and making the delta unrestorable.
    //
    // Audit (C1, data loss): this MUST be re-run after every later mutation of
    // keepMan. The previous code ran the walk exactly once, before the
    // last-snapshot guard below. When a volume's snapshots were all older than
    // keepDays and keepLatest=false, the guard pinned the newest delta leaf but
    // its parent .bsm files were never re-walked, so they landed in
    // manifestsToDelete. The chunks survived the current run (the live-set walk
    // still reads the chain), but deleting the parent manifest files left the
    // pinned leaf unrestorable on the next run. We now wrap the walk in a lambda
    // and call it to a fixpoint after each keepMan mutation.
    auto pin_ancestor_manifests = [&]() {
      std::vector<std::wstring> toWalk(keepMan.begin(), keepMan.end());
      for (size_t i = 0; i < toWalk.size(); ++i) {
        fs::path p = manDir / fs::path(toWalk[i]);
        if (!fs::exists(p)) continue;
        ManifestMeta m = ReadManifestMeta(p);
        if (!m.parent.empty()) {
          std::wstring pw = fs::path(widen(m.parent)).filename().wstring();
          if (keepMan.insert(pw).second) {
            toWalk.push_back(pw); // newly added, walk its parent too
          }
        }
      }
    };
    pin_ancestor_manifests();

    // SAFETY (B3): never let a volume end up with zero snapshots in the repo.
    // For every volume that has at least one manifest on disk, ensure at least
    // one is in keepMan. If GC would otherwise empty a volume, pin its newest
    // manifest. Bypass with --allow-empty-repo for explicit "wipe me" runs.
    if (!opts.allowEmptyRepo && !allManifests.empty()) {
      std::unordered_map<std::wstring, const ManifestEntry*> newestPerVolume;
      std::unordered_map<std::wstring, bool> volumeHasKept;
      for (const auto& m : allManifests) {
        const std::wstring& vol = m.volume;
        if (keepMan.find(m.filename) != keepMan.end()) volumeHasKept[vol] = true;
        else (void)volumeHasKept[vol];  // ensure the key exists with a default of false
        auto it = newestPerVolume.find(vol);
        if (it == newestPerVolume.end() || m.when > it->second->when) newestPerVolume[vol] = &m;
      }
      for (const auto& kv : volumeHasKept) {
        if (kv.second) continue;
        auto it = newestPerVolume.find(kv.first);
        if (it == newestPerVolume.end() || !it->second) continue;
        const std::wstring& f = it->second->filename;
        if (keepMan.insert(f).second) {
          Log::Warn("gc", "Last-snapshot guard: pinning newest manifest " + narrow(f) +
                          " for volume '" + narrow(kv.first) + "' (would have been pruned by retention).");
        }
      }
    }

    // C1: the last-snapshot guard may have pinned manifests whose ancestors are
    // not yet in keepMan. Re-pin ancestors to a fixpoint so a pinned delta leaf
    // never has its parents deleted out from under it.
    pin_ancestor_manifests();

    // Plan deletions before doing anything destructive (B5: build live set first).
    std::vector<fs::path> manifestsToDelete;
    for (const auto& de : fs::directory_iterator(manDir)) {
      if (!de.is_regular_file()) continue;
      fs::path p = de.path();
      if (p.extension() != ".bsm") continue;
      if (keepMan.find(p.filename().wstring()) != keepMan.end()) continue;
      manifestsToDelete.push_back(p);
    }

    // Cheap GC early-out (efficiency: retention window >> backup interval).
    // GC runs after every backup, but most runs under a long retention window
    // have nothing aged past the cutoff. If no .bsm and no .bdm is being pruned,
    // there is no reference to remove, so no previously-live pack can become
    // garbage; the only thing a full run would still reclaim is a crash-orphan
    // pack from an incomplete backup. Skip the expensive live-set rebuild, full
    // index rewrite, and pack-directory scan on those runs, but force a full
    // sweep about once a day (kGcFullSweepIntervalSec) so orphans are still
    // collected. Dry-run always does the full analysis so previews stay honest.
    bool anyDiskToDelete = false;
    if (fs::exists(disksDir)) {
      for (const auto& de : fs::directory_iterator(disksDir)) {
        if (!de.is_regular_file()) continue;
        fs::path p = de.path();
        if (p.extension() != ".bdm") continue;
        if (keepDisk.find(p.filename().wstring()) != keepDisk.end()) continue;
        auto ftime = fs::last_write_time(p);
        if (TimeTFromFileTime(ftime) >= cutoff) continue;
        anyDiskToDelete = true;
        break;
      }
    }
    const std::time_t nowUnix = std::time(nullptr);
    const bool fullSweepDue =
        (nowUnix - (std::time_t)read_gc_last_full_sweep(repoRoot)) >= kGcFullSweepIntervalSec;
    if (!opts.dryRun && !opts.forceFullSweep && manifestsToDelete.empty() && !anyDiskToDelete && !fullSweepDue) {
      std::ostringstream rep;
      rep << "GC REPORT (early-out: nothing to prune)\n";
      rep << "keepDays=" << keepDays << "\n";
      rep << "keepLatest=" << (keepLatest ? "true" : "false") << "\n";
      rep << "keptManifests=" << keepMan.size() << "\n";
      rep << "deletedManifests=0\n";
      rep << "deletedPacks=0\n";
      rep << "deletedDiskManifests=0\n";
      Log::Info("gc", "GC early-out: no manifests or disk manifests expired this run; "
                      "skipped live-set rebuild and index rewrite (next full sweep when due).");
      if (telemetryOutput) {
        Machine::result_ok(true);
        Machine::key(true, "deletedManifests", (uint64_t)0);
        Machine::key(true, "deletedPacks", (uint64_t)0);
        Machine::key(true, "earlyOut", "true");
      } else {
        std::cout << rep.str();
      }
      return 0;
    }

    // Build the live chunk set as the union of the OWN entries of every manifest
    // reachable from a kept manifest (kept leaf + all ancestors via parent),
    // reading each manifest file exactly once.
    //
    // Efficiency (was O(K^2)): the previous implementation called
    // ManifestChain::Resolve() once per kept manifest, and Resolve re-walks the
    // full parent chain on every call. With K retained delta snapshots that is
    // ~K(K+1)/2 manifest reads -- e.g. a 90-day window of hourly delta backups
    // (~2160 snapshots) is millions of file reads per GC run. Reading each
    // manifest's own entries once (memoized via liveWalkSeen) and unioning the
    // SHAs is O(distinct manifests). For standard (non-delta) incrementals each
    // manifest is self-contained (no parent), so this is identical work to
    // before, just without the redundant chain machinery.
    //
    // Correctness/safety: every chunk in a kept snapshot's resolved view is, by
    // construction, some reachable ancestor's own entry, so unioning own entries
    // over the reachable set is a SUPERSET of the strictly-live set and can
    // never drop a live chunk. Because C1 above already pins every ancestor in
    // keepMan, this superset equals the strictly-live set in the normal case; in
    // a degenerate missing-parent case it errs toward keeping data, never toward
    // deleting it. The parent reference is normalized to a bare filename (same
    // rule as ManifestChain) so it cannot escape the manifests directory, and
    // liveWalkSeen also serves as loop protection.
    tel.phase("gc_liveset");
    std::unordered_set<ShaKey, ShaKeyHash> live;
    uint64_t keptManCount = 0;
    gc_build_live_set(manDir, keepMan, live, keptManCount, tel);

    // SAFETY (B5): index swap and pack/manifest deletion happen in this order so a
    // crash never leaves a manifest pointing at a deleted pack.
    //   1. rewrite index (temp + rename) so survivors are reachable
    //   2. delete pruned manifests
    //   3. delete unreferenced packs
    //   4. delete pruned disk manifests
    //   5. repoint <latest> if the current latest got pruned (B4)

    fs::path idxPath = RepoIndexPath(repoRoot);
    if (!fs::exists(idxPath)) throw std::runtime_error("index.bsi not found");

    // In dry-run we still need livePacks (to predict pack deletions) but we must not
    // touch the on-disk index. Stream the same scan into a temp counter; for live
    // (non dry-run) we write the rewritten index to a temp file before swapping.
    tel.phase("gc_index");
    fs::path idxTmp = idxPath; idxTmp += L".tmp";
    std::unordered_map<uint32_t,uint64_t> livePacks;
    uint64_t keptRecs = 0;
    uint64_t totalRecs = 0;
    gc_rewrite_index(idxPath, idxTmp, opts.dryRun, live, livePacks, keptRecs, totalRecs, tel);

    fs::path packsDir = RepoPacksDir(repoRoot);
    uint64_t deletedMan = 0;
    uint64_t deletedPacks = 0;
    uint64_t deletedDisk = 0;

    if (opts.dryRun) {
      // Predict pack deletions without scanning the directory destructively.
      uint64_t plannedPacks = 0;
      if (fs::exists(packsDir)) {
        for (const auto& de : fs::directory_iterator(packsDir)) {
          if (!de.is_regular_file()) continue;
          fs::path p = de.path();
          if (p.extension() != ".bspack") continue;
          std::wstring fname = p.filename().wstring();
          uint32_t id = 0xFFFFFFFFu;
          if (fname.size() >= 6) {
            try { id = (uint32_t)std::stoul(std::wstring(fname.begin(), fname.begin()+6)); } catch (...) { id = 0xFFFFFFFFu; }
          }
          if (id == 0xFFFFFFFFu) continue;
          if (livePacks.find(id) != livePacks.end()) continue;
          plannedPacks++;
        }
      }
      uint64_t plannedDisk = 0;
      if (fs::exists(disksDir)) {
        for (const auto& de : fs::directory_iterator(disksDir)) {
          if (!de.is_regular_file()) continue;
          fs::path p = de.path();
          if (p.extension() != ".bdm") continue;
          if (keepDisk.find(p.filename().wstring()) != keepDisk.end()) continue;
          auto ftime = fs::last_write_time(p);
          if (TimeTFromFileTime(ftime) >= cutoff) continue;
          plannedDisk++;
        }
      }

      std::ostringstream rep;
      rep << "GC DRY-RUN REPORT (no changes made)\n";
      rep << "keepDays=" << keepDays << "\n";
      rep << "keepLatest=" << (keepLatest ? "true" : "false") << "\n";
      rep << "keptManifests=" << keptManCount << "\n";
      rep << "wouldDeleteManifests=" << manifestsToDelete.size() << "\n";
      rep << "indexTotalRecords=" << totalRecs << "\n";
      rep << "indexWouldKeepRecords=" << keptRecs << "\n";
      rep << "wouldDeletePacks=" << plannedPacks << "\n";
      rep << "wouldDeleteDiskManifests=" << plannedDisk << "\n";
      for (const auto& p : manifestsToDelete) {
        rep << "DEL_MAN " << narrow(p.filename().wstring()) << "\n";
      }
      Log::Info("gc", "GC dry-run complete. " + rep.str());
      if (telemetryOutput) {
        Machine::result_ok(true);
        Machine::key(true, "wouldDeleteManifests", manifestsToDelete.size());
        Machine::key(true, "wouldDeletePacks", plannedPacks);
        Machine::key(true, "dryRun", "true");
      } else {
        std::cout << rep.str();
      }
      // Cleanup the temp index that would otherwise hang around.
      std::error_code ec;
      fs::remove(idxTmp, ec);
      return 0;
    }

    // Last safe cancel point: everything above is non-destructive (temp index
    // only). Past the atomic swap we are committed, so honor a cancel request
    // here and leave the repo exactly as we found it (the temp index is removed
    // on the throw path by the caller's cleanup / next run).
    if (tel.cancelled()) {
      std::error_code ecCancel;
      fs::remove(idxTmp, ecCancel);
      throw std::runtime_error("GC cancelled before index swap; repo left unchanged");
    }

    // Step 1: swap the rewritten index into place atomically.
    //
    // The previous implementation did this in two MoveFileEx steps:
    //   (a) MoveFileEx(idxPath -> idxPath.bak)
    //   (b) MoveFileEx(idxTmp  -> idxPath)
    // A crash, kill, or power loss BETWEEN (a) and (b) left the repo with
    // NO live `index.bsi` -- only `.bak` and possibly `.tmp` -- so restore
    // and verify could not find any index until manual recovery. NTFS lets
    // us do this in a single atomic step: MoveFileEx with both
    // MOVEFILE_REPLACE_EXISTING and MOVEFILE_WRITE_THROUGH renames the new
    // file into place and replaces the old one in one transaction. We still
    // keep a `.bak` copy of the previous index for forensic recovery, but
    // we create it by COPYing first (non-atomic, but only used for human
    // recovery) and only then do the single atomic swap.
    fs::path idxBak = idxPath; idxBak += L".bak";
    std::error_code ec;
    fs::remove(idxBak, ec);
    if (fs::exists(idxPath, ec)) {
      // Copy is best-effort: a failure here is not fatal because the .bak
      // file is for forensic / recovery use only, not for normal operation.
      // The atomic rename below is what guarantees the repo always has a
      // live index.bsi after this step.
      fs::copy_file(idxPath, idxBak,
                    fs::copy_options::overwrite_existing, ec);
      if (ec) {
        // Continue without .bak; the operator loses the forensic copy but
        // the swap itself is still safe.
        ec.clear();
      }
    }
    if (!MoveFileExW(idxTmp.c_str(), idxPath.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
      DWORD e = GetLastError();
      throw std::runtime_error("MoveFileEx index swap failed: " + narrow(winerr(e)));
    }

    // Step 2: delete pruned manifest files (after index swap so the index never
    // describes a chunk reachable only through a deleted manifest). No cancel
    // checks from here on: the index is already swapped, so finishing the sweep
    // only ever reclaims space and never risks correctness. A cancel mid-sweep
    // would just leave stray unreferenced packs for the next run to collect.
    tel.phase("gc_manifests", 0, manifestsToDelete.size());
    for (const auto& p : manifestsToDelete) {
      std::error_code ec2;
      fs::remove(p, ec2);
      if (!ec2) deletedMan++;
      tel.beat(deletedMan, manifestsToDelete.size());
    }

    // Step 3: delete unreferenced pack files.
    tel.phase("gc_packs");
    if (fs::exists(packsDir)) {
      for (const auto& de : fs::directory_iterator(packsDir)) {
        if (!de.is_regular_file()) continue;
        fs::path p = de.path();
        if (p.extension() != ".bspack") continue;

        std::wstring fname = p.filename().wstring();
        uint32_t id = 0xFFFFFFFFu;
        if (fname.size() >= 6) {
          try { id = (uint32_t)std::stoul(std::wstring(fname.begin(), fname.begin()+6)); } catch (...) { id = 0xFFFFFFFFu; }
        }
        if (id == 0xFFFFFFFFu) continue;
        if (livePacks.find(id) != livePacks.end()) continue;

        std::error_code ec2;
        fs::remove(p, ec2);
        if (!ec2) deletedPacks++;
        tel.beat(deletedPacks, 0);
      }
    }

    // Step 4: delete pruned disk manifests.
    if (fs::exists(disksDir)) {
      for (const auto& de : fs::directory_iterator(disksDir)) {
        if (!de.is_regular_file()) continue;
        fs::path p = de.path();
        if (p.extension() != ".bdm") continue;
        if (keepDisk.find(p.filename().wstring()) != keepDisk.end()) continue;

        auto ftime = fs::last_write_time(p);
        if (TimeTFromFileTime(ftime) >= cutoff) continue;

        std::error_code ec3;
        fs::remove(p, ec3);
        if (!ec3) deletedDisk++;
      }
    }

    // Step 5 (B4): if the current <latest> got pruned, repoint to the newest
    // surviving manifest. Without this, "restore latest" would fail even though
    // other manifests exist.
    tel.phase("gc_finalize");
    bool latestRepointed = false;
    std::wstring repointedTo;
    if (!currentLatestFilename.empty() &&
        keepMan.find(currentLatestFilename) == keepMan.end()) {
      // Find newest surviving manifest.
      fs::path newest;
      std::time_t newestT = 0;
      for (const auto& wname : keepMan) {
        fs::path p = manDir / fs::path(wname);
        if (!fs::exists(p)) continue;
        ManifestMeta m = ReadManifestMeta(p);
        std::tm tm{};
        std::time_t t = ParseIsoTimestamp(m.ts, tm) ? TimeUtcFromTm(tm)
                                                    : TimeTFromFileTime(fs::last_write_time(p));
        if (newest.empty() || t > newestT) { newest = p; newestT = t; }
      }
      if (!newest.empty()) {
        if (Recovery::UpdateLatestInBst(repoRoot, newest.filename())) {
          latestRepointed = true;
          repointedTo = newest.filename().wstring();
          Log::Warn("gc", "Latest pointer was pointing at pruned manifest; repointed to " +
                          narrow(repointedTo));
        } else {
          Log::Error("gc", "Failed to repoint <latest> after pruning the previous latest manifest. "
                            "Restore --latest may fail until the next backup updates it.");
        }
      }
    }

    // Record that a full sweep completed so the early-out can skip subsequent
    // "nothing to prune" runs until the next periodic sweep is due.
    write_gc_last_full_sweep(repoRoot, (int64_t)nowUnix);

    std::ostringstream rep;
    rep << "GC REPORT\n";
    rep << "keepDays=" << keepDays << "\n";
    rep << "keepLatest=" << (keepLatest ? "true" : "false") << "\n";
    rep << "keptManifests=" << keptManCount << "\n";
    rep << "deletedManifests=" << deletedMan << "\n";
    rep << "indexTotalRecords=" << totalRecs << "\n";
    rep << "indexKeptRecords=" << keptRecs << "\n";
    rep << "deletedPacks=" << deletedPacks << "\n";
    rep << "deletedDiskManifests=" << deletedDisk << "\n";
    if (latestRepointed) rep << "latestRepointedTo=" << narrow(repointedTo) << "\n";

    std::wstring ts = iso_utc_now();
    write_gc_log(repoRoot, ts, rep.str());

    Log::Info("gc", "GC complete. " + rep.str());
    if (telemetryOutput) {
      Machine::result_ok(true);
      Machine::key(true, "deletedManifests", deletedMan);
      Machine::key(true, "deletedPacks", deletedPacks);
    } else {
      std::cout << rep.str();
    }
    return 0;
}

int cmd_gc(const Args& args) {
  RunReport report;
  report.operation = "gc";
  report.machine = get_stable_machine_id();
  report.startedUtc = narrow(iso_utc_now());
  auto t0 = std::chrono::steady_clock::now();
  std::string activityPlan = args.planName.empty() ? "default" : args.planName;

  // Notify dashboard: gc starting
  if (!args.repo.empty()) {
    activityPlan = Recovery::ResolvePrimaryPlanName(fs::path(args.repo), args.planName);
    report.planName = activityPlan;
    Report::ActivityEvent ae; ae.operation="gc"; ae.status="running";
    ae.machine=report.machine; ae.planName=activityPlan; ae.timestampUtc=report.startedUtc;
    Report::PushActivity(fs::path(args.repo), ae);
  }

  try {
    ConnectIfRequested(args);

    fs::path repoRoot(args.repo);
    if (repoRoot.empty()) throw std::runtime_error(kRepoRequiredMsg);
    activityPlan = Recovery::ResolvePrimaryPlanName(repoRoot, args.planName);
    report.planName = activityPlan;

    uint32_t keepDays = args.keepDays;
    bool keepLatest = args.keepLatest;
    if (!args.keepDaysExplicit) {
      keepDays = 90;
      keepLatest = true;
      Recovery::ReadEffectiveRepoRetention(repoRoot, keepDays, keepLatest);
    }
    if (keepDays == 0) keepDays = 1;

    GcOptions opts;
    opts.dryRun = args.gcDryRun;
    opts.allowEmptyRepo = args.allowEmptyRepo;
    int rc = RunGc(repoRoot, keepDays, keepLatest, args.telemetryOutput, opts);

    auto t1 = std::chrono::steady_clock::now();
    report.finishedUtc = narrow(iso_utc_now());
    report.durationSeconds = (uint64_t)std::chrono::duration_cast<std::chrono::seconds>(t1 - t0).count();
    report.result = (rc == 0) ? "success" : "failure";
    Report::Submit(repoRoot, report);

    { Report::ActivityEvent ae; ae.operation="gc"; ae.status=report.result;
      ae.machine=report.machine; ae.planName=activityPlan; ae.timestampUtc=report.finishedUtc;
      Report::PushActivity(repoRoot, ae); }
    return rc;
  } catch (const std::exception& ex) {
    Log::Error("gc", ex.what());
    if (args.telemetryOutput) Machine::result_fail(true, ex.what());

    auto t1 = std::chrono::steady_clock::now();
    report.finishedUtc = narrow(iso_utc_now());
    report.durationSeconds = (uint64_t)std::chrono::duration_cast<std::chrono::seconds>(t1 - t0).count();
    report.result = "failure";
    report.errorMessage = ex.what();
    if (!args.repo.empty()) Report::Submit(fs::path(args.repo), report);

    { Report::ActivityEvent ae; ae.operation="gc"; ae.status="failure";
      ae.machine=report.machine; ae.planName=activityPlan; ae.errorMessage=ex.what();
      ae.timestampUtc=report.finishedUtc;
      if (!args.repo.empty()) Report::PushActivity(fs::path(args.repo), ae); }
    return 2;
  }
}
