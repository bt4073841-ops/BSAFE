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
#include <regex>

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

static void write_gc_log(const fs::path& repoRoot, const std::wstring& ts, const std::string& body) {
  fs::path gcDir = RepoGcDir(repoRoot);
  ensure_dir(gcDir);
  fs::path p = gcDir / (L"gc-" + ts + L".log");
  std::ofstream f(p, std::ios::binary | std::ios::trunc);
  f << body;
  f.flush();
}

int RunGc(const fs::path& repoRoot, uint32_t keepDays, bool keepLatest, bool telemetryOutput) {
  RepoLock lock(repoRoot);

  fs::path manDir = RepoManifestsDir(repoRoot);
  if (!fs::exists(manDir)) throw std::runtime_error("manifests directory not found");

  std::time_t now = std::time(nullptr);
  std::time_t cutoff = now - (std::time_t)keepDays * 24 * 60 * 60;

  std::unordered_set<std::wstring> keepMan;
  std::unordered_set<std::wstring> keepDisk;

  if (keepLatest) {
      fs::path latest;
      if (ReadLatestPointer(repoRoot, latest)) keepMan.insert(latest.wstring());
    }

    for (const auto& de : fs::directory_iterator(manDir)) {
      if (!de.is_regular_file()) continue;
      fs::path p = de.path();
      if (p.extension() != ".bsm") continue;

      ManifestMeta m = ReadManifestMeta(p);
      std::tm tm{};
      bool keep = false;
      if (ParseIsoTimestamp(m.ts, tm)) keep = (TimeUtcFromTm(tm) >= cutoff);
      else {
        auto ftime = fs::last_write_time(p);
        keep = (TimeTFromFileTime(ftime) >= cutoff);
      }
      if (keep) keepMan.insert(p.filename().wstring());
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
        if (!diskMeta.empty()) keepMan.insert(diskMeta.wstring());
        for (const auto& r : refs) keepMan.insert(r.wstring());
      }
    }

    // Walk parent chains of every kept manifest and protect all ancestors.
    // Without this, GC could delete a base manifest that a kept delta depends on,
    // breaking the chain and making the delta unrestorable.
    {
      std::vector<std::wstring> toWalk(keepMan.begin(), keepMan.end());
      for (size_t i = 0; i < toWalk.size(); ++i) {
        fs::path p = manDir / fs::path(toWalk[i]);
        if (!fs::exists(p)) continue;
        ManifestMeta m = ReadManifestMeta(p);
        if (!m.parent.empty()) {
          std::wstring pw = widen(m.parent);
          if (keepMan.insert(pw).second) {
            toWalk.push_back(pw); // newly added, walk its parent too
          }
        }
      }
    }

    uint64_t deletedMan = 0;
    for (const auto& de : fs::directory_iterator(manDir)) {
      if (!de.is_regular_file()) continue;
      fs::path p = de.path();
      if (p.extension() != ".bsm") continue;
      if (keepMan.find(p.filename().wstring()) != keepMan.end()) continue;
      std::error_code ec;
      fs::remove(p, ec);
      if (!ec) deletedMan++;
    }

    std::unordered_set<ShaKey, ShaKeyHash> live;
    uint64_t keptManCount = 0;
    for (const auto& wname : keepMan) {
      fs::path p = manDir / fs::path(wname);
      if (!fs::exists(p)) continue;
      keptManCount++;
      auto chain = ManifestChain::Resolve(repoRoot, p);
      for (const auto& e : chain.resolvedEntriesByOffset) {
        ShaKey k; k.b = e.sha;
        live.insert(k);
      }
    }

    fs::path idxPath = RepoIndexPath(repoRoot);
    if (!fs::exists(idxPath)) throw std::runtime_error("index.bsi not found");

    fs::path idxTmp = idxPath; idxTmp += L".tmp";
    UniqueHandle hIn(CreateFileW(idxPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!hIn) { DWORD e = GetLastError(); throw std::runtime_error("Open index failed: " + narrow(winerr(e))); }
    UniqueHandle hOut(CreateFileW(idxTmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!hOut) { DWORD e = GetLastError(); throw std::runtime_error("Create temp index failed: " + narrow(winerr(e))); }

    std::unordered_map<uint32_t,uint64_t> livePacks;
    uint64_t keptRecs = 0;
    uint64_t totalRecs = 0;

    uint32_t fileMagic = 0;
    DWORD got = 0;
    if (!ReadFile(hIn.get(), &fileMagic, sizeof(fileMagic), &got, nullptr) || got != sizeof(fileMagic))
      throw std::runtime_error("Index file empty or unreadable");

    if (fileMagic == kIndexFileMagicV2) {
      uint32_t version = 0;
      if (!ReadFile(hIn.get(), &version, sizeof(version), &got, nullptr) || got != sizeof(version))
        throw std::runtime_error("Index v2 header truncated");
      const uint32_t header[2] = { kIndexFileMagicV2, version };
      DWORD bw = 0;
      if (!WriteFile(hOut.get(), header, sizeof(header), &bw, nullptr) || bw != sizeof(header))
        throw std::runtime_error("Write temp index header failed");
      while (true) {
        IndexRecordV2 rec{};
        if (!ReadFile(hIn.get(), &rec, sizeof(rec), &got, nullptr)) break;
        if (got != sizeof(rec)) break;
        totalRecs++;
        if (rec.magic != kIndexMagic) continue;
        if (index_record_v2_crc(rec) != rec.crc) continue;
        ShaKey k{};
        memcpy(k.b.data(), rec.sha, 32);
        if (live.find(k) == live.end()) continue;
        bw = 0;
        if (!WriteFile(hOut.get(), &rec, sizeof(rec), &bw, nullptr) || bw != sizeof(rec))
          throw std::runtime_error("Write temp index failed");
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
            DWORD bw = 0;
            if (!WriteFile(hOut.get(), &rec, sizeof(rec), &bw, nullptr) || bw != sizeof(rec))
              throw std::runtime_error("Write temp index failed");
            keptRecs++;
            livePacks[rec.packId] += 1;
          }
        }
      }
      while (true) {
        if (!ReadFile(hIn.get(), &rec, sizeof(rec), &got, nullptr)) break;
        if (got != sizeof(rec)) break;
        totalRecs++;
        if (rec.magic != kIndexMagic) continue;
        if (index_record_crc(rec) != rec.crc) continue;
        ShaKey k{};
        memcpy(k.b.data(), rec.sha, 32);
        if (live.find(k) == live.end()) continue;
        DWORD bw = 0;
        if (!WriteFile(hOut.get(), &rec, sizeof(rec), &bw, nullptr) || bw != sizeof(rec))
          throw std::runtime_error("Write temp index failed");
        keptRecs++;
        livePacks[rec.packId] += 1;
      }
    }

    hIn.reset();
    hOut.reset();

    fs::path idxBak = idxPath; idxBak += L".bak";
    std::error_code ec;
    fs::remove(idxBak, ec);
    if (!MoveFileExW(idxPath.c_str(), idxBak.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
      DWORD e = GetLastError();
      throw std::runtime_error("MoveFileEx index to .bak failed: " + narrow(winerr(e)));
    }
    if (!MoveFileExW(idxTmp.c_str(), idxPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
      DWORD e = GetLastError();
      throw std::runtime_error("MoveFileEx index swap failed: " + narrow(winerr(e)));
    }

    fs::path packsDir = RepoPacksDir(repoRoot);
    uint64_t deletedPacks = 0;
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
      }
    }

    uint64_t deletedDisk = 0;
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
  report.machine = narrow(get_machine_name());
  report.startedUtc = narrow(iso_utc_now());
  auto t0 = std::chrono::steady_clock::now();

  // Notify dashboard: gc starting
  if (!args.repo.empty()) {
    Report::ActivityEvent ae; ae.operation="gc"; ae.status="running";
    ae.machine=report.machine; ae.timestampUtc=report.startedUtc;
    Report::PushActivity(fs::path(args.repo), ae);
  }

  try {
    ConnectIfRequested(args);

    fs::path repoRoot(args.repo);
    if (repoRoot.empty()) throw std::runtime_error(kRepoRequiredMsg);

    uint32_t keepDays = args.keepDays;
    bool keepLatest = args.keepLatest;
    if (!args.keepDaysExplicit) {
      keepDays = 90;
      keepLatest = true;
      Recovery::ReadEffectiveRepoRetention(repoRoot, keepDays, keepLatest);
    }
    if (keepDays == 0) keepDays = 1;

    int rc = RunGc(repoRoot, keepDays, keepLatest, args.telemetryOutput);

    auto t1 = std::chrono::steady_clock::now();
    report.finishedUtc = narrow(iso_utc_now());
    report.durationSeconds = (uint64_t)std::chrono::duration_cast<std::chrono::seconds>(t1 - t0).count();
    report.result = (rc == 0) ? "success" : "failure";
    Report::Submit(repoRoot, report);

    { Report::ActivityEvent ae; ae.operation="gc"; ae.status=report.result;
      ae.machine=report.machine; ae.timestampUtc=report.finishedUtc;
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
      ae.machine=report.machine; ae.errorMessage=ex.what(); ae.timestampUtc=report.finishedUtc;
      if (!args.repo.empty()) Report::PushActivity(fs::path(args.repo), ae); }
    return 2;
  }
}
