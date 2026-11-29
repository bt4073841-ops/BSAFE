// Copyright (C) BSAFE Software

#include "recover_job_queue.h"

#include <windows.h>

#include <sstream>

namespace bsafe::service {

namespace {

void CloseOwnerToken(void*& token) {
  if (!token) return;
  CloseHandle(static_cast<HANDLE>(token));
  token = nullptr;
}

}  // namespace

void RecoverJobQueue::SetPolicy(SelfServiceRecoverPolicy policy) {
  std::lock_guard<std::mutex> lock(mtx_);
  policy_ = policy;
}

std::string RecoverJobQueue::NextIdLocked() {
  std::ostringstream oss;
  oss << "rj-" << next_id_++;
  return oss.str();
}

RecoverEnqueueResult RecoverJobQueue::TryEnqueue(RecoverJobRequest req, RecoverJob& out_job) {
  std::lock_guard<std::mutex> lock(mtx_);
  if (!policy_.enabled) {
    CloseOwnerToken(req.owner_token);
    return RecoverEnqueueResult::kDisabled;
  }
  if (req.owner_sid.empty()) {
    CloseOwnerToken(req.owner_token);
    return RecoverEnqueueResult::kInvalidOwner;
  }

  int active = 0;
  int per_user = 0;
  for (const auto& kv : jobs_) {
    if (!IsActiveState(kv.second.state)) continue;
    ++active;
    if (kv.second.owner_sid == req.owner_sid) ++per_user;
  }
  if (active >= policy_.max_jobs) {
    CloseOwnerToken(req.owner_token);
    return RecoverEnqueueResult::kGlobalCap;
  }
  if (per_user >= policy_.max_jobs_per_user) {
    CloseOwnerToken(req.owner_token);
    return RecoverEnqueueResult::kPerUserCap;
  }

  RecoverJob job;
  job.id = NextIdLocked();
  job.owner_sid = std::move(req.owner_sid);
  job.kind = req.kind;
  job.state = RecoverJobState::kQueued;
  job.live_path = std::move(req.live_path);
  job.dest_path = std::move(req.dest_path);
  job.repo = std::move(req.repo);
  job.manifest = std::move(req.manifest);
  job.ntfs_path = std::move(req.ntfs_path);
  job.snapshot_id = std::move(req.snapshot_id);
  job.overwrite = req.overwrite;
  job.owner_token = req.owner_token;
  req.owner_token = nullptr;
  job.created_at = std::chrono::steady_clock::now();
  job.updated_at = job.created_at;
  jobs_[job.id] = job;
  out_job = job;
  // Do not duplicate the HANDLE into out_job for callers — they use id only.
  out_job.owner_token = nullptr;
  return RecoverEnqueueResult::kOk;
}

RecoverEnqueueResult RecoverJobQueue::TryEnqueue(const std::string& owner_sid,
                                                 RecoverJobKind kind,
                                                 const std::wstring& live_path,
                                                 const std::wstring& dest_path,
                                                 const std::string& snapshot_id,
                                                 RecoverJob& out_job) {
  RecoverJobRequest req;
  req.owner_sid = owner_sid;
  req.kind = kind;
  req.live_path = live_path;
  req.dest_path = dest_path;
  req.snapshot_id = snapshot_id;
  return TryEnqueue(std::move(req), out_job);
}

bool RecoverJobQueue::TryGet(const std::string& job_id,
                             const std::string& owner_sid,
                             RecoverJob& out) const {
  std::lock_guard<std::mutex> lock(mtx_);
  auto it = jobs_.find(job_id);
  if (it == jobs_.end()) return false;
  if (it->second.owner_sid != owner_sid) return false;
  out = it->second;
  out.owner_token = nullptr;  // never hand the live HANDLE out via TryGet
  return true;
}

bool RecoverJobQueue::Cancel(const std::string& job_id, const std::string& owner_sid) {
  std::lock_guard<std::mutex> lock(mtx_);
  auto it = jobs_.find(job_id);
  if (it == jobs_.end()) return false;
  if (it->second.owner_sid != owner_sid) return false;
  if (it->second.state != RecoverJobState::kQueued) return false;
  it->second.state = RecoverJobState::kCancelled;
  it->second.updated_at = std::chrono::steady_clock::now();
  it->second.message = "cancelled";
  CloseOwnerToken(it->second.owner_token);
  return true;
}

bool RecoverJobQueue::MarkRunning(const std::string& job_id) {
  std::lock_guard<std::mutex> lock(mtx_);
  auto it = jobs_.find(job_id);
  if (it == jobs_.end()) return false;
  if (it->second.state != RecoverJobState::kQueued) return false;
  it->second.state = RecoverJobState::kRunning;
  it->second.updated_at = std::chrono::steady_clock::now();
  return true;
}

bool RecoverJobQueue::Complete(const std::string& job_id,
                               bool ok,
                               const std::string& error_code,
                               const std::string& message) {
  std::lock_guard<std::mutex> lock(mtx_);
  auto it = jobs_.find(job_id);
  if (it == jobs_.end()) return false;
  if (!IsActiveState(it->second.state)) return false;
  it->second.state = ok ? RecoverJobState::kSucceeded : RecoverJobState::kFailed;
  it->second.error_code = error_code;
  it->second.message = message;
  it->second.updated_at = std::chrono::steady_clock::now();
  CloseOwnerToken(it->second.owner_token);
  return true;
}

bool RecoverJobQueue::TakeOwnerToken(const std::string& job_id, void** out_token) {
  if (!out_token) return false;
  *out_token = nullptr;
  std::lock_guard<std::mutex> lock(mtx_);
  auto it = jobs_.find(job_id);
  if (it == jobs_.end()) return false;
  *out_token = it->second.owner_token;
  it->second.owner_token = nullptr;
  return *out_token != nullptr;
}

int RecoverJobQueue::ActiveCount() const {
  std::lock_guard<std::mutex> lock(mtx_);
  int n = 0;
  for (const auto& kv : jobs_) {
    if (IsActiveState(kv.second.state)) ++n;
  }
  return n;
}

int RecoverJobQueue::ActiveCountForUser(const std::string& owner_sid) const {
  std::lock_guard<std::mutex> lock(mtx_);
  int n = 0;
  for (const auto& kv : jobs_) {
    if (!IsActiveState(kv.second.state)) continue;
    if (kv.second.owner_sid == owner_sid) ++n;
  }
  return n;
}

}  // namespace bsafe::service
