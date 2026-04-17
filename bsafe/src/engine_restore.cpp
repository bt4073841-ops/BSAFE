#include "engine_restore.h"

#include "engine_common.h"
#include "bsafe_compress.h"
#include "bsafe_crypto.h"
#include "bsafe_format.h"
#include "bsafe_manifest_chain.h"
#include "bsafe_repo.h"
#include "image_writer.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <mutex>
#include <queue>
#include <thread>
#include <unordered_map>
#include <vector>

static void seek_abs(HANDLE h, uint64_t off) {
  LARGE_INTEGER li{};
  li.QuadPart = (LONGLONG)off;
  if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN)) {
    DWORD e = GetLastError();
    throw std::runtime_error("SetFilePointerEx failed: " + narrow(winerr(e)));
  }
}

static void read_exact(HANDLE h, uint8_t* buf, uint32_t len) {
  DWORD got = 0;
  if (!ReadFile(h, buf, len, &got, nullptr) || got != len) {
    DWORD e = GetLastError();
    throw std::runtime_error("ReadFile(pack) failed: " + narrow(winerr(e)));
  }
}

static const size_t kRestoreWriteQueueMax = 64;

// Thread-safe pack handle pool: up to 16 open packs, per-pack mutex so different packs read in parallel.
class PackHandlePool {
public:
  PackHandlePool(const fs::path& repoRoot, const uint8_t* decryptionKey = nullptr)
    : repoRoot_(repoRoot), decryptionKey_(decryptionKey) {}

  void read_chunk(const ChunkLoc& loc, uint8_t* buf) {
    uint32_t stored = loc.storedLength ? loc.storedLength : loc.length;
    std::unique_lock<std::mutex> poolLock(poolMutex_);
    auto it = pool_.find(loc.packId);
    if (it == pool_.end()) {
      while (pool_.size() >= 64u) {
        bool evicted = false;
        for (auto it2 = pool_.begin(); it2 != pool_.end(); ++it2) {
          if (it2->second.mutex.try_lock()) {
            it2->second.mutex.unlock();
            pool_.erase(it2);
            evicted = true;
            break;
          }
        }
        if (!evicted) {
          poolLock.unlock();
          std::this_thread::yield();
          poolLock.lock();
        }
      }
      fs::path p = PackPath(repoRoot_, loc.packId);
      UniqueHandle h(CreateFileW(p.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
      if (!h) {
        DWORD e = GetLastError();
        throw std::runtime_error("Open pack failed: " + narrow(p.wstring()) + " : " + narrow(winerr(e)));
      }
      pool_.emplace(std::piecewise_construct, std::forward_as_tuple(loc.packId), std::forward_as_tuple());
      it = pool_.find(loc.packId);
      it->second.h = std::move(h);
    }
    Entry& ent = it->second;
    std::unique_lock<std::mutex> entryLock(ent.mutex);
    poolLock.unlock();
    if (decryptionKey_) {
      ReadChunkPayload(ent.h.get(), loc, buf, decryptionKey_);
      return;
    }
    seek_abs(ent.h.get(), loc.offset);
    if (stored < loc.length) {
      std::vector<uint8_t> tmp(stored);
      read_exact(ent.h.get(), tmp.data(), stored);
      if (!DecompressChunk(tmp.data(), stored, buf, loc.length))
        throw std::runtime_error("Decompress chunk failed");
    } else {
      read_exact(ent.h.get(), buf, loc.length);
    }
  }

private:
  struct Entry {
    UniqueHandle h;
    std::mutex mutex;
  };
  fs::path repoRoot_;
  const uint8_t* decryptionKey_ = nullptr;
  std::mutex poolMutex_;
  std::unordered_map<uint32_t, Entry> pool_;
};

namespace Engine {

static unsigned compute_restore_workers(uint32_t requested) {
  if (requested != 0) {
    if (requested > 64u) return 64u; // sanity cap
    return (unsigned)requested;
  }
  unsigned hc = std::thread::hardware_concurrency();
  if (hc == 0) hc = 4;
  // Sensible default: cap to avoid too many concurrent pack opens and random reads.
  if (hc > 16u) hc = 16u;
  if (hc < 1u) hc = 1u;
  return hc;
}

static void read_chunk_from_open_pack(HANDLE hPack, uint64_t& curPos, const ChunkLoc& loc, uint32_t expectedLen, uint8_t* out, const uint8_t* decryptionKey) {
  const uint32_t stored = loc.storedLength ? loc.storedLength : loc.length;
  if (loc.length != expectedLen) {
    throw std::runtime_error("Chunk length mismatch between manifest and index: expected=" + std::to_string(expectedLen)
      + " index=" + std::to_string(loc.length));
  }
  if (decryptionKey) {
    ReadChunkPayload(hPack, loc, out, decryptionKey);
    curPos = loc.offset + stored;
    return;
  }
  if (stored > loc.length) {
    throw std::runtime_error("Invalid storedLength > length for chunk");
  }
  if (loc.offset != curPos) {
    seek_abs(hPack, loc.offset);
    curPos = loc.offset;
  }
  if (stored < loc.length) {
    std::vector<uint8_t> tmp(stored);
    read_exact(hPack, tmp.data(), stored);
    curPos += stored;
    if (!DecompressChunk(tmp.data(), stored, out, loc.length))
      throw std::runtime_error("Decompress chunk failed");
  } else {
    read_exact(hPack, out, loc.length);
    curPos += loc.length;
  }
}

struct WriteItem {
  size_t idx = 0; // manifest entry index (for ordered output writes)
  uint64_t offset = 0;
  std::vector<uint8_t> data;
};

RestoreResult RestoreManifestIntoWriter(const RestoreManifestOptions& opt,
                                        IImageWriter& out,
                                        Reporter* reporter)
{
  if (opt.repoRoot.empty()) throw std::runtime_error("RestoreManifestIntoWriter: repoRoot is required");
  if (opt.manifestPath.empty()) throw std::runtime_error("RestoreManifestIntoWriter: manifestPath is required");

  const fs::path& repoRoot = opt.repoRoot;
  const fs::path& manifestPath = opt.manifestPath;
  const uint64_t baseOffset = opt.baseOffset;
  const bool bestEffort = opt.bestEffort;

  RestoreResult result{};

  std::vector<ManifestEntry> entries;
  {
    auto chain = ManifestChain::Resolve(repoRoot, manifestPath);
    entries = std::move(chain.resolvedEntriesByOffset);
  }
  if (entries.empty()) return result;

  if (opt.maxVolumeBytes != 0) {
    std::vector<ManifestEntry> filtered;
    for (const auto& e : entries) {
      if (e.off > opt.maxVolumeBytes) continue;
      if (e.len > opt.maxVolumeBytes - e.off) continue; // chunk extends past limit; skip
      filtered.push_back(e);
    }
    entries = std::move(filtered);
    if (entries.empty()) return result;
  }

  uint64_t totalBytes = 0;
  for (const auto& e : entries) {
    if (e.len > UINT64_MAX - totalBytes) throw std::runtime_error("Manifest total size overflow");
    totalBytes += e.len;
  }

  IndexReader index(repoRoot);
  PackHandlePool pool(repoRoot, opt.decryptionKey);
  const unsigned workerCount = compute_restore_workers(opt.workers);

  // Atomic counters for best-effort gap tracking across worker threads
  std::atomic<uint64_t> gapChunksMissing{0};
  std::atomic<uint64_t> gapChunksPackMissing{0};
  std::atomic<uint64_t> gapBytesZeroFilled{0};
  std::atomic<uint64_t> gapChunksShaMismatch{0};
  const bool verifyChunks = opt.verifyChunks;

  if (reporter) reporter->Phase("restore", 0, totalBytes);
  RateEstimator rate;

  std::mutex writeMutex;
  std::condition_variable writeCv;
  std::queue<WriteItem> writeQueue;
  std::atomic<bool> taskEnd{false};
  std::exception_ptr workerEx;  // written/read only under writeMutex
  std::atomic<int> workersRunning{(int)workerCount};

  auto writerThread = [&]() {
    uint64_t written = 0;
    uint64_t nextReport = 0;
    try {
      if (!opt.packOrder) {
        // Write in manifest order to keep output mostly sequential.
        // This avoids long-run slowdowns from random writes and cache thrash.
        std::unordered_map<size_t, WriteItem> pending;
        pending.reserve(kRestoreWriteQueueMax * 4);
        size_t nextIdx = 0;

        while (nextIdx < entries.size()) {
          Engine::CheckCancelled();

          // Pull available completed items into pending.
          {
            std::unique_lock<std::mutex> lock(writeMutex);
            while (writeQueue.empty() && pending.find(nextIdx) == pending.end() && !workerEx) {
              if (workersRunning.load() == 0) break;
              writeCv.wait_for(lock, std::chrono::milliseconds(250));
              Engine::CheckCancelled();
            }
            if (workerEx) std::rethrow_exception(workerEx);
            while (!writeQueue.empty()) {
              WriteItem it = std::move(writeQueue.front());
              writeQueue.pop();
              pending.emplace(it.idx, std::move(it));
            }
          }
          writeCv.notify_all();

          auto pit = pending.find(nextIdx);
          if (pit == pending.end()) {
            if (workersRunning.load() == 0) {
              throw std::runtime_error("Restore writer stalled: missing completed item for index " + std::to_string(nextIdx));
            }
            continue;
          }

          WriteItem item = std::move(pit->second);
          pending.erase(pit);

          // Sanity: expected offset from manifest ordering.
          if (item.offset != entries[nextIdx].off) {
            throw std::runtime_error("Restore writer received mismatched offset at idx " + std::to_string(nextIdx));
          }

          if (baseOffset > UINT64_MAX - item.offset) throw std::runtime_error("Write offset overflow");
          out.WriteAt(baseOffset + item.offset, item.data.data(), (uint32_t)item.data.size());
          written += item.data.size();
          nextIdx++;

          if (reporter) {
            if (opt.progressEveryBytes == 0 || written >= nextReport || written == totalBytes) {
              reporter->Progress(written, totalBytes);
              nextReport = (opt.progressEveryBytes == 0) ? written + 1 : (written + opt.progressEveryBytes);
            }
            uint64_t avg=0, win=0, eta=0, el=0;
            if (rate.MaybeCompute(written, totalBytes, avg, win, eta, el)) {
              reporter->Stats(avg, win, eta, el);
            }
          }
        }
      } else {
        // Pack-order mode prioritizes read locality; writes may arrive out of order.
        // Keep a simple writer to avoid buffering the whole restore in memory.
        size_t wroteItems = 0;
        while (wroteItems < entries.size()) {
          Engine::CheckCancelled();
          WriteItem item;
          {
            std::unique_lock<std::mutex> lock(writeMutex);
            while (writeQueue.empty() && !workerEx) {
              if (workersRunning.load() == 0) break;
              writeCv.wait_for(lock, std::chrono::milliseconds(250));
              Engine::CheckCancelled();
            }
            if (workerEx) std::rethrow_exception(workerEx);
            if (writeQueue.empty()) break;
            item = std::move(writeQueue.front());
            writeQueue.pop();
          }
          writeCv.notify_all();
          if (baseOffset > UINT64_MAX - item.offset) throw std::runtime_error("Write offset overflow");
          out.WriteAt(baseOffset + item.offset, item.data.data(), (uint32_t)item.data.size());
          written += item.data.size();
          wroteItems++;
          if (reporter) {
            if (opt.progressEveryBytes == 0 || written >= nextReport || written == totalBytes) {
              reporter->Progress(written, totalBytes);
              nextReport = (opt.progressEveryBytes == 0) ? written + 1 : (written + opt.progressEveryBytes);
            }
            uint64_t avg=0, win=0, eta=0, el=0;
            if (rate.MaybeCompute(written, totalBytes, avg, win, eta, el)) {
              reporter->Stats(avg, win, eta, el);
            }
          }
        }
      }
    } catch (...) {
      std::lock_guard<std::mutex> lock(writeMutex);
      if (!workerEx) workerEx = std::current_exception();
    }
    writeCv.notify_all();
  };

  auto worker_taskqueue = [&](std::queue<size_t>& taskQueue, std::mutex& taskMutex, std::condition_variable& taskCv) {
    struct Dec {
      std::atomic<int>* c;
      ~Dec() { c->fetch_sub(1); }
    } dec{ &workersRunning };
    try {
      while (true) {
        size_t idx = 0;
        bool got = false;
        {
          std::unique_lock<std::mutex> lock(taskMutex);
          while (taskQueue.empty() && !taskEnd.load()) {
            taskCv.wait_for(lock, std::chrono::milliseconds(250));
            Engine::CheckCancelled();
          }
          if (taskEnd.load() && taskQueue.empty()) break;
          if (!taskQueue.empty()) {
            idx = taskQueue.front();
            taskQueue.pop();
            got = true;
          }
        }
        if (!got) continue;
        Engine::CheckCancelled();
        const ManifestEntry& e = entries[idx];
        ChunkLoc loc{};
        bool chunkAvailable = true;

        if (!index.TryGet(e.sha, loc)) {
          if (!bestEffort)
            throw std::runtime_error("Missing chunk in index for sha " + hex_encode(e.sha.data(), e.sha.size()));
          chunkAvailable = false;
          gapChunksMissing.fetch_add(1);
          gapBytesZeroFilled.fetch_add(e.len);
        } else if (loc.length != e.len) {
          if (!bestEffort) {
            throw std::runtime_error("Chunk length mismatch between manifest and index for sha " + hex_encode(e.sha.data(), e.sha.size())
              + " manifest_len=" + std::to_string(e.len) + " index_len=" + std::to_string(loc.length));
          }
          chunkAvailable = false;
          gapChunksMissing.fetch_add(1);
          gapBytesZeroFilled.fetch_add(e.len);
        }

        WriteItem item;
        item.idx = idx;
        item.offset = e.off;

        if (chunkAvailable) {
          // Try to read from pack; in best-effort mode, zero-fill if pack is missing
          try {
            item.data.resize(e.len);
            pool.read_chunk(loc, item.data.data());
          } catch (const std::exception&) {
            if (!bestEffort) throw;
            // Pack file missing or unreadable
            item.data.assign(e.len, 0);
            chunkAvailable = false;
            gapChunksPackMissing.fetch_add(1);
            gapBytesZeroFilled.fetch_add(e.len);
          }
          // SAFETY (C2): hash the decrypted+decompressed payload and confirm it
          // matches the manifest. Detects pack corruption / encryption tampering.
          if (chunkAvailable && verifyChunks) {
            auto got = sha256_bytes(item.data.data(), (size_t)e.len);
            if (got != e.sha) {
              if (!bestEffort) {
                throw std::runtime_error("Restore: SHA mismatch at offset " + std::to_string(e.off) +
                                         " (chunk corrupt or tampered). Use --no-verify-chunks to bypass at your own risk.");
              }
              // best-effort: zero-fill the bad chunk and account for it.
              item.data.assign(e.len, 0);
              chunkAvailable = false;
              gapChunksShaMismatch.fetch_add(1);
              gapBytesZeroFilled.fetch_add(e.len);
            }
          }
        } else {
          // Index miss: zero-fill
          item.data.assign(e.len, 0);
        }
        {
          std::unique_lock<std::mutex> lock(writeMutex);
          while (writeQueue.size() >= kRestoreWriteQueueMax && !workerEx) {
            writeCv.wait_for(lock, std::chrono::milliseconds(250));
            Engine::CheckCancelled();
          }
          if (workerEx) break;
          writeQueue.push(std::move(item));
        }
        writeCv.notify_all();
      }
    } catch (...) {
      std::lock_guard<std::mutex> lock(writeMutex);
      if (!workerEx) workerEx = std::current_exception();
    }
    writeCv.notify_all();
  };

  // Build scheduling structures
  std::mutex taskMutex;
  std::condition_variable taskCv;
  std::queue<size_t> taskQueue;

  // Optional pack-ordered scheduling to reduce seeks: group by packId and sort by pack offset.
  std::unordered_map<uint32_t, std::vector<size_t>> packTasks;
  std::queue<uint32_t> packQueue;

  if (opt.packOrder) {
    packTasks.reserve(256);
    // Pre-resolve index locations so we can group by pack.
    for (size_t i = 0; i < entries.size(); ++i) {
      const auto& e = entries[i];
      ChunkLoc loc{};
      if (!index.TryGet(e.sha, loc) || loc.length != e.len) {
        packTasks[0].push_back(i); // missing or length mismatch
      } else {
        packTasks[loc.packId].push_back(i);
      }
    }
    // Sort each pack's tasks by pack offset to minimize seeks within the pack.
    for (auto& kv : packTasks) {
      const uint32_t pid = kv.first;
      auto& v = kv.second;
      if (pid == 0) continue;
      std::sort(v.begin(), v.end(), [&](size_t a, size_t b) {
        ChunkLoc la{}, lb{};
        (void)index.TryGet(entries[a].sha, la);
        (void)index.TryGet(entries[b].sha, lb);
        return la.offset < lb.offset;
      });
    }
    // Enqueue pack ids; process missing/zero-fill tasks first so we fail fast in strict mode.
    if (packTasks.find(0) != packTasks.end() && !packTasks[0].empty()) packQueue.push(0);
    for (const auto& kv : packTasks) {
      if (kv.first == 0) continue;
      if (!kv.second.empty()) packQueue.push(kv.first);
    }
  } else {
    for (size_t i = 0; i < entries.size(); ++i) taskQueue.push(i);
  }

  // RAII guard must be constructed BEFORE threads so it joins them on any exception.
  // On destruction (including stack unwinding), signal taskEnd so workers drain and exit
  // instead of hanging in their wait loop.
  struct JoinThreads {
    std::thread* writer_ = nullptr;
    std::vector<std::thread>* workers_ = nullptr;
    std::atomic<bool>* taskEnd_ = nullptr;
    std::condition_variable* taskCv_ = nullptr;
    void join_all() {
      if (taskEnd_) { taskEnd_->store(true); }
      if (taskCv_) { taskCv_->notify_all(); }
      if (workers_) for (auto& w : *workers_) if (w.joinable()) w.join();
      if (writer_ && writer_->joinable()) writer_->join();
      writer_ = nullptr;
      workers_ = nullptr;
    }
    ~JoinThreads() { join_all(); }
  } joinGuard;

  std::thread writer;
  std::vector<std::thread> workers;
  joinGuard.writer_ = &writer;
  joinGuard.workers_ = &workers;
  joinGuard.taskEnd_ = &taskEnd;
  joinGuard.taskCv_ = &taskCv;
  workers.reserve(workerCount);

  writer = std::thread(writerThread);
  auto worker_packorder = [&]() {
    struct Dec {
      std::atomic<int>* c;
      ~Dec() { c->fetch_sub(1); }
    } dec{ &workersRunning };
    try {
      while (true) {
        uint32_t pid = 0;
        bool got = false;
        {
          std::unique_lock<std::mutex> lock(taskMutex);
          while (packQueue.empty() && !taskEnd.load()) {
            taskCv.wait_for(lock, std::chrono::milliseconds(250));
            Engine::CheckCancelled();
          }
          if (taskEnd.load() && packQueue.empty()) break;
          if (!packQueue.empty()) {
            pid = packQueue.front();
            packQueue.pop();
            got = true;
          }
        }
        if (!got) continue;
        Engine::CheckCancelled();

        auto it = packTasks.find(pid);
        if (it == packTasks.end()) continue;
        auto& idxs = it->second;

        UniqueHandle hPack;
        uint64_t curPos = 0;
        if (pid != 0) {
          fs::path p = PackPath(repoRoot, pid);
          hPack.reset(CreateFileW(p.c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
          if (!hPack) {
            DWORD e = GetLastError();
            if (!bestEffort) throw std::runtime_error("Open pack failed: " + narrow(p.wstring()) + " : " + narrow(winerr(e)));
            // Best-effort: all chunks from this pack become zeros
            for (size_t idx : idxs) {
              gapChunksPackMissing.fetch_add(1);
              gapBytesZeroFilled.fetch_add(entries[idx].len);
              WriteItem item;
              item.idx = idx;
              item.offset = entries[idx].off;
              item.data.assign(entries[idx].len, 0);
              std::unique_lock<std::mutex> lock(writeMutex);
              while (writeQueue.size() >= kRestoreWriteQueueMax && !workerEx) {
                writeCv.wait_for(lock, std::chrono::milliseconds(250));
                Engine::CheckCancelled();
              }
              if (workerEx) break;
              writeQueue.push(std::move(item));
              writeCv.notify_all();
            }
            continue;
          }
          // Ensure we start reading from beginning unless first loc.offset says otherwise.
          curPos = 0;
        }

        for (size_t idx : idxs) {
          Engine::CheckCancelled();
          const ManifestEntry& e = entries[idx];
          WriteItem item;
          item.idx = idx;
          item.offset = e.off;
          item.data.assign(e.len, 0);

          if (pid == 0) {
            if (!bestEffort) {
              // This pack group represents missing chunks or length mismatches.
              throw std::runtime_error("Missing chunk in index (or length mismatch) for sha " + hex_encode(e.sha.data(), e.sha.size()));
            }
            gapChunksMissing.fetch_add(1);
            gapBytesZeroFilled.fetch_add(e.len);
          } else {
            ChunkLoc loc{};
            if (!index.TryGet(e.sha, loc) || loc.length != e.len) {
              if (!bestEffort) throw std::runtime_error("Missing chunk in index (or length mismatch) for sha " + hex_encode(e.sha.data(), e.sha.size()));
              gapChunksMissing.fetch_add(1);
              gapBytesZeroFilled.fetch_add(e.len);
            } else {
              try {
                read_chunk_from_open_pack(hPack.get(), curPos, loc, (uint32_t)e.len, item.data.data(), opt.decryptionKey);
              } catch (...) {
                if (!bestEffort) throw;
                gapChunksPackMissing.fetch_add(1);
                gapBytesZeroFilled.fetch_add(e.len);
                item.data.assign(e.len, 0);
              }
            }
          }

          {
            std::unique_lock<std::mutex> lock(writeMutex);
            while (writeQueue.size() >= kRestoreWriteQueueMax && !workerEx) {
              writeCv.wait_for(lock, std::chrono::milliseconds(250));
              Engine::CheckCancelled();
            }
            if (workerEx) break;
            writeQueue.push(std::move(item));
          }
          writeCv.notify_all();
        }
      }
    } catch (...) {
      std::lock_guard<std::mutex> lock(writeMutex);
      if (!workerEx) workerEx = std::current_exception();
    }
    writeCv.notify_all();
  };

  for (unsigned i = 0; i < workerCount; ++i) {
    if (opt.packOrder) workers.emplace_back(worker_packorder);
    else workers.emplace_back(worker_taskqueue, std::ref(taskQueue), std::ref(taskMutex), std::ref(taskCv));
  }

  taskEnd.store(true);
  taskCv.notify_all();

  joinGuard.join_all();

  if (workerEx) std::rethrow_exception(workerEx);

  const uint64_t miss = gapChunksMissing.load();
  const uint64_t packMiss = gapChunksPackMissing.load();
  const uint64_t shaMiss = gapChunksShaMismatch.load();
  result.chunksOk = entries.size() - miss - packMiss - shaMiss;
  result.chunksMissing = miss;
  result.chunksPackMissing = packMiss;
  result.chunksShaMismatch = shaMiss;
  result.bytesWritten = totalBytes - gapBytesZeroFilled.load();
  result.bytesZeroFilled = gapBytesZeroFilled.load();
  return result;
}

uint64_t ManifestUsedBytes(const fs::path& manifestPath) {
  // If path is under repo\manifests\, infer repo root and use the two-arg overload.
  if (!manifestPath.empty()) {
    const fs::path parent = manifestPath.parent_path();
    if (!parent.empty()) {
      const std::wstring parentName = parent.filename().wstring();
      if (_wcsicmp(parentName.c_str(), L"manifests") == 0) {
        const fs::path repoRoot = parent.parent_path();
        if (!repoRoot.empty()) return ManifestUsedBytes(repoRoot, manifestPath);
      }
    }
  }

  std::vector<ManifestEntry> entries;
  ReadManifestEntries(manifestPath, entries);
  uint64_t used = 0;
  for (const auto& e : entries) {
    if (e.off > UINT64_MAX - e.len) throw std::runtime_error("Manifest entry offset overflow");
    uint64_t end = e.off + e.len;
    if (end > used) used = end;
  }
  return used;
}

uint64_t ManifestUsedBytes(const fs::path& repoRoot, const fs::path& manifestPath) {
  auto chain = ManifestChain::Resolve(repoRoot, manifestPath);
  std::vector<ManifestEntry> entries = std::move(chain.resolvedEntriesByOffset);
  uint64_t used = 0;
  for (const auto& e : entries) {
    if (e.off > UINT64_MAX - e.len) throw std::runtime_error("Manifest entry offset overflow");
    uint64_t end = e.off + e.len;
    if (end > used) used = end;
  }
  return used;
}

} // namespace Engine

