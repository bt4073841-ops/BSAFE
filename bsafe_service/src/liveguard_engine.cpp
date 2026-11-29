// Copyright (C) BSAFE Software

#include "liveguard_engine.h"
#include "liveguard_io.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace bsafe::service {

namespace fs = std::filesystem;

namespace {

struct AdsRingCache {
  std::vector<std::vector<char>> slots;
};

std::mutex g_ads_ring_mu;
std::unordered_map<std::string, AdsRingCache> g_ads_ring;

std::string AdsRingKey(const std::string& sid, const std::string& hash) { return sid + "\n" + hash; }

void DropAdsRing(const std::string& sid, const std::string& hash) {
  std::lock_guard<std::mutex> lock(g_ads_ring_mu);
  g_ads_ring.erase(AdsRingKey(sid, hash));
}

void MoveAdsRing(const std::string& sid, const std::string& old_hash, const std::string& new_hash) {
  if (old_hash == new_hash) return;
  std::lock_guard<std::mutex> lock(g_ads_ring_mu);
  auto it = g_ads_ring.find(AdsRingKey(sid, old_hash));
  if (it == g_ads_ring.end()) return;
  g_ads_ring[AdsRingKey(sid, new_hash)] = std::move(it->second);
  g_ads_ring.erase(it);
}

void RefreshAdsRing(const std::wstring& live, const std::string& sid, const std::string& hash,
                    int ads_keep) {
  AdsRingCache c;
  if (ads_keep > 0 && LiveGuardStore::VolumeSupportsNamedStreams(live)) {
    const int n = ads_keep > LiveGuardStore::kMaxAdsCopies ? LiveGuardStore::kMaxAdsCopies : ads_keep;
    for (int i = 1; i <= n; ++i) {
      std::vector<char> body;
      std::string err;
      if (!LiveGuardReadBytes(LiveGuardStore::AdsStreamPath(live, i), body, err)) break;
      c.slots.push_back(std::move(body));
    }
  }
  std::lock_guard<std::mutex> lock(g_ads_ring_mu);
  if (c.slots.empty()) {
    g_ads_ring.erase(AdsRingKey(sid, hash));
  } else {
    g_ads_ring[AdsRingKey(sid, hash)] = std::move(c);
  }
}

void RepublishAdsRingIfMissing(const std::wstring& live, const std::string& sid,
                               const std::string& hash) {
  if (LiveGuardPathIsFile(LiveGuardStore::AdsStreamPath(live, 1))) return;
  AdsRingCache c;
  {
    std::lock_guard<std::mutex> lock(g_ads_ring_mu);
    auto it = g_ads_ring.find(AdsRingKey(sid, hash));
    if (it == g_ads_ring.end() || it->second.slots.empty()) return;
    c = it->second;
  }
  std::uint64_t sz = 0, mt = 0;
  const bool restoreMtime = LiveGuardReadStats(live, sz, mt) && mt != 0;
  for (size_t i = 0; i < c.slots.size(); ++i) {
    std::string err;
    LiveGuardWriteBytes(LiveGuardStore::AdsStreamPath(live, (int)i + 1), c.slots[i].data(),
                        c.slots[i].size(), err);
  }
  if (restoreMtime) LiveGuardSetWriteTime(live, mt);
}

void StampSeen(LiveGuardEntryMeta& meta, const std::wstring& canon, const std::string& owner_sid,
               const std::string& path_hash, std::uint64_t live_size, std::uint64_t live_mtime,
               std::uint64_t live_create) {
  meta.live_path = canon;
  meta.owner_sid = owner_sid;
  meta.path_hash = path_hash;
  meta.tracked = true;
  meta.last_seen_size = live_size;
  meta.last_seen_mtime_ft = live_mtime;
  meta.create_time_ft = live_create;
  meta.missing_since_ft = 0;
}

}  // namespace

const char* LiveGuardRestoreResultCode(LiveGuardRestoreResult r) {
  switch (r) {
    case LiveGuardRestoreResult::kOk:
      return "";
    case LiveGuardRestoreResult::kDisabled:
      return "error.liveguard.disabled";
    case LiveGuardRestoreResult::kInvalidPath:
      return "error.liveguard.path_invalid";
    case LiveGuardRestoreResult::kNotFound:
      return "error.liveguard.restore_not_found";
    case LiveGuardRestoreResult::kStaleEntry:
      return "error.liveguard.stale_entry";
    case LiveGuardRestoreResult::kFailedCopy:
    default:
      return "error.liveguard.restore_failed";
  }
}

bool LiveGuardIsDifferentFile(std::uint64_t recorded_create_ft, std::uint64_t live_create_ft) {
  if (recorded_create_ft == 0 || live_create_ft == 0) return false;
  constexpr std::uint64_t kToleranceFt = 2ull * 10'000'000ull;
  return live_create_ft > recorded_create_ft + kToleranceFt;
}

const char* LiveGuardCaptureResultCode(LiveGuardCaptureResult r) {
  switch (r) {
    case LiveGuardCaptureResult::kOk:
      return "";
    case LiveGuardCaptureResult::kDisabled:
      return "error.liveguard.disabled";
    case LiveGuardCaptureResult::kSkippedTooLarge:
      return "error.liveguard.skipped_too_large";
    case LiveGuardCaptureResult::kSkippedQuota:
      return "error.liveguard.skipped_quota";
    case LiveGuardCaptureResult::kSkippedMissing:
      return "error.liveguard.skipped_missing";
    case LiveGuardCaptureResult::kSkippedUnchanged:
      return "error.liveguard.skipped_unchanged";
    case LiveGuardCaptureResult::kSkippedRecreated:
      return "error.liveguard.skipped_recreated";
    case LiveGuardCaptureResult::kInvalidPath:
      return "error.liveguard.path_invalid";
    case LiveGuardCaptureResult::kFailedCopy:
    default:
      return "error.liveguard.copy_failed";
  }
}

LiveGuardEngine::LiveGuardEngine(LiveGuardPolicy policy)
    : policy_(policy), store_(policy) {}

void LiveGuardEngine::SetPolicy(LiveGuardPolicy policy) {
  policy_ = policy;
  store_.SetPolicy(policy);
}

bool LiveGuardEngine::Track(const std::string& owner_sid, const std::wstring& live_path,
                            std::string& err, std::string* out_hash) {
  LiveGuardConfigureRequest req;
  req.tracked = true;
  req.autosave = true;
  req.seed_capture = true;
  LiveGuardEntryMeta meta;
  if (!Configure(owner_sid, live_path, req, err, &meta)) return false;
  if (out_hash) *out_hash = meta.path_hash;
  return true;
}

bool LiveGuardEngine::Untrack(const std::string& owner_sid, const std::wstring& live_path,
                              bool purge_now, std::string& err) {
  if (!LiveGuardStore::IsSafeOwnerSid(owner_sid) || live_path.empty()) {
    err = "sid and path required";
    return false;
  }
  const std::wstring canon = LiveGuardNormalizePath(live_path);
  const std::string hash = LiveGuardStore::HashLivePath(canon);
  if (hash.empty()) {
    err = "hash failed";
    return false;
  }
  if (purge_now) {
    LiveGuardEntryMeta meta;
    std::string e2;
    if (store_.ReadMeta(owner_sid, hash, meta, e2) && !meta.live_path.empty()) {
      store_.DeleteAds(meta.live_path);
    }
    DropAdsRing(owner_sid, hash);
    return store_.PurgeEntry(owner_sid, hash, err);
  }
  LiveGuardEntryMeta meta;
  if (!store_.ReadMeta(owner_sid, hash, meta, err)) return false;
  meta.tracked = false;
  meta.autosave = false;
  return store_.WriteMeta(meta, err);
}

bool LiveGuardEngine::DiscardEntryForPreviousFile(const std::string& owner_sid,
                                                 const std::string& path_hash,
                                                 const std::wstring& canon,
                                                 std::uint64_t live_create_ft,
                                                 LiveGuardEntryMeta& meta) {
  if (!LiveGuardIsDifferentFile(meta.create_time_ft, live_create_ft)) return false;

  std::string err;
  store_.PurgeEntry(owner_sid, path_hash, err);
  store_.DeleteAds(canon);
  DropAdsRing(owner_sid, path_hash);

  meta = {};
  meta.owner_sid = owner_sid;
  meta.path_hash = path_hash;
  meta.live_path = canon;
  meta.tracked = false;
  meta.autosave = true;
  return true;
}

bool LiveGuardEngine::Configure(const std::string& owner_sid, const std::wstring& live_path,
                                const LiveGuardConfigureRequest& req, std::string& err,
                                LiveGuardEntryMeta* out_meta) {
  if (!policy_.enabled) {
    err = "liveguard disabled";
    return false;
  }
  if (!LiveGuardStore::IsSafeOwnerSid(owner_sid) || live_path.empty()) {
    err = "sid and path required";
    return false;
  }
  if (LiveGuardLooksLikeNamedStream(live_path)) {
    err = "named stream path not allowed";
    return false;
  }
  const std::wstring canon = LiveGuardNormalizePath(live_path);
  const std::string hash = LiveGuardStore::HashLivePath(canon);
  if (hash.empty()) {
    err = "hash failed";
    return false;
  }
  LiveGuardEntryMeta meta;
  std::string e2;
  if (!store_.ReadMeta(owner_sid, hash, meta, e2)) {
    meta = {};
    meta.owner_sid = owner_sid;
    meta.path_hash = hash;
    meta.live_path = canon;
  }
  std::uint64_t cfgSize = 0, cfgMtime = 0, cfgCreate = 0;
  if (LiveGuardReadStats(canon, cfgSize, cfgMtime, &cfgCreate)) {
    DiscardEntryForPreviousFile(owner_sid, hash, canon, cfgCreate, meta);
  }
  meta.live_path = canon;
  meta.owner_sid = owner_sid;
  meta.path_hash = hash;
  meta.tracked = req.tracked;
  meta.autosave = req.tracked;
  meta.interval_sec = req.interval_sec < 0 ? 0 : req.interval_sec;
  if (meta.interval_sec > 86400) meta.interval_sec = 86400;
  meta.max_versions = req.max_versions < 0 ? 0 : req.max_versions;
  if (meta.max_versions > 32) meta.max_versions = 32;
  meta.ads_keep = req.ads_keep;
  if (meta.ads_keep > LiveGuardStore::kMaxAdsCopies) {
    meta.ads_keep = LiveGuardStore::kMaxAdsCopies;
  }
  if (!store_.WriteMeta(meta, err)) return false;
  if (req.tracked && req.seed_capture) Capture(owner_sid, canon, true);
  if (out_meta) {
    store_.ReadMeta(owner_sid, hash, *out_meta, e2);
  }
  return true;
}

bool LiveGuardEngine::GetConfig(const std::string& owner_sid, const std::wstring& live_path,
                                LiveGuardEntryMeta& out, std::string& err) {
  if (!LiveGuardStore::IsSafeOwnerSid(owner_sid) || live_path.empty()) {
    err = "sid and path required";
    return false;
  }
  const std::wstring canon = LiveGuardNormalizePath(live_path);
  const std::string hash = LiveGuardStore::HashLivePath(canon);
  if (hash.empty()) {
    err = "hash failed";
    return false;
  }
  if (!store_.ReadMeta(owner_sid, hash, out, err)) {
    out = {};
    out.owner_sid = owner_sid;
    out.path_hash = hash;
    out.live_path = canon;
    out.tracked = false;
    out.autosave = true;
    err.clear();
    return true;
  }
  std::uint64_t curSize = 0, curMtime = 0, curCreate = 0;
  if (LiveGuardReadStats(canon, curSize, curMtime, &curCreate) &&
      LiveGuardIsDifferentFile(out.create_time_ft, curCreate)) {
    out = {};
    out.owner_sid = owner_sid;
    out.path_hash = hash;
    out.live_path = canon;
    out.tracked = false;
    out.autosave = true;
    return true;
  }
  store_.CountAdsCopies(canon, LiveGuardStore::kMaxAdsCopies, out.version_count, out.total_bytes);
  return true;
}

bool LiveGuardEngine::PurgeIfDeleted(const std::string& owner_sid,
                                    const std::wstring& live_path) {
  if (!LiveGuardStore::IsSafeOwnerSid(owner_sid) || live_path.empty()) return false;
  const std::wstring canon = LiveGuardNormalizePath(live_path);
  std::error_code ec;
  if (fs::exists(canon, ec) && !ec) return false;
  if (!LiveGuardVolumeOnline(canon)) return false;
  const std::string hash = LiveGuardStore::HashLivePath(canon);
  if (hash.empty()) return false;
  LiveGuardEntryMeta meta;
  std::string err;
  if (!store_.ReadMeta(owner_sid, hash, meta, err)) return false;
  return store_.PurgeEntry(owner_sid, hash, err);
}

int LiveGuardEngine::PurgeVanishedEntries() {
  std::vector<LiveGuardEntryMeta> entries;
  std::string err;
  if (!store_.ListAllTrackedEntries(entries, err)) return 0;

  const std::uint64_t now = LiveGuardNowFileTimeUtc();
  constexpr std::uint64_t kGraceFt =
      (std::uint64_t)kLiveGuardMissingGraceSeconds * 10'000'000ull;
  int purged = 0;

  for (auto& e : entries) {
    if (e.live_path.empty()) continue;
    std::error_code ec;
    if (fs::exists(e.live_path, ec) && !ec) {
      if (e.missing_since_ft != 0) {
        e.missing_since_ft = 0;
        std::string e2;
        store_.WriteMeta(e, e2);
      }
      continue;
    }
    if (!LiveGuardVolumeOnline(e.live_path)) continue;

    if (e.missing_since_ft == 0 || e.missing_since_ft > now) {
      e.missing_since_ft = now;
      std::string e2;
      store_.WriteMeta(e, e2);
      continue;
    }
    if (now - e.missing_since_ft < kGraceFt) continue;

    std::string e2;
    if (store_.PurgeEntry(e.owner_sid, e.path_hash, e2)) {
      DropAdsRing(e.owner_sid, e.path_hash);
      ++purged;
    }
  }
  return purged;
}

bool LiveGuardEngine::Purge(const std::string& owner_sid, const std::wstring& live_path,
                            std::string& err) {
  if (!LiveGuardStore::IsSafeOwnerSid(owner_sid) || live_path.empty()) {
    err = "sid and path required";
    return false;
  }
  const std::wstring canon = LiveGuardNormalizePath(live_path);
  const std::string hash = LiveGuardStore::HashLivePath(canon);
  if (hash.empty()) {
    err = "hash failed";
    return false;
  }
  const bool ok = store_.PurgeEntry(owner_sid, hash, err);
  if (ok) DropAdsRing(owner_sid, hash);
  return ok;
}

bool LiveGuardEngine::Retarget(const std::string& owner_sid, const std::wstring& old_live_path,
                               const std::wstring& new_live_path, std::string& err) {
  if (!policy_.enabled) {
    err = "liveguard disabled";
    return false;
  }
  if (!LiveGuardStore::IsSafeOwnerSid(owner_sid) || old_live_path.empty() || new_live_path.empty() ||
      LiveGuardLooksLikeNamedStream(old_live_path) || LiveGuardLooksLikeNamedStream(new_live_path)) {
    err = "sid and path required";
    return false;
  }
  const std::wstring newCanon = LiveGuardNormalizePath(new_live_path);
  LiveGuardEntryMeta meta;
  std::string oldHash = LiveGuardStore::HashLivePath(old_live_path);
  if (oldHash.empty() || !store_.ReadMeta(owner_sid, oldHash, meta, err)) {
    oldHash = LiveGuardStore::HashLivePath(LiveGuardNormalizePath(old_live_path));
    if (oldHash.empty() || !store_.ReadMeta(owner_sid, oldHash, meta, err)) {
      if (err.empty()) err = "entry not found";
      return false;
    }
  }
  if (!meta.tracked) {
    err = "not tracked";
    return false;
  }
  std::uint64_t sz = 0, mt = 0, ct = 0;
  if (LiveGuardReadStats(newCanon, sz, mt, &ct) &&
      LiveGuardIsDifferentFile(meta.create_time_ft, ct)) {
    err = "new path is a different file";
    return false;
  }
  if (!store_.RelocateEntry(owner_sid, oldHash, newCanon, meta, err)) return false;
  MoveAdsRing(owner_sid, oldHash, meta.path_hash);
  return true;
}

LiveGuardCaptureOutcome LiveGuardEngine::Capture(const std::string& owner_sid,
                                                 const std::wstring& live_path, bool force) {
  LiveGuardCaptureOutcome o;
  if (!policy_.enabled) {
    o.result = LiveGuardCaptureResult::kDisabled;
    o.message = "liveguard disabled";
    return o;
  }
  if (!LiveGuardStore::IsSafeOwnerSid(owner_sid) || live_path.empty() ||
      LiveGuardLooksLikeNamedStream(live_path)) {
    o.result = LiveGuardCaptureResult::kInvalidPath;
    o.message = "sid and path required";
    return o;
  }
  const std::wstring canon = LiveGuardNormalizePath(live_path);
  o.path_hash = LiveGuardStore::HashLivePath(canon);
  if (o.path_hash.empty()) {
    o.result = LiveGuardCaptureResult::kInvalidPath;
    o.message = "hash failed";
    return o;
  }
  if (LiveGuardPathIsUnderDir(canon, store_.Root())) {
    o.result = LiveGuardCaptureResult::kInvalidPath;
    o.message = "refusing to capture LiveGuard store files";
    return o;
  }

  std::error_code ec;
  if (!fs::exists(canon, ec) || ec || !fs::is_regular_file(canon, ec)) {
    o.result = LiveGuardCaptureResult::kSkippedMissing;
    o.message = "live file missing or not a regular file";
    return o;
  }
  std::uint64_t liveSize = 0, liveMtime = 0, liveCreate = 0;
  if (!LiveGuardReadStats(canon, liveSize, liveMtime, &liveCreate)) {
    o.result = LiveGuardCaptureResult::kFailedCopy;
    o.message = "stat failed";
    return o;
  }
  if (liveSize > policy_.max_file_bytes) {
    o.result = LiveGuardCaptureResult::kSkippedTooLarge;
    o.message = "file exceeds LiveGuardMaxFileBytes";
    return o;
  }

  LiveGuardEntryMeta meta;
  std::string err;
  if (!store_.ReadMeta(owner_sid, o.path_hash, meta, err)) {
    meta = {};
    meta.owner_sid = owner_sid;
    meta.path_hash = o.path_hash;
    meta.live_path = canon;
    meta.tracked = true;
    meta.autosave = true;
  }
  if (DiscardEntryForPreviousFile(owner_sid, o.path_hash, canon, liveCreate, meta)) {
    o.result = LiveGuardCaptureResult::kSkippedRecreated;
    o.message =
        "a different file now exists at this path; LiveGuard history was cleared and tracking "
        "stopped";
    return o;
  }

  const int adsKeep = store_.EffectiveAdsKeep(meta);
  const bool unchanged = !force && meta.last_seen_mtime_ft != 0 &&
                         meta.last_seen_mtime_ft == liveMtime && meta.last_seen_size == liveSize;
  if (unchanged) {
    o.result = LiveGuardCaptureResult::kSkippedUnchanged;
    o.message = "file unchanged since last capture";
    return o;
  }

  const std::uint64_t used = store_.BytesUsedBySid(owner_sid);
  const std::uint64_t staging = store_.StagingBytes(owner_sid, o.path_hash);
  const std::uint64_t projected = used - (staging > used ? used : staging) + liveSize;
  if (projected > policy_.max_bytes_per_user) {
    o.result = LiveGuardCaptureResult::kSkippedQuota;
    o.message = "per-user LiveGuard quota exceeded";
    return o;
  }

  // The previous on-disk bytes live in scratch.bsb. Every real write promotes
  // that content into ADS on the live file (up to ads_keep) and timestamps the
  // slot with the write time of those bytes. Keep-N is only those streams.
  std::wstring previous;
  std::uint64_t previousMtime = 0;
  if (store_.ScratchExists(owner_sid, o.path_hash)) {
    previous = store_.ScratchPath(owner_sid, o.path_hash);
    previousMtime = meta.scratch_mtime_ft;
  }
  const bool alreadyPromoted = previousMtime != 0 && !meta.ads_mtimes.empty() &&
                               meta.ads_mtimes.front() == previousMtime;
  if (adsKeep > 0) {
    // Editors that replace the file drop named streams. Put the last ring back
    // on the file from process memory so keep-N stays ADS-only on disk.
    RepublishAdsRingIfMissing(canon, owner_sid, o.path_hash);
  }
  if (adsKeep > 0 && !previous.empty() && !alreadyPromoted) {
    if (store_.PromotePreviousToAds(canon, previous, adsKeep)) {
      meta.ads_mtimes.insert(meta.ads_mtimes.begin(), previousMtime);
      if ((int)meta.ads_mtimes.size() > adsKeep) meta.ads_mtimes.resize((size_t)adsKeep);
    }
  }

  std::uint64_t copied = 0;
  if (!store_.WriteScratchFromLive(owner_sid, o.path_hash, canon, copied, err)) {
    o.result = LiveGuardCaptureResult::kFailedCopy;
    o.message = err;
    return o;
  }
  store_.DeletePending(owner_sid, o.path_hash);
  meta.scratch_mtime_ft = liveMtime;
  meta.pending_mtime_ft = 0;

  // PromotePreviousToAds puts the live file's write time back after writing the
  // streams, so this normally re-reads the same values. Read anyway: if that
  // restore failed, stamping the pre-promotion time would leave every later
  // capture seeing a change that was ours.
  std::uint64_t seenSize = liveSize, seenMtime = liveMtime, seenCreate = liveCreate;
  LiveGuardReadStats(canon, seenSize, seenMtime, &seenCreate);
  StampSeen(meta, canon, owner_sid, o.path_hash, seenSize, seenMtime, seenCreate);
  meta.last_capture_tick_ms = GetTickCount64();
  store_.CountAdsCopies(canon, adsKeep, meta.version_count, meta.total_bytes);
  RefreshAdsRing(canon, owner_sid, o.path_hash, adsKeep);
  store_.WriteMeta(meta, err);
  o.result = LiveGuardCaptureResult::kOk;
  o.message = "ok";
  o.version = meta.version_count;
  o.ads_count = meta.version_count;
  o.bytes = copied;
  return o;
}

bool LiveGuardEngine::ListVersions(const std::string& owner_sid, const std::wstring& live_path,
                                   std::vector<LiveGuardVersionItem>& out,
                                   std::string& err) const {
  out.clear();
  if (!LiveGuardStore::IsSafeOwnerSid(owner_sid) || live_path.empty() ||
      LiveGuardLooksLikeNamedStream(live_path)) {
    err = "sid and path required";
    return false;
  }
  const std::wstring canon = LiveGuardNormalizePath(live_path);
  const std::string hash = LiveGuardStore::HashLivePath(canon);
  if (hash.empty()) {
    err = "hash failed";
    return false;
  }

  {
    LiveGuardEntryMeta known;
    std::string e0;
    std::uint64_t curSize = 0, curMtime = 0, curCreate = 0;
    if (store_.ReadMeta(owner_sid, hash, known, e0) &&
        LiveGuardReadStats(canon, curSize, curMtime, &curCreate) &&
        LiveGuardIsDifferentFile(known.create_time_ft, curCreate)) {
      return true;
    }
  }

  LiveGuardEntryMeta meta;
  std::string e2;
  store_.ReadMeta(owner_sid, hash, meta, e2);

  // Every slot that exists is listed, not just the first EffectiveAdsKeep of
  // them. Retention only bounds what Capture writes. The save time comes from
  // meta.ads_mtimes because NTFS timestamps are per file, not per stream.
  if (LiveGuardStore::VolumeSupportsNamedStreams(canon)) {
    for (int i = 1; i <= LiveGuardStore::kMaxAdsCopies; ++i) {
      const std::wstring ads = LiveGuardStore::AdsStreamPath(canon, i);
      if (!LiveGuardPathIsFile(ads)) continue;
      LiveGuardVersionItem item;
      item.kind = "ads";
      item.index = i;
      item.source_path = ads;
      LiveGuardReadStats(ads, item.bytes, item.mtime_ft);
      if ((size_t)i <= meta.ads_mtimes.size()) item.mtime_ft = meta.ads_mtimes[(size_t)i - 1];
      else item.mtime_ft = 0;
      out.push_back(std::move(item));
    }
  }
  return true;
}

LiveGuardRestoreOutcome LiveGuardEngine::Restore(const std::string& owner_sid,
                                                 const std::wstring& live_path,
                                                 const std::string& kind, int index) {
  LiveGuardRestoreOutcome o;
  if (!policy_.enabled) {
    o.result = LiveGuardRestoreResult::kDisabled;
    o.message = "liveguard disabled";
    return o;
  }
  if (!LiveGuardStore::IsSafeOwnerSid(owner_sid) || live_path.empty() ||
      LiveGuardLooksLikeNamedStream(live_path) || index <= 0) {
    o.result = LiveGuardRestoreResult::kInvalidPath;
    o.message = "sid, path, and index required";
    return o;
  }
  if (kind != "ads") {
    o.result = LiveGuardRestoreResult::kInvalidPath;
    o.message = "kind must be ads";
    return o;
  }

  const std::wstring canon = LiveGuardNormalizePath(live_path);
  o.path_hash = LiveGuardStore::HashLivePath(canon);
  if (o.path_hash.empty()) {
    o.result = LiveGuardRestoreResult::kInvalidPath;
    o.message = "hash failed";
    return o;
  }
  if (LiveGuardPathIsUnderDir(canon, store_.Root())) {
    o.result = LiveGuardRestoreResult::kInvalidPath;
    o.message = "refusing to restore LiveGuard store files";
    return o;
  }

  std::error_code ec;
  if (!fs::exists(canon, ec) || ec || !fs::is_regular_file(canon, ec)) {
    o.result = LiveGuardRestoreResult::kInvalidPath;
    o.message = "live file missing or not a regular file";
    return o;
  }

  LiveGuardEntryMeta meta;
  std::string err;
  if (!store_.ReadMeta(owner_sid, o.path_hash, meta, err)) {
    meta = {};
    meta.owner_sid = owner_sid;
    meta.path_hash = o.path_hash;
    meta.live_path = canon;
  }
  {
    std::uint64_t curSize = 0, curMtime = 0, curCreate = 0;
    if (LiveGuardReadStats(canon, curSize, curMtime, &curCreate) &&
        LiveGuardIsDifferentFile(meta.create_time_ft, curCreate)) {
      o.result = LiveGuardRestoreResult::kStaleEntry;
      o.message =
          "the file at this path is not the one LiveGuard captured; its saved copies belong to a "
          "file that was deleted";
      return o;
    }
  }
  const int adsKeep = store_.EffectiveAdsKeep(meta);

  // Bound by the slot ceiling only. Gating on adsKeep rejected copies that
  // exist on the file whenever retention was lowered, or whenever a rename
  // left no meta.json and EffectiveAdsKeep fell back to the machine default.
  if (index > LiveGuardStore::kMaxAdsCopies) {
    o.result = LiveGuardRestoreResult::kNotFound;
    o.message = "ads index out of range";
    return o;
  }
  const std::wstring source = LiveGuardStore::AdsStreamPath(canon, index);

  if (!LiveGuardPathIsFile(source)) {
    o.result = LiveGuardRestoreResult::kNotFound;
    o.message = "restore source not found";
    return o;
  }

  // A rename changes the path hash, so this can be the first write under the
  // new name and the entry folder will not exist yet. The copy below does not
  // create it, which used to fail the restore of copies still on the file.
  if (!store_.EnsureEntryDir(owner_sid, o.path_hash, err)) {
    o.result = LiveGuardRestoreResult::kFailedCopy;
    o.message = err.empty() ? "could not create the LiveGuard folder for this file" : err;
    return o;
  }

  const fs::path prevPath = fs::path(store_.EntryDir(owner_sid, o.path_hash)) / L"restore_prev.bsb";
  const std::wstring prevW = prevPath.wstring();
  DeleteFileW(prevW.c_str());
  // Read before the replace: this is when the content being displaced was last
  // saved, and it becomes the timestamp of the copy promoted below.
  std::uint64_t prevSize = 0, prevMtime = 0;
  LiveGuardReadStats(canon, prevSize, prevMtime);
  std::uint64_t prevBytes = 0;
  if (!LiveGuardCopyFile(canon, prevW, prevBytes, err)) {
    o.result = LiveGuardRestoreResult::kFailedCopy;
    o.message = err.empty() ? "could not snapshot current file" : err;
    return o;
  }

  const std::wstring tmp = canon + L".bsafe-lg-restore.tmp";
  DeleteFileW(tmp.c_str());
  std::uint64_t restoredBytes = 0;
  if (!LiveGuardCopyFile(source, tmp, restoredBytes, err)) {
    DeleteFileW(tmp.c_str());
    DeleteFileW(prevW.c_str());
    o.result = LiveGuardRestoreResult::kFailedCopy;
    o.message = err.empty() ? "restore copy failed" : err;
    return o;
  }
  // ReplaceFile drops named streams. Copy keep-N onto the incoming file first
  // so restore stays ADS-only.
  store_.CopyAdsStreams(canon, tmp);
  if (!LiveGuardInstallReplacement(canon, tmp, err)) {
    DeleteFileW(prevW.c_str());
    o.result = LiveGuardRestoreResult::kFailedCopy;
    o.message = err.empty() ? "restore copy failed" : err;
    return o;
  }

  if (adsKeep > 0) {
    if (store_.PromotePreviousToAds(canon, prevW, adsKeep)) {
      meta.ads_mtimes.insert(meta.ads_mtimes.begin(), prevMtime);
      if ((int)meta.ads_mtimes.size() > adsKeep) meta.ads_mtimes.resize((size_t)adsKeep);
    }
  }
  DeleteFileW(prevW.c_str());

  std::uint64_t liveSize = 0, liveMtime = 0, liveCreate = 0;
  if (LiveGuardReadStats(canon, liveSize, liveMtime, &liveCreate)) {
    // Point the scratch at what is now live, so the next capture promotes the
    // restored content rather than the copy this restore just displaced.
    std::uint64_t copied = 0;
    std::string e2;
    if (store_.WriteScratchFromLive(owner_sid, o.path_hash, canon, copied, e2)) {
      meta.scratch_mtime_ft = liveMtime;
      meta.pending_mtime_ft = 0;
      store_.DeletePending(owner_sid, o.path_hash);
    }
    StampSeen(meta, canon, owner_sid, o.path_hash, liveSize, liveMtime, liveCreate);
    store_.WriteMeta(meta, err);
    RefreshAdsRing(canon, owner_sid, o.path_hash, adsKeep);
  }

  o.result = LiveGuardRestoreResult::kOk;
  o.message = "ok";
  o.kind = "ads";
  o.index = index;
  return o;
}

}  // namespace bsafe::service
