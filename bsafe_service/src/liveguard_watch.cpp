// Copyright (C) BSAFE Software

#include "liveguard_watch.h"

#include "liveguard_engine.h"
#include "liveguard_filter_client.h"
#include "liveguard_policy.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace bsafe::service {

namespace {

namespace fs = std::filesystem;

constexpr DWORD kNotifyBufferBytes = 64 * 1024;
constexpr ULONGLONG kDebounceMs = 500;
constexpr ULONGLONG kRefreshWatchesMs = 5000;
constexpr ULONGLONG kFallbackSweepMs = 30000;
constexpr ULONGLONG kPolicyReloadMs = 2000;
constexpr DWORD kIocpWaitMs = 200;
constexpr DWORD kCancelDrainMs = 5000;

std::wstring ToLowerAsciiPath(std::wstring s) {
  for (auto& c : s) {
    if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    if (c == L'/') c = L'\\';
  }
  return s;
}

bool SplitParentAndName(const std::wstring& live_path, std::wstring& out_parent,
                        std::wstring& out_name) {
  fs::path p(live_path);
  if (!p.has_filename() || !p.has_parent_path()) return false;
  const fs::path parent = p.parent_path();
  out_parent = parent.wstring();
  out_name = p.filename().wstring();
  if (out_parent.empty() || out_name.empty()) return false;
  // Keep the trailing separator on a root such as "C:\": opening "C:" resolves
  // to the per-drive current directory, not the volume root.
  const std::wstring root = parent.root_path().wstring();
  while (out_parent.size() > root.size() &&
         (out_parent.back() == L'\\' || out_parent.back() == L'/')) {
    out_parent.pop_back();
  }
  return !out_parent.empty();
}

struct WatchTarget {
  std::string owner_sid;
  std::wstring live_path;
};

struct PendingCapture {
  std::string owner_sid;
  std::wstring live_path;
  ULONGLONG due_tick_ms = 0;
  // Set once the path has been seen missing. The entry is only purged if it is
  // still missing when the longer confirmation delay expires, and any fresh
  // notification for the path clears it, so a save that unlinks and rewrites
  // the file restarts the confirmation instead of losing its history.
  bool missing_confirmed_pending = false;
};

std::atomic<bool> g_watch_run{false};
std::thread g_watch_thread;
std::thread g_filter_thread;
std::atomic<bool> g_filter_on{false};
std::mutex g_pending_mu;
std::unordered_map<std::wstring, PendingCapture> g_pending;
std::unordered_map<std::wstring, WatchTarget> g_targets;

struct DirWatch {
  ULONG_PTR id = 0;
  std::wstring dir_key;
  std::wstring dir_path;
  HANDLE handle = INVALID_HANDLE_VALUE;
  // Signalled by the kernel on completion so close can drain a cancelled read
  // before the buffer / OVERLAPPED are freed.
  HANDLE io_event = nullptr;
  OVERLAPPED overlapped{};
  std::vector<BYTE> buffer;
  // Lowercase filename -> tracked targets in this directory.
  std::unordered_map<std::wstring, std::vector<WatchTarget>> by_name;
  bool io_pending = false;
  // RDCW delivers FILE_ACTION_RENAMED_OLD_NAME then NEW_NAME. Hold the old
  // targets until the new name arrives so we retarget instead of purging.
  std::wstring pending_rename_old_key;
  std::vector<WatchTarget> pending_rename_targets;

  DirWatch() {
    buffer.resize(kNotifyBufferBytes);
    io_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  }
  ~DirWatch() {
    if (io_event) CloseHandle(io_event);
  }
  DirWatch(const DirWatch&) = delete;
  DirWatch& operator=(const DirWatch&) = delete;
};

bool ArmDirectoryRead(DirWatch& dw) {
  if (dw.handle == INVALID_HANDLE_VALUE || dw.io_event == nullptr) return false;
  ResetEvent(dw.io_event);
  std::memset(&dw.overlapped, 0, sizeof(dw.overlapped));
  dw.overlapped.hEvent = dw.io_event;
  const BOOL ok = ReadDirectoryChangesW(
      dw.handle, dw.buffer.data(), (DWORD)dw.buffer.size(), FALSE,
      FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_ATTRIBUTES |
          FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_CREATION,
      nullptr, &dw.overlapped, nullptr);
  if (!ok) {
    const DWORD gle = GetLastError();
    if (gle != ERROR_IO_PENDING) {
      dw.io_pending = false;
      return false;
    }
  }
  dw.io_pending = true;
  return true;
}

void CloseDirWatch(DirWatch& dw) {
  if (dw.handle != INVALID_HANDLE_VALUE) {
    if (dw.io_pending) {
      // The kernel writes into dw.buffer / dw.overlapped until the read ends,
      // so wait for the cancellation to land before this object goes away.
      CancelIoEx(dw.handle, &dw.overlapped);
      if (dw.io_event) WaitForSingleObject(dw.io_event, kCancelDrainMs);
    }
    CloseHandle(dw.handle);
    dw.handle = INVALID_HANDLE_VALUE;
  }
  dw.io_pending = false;
  dw.by_name.clear();
}

void ScheduleCapture(const WatchTarget& t, ULONGLONG now, bool immediate) {
  const std::wstring key = ToLowerAsciiPath(t.live_path);
  std::lock_guard<std::mutex> lock(g_pending_mu);
  auto it = g_pending.find(key);
  if (it != g_pending.end()) {
    it->second.missing_confirmed_pending = false;
    it->second.owner_sid = t.owner_sid;
    it->second.live_path = t.live_path;
    if (immediate && it->second.due_tick_ms > now) it->second.due_tick_ms = now;
    return;
  }
  auto& slot = g_pending[key];
  slot.owner_sid = t.owner_sid;
  slot.live_path = t.live_path;
  slot.due_tick_ms = immediate ? now : now + kDebounceMs;
  slot.missing_confirmed_pending = false;
}

void ScheduleAllInDir(const DirWatch& dw, ULONGLONG now) {
  for (const auto& kv : dw.by_name) {
    for (const auto& t : kv.second) ScheduleCapture(t, now, false);
  }
}

void ApplyRename(DirWatch& dw, LiveGuardEngine& engine, ULONGLONG now,
                 const std::wstring& newNameKey, const std::wstring& newNameRaw) {
  if (dw.pending_rename_targets.empty()) return;
  std::wstring newFull = dw.dir_path;
  if (!newFull.empty() && newFull.back() != L'\\' && newFull.back() != L'/') newFull += L'\\';
  newFull += newNameRaw;

  std::vector<WatchTarget> moved = std::move(dw.pending_rename_targets);
  dw.pending_rename_targets.clear();
  dw.pending_rename_old_key.clear();

  for (auto& t : moved) {
    {
      std::lock_guard<std::mutex> lock(g_pending_mu);
      g_pending.erase(ToLowerAsciiPath(t.live_path));
    }
    std::string err;
    if (engine.Retarget(t.owner_sid, t.live_path, newFull, err)) {
      t.live_path = newFull;
      WatchTarget nt = t;
      dw.by_name[newNameKey].push_back(nt);
      {
        std::lock_guard<std::mutex> lock(g_pending_mu);
        g_targets[ToLowerAsciiPath(nt.live_path)] = nt;
      }
      ScheduleCapture(nt, now, true);
    } else {
      ScheduleCapture(t, now, false);
    }
  }
}

void HandleNotifyBuffer(DirWatch& dw, LiveGuardEngine& engine, ULONGLONG now, DWORD bytes) {
  const bool filter_on = g_filter_on.load(std::memory_order_relaxed);
  // bytes == 0 means the kernel dropped records (buffer overflow); anything past
  // the buffer would be a malformed record. Both mean "assume everything moved".
  if (bytes == 0 || bytes > dw.buffer.size()) {
    ScheduleAllInDir(dw, now);
    return;
  }

  constexpr size_t kHeaderBytes = offsetof(FILE_NOTIFY_INFORMATION, FileName);
  size_t offset = 0;
  while (offset + kHeaderBytes <= bytes) {
    auto* info = reinterpret_cast<FILE_NOTIFY_INFORMATION*>(dw.buffer.data() + offset);
    const DWORD action = info->Action;
    const DWORD nameBytes = info->FileNameLength;
    if (nameBytes >= sizeof(wchar_t) && offset + kHeaderBytes + nameBytes <= bytes) {
      const size_t nchars = nameBytes / sizeof(wchar_t);
      const std::wstring rawName(info->FileName, nchars);
      const std::wstring nameKey = ToLowerAsciiPath(rawName);

      if (action == FILE_ACTION_RENAMED_OLD_NAME) {
        auto it = dw.by_name.find(nameKey);
        if (it != dw.by_name.end()) {
          dw.pending_rename_old_key = nameKey;
          dw.pending_rename_targets = it->second;
          dw.by_name.erase(it);
          for (const auto& t : dw.pending_rename_targets) ScheduleCapture(t, now, false);
        }
      } else if (action == FILE_ACTION_RENAMED_NEW_NAME) {
        if (!dw.pending_rename_targets.empty()) {
          ApplyRename(dw, engine, now, nameKey, rawName);
        } else {
          auto it = dw.by_name.find(nameKey);
          if (it != dw.by_name.end()) {
            for (const auto& t : it->second) ScheduleCapture(t, now, filter_on);
          }
        }
      } else if (action == FILE_ACTION_ADDED || action == FILE_ACTION_MODIFIED ||
                 action == FILE_ACTION_REMOVED) {
        if (action == FILE_ACTION_MODIFIED && filter_on) {
          // The minifilter already queued a save event for this write.
        } else {
          auto it = dw.by_name.find(nameKey);
          if (it != dw.by_name.end()) {
            for (const auto& t : it->second) ScheduleCapture(t, now, filter_on);
          }
        }
      }
    }
    const DWORD next = info->NextEntryOffset;
    if (next < kHeaderBytes) break;
    offset += next;
  }
}

void FlushDueCaptures(LiveGuardEngine& engine, ULONGLONG now) {
  std::vector<std::wstring> ready;
  {
    std::lock_guard<std::mutex> lock(g_pending_mu);
    ready.reserve(g_pending.size());
    for (const auto& kv : g_pending) {
      if (kv.second.due_tick_ms <= now) ready.push_back(kv.first);
    }
  }
  for (const auto& key : ready) {
    PendingCapture job;
    {
      std::lock_guard<std::mutex> lock(g_pending_mu);
      auto it = g_pending.find(key);
      if (it == g_pending.end()) continue;
      job = it->second;
      g_pending.erase(it);
    }
    if (!g_watch_run.load(std::memory_order_relaxed)) return;

    std::error_code ec;
    if (fs::exists(job.live_path, ec) && !ec) {
      auto outcome = engine.Capture(job.owner_sid, job.live_path, false);
      if (outcome.result == LiveGuardCaptureResult::kOk) {
        auto again = engine.Capture(job.owner_sid, job.live_path, false);
        if (again.result == LiveGuardCaptureResult::kOk) {
          job.due_tick_ms = now + kDebounceMs;
          std::lock_guard<std::mutex> lock(g_pending_mu);
          g_pending[key] = std::move(job);
        }
      }
      continue;
    }

    if (!job.missing_confirmed_pending) {
      job.missing_confirmed_pending = true;
      job.due_tick_ms = now + (ULONGLONG)kLiveGuardDeleteConfirmMs;
      std::lock_guard<std::mutex> lock(g_pending_mu);
      g_pending[key] = std::move(job);
      continue;
    }
    engine.PurgeIfDeleted(job.owner_sid, job.live_path);
  }
}

void FallbackSweep(LiveGuardEngine& engine) {
  // Drop entries for files that are really gone before capturing, so a deleted
  // file's history cannot outlive it and get inherited by a new file created
  // later under the same name.
  engine.PurgeVanishedEntries();

  std::vector<LiveGuardEntryMeta> entries;
  std::string err;
  if (!engine.Store().ListAllTrackedEntries(entries, err)) return;
  for (const auto& e : entries) {
    if (!g_watch_run.load(std::memory_order_relaxed)) return;
    if (!e.tracked || e.live_path.empty()) continue;
    engine.Capture(e.owner_sid, e.live_path, false);
  }
}

struct WatchState {
  HANDLE iocp = nullptr;
  ULONG_PTR next_id = 1;
  std::unordered_map<ULONG_PTR, std::unique_ptr<DirWatch>> by_id;
  std::unordered_map<std::wstring, ULONG_PTR> dir_to_id;
};

void RemoveWatch(WatchState& st, ULONG_PTR id) {
  auto it = st.by_id.find(id);
  if (it == st.by_id.end()) return;
  st.dir_to_id.erase(it->second->dir_key);
  CloseDirWatch(*it->second);
  st.by_id.erase(it);
}

void SyncDirWatches(LiveGuardEngine& engine, WatchState& st) {
  std::vector<LiveGuardEntryMeta> entries;
  std::string err;
  if (!engine.Store().ListAllTrackedEntries(entries, err)) return;

  struct Desired {
    std::wstring dir_path;
    std::unordered_map<std::wstring, std::vector<WatchTarget>> by_name;
  };
  std::unordered_map<std::wstring, Desired> desired;

  for (const auto& e : entries) {
    if (!e.tracked || e.live_path.empty()) continue;
    std::wstring parent, name;
    if (!SplitParentAndName(e.live_path, parent, name)) continue;
    const std::wstring dirKey = ToLowerAsciiPath(parent);
    const std::wstring nameKey = ToLowerAsciiPath(name);
    auto& d = desired[dirKey];
    if (d.dir_path.empty()) d.dir_path = parent;
    d.by_name[nameKey].push_back(WatchTarget{e.owner_sid, e.live_path});
  }

  std::vector<std::wstring> filter_paths;
  {
    std::lock_guard<std::mutex> lock(g_pending_mu);
    g_targets.clear();
    for (const auto& e : entries) {
      if (!e.tracked || e.live_path.empty()) continue;
      g_targets[ToLowerAsciiPath(e.live_path)] = WatchTarget{e.owner_sid, e.live_path};
      filter_paths.push_back(e.live_path);
    }
  }
  if (g_filter_on.load(std::memory_order_relaxed)) {
    LiveGuardFilterPushWatches(filter_paths);
  }

  std::vector<ULONG_PTR> drop;
  for (const auto& kv : st.dir_to_id) {
    if (desired.find(kv.first) == desired.end()) drop.push_back(kv.second);
  }
  for (ULONG_PTR id : drop) RemoveWatch(st, id);

  for (auto& kv : desired) {
    const std::wstring& dirKey = kv.first;
    Desired& want = kv.second;
    auto existing = st.dir_to_id.find(dirKey);
    if (existing == st.dir_to_id.end()) {
      auto dw = std::make_unique<DirWatch>();
      dw->id = st.next_id++;
      dw->dir_key = dirKey;
      dw->dir_path = want.dir_path;
      dw->by_name = std::move(want.by_name);

      HANDLE h = CreateFileW(dw->dir_path.c_str(), FILE_LIST_DIRECTORY,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                             OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED,
                             nullptr);
      if (h == INVALID_HANDLE_VALUE) continue;
      dw->handle = h;
      if (CreateIoCompletionPort(h, st.iocp, dw->id, 0) == nullptr) {
        CloseDirWatch(*dw);
        continue;
      }
      if (!ArmDirectoryRead(*dw)) {
        CloseDirWatch(*dw);
        continue;
      }
      const ULONG_PTR id = dw->id;
      st.dir_to_id.emplace(dirKey, id);
      st.by_id.emplace(id, std::move(dw));
    } else {
      auto wit = st.by_id.find(existing->second);
      if (wit == st.by_id.end()) continue;
      wit->second->by_name = std::move(want.by_name);
      if (!wit->second->io_pending) {
        if (!ArmDirectoryRead(*wit->second)) RemoveWatch(st, wit->first);
      }
    }
  }
}

void StopFilterThread() {
  g_filter_on.store(false, std::memory_order_relaxed);
  LiveGuardFilterDisconnect();
  if (g_filter_thread.joinable()) g_filter_thread.join();
}

void FilterRecvMain() {
  while (g_watch_run.load(std::memory_order_relaxed) &&
         g_filter_on.load(std::memory_order_relaxed)) {
    LIVEGUARD_FILTER_EVENT evt{};
    if (!LiveGuardFilterWaitEvent(evt)) {
      if (!g_watch_run.load(std::memory_order_relaxed) ||
          !g_filter_on.load(std::memory_order_relaxed)) {
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      continue;
    }
    std::wstring dos;
    if (!LiveGuardFilterLookupPath(evt.path_hash, dos)) continue;
    WatchTarget t;
    {
      std::lock_guard<std::mutex> lock(g_pending_mu);
      auto it = g_targets.find(ToLowerAsciiPath(dos));
      if (it == g_targets.end()) continue;
      t = it->second;
    }
    ScheduleCapture(t, GetTickCount64(), true);
  }
}

void EnsureFilter() {
  if (!LiveGuardFilterConnected()) {
    if (!LiveGuardFilterConnect()) {
      g_filter_on.store(false, std::memory_order_relaxed);
      return;
    }
  }
  g_filter_on.store(true, std::memory_order_relaxed);
  if (!g_filter_thread.joinable()) g_filter_thread = std::thread(FilterRecvMain);
}

void WatcherMain() {
  WatchState st;
  st.iocp = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 1);
  if (!st.iocp) {
    while (g_watch_run.load(std::memory_order_relaxed)) {
      auto policy = LoadLiveGuardPolicy();
      if (policy.enabled) {
        LiveGuardEngine engine(policy);
        FallbackSweep(engine);
      }
      for (int i = 0; i < 50 && g_watch_run.load(std::memory_order_relaxed); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
      }
    }
    return;
  }

  ULONGLONG last_refresh = 0;
  ULONGLONG last_fallback = 0;
  ULONGLONG last_policy = 0;
  LiveGuardPolicy policy;

  while (g_watch_run.load(std::memory_order_relaxed)) {
    const ULONGLONG now = GetTickCount64();
    if (last_policy == 0 || now - last_policy >= kPolicyReloadMs) {
      policy = LoadLiveGuardPolicy();
      last_policy = now;
    }

    if (!policy.enabled) {
      std::vector<ULONG_PTR> ids;
      for (const auto& kv : st.by_id) ids.push_back(kv.first);
      for (ULONG_PTR id : ids) RemoveWatch(st, id);
      StopFilterThread();
      {
        std::lock_guard<std::mutex> lock(g_pending_mu);
        g_pending.clear();
        g_targets.clear();
      }
      for (int i = 0; i < 10 && g_watch_run.load(std::memory_order_relaxed); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
      }
      continue;
    }

    EnsureFilter();
    LiveGuardEngine engine(policy);

    if (last_refresh == 0 || now - last_refresh >= kRefreshWatchesMs) {
      SyncDirWatches(engine, st);
      last_refresh = now;
    }

    DWORD bytes = 0;
    ULONG_PTR key = 0;
    LPOVERLAPPED pov = nullptr;
    const BOOL ok = GetQueuedCompletionStatus(st.iocp, &bytes, &key, &pov, kIocpWaitMs);
    const DWORD gle = ok ? ERROR_SUCCESS : GetLastError();
    if (pov != nullptr) {
      auto wit = st.by_id.find(key);
      if (wit != st.by_id.end()) {
        DirWatch& dw = *wit->second;
        dw.io_pending = false;
        if (ok) {
          HandleNotifyBuffer(dw, engine, GetTickCount64(), bytes);
          if (!ArmDirectoryRead(dw)) RemoveWatch(st, key);
        } else if (gle == ERROR_NOTIFY_ENUM_DIR || gle == ERROR_MORE_DATA) {
          ScheduleAllInDir(dw, GetTickCount64());
          if (!ArmDirectoryRead(dw)) RemoveWatch(st, key);
        } else {
          // Directory deleted, handle closed, or read aborted: drop the watch.
          // SyncDirWatches re-creates it if the path comes back.
          RemoveWatch(st, key);
        }
      }
      // Else: late completion for a watch already removed. Safe to ignore because
      // the key is an id, not a pointer, and pov is never dereferenced.
    }

    FlushDueCaptures(engine, GetTickCount64());

    const ULONGLONG now2 = GetTickCount64();
    if (last_fallback == 0 || now2 - last_fallback >= kFallbackSweepMs) {
      FallbackSweep(engine);
      last_fallback = now2;
    }
  }

  std::vector<ULONG_PTR> ids;
  for (const auto& kv : st.by_id) ids.push_back(kv.first);
  for (ULONG_PTR id : ids) RemoveWatch(st, id);
  StopFilterThread();
  CloseHandle(st.iocp);
}

}  // namespace

void StartLiveGuardWatcher() {
  bool expected = false;
  if (!g_watch_run.compare_exchange_strong(expected, true)) return;
  g_watch_thread = std::thread(WatcherMain);
}

void StopLiveGuardWatcher() {
  g_watch_run.store(false, std::memory_order_relaxed);
  LiveGuardFilterDisconnect();
  if (g_watch_thread.joinable()) g_watch_thread.join();
}

}  // namespace bsafe::service
