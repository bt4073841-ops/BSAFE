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
#include <regex>
#include <unordered_set>
#include <unordered_map>
#include <vector>

struct ShaKey {
  std::array<uint8_t,32> b{};
  bool operator==(const ShaKey& o) const noexcept { return b == o.b; }
};

static void CompleteRepackSwap(const fs::path& repoRoot, const fs::path& stageRoot) {
  fs::path stagePacks = stageRoot / "packs";
  fs::path stageIndex = stageRoot / "index.bsi";
  fs::path stageChk   = stageRoot / "index.bsi.chk";
  fs::path ready      = stageRoot / "READY";

  if (!fs::exists(ready) || !fs::exists(stagePacks) || !fs::exists(stageIndex)) {
    throw std::runtime_error("repack_tmp is missing READY/packs/index.bsi; cannot complete swap");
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

  // Move old repo state to backup (if present)
  if (fs::exists(oldPacks)) fs::rename(oldPacks, bakPacks);
  if (fs::exists(oldIndex)) fs::rename(oldIndex, bakIndex);
  if (fs::exists(oldChk))   fs::rename(oldChk,   bakChk);

  // Move staged into place
  fs::rename(stagePacks, oldPacks);
  fs::rename(stageIndex, oldIndex);
  if (fs::exists(stageChk)) fs::rename(stageChk, oldChk);

  // Cleanup staging directory
  std::error_code ec;
  fs::remove_all(stageRoot, ec);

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

  std::regex diskmetaRg("\"diskmeta_manifest\"\\s*:\\s*\"([^\"]*)\"");
  std::smatch dm;
  if (std::regex_search(txt, dm, diskmetaRg)) outDiskMeta = fs::path(widen(dm[1].str()));

  std::regex manRg("\"manifest\"\\s*:\\s*\"([^\"]*)\"");
  auto it = std::sregex_iterator(txt.begin(), txt.end(), manRg);
  auto end = std::sregex_iterator();
  for (; it != end; ++it) outManifests.push_back(fs::path(widen((*it)[1].str())));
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

  for (const auto& de : fs::directory_iterator(manDir)) {
    if (!de.is_regular_file()) continue;
    fs::path p = de.path();
    if (p.extension() != ".bsm") continue;

    ManifestMeta m = ReadManifestMeta(p);
    bool keep = false;
    std::tm tm{};
    if (ParseIsoTimestamp(m.ts, tm)) keep = (TimeUtcFromTm(tm) >= cutoff);
    else keep = (TimeTFromFileTime(fs::last_write_time(p)) >= cutoff);

    if (keep) keepSet.insert(p.filename().wstring());
  }

  // Disk backups reference volume manifests and optional diskmeta manifests.
  // Keep those references as roots so repack preserves all required chunks.
  fs::path disksDir = RepoDisksDir(repoRoot);
  if (!fs::exists(disksDir)) return;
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
  report.machine = narrow(get_machine_name());
  report.startedUtc = narrow(iso_utc_now());
  auto t0 = std::chrono::steady_clock::now();

  // Notify dashboard: repack starting
  if (!args.repo.empty()) {
    Report::ActivityEvent ae; ae.operation="repack"; ae.status="running";
    ae.machine=report.machine; ae.timestampUtc=report.startedUtc;
    Report::PushActivity(fs::path(args.repo), ae);
  }

  try {
    ConnectIfRequested(args);
    fs::path repoRoot(args.repo);
    if (repoRoot.empty()) throw std::runtime_error(kRepoRequiredMsg);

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
    {
      fs::path manDir2 = RepoManifestsDir(repoRoot);
      std::vector<std::wstring> toWalk(keepMan.begin(), keepMan.end());
      for (size_t i = 0; i < toWalk.size(); ++i) {
        fs::path mp = manDir2 / fs::path(toWalk[i]);
        if (!fs::exists(mp)) continue;
        ManifestMeta m = ReadManifestMeta(mp);
        if (!m.parent.empty()) {
          std::wstring pw = widen(m.parent);
          if (keepMan.insert(pw).second) {
            toWalk.push_back(pw);
          }
        }
      }
    }

    // Collect live chunk SHAs from kept manifests
    std::unordered_set<ShaKey, ShaHash> live;
    fs::path manDir = RepoManifestsDir(repoRoot);
    uint64_t keptCount = 0;
    for (const auto& wname : keepMan) {
      fs::path mp = manDir / fs::path(wname);
      if (!fs::exists(mp)) continue;
      keptCount++;
      auto chain = ManifestChain::Resolve(repoRoot, mp);
      for (const auto& e : chain.resolvedEntriesByOffset) {
        ShaKey k; k.b = e.sha;
        live.insert(k);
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
      ae.machine=report.machine; ae.timestampUtc=report.finishedUtc;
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
      ae.machine=report.machine; ae.errorMessage=ex.what(); ae.timestampUtc=report.finishedUtc;
      if (!args.repo.empty()) Report::PushActivity(fs::path(args.repo), ae); }
    return 2;
  }
}
