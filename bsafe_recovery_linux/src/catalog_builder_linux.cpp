#include "catalog_builder_linux.hpp"

#include "index_map_linux.hpp"
#include "repo_crypto_linux.hpp"
#include "repo_paths.hpp"
#include "volume_reader_linux.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <vector>

namespace bsafe::catalog {

namespace {

constexpr char kCatalogMagic[16] = {'B', 'S', 'A', 'F', 'E', '_', 'C', 'A', 'T', 'A', 'L', 'O', 'G', '\0', '\0', '\0'};
constexpr uint32_t kCatalogVersion = 1;

constexpr uint32_t ATTR_TYPE_STANDARD_INFORMATION = 0x10;
constexpr uint32_t ATTR_TYPE_FILE_NAME            = 0x30;
constexpr uint32_t ATTR_TYPE_DATA                 = 0x80;
constexpr uint32_t ATTR_TYPE_END                  = 0xFFFFFFFFu;

inline uint16_t rd16(const uint8_t* p) { uint16_t v; std::memcpy(&v, p, 2); return v; }
inline uint32_t rd32(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }
inline uint64_t rd64(const uint8_t* p) { uint64_t v; std::memcpy(&v, p, 8); return v; }

inline int64_t rd_signed_le(const uint8_t* p, size_t nbytes) {
  int64_t v = 0;
  for (size_t i = 0; i < nbytes; ++i) v |= static_cast<int64_t>(p[i]) << (8 * i);
  const int shift = static_cast<int>(64 - (nbytes * 8));
  v = (v << shift) >> shift;
  return v;
}

uint32_t calc_record_size(int32_t clustersPer, uint32_t bytesPerCluster) {
  if (clustersPer == 0) return 0;
  if (clustersPer > 0) return static_cast<uint32_t>(clustersPer) * bytesPerCluster;
  uint32_t shift = static_cast<uint32_t>(-clustersPer);
  if (shift >= 31) return 0;
  return 1u << shift;
}

void apply_usa_fixup(uint8_t* buf, uint32_t bytes, uint16_t bytesPerSector) {
  if (!buf || bytes < 64 || bytesPerSector == 0) return;
  const uint16_t usaOff = rd16(buf + 0x04);
  const uint16_t usaCount = rd16(buf + 0x06);
  if (usaOff == 0 || usaCount < 2) return;
  if (static_cast<uint32_t>(usaOff) + static_cast<uint32_t>(usaCount) * 2 > bytes) return;
  const uint16_t usn = rd16(buf + usaOff);
  const uint8_t* usa = buf + usaOff + 2;
  const uint32_t sectors = bytes / bytesPerSector;
  if (sectors + 1 != usaCount) return;
  for (uint32_t i = 0; i < sectors; ++i) {
    uint32_t end = (i + 1) * bytesPerSector;
    if (end < 2 || end > bytes) return;
    uint16_t* last = reinterpret_cast<uint16_t*>(buf + end - 2);
    if (*last != usn) return;
    uint16_t fix = rd16(usa + (i * 2));
    *last = fix;
  }
}

struct RunEntry {
  int64_t lcn;
  uint64_t vcn;
  uint64_t len;
};

std::vector<RunEntry> parse_runlist(const uint8_t* rl, uint32_t bytes, uint64_t startVcn) {
  std::vector<RunEntry> runs;
  uint32_t i = 0;
  int64_t curLcn = 0;
  uint64_t vcn = startVcn;
  while (i < bytes) {
    uint8_t hdr = rl[i++];
    if (hdr == 0) break;
    uint8_t lenBytes = hdr & 0x0F;
    uint8_t offBytes = (hdr >> 4) & 0x0F;
    if (lenBytes == 0 || lenBytes > 8 || offBytes > 8) break;
    if (i + lenBytes + offBytes > bytes) break;
    uint64_t runLen = 0;
    for (uint8_t j = 0; j < lenBytes; ++j) runLen |= static_cast<uint64_t>(rl[i + j]) << (8 * j);
    i += lenBytes;
    bool sparse = false;
    if (offBytes > 0) {
      int64_t relOff = rd_signed_le(rl + i, offBytes);
      i += offBytes;
      curLcn += relOff;
    } else {
      sparse = true;
    }
    RunEntry r{};
    r.vcn = vcn;
    r.len = runLen;
    r.lcn = sparse ? -1 : curLcn;
    runs.push_back(r);
    vcn += runLen;
  }
  return runs;
}

const RunEntry* find_run_for_vcn(const std::vector<RunEntry>& runs, uint64_t vcn) {
  if (runs.empty()) return nullptr;
  size_t lo = 0, hi = runs.size();
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (runs[mid].vcn + runs[mid].len <= vcn) lo = mid + 1;
    else hi = mid;
  }
  if (lo < runs.size() && vcn >= runs[lo].vcn && vcn < runs[lo].vcn + runs[lo].len)
    return &runs[lo];
  return nullptr;
}

// Resolve an MFT record range (startRecord..startRecord+count-1) into a
// contiguous in-memory buffer of `count * fileRecordSize` bytes. Records
// covered by sparse runs (no LCN) are left zero-filled, mirroring the
// Windows behaviour. Reads are issued via VolumeImageReader::read_at; the
// reader's own chunk cache amortises pack-file decompression across batches.
void bulk_read_mft(bsafe::volume::VolumeImageReader& reader,
                   const std::vector<RunEntry>& mftRuns,
                   uint32_t bytesPerCluster, uint32_t fileRecordSize,
                   uint64_t startRecord, uint64_t count,
                   std::vector<uint8_t>& buf) {
  uint64_t startByte = startRecord * fileRecordSize;
  uint64_t totalBytes = count * fileRecordSize;
  buf.assign(static_cast<size_t>(totalBytes), 0);

  uint64_t pos = startByte;
  uint64_t remaining = totalBytes;
  uint64_t bufOff = 0;

  while (remaining > 0) {
    uint64_t vcn = pos / bytesPerCluster;
    uint64_t vcnOff = pos % bytesPerCluster;
    const RunEntry* run = find_run_for_vcn(mftRuns, vcn);
    if (!run) break;

    uint64_t runEnd = run->vcn + run->len;
    uint64_t bytesAvail = (runEnd - vcn) * bytesPerCluster - vcnOff;
    uint64_t take = (bytesAvail < remaining) ? bytesAvail : remaining;

    if (run->lcn >= 0) {
      uint64_t lcn = static_cast<uint64_t>(run->lcn) + (vcn - run->vcn);
      uint64_t absOff = lcn * bytesPerCluster + vcnOff;

      // VolumeImageReader::read_at takes uint32_t length, so issue in 4 MiB
      // sub-reads to stay below the limit and to keep individual cache
      // operations bounded.
      uint64_t readLeft = take;
      uint64_t srcOff = absOff;
      while (readLeft > 0) {
        uint32_t chunk = (readLeft > 4u * 1024 * 1024) ? (4u * 1024 * 1024) : static_cast<uint32_t>(readLeft);
        reader.read_at(srcOff, buf.data() + static_cast<size_t>(bufOff), chunk);
        bufOff += chunk;
        srcOff += chunk;
        readLeft -= chunk;
      }
    } else {
      bufOff += take;
    }
    pos += take;
    remaining -= take;
  }
}

// UTF-16LE -> UTF-8. The wchar_t* path on Windows works because wchar_t is
// 16-bit, but on Linux wchar_t is 32-bit, so we must read 16-bit code units
// explicitly from the raw FILE_NAME bytes.
std::string utf16le_to_utf8(const uint8_t* src, size_t units) {
  std::string out;
  out.reserve(units);
  for (size_t i = 0; i < units; ++i) {
    uint32_t cp = static_cast<uint16_t>(src[i * 2]) |
                  (static_cast<uint16_t>(src[i * 2 + 1]) << 8);
    if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < units) {
      uint32_t lo = static_cast<uint16_t>(src[(i + 1) * 2]) |
                    (static_cast<uint16_t>(src[(i + 1) * 2 + 1]) << 8);
      if (lo >= 0xDC00 && lo <= 0xDFFF) {
        cp = 0x10000 + (((cp - 0xD800) << 10) | (lo - 0xDC00));
        ++i;
      }
    }
    if (cp < 0x80) {
      out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
      out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
      out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
      out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
  }
  return out;
}

std::string json_escape(const std::string& in) {
  std::string out;
  out.reserve(in.size() + 8);
  for (char c : in) {
    switch (c) {
      case '"':  out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b";  break;
      case '\f': out += "\\f";  break;
      case '\n': out += "\\n";  break;
      case '\r': out += "\\r";  break;
      case '\t': out += "\\t";  break;
      default:
        if (static_cast<unsigned char>(c) < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(static_cast<unsigned char>(c)));
          out += buf;
        } else {
          out.push_back(c);
        }
    }
  }
  return out;
}

} // namespace

bool BuildCatalogFromVolumeImage(bsafe::volume::VolumeImageReader& reader, FileCatalog& out) {
  out = FileCatalog{};

  // Boot sector
  uint8_t boot[512] = {};
  reader.read_at(0, boot, 512);
  if (!(boot[3] == 'N' && boot[4] == 'T' && boot[5] == 'F' && boot[6] == 'S')) {
    std::cerr << "[catalog] volume is not NTFS (boot sector signature missing)\n";
    return false;
  }

  uint16_t bytesPerSector = rd16(boot + 0x0B);
  uint8_t sectorsPerCluster = boot[0x0D];
  if (bytesPerSector == 0 || sectorsPerCluster == 0) return false;
  uint32_t bytesPerCluster = static_cast<uint32_t>(bytesPerSector) * static_cast<uint32_t>(sectorsPerCluster);
  uint64_t mftLcn = rd64(boot + 0x30);
  int32_t clustersPerFileRecord = static_cast<int8_t>(boot[0x40]);
  uint32_t fileRecordSize = calc_record_size(clustersPerFileRecord, bytesPerCluster);
  if (fileRecordSize < 512) {
    std::cerr << "[catalog] invalid MFT file record size " << fileRecordSize << "\n";
    return false;
  }

  out.bytesPerCluster = bytesPerCluster;

  // Read MFT record 0 to learn the $MFT data runlist.
  uint64_t mft0Off = mftLcn * bytesPerCluster;
  std::vector<uint8_t> rec0(fileRecordSize);
  reader.read_at(mft0Off, rec0.data(), fileRecordSize);
  if (!(rec0[0] == 'F' && rec0[1] == 'I' && rec0[2] == 'L' && rec0[3] == 'E')) {
    std::cerr << "[catalog] could not read MFT record 0 (no FILE signature)\n";
    return false;
  }
  apply_usa_fixup(rec0.data(), fileRecordSize, bytesPerSector);

  std::vector<RunEntry> mftRuns;
  uint64_t mftDataSize = 0;
  {
    uint16_t attrOff = rd16(rec0.data() + 0x14);
    uint32_t off = attrOff;
    while (off + 8 <= fileRecordSize) {
      uint32_t type = rd32(rec0.data() + off);
      if (type == ATTR_TYPE_END) break;
      uint32_t len = rd32(rec0.data() + off + 4);
      if (len < 24 || off + len > fileRecordSize) break;
      uint8_t nonres = rec0[off + 8];
      uint8_t nameLen = rec0[off + 9];
      if (type == ATTR_TYPE_DATA && nameLen == 0 && nonres != 0) {
        uint64_t startVcn = rd64(rec0.data() + off + 16);
        uint16_t rlOff = rd16(rec0.data() + off + 32);
        mftDataSize = rd64(rec0.data() + off + 48);
        if (rlOff < len) {
          mftRuns = parse_runlist(rec0.data() + off + rlOff, len - rlOff, startVcn);
        }
        break;
      }
      off += len;
    }
  }
  if (mftRuns.empty() || mftDataSize == 0) {
    std::cerr << "[catalog] could not parse $MFT $DATA runlist\n";
    return false;
  }

  uint64_t totalRecords = mftDataSize / fileRecordSize;
  std::cerr << "[catalog] walking MFT: " << totalRecords << " records ("
            << fileRecordSize << " bytes each, ~"
            << (totalRecords * fileRecordSize / (1024 * 1024)) << " MiB)\n";

  out.entries.reserve(std::min<uint64_t>(totalRecords, 2000000));
  uint64_t validCount = 0;

  const uint64_t batchRecords = std::max<uint64_t>(1, (4u * 1024 * 1024) / fileRecordSize);
  std::vector<uint8_t> batchBuf;

  uint64_t lastProgressReport = 0;
  for (uint64_t batchStart = 0; batchStart < totalRecords; batchStart += batchRecords) {
    uint64_t count = std::min(batchRecords, totalRecords - batchStart);
    bulk_read_mft(reader, mftRuns, bytesPerCluster, fileRecordSize, batchStart, count, batchBuf);

    for (uint64_t i = 0; i < count; ++i) {
      uint64_t recNum = batchStart + i;
      uint8_t* recBuf = batchBuf.data() + static_cast<size_t>(i * fileRecordSize);

      if (!(recBuf[0] == 'F' && recBuf[1] == 'I' && recBuf[2] == 'L' && recBuf[3] == 'E')) continue;
      apply_usa_fixup(recBuf, fileRecordSize, bytesPerSector);

      uint16_t flags = rd16(recBuf + 0x16);
      if (!(flags & 0x01)) continue;  // not in use

      bool isDir = (flags & 0x02) != 0;

      CatalogEntry entry{};
      entry.mftRecord = recNum;
      entry.isDirectory = isDir;
      bool haveFileName = false;

      uint16_t attrOff = rd16(recBuf + 0x14);
      uint32_t off = attrOff;
      while (off + 8 <= fileRecordSize) {
        uint32_t type = rd32(recBuf + off);
        if (type == ATTR_TYPE_END) break;
        uint32_t len = rd32(recBuf + off + 4);
        if (len < 24 || off + len > fileRecordSize) break;
        uint8_t nonres = recBuf[off + 8];
        uint8_t nameLen = recBuf[off + 9];

        if (type == ATTR_TYPE_FILE_NAME && nonres == 0 && nameLen == 0) {
          uint32_t vlen = rd32(recBuf + off + 16);
          uint16_t voff = rd16(recBuf + off + 20);
          if (static_cast<uint32_t>(voff) + vlen <= len && vlen >= 66) {
            const uint8_t* fn = recBuf + off + voff;
            uint64_t parentRef = rd64(fn + 0) & 0x0000FFFFFFFFFFFFull;
            uint64_t modTime = rd64(fn + 24);
            uint8_t fnNameLen = fn[64];
            uint8_t fnNamespace = fn[65];
            if (66u + static_cast<uint32_t>(fnNameLen) * 2 <= vlen) {
              std::string nameUtf8 = utf16le_to_utf8(fn + 66, fnNameLen);
              // NTFS FILE_NAME namespaces: 0=POSIX, 1=Win32, 2=DOS(8.3), 3=Win32+DOS.
              // Always prefer a non-DOS name; only accept DOS if nothing else found.
              bool isDos = (fnNamespace == 2);
              if (!haveFileName || !isDos) {
                entry.nameUtf8 = std::move(nameUtf8);
                entry.parentRecord = parentRef;
                entry.modifiedTime = modTime;
                haveFileName = true;
              }
            }
          }
        }

        if (type == ATTR_TYPE_STANDARD_INFORMATION && nonres == 0 && nameLen == 0) {
          uint32_t vlen = rd32(recBuf + off + 16);
          uint16_t voff = rd16(recBuf + off + 20);
          if (static_cast<uint32_t>(voff) + vlen <= len && vlen >= 32) {
            const uint8_t* si = recBuf + off + voff;
            entry.modifiedTime = rd64(si + 16);
          }
        }

        if (type == ATTR_TYPE_DATA && nameLen == 0) {
          if (nonres == 0) {
            uint32_t vlen = rd32(recBuf + off + 16);
            entry.fileSize = vlen;
          } else {
            uint64_t startVcn = rd64(recBuf + off + 16);
            uint16_t rlOff = rd16(recBuf + off + 32);
            uint64_t dataSize = rd64(recBuf + off + 48);
            entry.fileSize = dataSize;
            if (rlOff < len) {
              auto runs = parse_runlist(recBuf + off + rlOff, len - rlOff, startVcn);
              for (const auto& r : runs) {
                if (r.lcn >= 0 && r.len > 0) {
                  entry.extents.push_back({
                    static_cast<uint64_t>(r.lcn) * bytesPerCluster,
                    r.len * bytesPerCluster
                  });
                }
              }
            }
          }
        }

        off += len;
      }

      if (haveFileName) {
        out.entries.push_back(std::move(entry));
        ++validCount;
      }
    }

    // Progress every 64 batches (~256 MiB of MFT data).
    if (batchStart - lastProgressReport >= batchRecords * 64) {
      std::cerr << "[catalog]   enumerated " << batchStart << " / " << totalRecords
                << " MFT records (" << validCount << " valid so far)\n";
      lastProgressReport = batchStart;
    }
  }

  std::cerr << "[catalog] built: " << validCount << " entries from "
            << totalRecords << " records\n";
  return validCount > 0;
}

void SaveCatalogToRepo(const fs::path& repoRoot, const std::string& manifestStemUtf8, const FileCatalog& cat) {
  fs::path dir = bsafe::repo::RepoCatalogsDir(repoRoot);
  std::error_code ec;
  fs::create_directories(dir, ec);  // tolerate races; final write will fail loudly if dir is bogus
  fs::path path = CatalogPathForStem(repoRoot, manifestStemUtf8);

  // Build JSON lines (matches the on-disk format produced by the Windows
  // agent's SaveCatalogToRepo so the same loader can read it back).
  std::ostringstream ss;
  for (const auto& e : cat.entries) {
    ss << "{\"r\":" << e.mftRecord
       << ",\"p\":" << e.parentRecord
       << ",\"n\":\"" << json_escape(e.nameUtf8) << "\""
       << ",\"s\":" << e.fileSize
       << ",\"d\":" << (e.isDirectory ? 1 : 0)
       << ",\"m\":" << e.modifiedTime;
    if (!e.extents.empty()) {
      ss << ",\"e\":[";
      for (size_t i = 0; i < e.extents.size(); ++i) {
        if (i > 0) ss << ",";
        ss << "[" << e.extents[i].first << "," << e.extents[i].second << "]";
      }
      ss << "]";
    }
    ss << "}\n";
  }
  std::string jsonData = ss.str();

  // The Linux side has no XPRESS Huffman *compressor* (only a decompressor),
  // so we store the payload uncompressed. The loader treats
  // compressedSize == uncompressedSize as a passthrough, which is the same
  // contract the Windows reader honours, so files written here remain
  // readable by both Windows and Linux tooling.
  uint64_t payloadSize = jsonData.size();
  uint64_t uncompressedSize = jsonData.size();

  fs::path tmp = path;
  tmp += ".tmp";

  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) throw std::runtime_error("SaveCatalog: cannot create " + tmp.string());

    uint8_t header[40] = {};
    std::memcpy(header, kCatalogMagic, 16);
    std::memcpy(header + 16, &kCatalogVersion, 4);
    std::memcpy(header + 20, &cat.bytesPerCluster, 4);
    uint64_t ec_count = cat.entries.size();
    std::memcpy(header + 24, &ec_count, 8);
    std::memcpy(header + 32, &uncompressedSize, 8);

    f.write(reinterpret_cast<const char*>(header), 40);
    if (payloadSize > 0) {
      f.write(reinterpret_cast<const char*>(&payloadSize), 8);
      f.write(jsonData.data(), static_cast<std::streamsize>(payloadSize));
    }
    f.flush();
    if (!f) {
      std::error_code rmEc;
      fs::remove(tmp, rmEc);
      throw std::runtime_error("SaveCatalog: write failed for " + tmp.string());
    }
  }

  fs::rename(tmp, path, ec);
  if (ec) {
    // Fall back to copy+remove for filesystems that disallow rename across
    // mounts (e.g. /tmp -> /mnt/repo). Loud failure if even that fails.
    std::error_code copyEc;
    fs::copy_file(tmp, path, fs::copy_options::overwrite_existing, copyEc);
    if (copyEc) throw std::runtime_error("SaveCatalog: rename and copy both failed: " + ec.message());
    fs::remove(tmp, copyEc);
  }
}

bool LoadOrBuildCatalog(const fs::path& repoRoot,
                        const fs::path& manifestPath,
                        const std::string& passwordSource,
                        const uint8_t* decryptionKeyIfEncrypted,
                        bool bestEffort,
                        FileCatalog& out) {
  std::string stem = manifestPath.stem().string();

  if (LoadCatalogFromRepo(repoRoot, stem, out)) return true;

  // Catalog missing: derive an encryption key if the repo needs one, then
  // walk the MFT directly via VolumeImageReader.
  std::cerr << "[catalog] no .bscat for " << stem
            << "; rebuilding from volume image (this can take a moment for large MFTs)\n";

  const bool markerEncrypted = bsafe::repo_crypto::IsRepoEncrypted(repoRoot);
  const bool encryptedChunks = bsafe::index_map::RepoHasEncryptedChunksBestEffort(repoRoot);
  if (encryptedChunks && !markerEncrypted) {
    throw std::runtime_error(
        "Repo appears to contain encrypted chunks but repo.encrypted marker is missing or invalid; "
        "cannot rebuild catalog.");
  }
  if (markerEncrypted && !decryptionKeyIfEncrypted && passwordSource.empty()) {
    throw std::runtime_error(
        "Repo is encrypted but no decryption key supplied (missing --password or escrow open); "
        "catalog rebuild needs the chunk key to read the volume image.");
  }

  struct KeyHolder {
    std::array<uint8_t, 32> key{};
    bool loaded = false;
    ~KeyHolder() {
      if (loaded) bsafe::repo_crypto::SecureZero(key.data(), key.size());
    }
  } keyHolder;
  const uint8_t* decKey = nullptr;
  if (markerEncrypted) {
    if (decryptionKeyIfEncrypted) {
      decKey = decryptionKeyIfEncrypted;
    } else {
      bsafe::repo_crypto::RepoEncryptionParams ep{};
      if (!bsafe::repo_crypto::ReadRepoEncryptionParams(repoRoot, ep))
        throw std::runtime_error("Repo encryption marker missing or invalid");
      bsafe::repo_crypto::SecretString pw(bsafe::repo_crypto::PasswordFromSource(passwordSource));
      if (pw.value.empty()) throw std::runtime_error("Empty password from --password source");
      keyHolder.key = bsafe::repo_crypto::DeriveKeyPbkdf2Sha256(pw.value.data(), pw.value.size(),
                                                              ep.salt.data(), ep.salt.size(), ep.iterations);
      keyHolder.loaded = true;
      decKey = keyHolder.key.data();
    }
  }

  bsafe::volume::VolumeImageReader vol(repoRoot, manifestPath, decKey, bestEffort);
  if (!BuildCatalogFromVolumeImage(vol, out)) {
    // The on-demand build failed too. Attach the same diagnostic the caller
    // would have produced for the original missing-catalog case so the user
    // can see what's in the repo.
    throw std::runtime_error(
        ComposeMissingCatalogError(repoRoot, stem) +
        "\n  In-place catalog rebuild also failed (see [catalog] log lines above for the cause).");
  }

  // Persist for next time. Best-effort: a read-only repo is still usable for
  // the current call, just slower next time.
  try {
    SaveCatalogToRepo(repoRoot, stem, out);
    std::cerr << "[catalog] persisted rebuilt catalog to "
              << CatalogPathForStem(repoRoot, stem).string() << "\n";
  } catch (const std::exception& ex) {
    std::cerr << "[catalog] WARNING: could not persist rebuilt catalog (" << ex.what()
              << "); will rebuild again on next browse/get\n";
  }
  return true;
}

} // namespace bsafe::catalog
