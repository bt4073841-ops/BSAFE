// Copyright (C) BSAFE Software
//
// LiveGuard on-disk state under %ProgramData%\BSAFE\LiveGuard\<sid>\<hash>\.
  // Restore copies live only on the file as :BSAFE.LiveGuard[.N]. ProgramData
  // holds meta.json, scratch.bsb (last seen live $DATA, used to fill ADS slot 1
  // on the next capture), and optional pending.bsb. Keep-N is not duplicated
  // off the file. Editors that replace the file drop named streams; the
  // minifilter copies :BSAFE.LiveGuard* onto the incoming file first.

#pragma once

#include "liveguard_policy.h"

#include <cstdint>
#include <string>
#include <vector>

namespace bsafe::service {

struct LiveGuardEntryMeta {
  std::wstring live_path;
  std::string owner_sid;
  std::string path_hash;
  int version_count = 0;
  std::uint64_t total_bytes = 0;
  std::uint64_t last_capture_tick_ms = 0;
  bool tracked = false;
  // Kept for older meta.json; a tracked file is captured on every disk write.
  bool autosave = true;
  // Kept for older meta.json / IPC. Capture is not interval-throttled.
  int interval_sec = 0;
  int max_versions = 0;
  // ADS previous-copy count on the live file (0 = machine default; -1 = force off).
  int ads_keep = 0;
  std::uint64_t last_seen_size = 0;
  std::uint64_t last_seen_mtime_ft = 0;
  // Creation time of the file this entry belongs to. A save-via-replace
  // (Word, Excel) carries the creation time across, but a file that was
  // deleted and recreated under the same name gets a fresh one.
  std::uint64_t create_time_ft = 0;
  // Write time of the content held in scratch.bsb, taken from the live file
  // when the copy was made. NTFS does not stamp individual named streams.
  std::uint64_t scratch_mtime_ft = 0;
  std::uint64_t pending_mtime_ft = 0;
  // Write times of the content in :BSAFE.LiveGuard[.N], index 0 = slot 1,
  // shifted alongside the streams. NTFS timestamps are per file, not per
  // stream, so every stream reports the live file's write time and cannot say
  // when its own contents were saved. This is where that answer lives.
  std::vector<std::uint64_t> ads_mtimes;
  // UTC FILETIME the live file was first observed missing, 0 while present.
  std::uint64_t missing_since_ft = 0;
};

struct LiveGuardStore {
  explicit LiveGuardStore(LiveGuardPolicy policy);

  void SetPolicy(LiveGuardPolicy policy);
  const LiveGuardPolicy& Policy() const { return policy_; }

  std::wstring Root() const;
  std::wstring SidDir(const std::string& owner_sid) const;
  std::wstring EntryDir(const std::string& owner_sid, const std::string& path_hash) const;

  static std::string HashLivePath(const std::wstring& live_path);
  static bool IsSafeOwnerSid(const std::string& owner_sid);
  static bool IsSafePathHash(const std::string& path_hash);

  static const wchar_t* AdsStreamName();
  static std::wstring AdsStreamPath(const std::wstring& live_path, int index_1based = 1);
  static bool VolumeSupportsNamedStreams(const std::wstring& live_path);

  // Hard ceiling on :BSAFE.LiveGuard[.N] slots. Distinct from ads_keep, which
  // is retention: it caps how many copies get written. Reads accept any slot
  // that exists, so lowering the setting or renaming the file (which changes
  // the path hash and loses meta.json) never hides a copy still on the file.
  // bsafe_shell hardcodes the same ceiling when it builds the Explorer menu.
  static constexpr int kMaxAdsCopies = 5;

  std::wstring ScratchPath(const std::string& owner_sid, const std::string& path_hash) const;
  std::wstring PendingPath(const std::string& owner_sid, const std::string& path_hash) const;
  bool ScratchExists(const std::string& owner_sid, const std::string& path_hash) const;
  bool PendingExists(const std::string& owner_sid, const std::string& path_hash) const;
  bool WriteScratchFromLive(const std::string& owner_sid, const std::string& path_hash,
                            const std::wstring& live_path, std::uint64_t& bytes,
                            std::string& err) const;
  bool WritePendingFromLive(const std::string& owner_sid, const std::string& path_hash,
                            const std::wstring& live_path, std::uint64_t& bytes,
                            std::string& err) const;
  bool DeletePending(const std::string& owner_sid, const std::string& path_hash) const;
  bool PendingMatchesLive(const std::string& owner_sid, const std::string& path_hash,
                          std::uint64_t live_size, std::uint64_t live_mtime_ft) const;
  void RemoveLegacyCaptures(const std::string& owner_sid, const std::string& path_hash) const;

  // Copy :BSAFE.LiveGuard[.N] from one file onto another. Used when a
  // replacement file is about to take the live path, so keep-N stays on-file.
  static bool CopyAdsStreams(const std::wstring& from_live, const std::wstring& to_live);
  // Shift :BSAFE.LiveGuard[.N] down and write index 1 from previous_content_path.
  bool PromotePreviousToAds(const std::wstring& live_path, const std::wstring& previous_content_path,
                            int ads_keep) const;
  void CountAdsCopies(const std::wstring& live_path, int ads_keep, int& count,
                      std::uint64_t& bytes) const;
  bool DeleteAds(const std::wstring& live_path, int max_index = 8) const;

  bool EnsureSidTree(const std::string& owner_sid, std::string& err) const;
  bool EnsureEntryDir(const std::string& owner_sid, const std::string& path_hash,
                      std::string& err) const;
  bool ReadMeta(const std::string& owner_sid, const std::string& path_hash,
                LiveGuardEntryMeta& out, std::string& err) const;
  bool WriteMeta(const LiveGuardEntryMeta& meta, std::string& err) const;
  bool ListEntries(const std::string& owner_sid, std::vector<LiveGuardEntryMeta>& out,
                   std::string& err) const;
  bool ListAllTrackedEntries(std::vector<LiveGuardEntryMeta>& out, std::string& err) const;
  bool PurgeEntry(const std::string& owner_sid, const std::string& path_hash,
                  std::string& err) const;
  bool RelocateEntry(const std::string& owner_sid, const std::string& old_hash,
                     const std::wstring& new_live_path, LiveGuardEntryMeta& meta,
                     std::string& err) const;
  std::uint64_t BytesUsedBySid(const std::string& owner_sid) const;
  std::uint64_t StagingBytes(const std::string& owner_sid, const std::string& path_hash) const;

  int EffectiveIntervalSec(const LiveGuardEntryMeta& meta) const;
  int EffectiveMaxVersions(const LiveGuardEntryMeta& meta) const;
  int EffectiveAdsKeep(const LiveGuardEntryMeta& meta) const;

 private:
  bool CopyLiveToEntryFile(const std::string& owner_sid, const std::string& path_hash,
                           const wchar_t* file_name, const std::wstring& live_path,
                           std::uint64_t& bytes, std::string& err) const;

  LiveGuardPolicy policy_;
};

}  // namespace bsafe::service
