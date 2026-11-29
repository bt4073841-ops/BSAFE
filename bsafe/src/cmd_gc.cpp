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

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <fstream>
#include <sstream>
#include <iostream>
#include <mutex>
#include <thread>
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

static void gc_check_cancel() {
  if (g_cancel.load()) throw std::runtime_error("Cancelled");
}

static void gc_emit_phase(bool telemetryOutput, const char* phase, uint64_t current, uint64_t total) {
  if (telemetryOutput) Machine::phase(true, phase, current, total);
}

static uint32_t pack_id_from_filename(const std::wstring& fname) {
  if (fname.size() < 6) return 0xFFFFFFFFu;
  try {
    return (uint32_t)std::stoul(std::wstring(fname.begin(), fname.begin() + 6));
  } catch (...) {
    return 0xFFFFFFFFu;
  }
}

static void collect_index_live_packs(const fs::path& idxPath, std::unordered_set<uint32_t>& livePacks) {
  UniqueHandle hIn(CreateFileW(idxPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!hIn) {
    DWORD e = GetLastError();
    throw std::runtime_error("Open index failed: " + narrow(winerr(e)));
  }
  uint32_t fileMagic = 0;
  DWORD got = 0;
  if (!ReadFile(hIn.get(), &fileMagic, sizeof(fileMagic), &got, nullptr) || got != sizeof(fileMagic))
    return;
  if (fileMagic == kIndexFileMagicV2) {
    uint32_t version = 0;
    if (!ReadFile(hIn.get(), &version, sizeof(version), &got, nullptr) || got != sizeof(version))
      return;
    while (true) {
      gc_check_cancel();
      IndexRecordV2 rec{};
      if (!ReadFile(hIn.get(), &rec, sizeof(rec), &got, nullptr)) break;
      if (got != sizeof(rec)) break;
      if (rec.magic != kIndexMagic) continue;
      if (index_record_v2_crc(rec) != rec.crc) continue;
      livePacks.insert(rec.packId);
    }
  } else {
    IndexRecord rec{};
    rec.magic = fileMagic;
    const size_t firstRecRest = sizeof(IndexRecord) - sizeof(uint32_t);
    if (ReadFile(hIn.get(), &rec.sha, (DWORD)firstRecRest, &got, nullptr) && got == firstRecRest) {
      if (rec.magic == kIndexMagic && index_record_crc(rec) == rec.crc)
        livePacks.insert(rec.packId);
    }
    while (true) {
      gc_check_cancel();
      if (!ReadFile(hIn.get(), &rec, sizeof(rec), &got, nullptr)) break;
      if (got != sizeof(rec)) break;
      if (rec.magic != kIndexMagic) continue;
      if (index_record_crc(rec) != rec.crc) continue;
      livePacks.insert(rec.packId);
    }
  }
}

static uint64_t delete_unreferenced_packs(const fs::path& packsDir,
                                          const std::unordered_set<uint32_t>& livePacks) {
  uint64_t deleted = 0;
  if (!fs::exists(packsDir)) return 0;
  for (const auto& de : fs::directory_iterator(packsDir)) {
    gc_check_cancel();
    if (!de.is_regular_file()) continue;
    fs::path p = de.path();
    if (p.extension() != ".bspack") continue;
    const uint32_t id = pack_id_from_filename(p.filename().wstring());
    if (id == 0xFFFFFFFFu) continue;
    if (livePacks.find(id) != livePacks.end()) continue;
    std::error_code ec2;
    fs::remove(p, ec2);
    if (!ec2) deleted++;
  }
  return deleted;
}

using RefMap = std::unordered_map<ShaKey, uint32_t, ShaKeyHash>;

static bool hex_nibble(char c, uint8_t& o) {
  if (c >= '0' && c <= '9') { o = (uint8_t)(c - '0'); return true; }
  if (c >= 'a' && c <= 'f') { o = (uint8_t)(c - 'a' + 10); return true; }
  if (c >= 'A' && c <= 'F') { o = (uint8_t)(c - 'A' + 10); return true; }
  return false;
}

static bool hex_decode_32_ptr(const char* p, ShaKey& out) {
  for (int i = 0; i < 32; ++i) {
    uint8_t hi = 0, lo = 0;
    if (!hex_nibble(p[i * 2], hi) || !hex_nibble(p[i * 2 + 1], lo)) return false;
    out.b[(size_t)i] = (uint8_t)((hi << 4) | lo);
  }
  return true;
}

// Stream a .bsm and invoke fn for every own-entry SHA. Scans for `"sha":"` so we
// do not allocate a ManifestEntry vector (millions of rows on a large volume).
template<typename Fn>
static uint64_t visit_manifest_own_shas(const fs::path& path, Fn&& fn) {
  UniqueHandle h(CreateFileW(path.c_str(), GENERIC_READ,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
  if (!h) throw std::runtime_error("Failed to open manifest: " + narrow(path.wstring()));

  static const char kNeedle[] = "\"sha\":\"";
  constexpr size_t kNeedleLen = 7;
  constexpr size_t kHexLen = 64;
  constexpr size_t kNeed = kNeedleLen + kHexLen;
  constexpr size_t kKeep = kNeed;
  constexpr DWORD kChunk = 1u << 20;

  std::vector<char> buf((size_t)kChunk + kKeep);
  size_t carry = 0;
  uint64_t n = 0;

  auto scan = [&](const char* data, size_t len, size_t& consumed) {
    size_t i = 0;
    while (i + kNeed <= len) {
      const void* q = memchr(data + i, '"', len - i);
      if (!q) { i = len; break; }
      i = (size_t)((const char*)q - data);
      if (i + kNeed > len) break;
      if (memcmp(data + i, kNeedle, kNeedleLen) == 0) {
        ShaKey k{};
        if (hex_decode_32_ptr(data + i + kNeedleLen, k)) {
          fn(k);
          n++;
        }
        i += kNeed;
        continue;
      }
      i++;
    }
    consumed = i;
  };

  while (true) {
    gc_check_cancel();
    DWORD got = 0;
    if (!ReadFile(h.get(), buf.data() + carry, kChunk, &got, nullptr)) {
      DWORD e = GetLastError();
      throw std::runtime_error("Read manifest failed: " + narrow(winerr(e)));
    }
    if (got == 0) break;
    const size_t total = carry + got;
    size_t consumed = 0;
    scan(buf.data(), total, consumed);
    if (consumed > total) consumed = total;
    size_t remain = total - consumed;
    if (remain > kKeep) {
      memmove(buf.data(), buf.data() + (total - kKeep), kKeep);
      remain = kKeep;
    } else if (remain > 0 && consumed > 0) {
      memmove(buf.data(), buf.data() + consumed, remain);
    }
    carry = remain;
  }
  if (carry >= kNeed) {
    size_t consumed = 0;
    scan(buf.data(), carry, consumed);
  }
  return n;
}

static fs::path gc_refs_path(const fs::path& repoRoot) {
  return RepoGcDir(repoRoot) / L"gc_refs.bsb";
}

static fs::path gc_refs_path_legacy(const fs::path& repoRoot) {
  return RepoGcDir(repoRoot) / L"gc_refs.bin";
}

static constexpr uint32_t kGcRefsMagic = 0x52475342u; // 'BSGR'
static constexpr uint32_t kGcRefsVersion = 1;

static std::vector<std::wstring> sorted_keep_names(const std::unordered_set<std::wstring>& keep) {
  std::vector<std::wstring> v(keep.begin(), keep.end());
  std::sort(v.begin(), v.end());
  return v;
}

static bool load_gc_refs(const fs::path& repoRoot, RefMap& refs, std::unordered_set<std::wstring>& keepOut) {
  fs::path p = gc_refs_path(repoRoot);
  UniqueHandle h(CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                             FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!h) {
    p = gc_refs_path_legacy(repoRoot);
    h.reset(CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                        FILE_ATTRIBUTE_NORMAL, nullptr));
  }
  if (!h) return false;
  auto read_exact = [&](void* dst, DWORD n) -> bool {
    DWORD got = 0;
    return ReadFile(h.get(), dst, n, &got, nullptr) && got == n;
  };
  uint32_t magic = 0, ver = 0, keepCount = 0;
  if (!read_exact(&magic, 4) || magic != kGcRefsMagic) return false;
  if (!read_exact(&ver, 4) || ver != kGcRefsVersion) return false;
  if (!read_exact(&keepCount, 4) || keepCount > 1000000u) return false;
  keepOut.clear();
  for (uint32_t i = 0; i < keepCount; ++i) {
    uint16_t nlen = 0;
    if (!read_exact(&nlen, 2) || nlen == 0 || nlen > 4096) return false;
    std::string utf8((size_t)nlen, '\0');
    if (!read_exact(utf8.data(), nlen)) return false;
    keepOut.insert(widen(utf8));
  }
  uint64_t entryCount = 0;
  // 64M unique chunks is ~256 TB at the default 4 MiB chunk size. A larger
  // count is treated as corrupt so we fail closed and rebuild.
  if (!read_exact(&entryCount, 8) || entryCount > (64ull << 20)) return false;
  refs.clear();
  refs.reserve((size_t)std::min<uint64_t>(entryCount, 16ull << 20));
  for (uint64_t i = 0; i < entryCount; ++i) {
    ShaKey k{};
    uint32_t ref = 0;
    if (!read_exact(k.b.data(), 32) || !read_exact(&ref, 4)) return false;
    if (ref > 0) refs.emplace(k, ref);
  }
  return true;
}

static void save_gc_refs(const fs::path& repoRoot, const RefMap& refs,
                         const std::unordered_set<std::wstring>& keep) {
  fs::path tmp;
  try {
    ensure_dir(RepoGcDir(repoRoot));
    const fs::path finalPath = gc_refs_path(repoRoot);
    tmp = finalPath;
    tmp += L".tmp";
    UniqueHandle h(CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!h) {
      Log::Warn("gc", "Could not write gc_refs.bsb tmp");
      return;
    }
    auto write_exact = [&](const void* src, DWORD n) {
      DWORD bw = 0;
      if (!WriteFile(h.get(), src, n, &bw, nullptr) || bw != n)
        throw std::runtime_error("Write gc_refs.bsb failed");
    };
    const uint32_t magic = kGcRefsMagic;
    const uint32_t ver = kGcRefsVersion;
    write_exact(&magic, 4);
    write_exact(&ver, 4);
    const auto names = sorted_keep_names(keep);
    for (const auto& w : names) {
      if (narrow(w).size() > 4096) {
        Log::Warn("gc", "gc_refs save skipped: manifest name exceeds 4096 UTF-8 bytes");
        h.reset();
        std::error_code ec;
        fs::remove(tmp, ec);
        return;
      }
    }
    const uint32_t keepCount = (uint32_t)names.size();
    write_exact(&keepCount, 4);
    for (const auto& w : names) {
      const std::string utf8 = narrow(w);
      const uint16_t nlen = (uint16_t)utf8.size();
      write_exact(&nlen, 2);
      if (nlen) write_exact(utf8.data(), nlen);
    }
    uint64_t entryCount = 0;
    for (const auto& kv : refs) if (kv.second > 0) entryCount++;
    write_exact(&entryCount, 8);
    for (const auto& kv : refs) {
      if (kv.second == 0) continue;
      write_exact(kv.first.b.data(), 32);
      write_exact(&kv.second, 4);
    }
    h.reset();
    if (!MoveFileExW(tmp.c_str(), finalPath.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
      DWORD e = GetLastError();
      Log::Warn("gc", "Could not install gc_refs.bsb: " + narrow(winerr(e)));
      std::error_code ec;
      fs::remove(tmp, ec);
    }
  } catch (const std::exception& ex) {
    Log::Warn("gc", std::string("gc_refs save failed: ") + ex.what());
    if (!tmp.empty()) {
      std::error_code ec;
      fs::remove(tmp, ec);
    }
  }
}

// Count each SHA once per manifest. That matches the old live-set (union of
// own entries) and keeps refcounts at "how many kept snapshots mention this
// chunk" so a sparse/zero-heavy volume cannot overflow a 32-bit counter.
static void add_manifest_to_refs(const fs::path& p, RefMap& refs) {
  std::unordered_set<ShaKey, ShaKeyHash> seen;
  visit_manifest_own_shas(p, [&](const ShaKey& k) {
    if (seen.insert(k).second) refs[k]++;
  });
}

static uint64_t sub_manifest_from_refs(const fs::path& p, RefMap& refs) {
  std::unordered_set<ShaKey, ShaKeyHash> seen;
  uint64_t hitZero = 0;
  visit_manifest_own_shas(p, [&](const ShaKey& k) {
    if (!seen.insert(k).second) return;
    auto it = refs.find(k);
    if (it == refs.end() || it->second == 0) return;
    if (--it->second == 0) hitZero++;
  });
  return hitZero;
}

static bool try_incremental_refs(const fs::path& manDir,
                                 const std::unordered_set<std::wstring>& keepMan,
                                 const std::vector<fs::path>& manifestsToDelete,
                                 const std::unordered_set<std::wstring>& prevKeep,
                                 RefMap& refs,
                                 uint64_t& newlyDead,
                                 bool telemetryOutput,
                                 const char* phase) {
  newlyDead = 0;
  std::unordered_set<std::wstring> allNow = keepMan;
  std::unordered_set<std::wstring> removed;
  for (const auto& p : manifestsToDelete) {
    const std::wstring name = p.filename().wstring();
    allNow.insert(name);
    removed.insert(name);
  }
  for (const auto& name : prevKeep) {
    if (allNow.find(name) == allNow.end()) return false;
  }
  std::vector<std::wstring> added;
  for (const auto& name : allNow) {
    if (prevKeep.find(name) == prevKeep.end() && removed.find(name) == removed.end())
      added.push_back(name);
  }
  std::unordered_set<std::wstring> expected = prevKeep;
  for (const auto& a : added) expected.insert(a);
  for (const auto& r : removed) expected.erase(r);
  if (expected.size() != keepMan.size()) return false;
  for (const auto& k : keepMan) {
    if (expected.find(k) == expected.end()) return false;
  }

  // Fail before mutating refs so a missing file cannot leave a half-applied map.
  for (const auto& name : added) {
    if (!fs::exists(manDir / name)) return false;
  }
  for (const auto& p : manifestsToDelete) {
    if (!fs::exists(p)) return false;
  }

  uint64_t step = 0;
  const uint64_t total = added.size() + manifestsToDelete.size();
  for (const auto& name : added) {
    gc_check_cancel();
    fs::path p = manDir / name;
    if (!fs::exists(p))
      throw std::runtime_error("GC manifest disappeared during incremental refs: " + narrow(p.wstring()));
    add_manifest_to_refs(p, refs);
    step++;
    if (telemetryOutput) Machine::phase(true, phase, step, total);
  }
  for (const auto& p : manifestsToDelete) {
    gc_check_cancel();
    if (!fs::exists(p))
      throw std::runtime_error("GC manifest disappeared during incremental refs: " + narrow(p.wstring()));
    newlyDead += sub_manifest_from_refs(p, refs);
    step++;
    if (telemetryOutput) Machine::phase(true, phase, step, total);
  }
  return true;
}

static void rebuild_refs_from_keep(const fs::path& manDir,
                                   const std::unordered_set<std::wstring>& keepMan,
                                   RefMap& refs,
                                   bool telemetryOutput,
                                   const char* phase) {
  refs.clear();
  std::vector<std::wstring> names(keepMan.begin(), keepMan.end());
  const uint64_t total = names.size();
  if (total == 0) return;

  unsigned nthreads = std::thread::hardware_concurrency();
  if (nthreads == 0) nthreads = 2;
  if (nthreads > 4) nthreads = 4;
  if (IsRemoteRepoPath(manDir.wstring()) && nthreads > 2) nthreads = 2;
  if (total < 2) nthreads = 1;

  gc_emit_phase(telemetryOutput, phase, 0, total);
  if (nthreads == 1) {
    uint64_t i = 0;
    for (const auto& name : names) {
      gc_check_cancel();
      fs::path p = manDir / name;
      if (fs::exists(p)) add_manifest_to_refs(p, refs);
      i++;
      if (telemetryOutput && (i % 2ull) == 0) Machine::phase(true, phase, i, total);
    }
    return;
  }

  std::vector<RefMap> locals(nthreads);
  std::atomic<size_t> next{0};
  std::atomic<size_t> done{0};
  std::atomic<bool> fail{false};
  std::mutex phaseMu;
  std::vector<std::thread> threads;
  threads.reserve(nthreads);
  for (unsigned t = 0; t < nthreads; ++t) {
    threads.emplace_back([&, t]() {
      try {
        for (;;) {
          if (fail.load() || g_cancel.load()) return;
          const size_t i = next.fetch_add(1);
          if (i >= names.size()) return;
          fs::path p = manDir / names[i];
          if (fs::exists(p)) add_manifest_to_refs(p, locals[t]);
          const size_t d = done.fetch_add(1) + 1;
          if (telemetryOutput && (d % 2ull) == 0) {
            std::lock_guard<std::mutex> lock(phaseMu);
            Machine::phase(true, phase, (uint64_t)d, total);
          }
        }
      } catch (...) {
        fail.store(true);
      }
    });
  }
  for (auto& th : threads) th.join();
  if (g_cancel.load()) throw std::runtime_error("Cancelled");
  if (fail.load()) throw std::runtime_error("GC live-set rebuild failed");
  for (auto& loc : locals) {
    for (auto& kv : loc) refs[kv.first] += kv.second;
    loc.clear();
  }
}

// After a backup that expired nothing, keep the refcount cache current by
// adding only the new snapshot. On a cache miss (first backup, or upgrade
// of an existing repo) rebuild from every kept snapshot once so later
// backups and prunes stay incremental.
static void refresh_refs_after_early_out(const fs::path& repoRoot, const fs::path& manDir,
                                         const std::unordered_set<std::wstring>& keepMan,
                                         bool telemetryOutput, const char* phase) {
  try {
    RefMap refs;
    std::unordered_set<std::wstring> prevKeep;
    if (load_gc_refs(repoRoot, refs, prevKeep)) {
      if (prevKeep == keepMan) return;
      uint64_t newlyDead = 0;
      std::vector<fs::path> none;
      if (try_incremental_refs(manDir, keepMan, none, prevKeep, refs, newlyDead,
                               telemetryOutput, phase)) {
        save_gc_refs(repoRoot, refs, keepMan);
        return;
      }
    }
    Log::Info("gc", "Seeding gc_refs from " + std::to_string(keepMan.size()) +
                    " kept snapshot(s) (once). Later backups only add the new snapshot.");
    rebuild_refs_from_keep(manDir, keepMan, refs, telemetryOutput, phase);
    save_gc_refs(repoRoot, refs, keepMan);
  } catch (const std::exception& ex) {
    Log::Warn("gc", std::string("gc_refs refresh skipped: ") + ex.what());
  }
}

void NoteCommittedManifestForGc(const fs::path& repoRoot, const fs::path& manifestPath) {
  try {
    if (manifestPath.empty() || manifestPath.extension() != L".bsm") return;
    if (!fs::exists(manifestPath)) return;
    const std::wstring name = manifestPath.filename().wstring();
    const fs::path manDir = RepoManifestsDir(repoRoot);

    RefMap refs;
    std::unordered_set<std::wstring> prevKeep;
    if (load_gc_refs(repoRoot, refs, prevKeep)) {
      if (prevKeep.find(name) != prevKeep.end()) return;
      add_manifest_to_refs(manifestPath, refs);
      prevKeep.insert(name);
      save_gc_refs(repoRoot, refs, prevKeep);
      Log::Info("gc", "gc_refs: added committed snapshot " + narrow(name));
      return;
    }

    uint32_t bsmCount = 0;
    if (fs::exists(manDir)) {
      for (const auto& de : fs::directory_iterator(manDir)) {
        if (!de.is_regular_file()) continue;
        if (de.path().extension() == L".bsm") bsmCount++;
      }
    }
    // Other snapshots already exist: do not write a keep-set of one file
    // (the next GC would treat every older snapshot as "added"). RunGc
    // seeds the full keep set once on this first backup.
    if (bsmCount != 1) return;

    add_manifest_to_refs(manifestPath, refs);
    std::unordered_set<std::wstring> keep;
    keep.insert(name);
    save_gc_refs(repoRoot, refs, keep);
    Log::Info("gc", "gc_refs: seeded from first snapshot " + narrow(name));
  } catch (const std::exception& ex) {
    Log::Warn("gc", std::string("gc_refs note skipped: ") + ex.what());
  }
}

static void refs_to_live_set(const RefMap& refs, std::unordered_set<ShaKey, ShaKeyHash>& live) {
  live.clear();
  live.reserve(refs.size());
  for (const auto& kv : refs) {
    if (kv.second > 0) live.insert(kv.first);
  }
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
    if (!opts.dryRun && !opts.forceFullSweep && manifestsToDelete.empty() && !anyDiskToDelete) {
      if (opts.skipOrphanSweep || !fullSweepDue) {
        std::ostringstream rep;
        rep << "GC REPORT (early-out: nothing to prune)\n";
        rep << "keepDays=" << keepDays << "\n";
        rep << "keepLatest=" << (keepLatest ? "true" : "false") << "\n";
        rep << "keptManifests=" << keepMan.size() << "\n";
        rep << "deletedManifests=0\n";
        rep << "deletedPacks=0\n";
        rep << "deletedDiskManifests=0\n";
        Log::Info("gc", std::string("GC early-out: no manifests or disk manifests expired this run; ")
                        + (opts.skipOrphanSweep
                               ? "skipped orphan scan after backup."
                               : "skipped live-set rebuild and index rewrite (next full sweep when due)."));
        if (telemetryOutput) {
          if (opts.emitResult) Machine::result_ok(true);
          Machine::key(true, "deletedManifests", (uint64_t)0);
          Machine::key(true, "deletedPacks", (uint64_t)0);
          Machine::key(true, "earlyOut", "true");
        } else {
          std::cout << rep.str();
        }
        refresh_refs_after_early_out(repoRoot, manDir, keepMan, telemetryOutput, "gc_liveset");
        return 0;
      }

      tel.phase("gc_packs");
      Log::Info("gc", "GC orphan sweep: no manifests expired; scanning index for unreferenced packs.");
      fs::path idxPathOrphan = RepoIndexPath(repoRoot);
      if (!fs::exists(idxPathOrphan)) throw std::runtime_error("index.bsi not found");
      std::unordered_set<uint32_t> livePacksOrphan;
      collect_index_live_packs(idxPathOrphan, livePacksOrphan);
      const uint64_t deletedOrphanPacks = delete_unreferenced_packs(RepoPacksDir(repoRoot), livePacksOrphan);
      write_gc_last_full_sweep(repoRoot, (int64_t)nowUnix);
      std::ostringstream orphanRep;
      orphanRep << "GC REPORT (orphan sweep)\n";
      orphanRep << "keepDays=" << keepDays << "\n";
      orphanRep << "keptManifests=" << keepMan.size() << "\n";
      orphanRep << "deletedManifests=0\n";
      orphanRep << "deletedPacks=" << deletedOrphanPacks << "\n";
      write_gc_log(repoRoot, iso_utc_now(), orphanRep.str());
      if (telemetryOutput) {
        if (opts.emitResult) Machine::result_ok(true);
        Machine::key(true, "deletedManifests", (uint64_t)0);
        Machine::key(true, "deletedPacks", deletedOrphanPacks);
        Machine::key(true, "orphanSweep", "true");
      } else {
        std::cout << orphanRep.str();
      }
      refresh_refs_after_early_out(repoRoot, manDir, keepMan, telemetryOutput, "gc_liveset");
      return 0;
    }

    tel.phase("gc_liveset");
    std::unordered_set<ShaKey, ShaKeyHash> live;
    uint64_t keptManCount = (uint64_t)keepMan.size();
    RefMap refs;
    std::unordered_set<std::wstring> prevKeep;
    uint64_t newlyDead = 1;
    const bool loadedRefs = load_gc_refs(repoRoot, refs, prevKeep);
    if (loadedRefs &&
        try_incremental_refs(manDir, keepMan, manifestsToDelete, prevKeep, refs, newlyDead,
                             telemetryOutput, "gc_liveset")) {
      Log::Info("gc", "GC incremental refs: added/removed manifests only, newlyDeadShas=" +
                      std::to_string(newlyDead));
    } else {
      refs.clear();
      Log::Info("gc", "GC rebuilding chunk refcounts from " + std::to_string(keepMan.size()) +
                      " kept manifests (one-time or cache miss).");
      rebuild_refs_from_keep(manDir, keepMan, refs, telemetryOutput, "gc_liveset");
      newlyDead = ~uint64_t{0};
    }

    if (opts.dryRun && newlyDead == 0) {
      std::ostringstream rep;
      rep << "GC DRY-RUN REPORT (no changes made)\n";
      rep << "keepDays=" << keepDays << "\n";
      rep << "keepLatest=" << (keepLatest ? "true" : "false") << "\n";
      rep << "keptManifests=" << keptManCount << "\n";
      rep << "wouldDeleteManifests=" << manifestsToDelete.size() << "\n";
      rep << "wouldDeletePacks=0\n";
      rep << "fastPrune=true\n";
      Log::Info("gc", "GC dry-run fast prune (expired snapshots still referenced). " + rep.str());
      if (telemetryOutput) {
        if (opts.emitResult) Machine::result_ok(true);
        Machine::key(true, "wouldDeleteManifests", manifestsToDelete.size());
        Machine::key(true, "wouldDeletePacks", (uint64_t)0);
        Machine::key(true, "dryRun", "true");
      } else {
        std::cout << rep.str();
      }
      return 0;
    }

    if (!opts.dryRun && newlyDead == 0) {
      uint64_t deletedManFast = 0;
      for (const auto& p : manifestsToDelete) {
        gc_check_cancel();
        std::error_code ec2;
        fs::remove(p, ec2);
        if (!ec2) deletedManFast++;
      }
      uint64_t deletedDiskFast = 0;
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
          if (!ec3) deletedDiskFast++;
        }
      }
      std::wstring repointedToFast;
      bool latestRepointedFast = false;
      if (!currentLatestFilename.empty() &&
          keepMan.find(currentLatestFilename) == keepMan.end()) {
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
        if (!newest.empty() && Recovery::UpdateLatestInBst(repoRoot, newest.filename())) {
          latestRepointedFast = true;
          repointedToFast = newest.filename().wstring();
          Log::Warn("gc", "Latest pointer was pointing at pruned manifest; repointed to " +
                          narrow(repointedToFast));
        }
      }
      save_gc_refs(repoRoot, refs, keepMan);
      std::ostringstream rep;
      rep << "GC REPORT (fast prune)\n";
      rep << "keepDays=" << keepDays << "\n";
      rep << "keepLatest=" << (keepLatest ? "true" : "false") << "\n";
      rep << "keptManifests=" << keptManCount << "\n";
      rep << "deletedManifests=" << deletedManFast << "\n";
      rep << "deletedPacks=0\n";
      rep << "deletedDiskManifests=" << deletedDiskFast << "\n";
      if (latestRepointedFast) rep << "latestRepointedTo=" << narrow(repointedToFast) << "\n";
      write_gc_log(repoRoot, iso_utc_now(), rep.str());
      Log::Info("gc", "GC fast prune: expired snapshots still fully referenced; "
                      "skipped index rewrite. " + rep.str());
      if (telemetryOutput) {
        if (opts.emitResult) Machine::result_ok(true);
        Machine::key(true, "deletedManifests", deletedManFast);
        Machine::key(true, "deletedPacks", (uint64_t)0);
        Machine::key(true, "deletedDiskManifests", deletedDiskFast);
        Machine::key(true, "fastPrune", "true");
      } else {
        std::cout << rep.str();
      }
      return 0;
    }
    refs_to_live_set(refs, live);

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
        if (opts.emitResult) Machine::result_ok(true);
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
      std::error_code szEc;
      const uint64_t idxBytes = (uint64_t)fs::file_size(idxPath, szEc);
      const bool skipBak = IsRemoteRepoPath(repoRoot.wstring()) ||
                           idxBytes > (64ull * 1024ull * 1024ull);
      if (!skipBak) {
        fs::copy_file(idxPath, idxBak,
                      fs::copy_options::overwrite_existing, ec);
        if (ec) ec.clear();
      } else {
        Log::Info("gc", "Skipping index.bsi.bak copy (remote or large index); atomic swap remains crash-safe.");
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
    save_gc_refs(repoRoot, refs, keepMan);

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
      if (opts.emitResult) Machine::result_ok(true);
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
