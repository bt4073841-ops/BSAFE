// Copyright (C) BSAFE Software

#include "recover_job_queue.h"

#include <sstream>

namespace bsafe::service {

void RecoverJobQueue::SetPolicy(SelfServiceRecoverPolicy policy) {
  std::lock_guard<std::mutex> lock(mtx_);
  policy_ = policy;
}

std::string RecoverJobQueue::NextIdLocked() {
  std::ostringstream oss;
  oss << "rj-" << next_id_++;
  return oss.str();
}

RecoverEnqueueResult RecoverJobQueue::TryEnqueue(const std::string& owner_sid,
                                                 RecoverJobKind kind,
                                                 const std::wstring& live_path,
                                                 const std::wstring& dest_path,
                                                 const std::string& snapshot_id,
                                                 RecoverJob& out_job) {
  std::lock_guard<std::mutex> lock(mtx_);
  if (!policy_.enabled) return RecoverEnqueueResult::kDisabled;
  if (owner_sid.empty()) return RecoverEnqueueResult::kInvalidOwner;

  int active = 0;
  int per_user = 0;
  for (const auto& kv : jobs_) {
    if (!IsActiveState(kv.second.state)) continue;
    ++active;
    if (kv.second.owner_sid == owner_sid) ++per_user;
  }
  if (active >= policy_.max_jobs) return RecoverEnqueueResult::kGlobalCap;
  if (per_user >= policy_.max_jobs_per_user) return RecoverEnqueueResult::kPerUserCap;

  RecoverJob job;
  job.id = NextIdLocked();
  job.owner_sid = owner_sid;
  job.kind = kind;
  job.state = RecoverJobState::kQueued;
  job.live_path = live_path;
  job.dest_path = dest_path;
  job.snapshot_id = snapshot_id;
  job.created_at = std::chrono::steady_clock::now();
  job.updated_at = job.created_at;
  jobs_[job.id] = job;
  out_job = job;
  return RecoverEnqueueResult::kOk;
}

bool RecoverJobQueue::TryGet(const std::string& job_id,
                             const std::string& owner_sid,
                             RecoverJob& out) const {
  std::lock_guard<std::mutex> lock(mtx_);
  auto it = jobs_.find(job_id);
  if (it == jobs_.end()) return false;
  if (it->second.owner_sid != owner_sid) return false;
  out = it->second;
  return true;
}

bool RecoverJobQueue::Cancel(const std::string& job_id, const std::string& owner_sid) {
  std::lock_guard<std::mutex> lock(mtx_);
  auto it = jobs_.find(job_id);
  if (it == jobs_.end()) return false;
  if (it->second.owner_sid != owner_sid) return false;
  if (!IsActiveState(it->second.state)) return false;
  it->second.state = RecoverJobState::kCancelled;
  it->second.updated_at = std::chrono::steady_clock::now();
  it->second.message = "cancelled";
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
  return true;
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
