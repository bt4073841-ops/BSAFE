#include "verify_engine_linux.hpp"

#include "chunk_read_linux.hpp"
#include "index_map_linux.hpp"
#include "manifest_meta.h"
#include "manifest_io_linux.hpp"
#include "pack_trailer_linux.hpp"
#include "repo_paths.hpp"
#include "sha256_linux.hpp"

#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <unordered_map>

#include "manifest_seal_linux.hpp"

namespace bsafe::verify_eng {

namespace {

std::string sha_hex(const std::array<uint8_t, 32>& sha) {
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

VerifyResult VerifyManifest(const VerifyOptions& opt, const std::function<void(uint64_t, uint64_t)>& onProgress) {
  namespace fs = std::filesystem;
  if (opt.repoRoot.empty()) throw std::runtime_error("VerifyManifest: repoRoot is required");
  if (opt.manifestPath.empty()) throw std::runtime_error("VerifyManifest: manifestPath is required");
  if (opt.quick && opt.checkSeal) throw std::runtime_error("verify: --quick cannot be used with --check-seal");

  bsafe::manifest::ManifestMeta meta = bsafe::manifest::ReadManifestMeta(opt.manifestPath);
  if (meta.chunk == 0) throw std::runtime_error("Manifest has invalid chunk size 0");

  std::vector<packfmt::ManifestEntry> entries = bsafe::manifest_io::ResolveManifestChain(opt.repoRoot, opt.manifestPath);

  uint64_t totalBytes = 0;
  for (const auto& e : entries) totalBytes += e.len;

  bsafe::manifest_seal::ManifestSeal seal{};
  const bool hasSeal = bsafe::manifest_seal::ReadManifestSeal(opt.manifestPath, seal);
  bool checkSeal = opt.checkSeal;
  if (checkSeal && !hasSeal) {
    std::cerr << "WARNING: --check-seal: manifest has no seal; skipped\n";
    checkSeal = false;
  }

  bsafe::index_map::ChunkIndexMap index(opt.repoRoot);
  VerifyResult stats{};
  const uint64_t total = entries.size();
  const uint32_t every = opt.progressEvery;

  if (opt.quick) {
    uint64_t processedBytes = 0;
    uint64_t quick_verified = 0;
    uint64_t quick_failed = 0;
    struct PackInfo {
      bool ok = false;
      uint64_t payloadBytes = 0;
    };
    std::unordered_map<uint32_t, PackInfo> packs;

    for (const auto& e : entries) {
      processedBytes += e.len;

      packfmt::ChunkLoc loc{};
      bool chunk_ok = true;
      if (!index.try_get(e.sha, loc)) {
        chunk_ok = false;
        std::cerr << "ERROR: MISSING sha=" << sha_hex(e.sha) << "\n";
      } else if (loc.length != e.len) {
        chunk_ok = false;
        std::cerr << "ERROR: LEN_MISMATCH sha=" << sha_hex(e.sha) << "\n";
      } else {
        const uint32_t stored = (loc.storedLength != 0) ? loc.storedLength : loc.length;
        auto it = packs.find(loc.packId);
        if (it == packs.end()) {
          PackInfo pi{};
          packfmt::PackTrailer t{};
          const fs::path packPath = bsafe::repo::PackFilePath(opt.repoRoot, loc.packId);
          if (!packfmt::ReadPackTrailer(packPath, t)) {
            chunk_ok = false;
            std::cerr << "ERROR: PACK_TRAILER_BAD pack=" << packPath.string() << "\n";
          } else if (t.ver != 1 || t.packId != loc.packId) {
            chunk_ok = false;
            std::cerr << "ERROR: PACK_TRAILER_MISMATCH pack=" << packPath.string() << "\n";
          } else {
            std::error_code ec;
            const uint64_t sz = fs::file_size(packPath, ec);
            if (ec || sz < sizeof(packfmt::PackTrailer)) {
              chunk_ok = false;
              std::cerr << "ERROR: PACK_SIZE_BAD pack=" << packPath.string() << "\n";
            } else if (sz != static_cast<uint64_t>(t.payloadBytes) + sizeof(packfmt::PackTrailer)) {
              chunk_ok = false;
              std::cerr << "ERROR: PACK_SIZE_MISMATCH pack=" << packPath.string() << "\n";
            } else {
              pi.ok = true;
              pi.payloadBytes = t.payloadBytes;
            }
          }
          it = packs.emplace(loc.packId, pi).first;
        }
        if (!it->second.ok) {
          chunk_ok = false;
        } else {
          const uint64_t end = static_cast<uint64_t>(loc.offset) + static_cast<uint64_t>(stored);
          if (end > it->second.payloadBytes) {
            chunk_ok = false;
            std::cerr << "ERROR: PACK_RANGE_OOB sha=" << sha_hex(e.sha) << "\n";
          }
        }
      }

      if (chunk_ok)
        quick_verified++;
      else
        quick_failed++;

      if (onProgress) {
        const uint64_t cur = quick_verified + quick_failed;
        if (every == 0 || (cur % every) == 0 || cur == total) onProgress(processedBytes, totalBytes);
      }
    }
    stats.verified_count = quick_verified;
    stats.failed_count = quick_failed;
    return stats;
  }

#if !defined(BSAFE_HAVE_OPENSSL)
  (void)onProgress;
  (void)every;
  (void)total;
  throw std::runtime_error("Full verify requires OpenSSL (SHA256). Use --quick or rebuild with OpenSSL.");
#else

  std::vector<uint8_t> buf(meta.chunk);
  bsafe::sha256::Stream sealStream;
  uint64_t streamBytes = 0;
  uint64_t processedBytes = 0;
  uint64_t full_verified = 0;
  uint64_t full_failed = 0;

  uint32_t currentPackId = 0;
  std::unique_ptr<std::ifstream> pack;
  bool currentPackOk = true;

  for (const auto& e : entries) {
    processedBytes += e.len;

    packfmt::ChunkLoc loc{};
    if (!index.try_get(e.sha, loc)) {
      full_failed++;
      std::cerr << "ERROR: MISSING sha=" << sha_hex(e.sha) << "\n";
    } else if (loc.length != e.len) {
      full_failed++;
      std::cerr << "ERROR: LEN_MISMATCH sha=" << sha_hex(e.sha) << "\n";
    } else if (e.len > meta.chunk) {
      full_failed++;
      std::cerr << "ERROR: OVERSIZE sha=" << sha_hex(e.sha) << "\n";
    } else {
      if (loc.packId != currentPackId) {
        currentPackId = loc.packId;
        const fs::path packPath = bsafe::repo::PackFilePath(opt.repoRoot, currentPackId);
        pack = std::make_unique<std::ifstream>(packPath, std::ios::binary);
        currentPackOk = static_cast<bool>(*pack);
        if (!currentPackOk) {
          std::cerr << "ERROR: PACK_OPEN_FAILED pack=" << packPath.string() << "\n";
        }
      }

      if (!currentPackOk) {
        full_failed++;
        std::cerr << "ERROR: PACK_MISSING sha=" << sha_hex(e.sha) << "\n";
      } else {
        chunk_io::ReadChunkPayload(*pack, loc, buf.data(), opt.decryptionKey);
        std::array<uint8_t, 32> calc = bsafe::sha256::hash_bytes(buf.data(), e.len);
        if (calc != e.sha) {
          full_failed++;
          std::cerr << "ERROR: CORRUPT sha=" << sha_hex(e.sha) << "\n";
        } else {
          if (checkSeal) {
            sealStream.update(buf.data(), e.len);
            streamBytes += e.len;
          }
          full_verified++;
        }
      }
    }

    if (onProgress) {
      const uint64_t cur = full_verified + full_failed;
      if (every == 0 || (cur % every) == 0 || cur == total) onProgress(processedBytes, totalBytes);
    }
  }

  stats.verified_count = full_verified;
  stats.failed_count = full_failed;

  if (checkSeal) {
    stats.sealChecked = true;
    auto dig = sealStream.final();
    if (dig != seal.streamSha || streamBytes != seal.bytes) {
      stats.sealOk = false;
      stats.failed_count++;
      std::cerr << "ERROR: SEAL_MISMATCH\n";
    }
  }

  return stats;
#endif
}

} // namespace bsafe::verify_eng
