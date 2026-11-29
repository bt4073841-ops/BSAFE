#include "engine_verify.h"

#include "bsafe_compress.h"
#include "bsafe_crypto.h"
#include "bsafe_format.h"
#include "bsafe_log.h"
#include "bsafe_manifest_chain.h"
#include "bsafe_repo.h"

#include <vector>
#include <unordered_map>
#include <algorithm>

static UniqueHandle open_pack_ro(const fs::path& repoRoot, uint32_t packId) {
  fs::path p = PackPath(repoRoot, packId);
  UniqueHandle h(CreateFileW(p.c_str(), GENERIC_READ,
    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
    FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!h) {
    DWORD e = GetLastError();
    throw std::runtime_error("Open pack failed: " + narrow(p.wstring()) + " : " + narrow(winerr(e)));
  }
  return h;
}

namespace Engine {

static std::vector<uint32_t> list_all_pack_ids(const fs::path& repoRoot) {
  std::vector<uint32_t> ids;
  const fs::path packsDir = RepoPacksDir(repoRoot);
  if (!fs::exists(packsDir)) return ids;
  for (const auto& de : fs::directory_iterator(packsDir)) {
    if (!de.is_regular_file()) continue;
    const fs::path p = de.path();
    if (p.extension() != ".bspack") continue;
    const std::wstring fn = p.filename().wstring();
    if (fn.size() != 13) continue; // "000001.bspack"
    try {
      uint32_t id = (uint32_t)std::stoul(fn.substr(0, 6));
      ids.push_back(id);
    } catch (...) {}
  }
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
  return ids;
}

VerifyPackHashResult VerifyPacksByTrailerSha256(const VerifyPackHashOptions& opt, Reporter* reporter) {
  if (opt.repoRoot.empty()) throw std::runtime_error("VerifyPacks: repoRoot is required");

  std::vector<uint32_t> packIds = opt.packIds;
  if (packIds.empty()) packIds = list_all_pack_ids(opt.repoRoot);
  std::sort(packIds.begin(), packIds.end());
  packIds.erase(std::unique(packIds.begin(), packIds.end()), packIds.end());

  // Collect payload sizes from trailers first so we can compute totalBytes for ETA.
  struct PInfo { uint64_t payloadBytes = 0; std::array<uint8_t,32> sha{}; };
  std::unordered_map<uint32_t, PInfo> info;
  info.reserve(packIds.size() + 8);

  uint64_t totalBytes = 0;
  VerifyPackHashResult r{};
  for (uint32_t id : packIds) {
    const fs::path packPath = PackPath(opt.repoRoot, id);
    PackTrailer t{};
    if (!ReadPackTrailer(packPath, t) || t.ver != 1 || t.packId != id) {
      r.bad++;
      Log::Error("verify", "PACK_TRAILER_BAD pack=" + narrow(packPath.wstring()));
      continue;
    }
    std::error_code ec;
    uint64_t sz = (uint64_t)fs::file_size(packPath, ec);
    if (ec || sz < sizeof(PackTrailer) || sz != (uint64_t)t.payloadBytes + (uint64_t)sizeof(PackTrailer)) {
      r.bad++;
      Log::Error("verify", "PACK_SIZE_MISMATCH pack=" + narrow(packPath.wstring()));
      continue;
    }
    PInfo pi{};
    pi.payloadBytes = t.payloadBytes;
    memcpy(pi.sha.data(), t.payloadSha256, 32);
    info[id] = pi;
    totalBytes += pi.payloadBytes;
  }

  if (reporter) reporter->Phase("verify_packs", 0, totalBytes);
  RateEstimator rate;

  // Hash payloads sequentially.
  std::vector<uint8_t> buf(4ull * 1024ull * 1024ull);
  uint64_t done = 0;

  for (uint32_t id : packIds) {
    CheckCancelled();
    auto it = info.find(id);
    if (it == info.end()) continue; // already counted bad

    const fs::path packPath = PackPath(opt.repoRoot, id);
    UniqueHandle h(CreateFileW(packPath.c_str(), GENERIC_READ,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
      FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!h) {
      r.bad++;
      Log::Error("verify", "Open pack failed: " + narrow(packPath.wstring()) + " : " + narrow(winerr(GetLastError())));
      continue;
    }

    Sha256Stream s;
    uint64_t remaining = it->second.payloadBytes;
    bool packOk = true;
    while (remaining > 0) {
      CheckCancelled();
      const uint32_t toRead = (uint32_t)std::min<uint64_t>(remaining, buf.size());
      DWORD got = 0;
      const BOOL ok = ReadFile(h.get(), buf.data(), toRead, &got, nullptr);
      if (!ok || got != toRead) {
        r.bad++;
        packOk = false;
        if (!ok) {
          Log::Error("verify", "Read pack failed: " + narrow(packPath.wstring()) + " : " + narrow(winerr(GetLastError())));
        } else {
          Log::Error("verify", "Read pack failed: " + narrow(packPath.wstring()) + " : unexpected EOF (truncated pack)");
        }
        break;
      }
      s.Update(buf.data(), toRead);
      remaining -= toRead;
      done += toRead;
      r.bytesHashed += toRead;

      if (reporter) {
        reporter->Progress(done, totalBytes);
        uint64_t avg = 0, win = 0, eta = 0, elapsed = 0;
        if (rate.MaybeCompute(done, totalBytes, avg, win, eta, elapsed)) reporter->Stats(avg, win, eta, elapsed);
      }
    }

    if (!packOk) {
      // pack already counted as bad; don't finalize SHA on partial reads
      continue;
    }

    if (it->second.payloadBytes == 0) {
      // Empty pack payload: SHA of empty.
      auto dig = s.Final();
      if (dig != it->second.sha) {
        r.bad++;
        Log::Error("verify", "PACK_SHA_MISMATCH pack=" + narrow(packPath.wstring()));
      } else {
        r.ok++;
      }
      continue;
    }

    // Compare SHA
    auto dig = s.Final();
    if (dig != it->second.sha) {
      r.bad++;
      Log::Error("verify", "PACK_SHA_MISMATCH pack=" + narrow(packPath.wstring()));
    } else {
      r.ok++;
    }
  }

  return r;
}

VerifyResult VerifyManifest(const VerifyOptions& opt, Reporter* reporter) {
  if (opt.repoRoot.empty()) throw std::runtime_error("VerifyManifest: repoRoot is required");
  if (opt.manifestPath.empty()) throw std::runtime_error("VerifyManifest: manifestPath is required");
  if ((opt.quick || opt.indexOnly) && opt.checkSeal) throw std::runtime_error("verify: --quick/--index-only cannot be used with --check-seal");
  if (opt.indexOnly && opt.quick) throw std::runtime_error("verify: --index-only and --quick are mutually exclusive");
  if (opt.quickSamplePct > 100) throw std::runtime_error("verify: --quick-sample-pct must be in [0, 100]");

  ManifestMeta meta = ReadManifestMeta(opt.manifestPath);
  if (meta.chunk == 0) throw std::runtime_error("Manifest has invalid chunk size 0");
  std::vector<ManifestEntry> entries;
  entries.reserve((size_t)(meta.size / meta.chunk) + 4);
  {
    auto chain = ManifestChain::Resolve(opt.repoRoot, opt.manifestPath);
    entries = std::move(chain.resolvedEntriesByOffset);
  }
  uint64_t totalBytes = 0;
  for (const auto& e : entries) totalBytes += e.len;

  ManifestSeal seal;
  bool hasSeal = ReadManifestSeal(opt.manifestPath, seal);
  bool checkSeal = opt.checkSeal;
  if (checkSeal && !hasSeal) {
    // Delta-chain leaf manifests intentionally omit seal lines today. Also, older manifests may not have seals.
    // Honor help text: check seal if present, otherwise warn and continue.
    Log::Warn("verify", "--check-seal: manifest has no seal; skipped");
    checkSeal = false;
  }

  IndexReader index(opt.repoRoot);

  VerifyResult r{};
  const uint64_t total = (uint64_t)entries.size();
  const uint32_t every = opt.progressEvery;

  if (opt.quick || opt.indexOnly) {
    // Audit W5.3: Combined metadata + (optional) payload sampling path.
    //
    //   --index-only      : pure metadata check (legacy --quick behaviour).
    //   --quick           : metadata check PLUS payload-hash a deterministic
    //                       random sample of chunks (default 1%).
    //
    // Metadata checks (always):
    //   - manifest entry exists in the index
    //   - index-recorded length matches manifest length
    //   - the referenced pack exists and has a valid trailer (CRC + matching packId)
    //   - the chunk's (offset, storedLength) range fits inside the pack payload
    //
    // Payload sampling (only when opt.quick && !opt.indexOnly && quickSamplePct > 0):
    //   - we payload-hash a uniformly distributed sample of chunks. The sample
    //     is selected by `(stableSampleHash(chunkSha) % 1_000_000) < threshold`,
    //     which is deterministic per repo+manifest so re-running verify with
    //     the same sample-pct hits the same chunks (good for triage) but the
    //     selection has no pathological correlation with pack layout.
    if (reporter) reporter->Phase(opt.indexOnly ? "verify_index_only" : "verify_quick", 0, totalBytes);
    const bool doSample = (opt.quick && !opt.indexOnly && opt.quickSamplePct > 0);
    const uint32_t sampleThreshold = doSample
        ? (opt.quickSamplePct >= 100 ? 1000000u : opt.quickSamplePct * 10000u)
        : 0u;
    std::vector<uint8_t> sampleBuf;
    if (doSample) sampleBuf.resize(meta.chunk);
    UniqueHandle samplePack;
    uint32_t samplePackId = 0;
    bool samplePackOk = false;
    uint64_t processedBytes = 0;
    RateEstimator rate;

    struct PackInfo {
      bool ok = false;
      uint64_t payloadBytes = 0;
    };
    std::unordered_map<uint32_t, PackInfo> packs;
    packs.reserve(256);

    for (const auto& e : entries) {
      CheckCancelled();
      processedBytes += e.len;

      ChunkLoc loc{};
      bool ok = true;
      if (!index.TryGet(e.sha, loc)) {
        ok = false;
        Log::Error("verify", "MISSING sha=" + hex_encode(e.sha.data(), e.sha.size()));
      } else if (loc.length != e.len) {
        ok = false;
        Log::Error("verify", "LEN_MISMATCH sha=" + hex_encode(e.sha.data(), e.sha.size()));
      } else {
        const uint32_t stored = (loc.storedLength != 0) ? loc.storedLength : loc.length;
        auto it = packs.find(loc.packId);
        if (it == packs.end()) {
          PackInfo pi{};
          PackTrailer t{};
          const fs::path packPath = PackPath(opt.repoRoot, loc.packId);
          if (!ReadPackTrailer(packPath, t)) {
            ok = false;
            Log::Error("verify", "PACK_TRAILER_BAD pack=" + narrow(packPath.wstring()));
          } else if (t.ver != 1 || t.packId != loc.packId) {
            ok = false;
            Log::Error("verify", "PACK_TRAILER_MISMATCH pack=" + narrow(packPath.wstring()));
          } else {
            // Sanity: file size should be payloadBytes + trailer
            std::error_code ec;
            uint64_t sz = (uint64_t)fs::file_size(packPath, ec);
            if (ec || sz < sizeof(PackTrailer)) {
              ok = false;
              Log::Error("verify", "PACK_SIZE_BAD pack=" + narrow(packPath.wstring()));
            } else if (sz != (uint64_t)t.payloadBytes + (uint64_t)sizeof(PackTrailer)) {
              ok = false;
              Log::Error("verify", "PACK_SIZE_MISMATCH pack=" + narrow(packPath.wstring())
                         + " file=" + std::to_string(sz) + " payload=" + std::to_string((unsigned long long)t.payloadBytes));
            } else {
              pi.ok = true;
              pi.payloadBytes = t.payloadBytes;
            }
          }
          it = packs.emplace(loc.packId, pi).first;
        }
        if (!it->second.ok) {
          ok = false;
        } else {
          const uint64_t end = (uint64_t)loc.offset + (uint64_t)stored;
          if (end > it->second.payloadBytes) {
            ok = false;
            Log::Error("verify", "PACK_RANGE_OOB sha=" + hex_encode(e.sha.data(), e.sha.size())
                       + " pack=" + std::to_string(loc.packId)
                       + " off=" + std::to_string((unsigned long long)loc.offset)
                       + " len=" + std::to_string((unsigned long long)stored)
                       + " payload=" + std::to_string((unsigned long long)it->second.payloadBytes));
          }
        }
      }

      // Audit W5.3: Payload sample. Only perform when:
      //   - sampling is enabled,
      //   - all metadata checks above passed (no point payload-hashing a
      //     chunk we already know is missing/corrupt at the index level),
      //   - this chunk is selected by the deterministic sampler.
      if (ok && doSample) {
        // Stable per-chunk hash from the SHA. We use the first 4 bytes (already
        // a strong hash) as a uniform pseudo-random source. Modulo 1_000_000
        // gives a 0.0001%-precision threshold.
        uint32_t bucket = 0;
        memcpy(&bucket, e.sha.data(), sizeof(bucket));
        if ((bucket % 1000000u) < sampleThreshold) {
          try {
            if (loc.packId != samplePackId || !samplePack) {
              samplePack = open_pack_ro(opt.repoRoot, loc.packId);
              samplePackId = loc.packId;
              samplePackOk = true;
            }
            if (samplePackOk) {
              ReadChunkPayload(samplePack.get(), loc, sampleBuf.data(), opt.decryptionKey);
              auto calc = sha256_bytes(sampleBuf.data(), e.len);
              r.sampled++;
              if (calc != e.sha) {
                ok = false;
                r.sampledBad++;
                Log::Error("verify", "SAMPLE_CORRUPT sha=" + hex_encode(e.sha.data(), e.sha.size())
                           + " pack=" + std::to_string(loc.packId)
                           + " off=" + std::to_string((unsigned long long)loc.offset));
              }
            } else {
              ok = false;
              Log::Error("verify", "SAMPLE_PACK_OPEN_FAILED pack=" + std::to_string(loc.packId));
            }
          } catch (const std::exception& ex) {
            ok = false;
            samplePackOk = false;
            Log::Error("verify", std::string("SAMPLE_READ_FAILED sha=") + hex_encode(e.sha.data(), e.sha.size())
                       + " pack=" + std::to_string(loc.packId) + " err=" + ex.what());
          }
        }
      }

      if (ok) r.ok++;
      else r.bad++;

      if (reporter) {
        uint64_t cur = r.ok + r.bad;
        if (every == 0 || (cur % every) == 0 || cur == total) reporter->Progress(processedBytes, totalBytes);
        uint64_t avg = 0, win = 0, eta = 0, elapsed = 0;
        if (rate.MaybeCompute(processedBytes, totalBytes, avg, win, eta, elapsed)) {
          reporter->Stats(avg, win, eta, elapsed);
        }
      }
    }
    if (doSample) {
      Log::Info("verify",
                "Quick verify sampled " + std::to_string(r.sampled) +
                " chunk(s) at " + std::to_string(opt.quickSamplePct) + "% (bad=" +
                std::to_string(r.sampledBad) + ").");
    }
    return r;
  }

  std::vector<uint8_t> buf(meta.chunk);
  Sha256Stream stream;
  uint64_t streamBytes = 0;
  uint64_t processedBytes = 0;
  RateEstimator rate;

  uint32_t currentPackId = 0;
  UniqueHandle pack;
  bool currentPackOk = true;

  if (reporter) reporter->Phase("verify", 0, totalBytes);

  for (const auto& e : entries) {
    CheckCancelled();
    processedBytes += e.len;

    ChunkLoc loc{};
    if (!index.TryGet(e.sha, loc)) {
      r.bad++;
      Log::Error("verify", "MISSING sha=" + hex_encode(e.sha.data(), e.sha.size()));
    } else if (loc.length != e.len) {
      r.bad++;
      Log::Error("verify", "LEN_MISMATCH sha=" + hex_encode(e.sha.data(), e.sha.size()));
    } else if (e.len > meta.chunk) {
      r.bad++;
      Log::Error("verify", "OVERSIZE sha=" + hex_encode(e.sha.data(), e.sha.size())
                 + " len=" + std::to_string(e.len) + " chunk=" + std::to_string(meta.chunk));
    } else {
      if (loc.packId != currentPackId) {
        currentPackId = loc.packId;
        try {
          pack = open_pack_ro(opt.repoRoot, currentPackId);
          currentPackOk = true;
        } catch (const std::exception& ex) {
          currentPackOk = false;
          Log::Error("verify", std::string("PACK_OPEN_FAILED pack=") + std::to_string(currentPackId) + " err=" + ex.what());
        }
      }

      if (!currentPackOk) {
        r.bad++;
        Log::Error("verify", "PACK_MISSING sha=" + hex_encode(e.sha.data(), e.sha.size())
                   + " pack=" + std::to_string(loc.packId));
      } else {
      ReadChunkPayload(pack.get(), loc, buf.data(), opt.decryptionKey);

      auto calc = sha256_bytes(buf.data(), e.len);
      if (calc != e.sha) {
        r.bad++;
        Log::Error("verify", "CORRUPT sha=" + hex_encode(e.sha.data(), e.sha.size()));
      } else {
        // Only legacy v1 seals need the per-chunk plaintext stream; v2 seals are
        // recomputed from manifest entries below (no pack reads needed).
        if (checkSeal && seal.version != 2) { stream.Update(buf.data(), e.len); streamBytes += e.len; }
        r.ok++;
      }
      }
    }

    if (reporter) {
      uint64_t cur = r.ok + r.bad;
      if (every == 0 || (cur % every) == 0 || cur == total) reporter->Progress(processedBytes, totalBytes);
      uint64_t avg = 0, win = 0, eta = 0, elapsed = 0;
      if (rate.MaybeCompute(processedBytes, totalBytes, avg, win, eta, elapsed)) {
        reporter->Stats(avg, win, eta, elapsed);
      }
    }
  }

  if (checkSeal) {
    CheckCancelled();
    r.sealChecked = true;
    std::array<uint8_t, 32> dig{};
    uint64_t observedBytes = 0;
    if (seal.version == 2) {
      // v2: deterministic seal recomputed from manifest entries (no pack reads).
      // Both the digest and the byte count must use the canonical (per-offset
      // last-wins) entry set so a resume-induced duplicate tail does not cause
      // a false-positive verify failure. ComputeManifestSealV2 already dedups
      // internally; we mirror that here for observedBytes.
      auto canonical = CanonicalManifestEntries(entries);
      dig = ComputeManifestSealV2(canonical);
      for (const auto& e : canonical) observedBytes += e.len;
    } else {
      dig = stream.Final();
      observedBytes = streamBytes;
    }
    if (dig != seal.streamSha || observedBytes != seal.bytes) {
      r.sealOk = false;
      Log::Error("verify", std::string("SEAL_MISMATCH v=") + std::to_string(seal.version) +
                 " expected=" + hex_encode(seal.streamSha.data(), seal.streamSha.size()) +
                 " got=" + hex_encode(dig.data(), dig.size()) +
                 " bytes_expected=" + std::to_string(seal.bytes) + " bytes_got=" + std::to_string(observedBytes));
      r.bad++;
    }
  }

  return r;
}

} // namespace Engine

