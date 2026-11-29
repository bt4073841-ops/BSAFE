// Copyright (C) BSAFE Software
//
// Bounded job queue for self-service recover. Phase 1 scaffolds reservation
// / status / cancel; Phase 2 attaches list/browse/get workers.

#pragma once

#include "recover_policy.h"

#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace bsafe::service {

enum class RecoverJobState {
  kQueued = 0,
  kRunning,
  kSucceeded,
  kFailed,
  kCancelled,
};

enum class RecoverJobKind {
  kProbe = 0,
  kList,
  kBrowse,
  kGet,
};

struct RecoverJob {
  std::string id;
  std::string owner_sid;
  RecoverJobKind kind = RecoverJobKind::kProbe;
  RecoverJobState state = RecoverJobState::kQueued;
  std::wstring live_path;
  std::wstring dest_path;
  std::wstring repo;
  std::string manifest;
  std::wstring ntfs_path;
  // Legacy / display: often "repo|manifest". Prefer repo + manifest fields.
  std::string snapshot_id;
  bool overwrite = true;
  // Duplicated caller token; queue takes ownership and closes on terminal state.
  void* owner_token = nullptr;  // HANDLE; void* avoids forcing windows.h on all TUs
  std::string error_code;
  std::string message;
  std::chrono::steady_clock::time_point created_at{};
  std::chrono::steady_clock::time_point updated_at{};
};

struct RecoverJobRequest {
  std::string owner_sid;
  RecoverJobKind kind = RecoverJobKind::kGet;
  std::wstring live_path;
  std::wstring dest_path;
  std::wstring repo;
  std::string manifest;
  std::wstring ntfs_path;
  std::string snapshot_id;
  bool overwrite = true;
  void* owner_token = nullptr;  // HANDLE; transferred into the job on success
};

enum class RecoverEnqueueResult {
  kOk = 0,
  kDisabled,
  kGlobalCap,
  kPerUserCap,
  kInvalidOwner,
};

class RecoverJobQueue {
 public:
  RecoverJobQueue() = default;
  explicit RecoverJobQueue(SelfServiceRecoverPolicy policy) : policy_(policy) {}

  RecoverJobQueue(const RecoverJobQueue&) = delete;
  RecoverJobQueue& operator=(const RecoverJobQueue&) = delete;

  void SetPolicy(SelfServiceRecoverPolicy policy);

  // Reserve a job slot. Does not spawn workers by itself (state stays Queued
  // until MarkRunning / Complete / Cancel). On success, owns req.owner_token.
  RecoverEnqueueResult TryEnqueue(RecoverJobRequest req, RecoverJob& out_job);

  // Convenience for tests / simple callers (no token / repo).
  RecoverEnqueueResult TryEnqueue(const std::string& owner_sid,
                                  RecoverJobKind kind,
                                  const std::wstring& live_path,
                                  const std::wstring& dest_path,
                                  const std::string& snapshot_id,
                                  RecoverJob& out_job);

  bool TryGet(const std::string& job_id, const std::string& owner_sid, RecoverJob& out) const;
  bool Cancel(const std::string& job_id, const std::string& owner_sid);

  // Test / Phase 2 hooks.
  bool MarkRunning(const std::string& job_id);
  bool Complete(const std::string& job_id, bool ok, const std::string& error_code,
                const std::string& message);

  // Take ownership of the job's owner_token (sets job.token to null). Caller closes.
  bool TakeOwnerToken(const std::string& job_id, void** out_token);

  int ActiveCount() const;
  int ActiveCountForUser(const std::string& owner_sid) const;

 private:
  bool IsActiveState(RecoverJobState s) const {
    return s == RecoverJobState::kQueued || s == RecoverJobState::kRunning;
  }

  std::string NextIdLocked();

  mutable std::mutex mtx_;
  SelfServiceRecoverPolicy policy_{};
  std::uint64_t next_id_{1};
  std::unordered_map<std::string, RecoverJob> jobs_;
};

}  // namespace bsafe::service
