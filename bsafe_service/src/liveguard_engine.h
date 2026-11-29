// Copyright (C) BSAFE Software
//
// LiveGuard capture / track / purge / configure / restore.

#pragma once

#include "liveguard_policy.h"
#include "liveguard_store.h"

#include <string>
#include <vector>

namespace bsafe::service {

enum class LiveGuardCaptureResult {
  kOk = 0,
  kDisabled,
  kSkippedTooLarge,
  kSkippedQuota,
  kSkippedMissing,
  kFailedCopy,
  kInvalidPath,
  kSkippedUnchanged,
  // A different file now occupies the tracked path. History was purged and
  // tracking stopped; the new file is not captured under the old entry.
  kSkippedRecreated,
};

struct LiveGuardCaptureOutcome {
  LiveGuardCaptureResult result = LiveGuardCaptureResult::kFailedCopy;
  std::string message;
  std::string path_hash;
  int version = 0;  // ADS restore copies after this capture
  int ads_count = 0;
  std::uint64_t bytes = 0;
};

enum class LiveGuardRestoreResult {
  kOk = 0,
  kDisabled,
  kInvalidPath,
  kNotFound,
  kFailedCopy,
  kStaleEntry,
};

struct LiveGuardVersionItem {
  std::string kind;  // "ads"
  int index = 0;
  std::wstring source_path;
  std::uint64_t bytes = 0;
  std::uint64_t mtime_ft = 0;
};

struct LiveGuardRestoreOutcome {
  LiveGuardRestoreResult result = LiveGuardRestoreResult::kFailedCopy;
  std::string message;
  std::string path_hash;
  std::string kind;
  int index = 0;
};

struct LiveGuardConfigureRequest {
  bool tracked = true;
  bool autosave = true;  // ignored; tracked files capture every write
  int interval_sec = 0;  // ignored; kept for older clients
  int max_versions = 0;  // unused for restore (kept for older clients)
  int ads_keep = 0;      // 0 = machine default; -1 = force ADS off
  bool seed_capture = true;
};

class LiveGuardEngine {
 public:
  explicit LiveGuardEngine(LiveGuardPolicy policy);
  void SetPolicy(LiveGuardPolicy policy);
  LiveGuardStore& Store() { return store_; }
  const LiveGuardStore& Store() const { return store_; }

  bool Track(const std::string& owner_sid, const std::wstring& live_path, std::string& err,
             std::string* out_hash = nullptr);
  bool Untrack(const std::string& owner_sid, const std::wstring& live_path, bool purge_now,
               std::string& err);

  bool Configure(const std::string& owner_sid, const std::wstring& live_path,
                 const LiveGuardConfigureRequest& req, std::string& err,
                 LiveGuardEntryMeta* out_meta = nullptr);

  bool GetConfig(const std::string& owner_sid, const std::wstring& live_path,
                 LiveGuardEntryMeta& out, std::string& err);

  LiveGuardCaptureOutcome Capture(const std::string& owner_sid, const std::wstring& live_path,
                                  bool force);

  bool ListVersions(const std::string& owner_sid, const std::wstring& live_path,
                    std::vector<LiveGuardVersionItem>& out, std::string& err) const;

  LiveGuardRestoreOutcome Restore(const std::string& owner_sid, const std::wstring& live_path,
                                  const std::string& kind, int index);

  bool Purge(const std::string& owner_sid, const std::wstring& live_path, std::string& err);

  bool Retarget(const std::string& owner_sid, const std::wstring& old_live_path,
                const std::wstring& new_live_path, std::string& err);

  int PurgeVanishedEntries();
  bool PurgeIfDeleted(const std::string& owner_sid, const std::wstring& live_path);

 private:
  bool DiscardEntryForPreviousFile(const std::string& owner_sid, const std::string& path_hash,
                                   const std::wstring& canon, std::uint64_t live_create_ft,
                                   LiveGuardEntryMeta& meta);

  LiveGuardPolicy policy_;
  LiveGuardStore store_;
};

const char* LiveGuardCaptureResultCode(LiveGuardCaptureResult r);
const char* LiveGuardRestoreResultCode(LiveGuardRestoreResult r);

constexpr int kLiveGuardMissingGraceSeconds = 60;
constexpr int kLiveGuardDeleteConfirmMs = 3000;

bool LiveGuardIsDifferentFile(std::uint64_t recorded_create_ft, std::uint64_t live_create_ft);

}  // namespace bsafe::service
