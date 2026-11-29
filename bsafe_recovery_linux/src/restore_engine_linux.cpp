#include "restore_engine_linux.hpp"

#include "chunk_read_linux.hpp"
#include "index_map_linux.hpp"
#include "manifest_io_linux.hpp"
#include "ms_xpress_huffman.h"
#include "pack_index_format.hpp"
#include "repo_paths.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <exception>
#include <fstream>
#include <memory>
#include <mutex>
#include <queue>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <vector>

namespace bsafe::restore {

namespace {

constexpr size_t kRestoreWriteQueueMax = 64;

class PackReadPool {
public:
  explicit PackReadPool(std::filesystem::path repoRoot, const uint8_t* decryptionKey)
      : repoRoot_(std::move(repoRoot)), decryptionKey_(decryptionKey) {}

  void read_chunk(const packfmt::ChunkLoc& loc, uint8_t* buf) {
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
      std::filesystem::path p = bsafe::repo::PackFilePath(repoRoot_, loc.packId);
      auto f = std::make_unique<std::ifstream>(p, std::ios::binary);
      if (!*f) throw std::runtime_error("Open pack failed: " + p.string());
      const auto ins = pool_.try_emplace(loc.packId);
      it = ins.first;
      it->second.file = std::move(f);
    }
    Entry& ent = it->second;
    std::unique_lock<std::mutex> entryLock(ent.mutex);
    poolLock.unlock();
    chunk_io::ReadChunkPayload(*ent.file, loc, buf, decryptionKey_);
  }

private:
  struct Entry {
    std::unique_ptr<std::ifstream> file;
    std::mutex mutex;
  };
  std::filesystem::path repoRoot_;
  const uint8_t* decryptionKey_ = nullptr;
  std::mutex poolMutex_;
  std::unordered_map<uint32_t, Entry> pool_;
};

unsigned compute_restore_workers(uint32_t requested) {
  if (requested != 0) {
    if (requested > 64u) return 64u;
    return static_cast<unsigned>(requested);
  }
  unsigned hc = std::thread::hardware_concurrency();
  if (hc == 0) hc = 4;
  if (hc > 16u) hc = 16u;
  if (hc < 1u) hc = 1u;
  return hc;
}

void seek_pack(std::ifstream& pack, uint64_t off) {
  pack.clear();
  pack.seekg(static_cast<std::streamoff>(off), std::ios::beg);
  if (!pack) throw std::runtime_error("Seek pack failed");
}

// assign(0, 0) can make libstdc++ call memset(nullptr, 0, 0); GCC 13 -Wnonnull warns. Use clear for empty.
inline void vector_zero_assign(std::vector<uint8_t>& v, size_t n) {
  if (n == 0)
    v.clear();
  else
    v.assign(n, 0);
}

void read_chunk_from_open_pack(std::ifstream& pack, uint64_t& curPos, const packfmt::ChunkLoc& loc, uint32_t expectedLen,
                               uint8_t* out, const uint8_t* decryptionKey) {
  const uint32_t stored = loc.storedLength ? loc.storedLength : loc.length;
  if (loc.length != expectedLen) {
    throw std::runtime_error("Chunk length mismatch between manifest and index");
  }
  if (decryptionKey) {
    chunk_io::ReadChunkPayload(pack, loc, out, decryptionKey);
    curPos = loc.offset + stored;
    return;
  }
  if (stored > loc.length) throw std::runtime_error("Invalid storedLength > length for chunk");
  if (loc.offset != curPos) {
    seek_pack(pack, loc.offset);
    curPos = loc.offset;
  }
  if (stored < loc.length) {
    std::vector<uint8_t> tmp(stored);
    if (!pack.read(reinterpret_cast<char*>(tmp.data()), static_cast<std::streamsize>(stored)) ||
        static_cast<size_t>(pack.gcount()) != static_cast<size_t>(stored))
      throw std::runtime_error("Read pack failed");
    curPos += stored;
    if (!bsafe::xpress::DecompressHuffman(tmp.data(), stored, out, loc.length))
      bsafe::chunk_io::ThrowChunkDecompressFailed(loc, false);
  } else {
    if (!pack.read(reinterpret_cast<char*>(out), static_cast<std::streamsize>(loc.length)) ||
        static_cast<size_t>(pack.gcount()) != static_cast<size_t>(loc.length))
      throw std::runtime_error("Read pack failed");
    curPos += loc.length;
  }
}

struct WriteItem {
  size_t idx = 0;
  uint64_t offset = 0;
  std::vector<uint8_t> data;
};

std::string sha_hex_for_err(const std::array<uint8_t, 32>& sha) {
  static const char* hx = "0123456789abcdef";
  std::string s;
  s.resize(64);
  for (size_t i = 0; i < 32; ++i) {
    s[i * 2] = hx[sha[i] >> 4];
    s[i * 2 + 1] = hx[sha[i] & 0xF];
  }
  return s;
}

} // namespace

void PatchNtfsBootSector(uint8_t* sec512, uint32_t hiddenSectors, uint64_t totalSectors) {
  if (!sec512) throw std::runtime_error("boot sector buffer is null");
  const bool isNtfs =
      (sec512[3] == 'N' && sec512[4] == 'T' && sec512[5] == 'F' && sec512[6] == 'S');
  if (isNtfs) {
    *reinterpret_cast<uint32_t*>(sec512 + 0x1C) = hiddenSectors;
    *reinterpret_cast<uint64_t*>(sec512 + 0x28) = totalSectors;
  }
}

RestoreResult RestoreManifestToRaw(const RestoreManifestOptions& opt,
                                   bsafe::image_writer::IImageWriter& out,
                                   const std::function<void(uint64_t, uint64_t)>& onProgress) {
  namespace fs = std::filesystem;
  if (opt.repoRoot.empty()) throw std::runtime_error("RestoreManifestToRaw: repoRoot is required");
  if (opt.manifestPath.empty()) throw std::runtime_error("RestoreManifestToRaw: manifestPath is required");

  bsafe::index_map::ChunkIndexMap index(opt.repoRoot);
  std::vector<packfmt::ManifestEntry> entries =
      bsafe::manifest_io::ResolveManifestChain(opt.repoRoot, opt.manifestPath);
  if (entries.empty()) return {};

  if (opt.maxVolumeBytes != 0) {
    std::vector<packfmt::ManifestEntry> filtered;
    for (const auto& e : entries) {
      if (e.off > opt.maxVolumeBytes) continue;
      if (e.len > opt.maxVolumeBytes - e.off) continue;
      filtered.push_back(e);
    }
    entries = std::move(filtered);
    if (entries.empty()) return {};
  }

  uint64_t totalBytes = 0;
  for (const auto& e : entries) {
    if (e.len > UINT64_MAX - totalBytes) throw std::runtime_error("Manifest total size overflow");
    totalBytes += e.len;
  }

  PackReadPool pool(opt.repoRoot, opt.decryptionKey);
  const unsigned workerCount = compute_restore_workers(opt.workers);

  std::atomic<uint64_t> gapChunksMissing{0};
  std::atomic<uint64_t> gapChunksPackMissing{0};
  std::atomic<uint64_t> gapBytesZeroFilled{0};

  std::mutex writeMutex;
  std::condition_variable writeCv;
  std::queue<WriteItem> writeQueue;
  std::atomic<bool> taskEnd{false};
  std::exception_ptr workerEx;
  std::atomic<int> workersRunning{static_cast<int>(workerCount)};

  auto writerThread = [&]() {
    uint64_t written = 0;
    uint64_t nextReport = 0;
    try {
      if (!opt.packOrder) {
        std::unordered_map<size_t, WriteItem> pending;
        pending.reserve(kRestoreWriteQueueMax * 4);
        size_t nextIdx = 0;

        while (nextIdx < entries.size()) {
          {
            std::unique_lock<std::mutex> lock(writeMutex);
            while (writeQueue.empty() && pending.find(nextIdx) == pending.end() && !workerEx) {
              if (workersRunning.load() == 0) break;
              writeCv.wait_for(lock, std::chrono::milliseconds(250));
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

          if (item.offset != entries[nextIdx].off) {
            throw std::runtime_error("Restore writer received mismatched offset at idx " + std::to_string(nextIdx));
          }

          if (opt.baseOffset > UINT64_MAX - item.offset) throw std::runtime_error("Write offset overflow");
          out.write_at(opt.baseOffset + item.offset, item.data.data(), static_cast<uint32_t>(item.data.size()));
          written += item.data.size();
          nextIdx++;

          if (onProgress) {
            if (opt.progressEveryBytes == 0 || written >= nextReport || written == totalBytes) {
              onProgress(written, totalBytes);
              nextReport = (opt.progressEveryBytes == 0) ? written + 1 : (written + opt.progressEveryBytes);
            }
          }
        }
      } else {
        size_t wroteItems = 0;
        while (wroteItems < entries.size()) {
          WriteItem item;
          {
            std::unique_lock<std::mutex> lock(writeMutex);
            while (writeQueue.empty() && !workerEx) {
              if (workersRunning.load() == 0) break;
              writeCv.wait_for(lock, std::chrono::milliseconds(250));
            }
            if (workerEx) std::rethrow_exception(workerEx);
            if (writeQueue.empty()) break;
            item = std::move(writeQueue.front());
            writeQueue.pop();
          }
          writeCv.notify_all();
          if (opt.baseOffset > UINT64_MAX - item.offset) throw std::runtime_error("Write offset overflow");
          out.write_at(opt.baseOffset + item.offset, item.data.data(), static_cast<uint32_t>(item.data.size()));
          written += item.data.size();
          wroteItems++;
          if (onProgress) {
            if (opt.progressEveryBytes == 0 || written >= nextReport || written == totalBytes) {
              onProgress(written, totalBytes);
              nextReport = (opt.progressEveryBytes == 0) ? written + 1 : (written + opt.progressEveryBytes);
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
    } dec{&workersRunning};
    try {
      while (true) {
        size_t idx = 0;
        bool got = false;
        {
          std::unique_lock<std::mutex> lock(taskMutex);
          while (taskQueue.empty() && !taskEnd.load()) {
            taskCv.wait_for(lock, std::chrono::milliseconds(250));
          }
          if (taskEnd.load() && taskQueue.empty()) break;
          if (!taskQueue.empty()) {
            idx = taskQueue.front();
            taskQueue.pop();
            got = true;
          }
        }
        if (!got) continue;

        const packfmt::ManifestEntry& e = entries[idx];
        packfmt::ChunkLoc loc{};
        bool chunkAvailable = true;

        if (!index.try_get(e.sha, loc)) {
          if (!opt.bestEffort)
            throw std::runtime_error("Missing chunk in index for sha " + sha_hex_for_err(e.sha));
          chunkAvailable = false;
          gapChunksMissing.fetch_add(1);
          gapBytesZeroFilled.fetch_add(e.len);
        } else if (loc.length != e.len) {
          if (!opt.bestEffort) {
            throw std::runtime_error("Chunk length mismatch for sha " + sha_hex_for_err(e.sha));
          }
          chunkAvailable = false;
          gapChunksMissing.fetch_add(1);
          gapBytesZeroFilled.fetch_add(e.len);
        }

        WriteItem item;
        item.idx = idx;
        item.offset = e.off;

        if (chunkAvailable) {
          try {
            item.data.resize(e.len);
            pool.read_chunk(loc, item.data.data());
          } catch (...) {
            if (!opt.bestEffort) throw;
            vector_zero_assign(item.data, e.len);
            gapChunksPackMissing.fetch_add(1);
            gapBytesZeroFilled.fetch_add(e.len);
          }
        } else {
          vector_zero_assign(item.data, e.len);
        }

        {
          std::unique_lock<std::mutex> lock(writeMutex);
          while (writeQueue.size() >= kRestoreWriteQueueMax && !workerEx) {
            writeCv.wait_for(lock, std::chrono::milliseconds(250));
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

  std::mutex taskMutex;
  std::condition_variable taskCv;
  std::queue<size_t> taskQueue;
  std::unordered_map<uint32_t, std::vector<size_t>> packTasks;
  std::queue<uint32_t> packQueue;

  if (opt.packOrder) {
    for (size_t i = 0; i < entries.size(); ++i) {
      const auto& e = entries[i];
      packfmt::ChunkLoc loc{};
      if (!index.try_get(e.sha, loc) || loc.length != e.len) {
        packTasks[0].push_back(i);
      } else {
        packTasks[loc.packId].push_back(i);
      }
    }
    for (auto& kv : packTasks) {
      const uint32_t pid = kv.first;
      auto& v = kv.second;
      if (pid == 0) continue;
      std::sort(v.begin(), v.end(), [&](size_t a, size_t b) {
        packfmt::ChunkLoc la{}, lb{};
        (void)index.try_get(entries[a].sha, la);
        (void)index.try_get(entries[b].sha, lb);
        return la.offset < lb.offset;
      });
    }
    if (packTasks.find(0) != packTasks.end() && !packTasks[0].empty()) packQueue.push(0);
    for (const auto& kv : packTasks) {
      if (kv.first == 0) continue;
      if (!kv.second.empty()) packQueue.push(kv.first);
    }
  } else {
    for (size_t i = 0; i < entries.size(); ++i) taskQueue.push(i);
  }

  struct JoinThreads {
    std::thread* writer_ = nullptr;
    std::vector<std::thread>* workers_ = nullptr;
    std::atomic<bool>* taskEnd_ = nullptr;
    std::condition_variable* taskCv_ = nullptr;
    void join_all() {
      if (taskEnd_) taskEnd_->store(true);
      if (taskCv_) taskCv_->notify_all();
      if (workers_)
        for (auto& w : *workers_)
          if (w.joinable()) w.join();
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

  auto worker_packorder = [&]() {
    struct Dec {
      std::atomic<int>* c;
      ~Dec() { c->fetch_sub(1); }
    } dec{&workersRunning};
    try {
      while (true) {
        uint32_t pid = 0;
        bool got = false;
        {
          std::unique_lock<std::mutex> lock(taskMutex);
          while (packQueue.empty() && !taskEnd.load()) {
            taskCv.wait_for(lock, std::chrono::milliseconds(250));
          }
          if (taskEnd.load() && packQueue.empty()) break;
          if (!packQueue.empty()) {
            pid = packQueue.front();
            packQueue.pop();
            got = true;
          }
        }
        if (!got) continue;

        auto it = packTasks.find(pid);
        if (it == packTasks.end()) continue;
        auto& idxs = it->second;

        std::unique_ptr<std::ifstream> hPack;
        uint64_t curPos = 0;
        if (pid != 0) {
          fs::path p = bsafe::repo::PackFilePath(opt.repoRoot, pid);
          hPack = std::make_unique<std::ifstream>(p, std::ios::binary);
          if (!*hPack) {
            if (!opt.bestEffort) throw std::runtime_error("Open pack failed: " + p.string());
            for (size_t idx : idxs) {
              gapChunksPackMissing.fetch_add(1);
              gapBytesZeroFilled.fetch_add(entries[idx].len);
              WriteItem item;
              item.idx = idx;
              item.offset = entries[idx].off;
              vector_zero_assign(item.data, entries[idx].len);
              std::unique_lock<std::mutex> lock(writeMutex);
              while (writeQueue.size() >= kRestoreWriteQueueMax && !workerEx) {
                writeCv.wait_for(lock, std::chrono::milliseconds(250));
              }
              if (workerEx) break;
              writeQueue.push(std::move(item));
              writeCv.notify_all();
            }
            continue;
          }
          curPos = 0;
        }

        for (size_t idx : idxs) {
          const packfmt::ManifestEntry& e = entries[idx];
          WriteItem item;
          item.idx = idx;
          item.offset = e.off;
          vector_zero_assign(item.data, e.len);

          if (pid == 0) {
            if (!opt.bestEffort) {
              throw std::runtime_error("Missing chunk in index for sha " + sha_hex_for_err(e.sha));
            }
            gapChunksMissing.fetch_add(1);
            gapBytesZeroFilled.fetch_add(e.len);
          } else {
            packfmt::ChunkLoc loc{};
            if (!index.try_get(e.sha, loc) || loc.length != e.len) {
              if (!opt.bestEffort) throw std::runtime_error("Missing chunk for sha " + sha_hex_for_err(e.sha));
              gapChunksMissing.fetch_add(1);
              gapBytesZeroFilled.fetch_add(e.len);
            } else {
              try {
                read_chunk_from_open_pack(*hPack, curPos, loc, e.len, item.data.data(), opt.decryptionKey);
              } catch (...) {
                if (!opt.bestEffort) throw;
                gapChunksPackMissing.fetch_add(1);
                gapBytesZeroFilled.fetch_add(e.len);
                vector_zero_assign(item.data, e.len);
              }
            }
          }

          {
            std::unique_lock<std::mutex> lock(writeMutex);
            while (writeQueue.size() >= kRestoreWriteQueueMax && !workerEx) {
              writeCv.wait_for(lock, std::chrono::milliseconds(250));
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

  writer = std::thread(writerThread);
  for (unsigned i = 0; i < workerCount; ++i) {
    if (opt.packOrder)
      workers.emplace_back(worker_packorder);
    else
      workers.emplace_back(worker_taskqueue, std::ref(taskQueue), std::ref(taskMutex), std::ref(taskCv));
  }

  taskEnd.store(true);
  taskCv.notify_all();

  joinGuard.join_all();

  if (workerEx) std::rethrow_exception(workerEx);

  RestoreResult result{};
  result.chunksOk = entries.size() - gapChunksMissing.load() - gapChunksPackMissing.load();
  result.chunksMissing = gapChunksMissing.load();
  result.chunksPackMissing = gapChunksPackMissing.load();
  result.bytesWritten = totalBytes - gapBytesZeroFilled.load();
  result.bytesZeroFilled = gapBytesZeroFilled.load();
  return result;
}

} // namespace bsafe::restore
