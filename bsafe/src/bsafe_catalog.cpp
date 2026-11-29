#include "bsafe_catalog.h"
#include "bsafe_compress.h"
#include "bsafe_format.h"
#include "bsafe_log.h"

#include <windows.h>
#include <winioctl.h>

#include <algorithm>
#include <fstream>
#include <sstream>
#include <stdexcept>

// --- NTFS on-disk constants (duplicated from ntfs_reader.cpp for self-contained MFT enumeration) ---

static constexpr uint32_t ATTR_TYPE_STANDARD_INFORMATION = 0x10;
static constexpr uint32_t ATTR_TYPE_FILE_NAME           = 0x30;
static constexpr uint32_t ATTR_TYPE_DATA                = 0x80;
static constexpr uint32_t ATTR_TYPE_END                 = 0xFFFFFFFFu;

static uint16_t rd16(const uint8_t* p) { uint16_t v; memcpy(&v, p, 2); return v; }
static uint32_t rd32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t rd64(const uint8_t* p) { uint64_t v; memcpy(&v, p, 8); return v; }

static int64_t rd_signed_le(const uint8_t* p, size_t nbytes) {
  int64_t v = 0;
  for (size_t i = 0; i < nbytes; ++i) v |= (int64_t)p[i] << (8 * i);
  const int shift = (int)(64 - (nbytes * 8));
  v = (v << shift) >> shift;
  return v;
}

static uint32_t calc_record_size(int32_t clustersPer, uint32_t bytesPerCluster) {
  if (clustersPer == 0) return 0;
  if (clustersPer > 0) return (uint32_t)clustersPer * bytesPerCluster;
  uint32_t shift = (uint32_t)(-clustersPer);
  if (shift >= 31) return 0;
  return 1u << shift;
}

static void apply_usa_fixup(uint8_t* buf, uint32_t bytes, uint16_t bytesPerSector) {
  if (!buf || bytes < 64 || bytesPerSector == 0) return;
  const uint16_t usaOff = rd16(buf + 0x04);
  const uint16_t usaCount = rd16(buf + 0x06);
  if (usaOff == 0 || usaCount < 2) return;
  if ((uint32_t)usaOff + (uint32_t)usaCount * 2 > bytes) return; // skip silently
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

static std::vector<RunEntry> parse_runlist(const uint8_t* rl, uint32_t bytes, uint64_t startVcn) {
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
    for (uint8_t j = 0; j < lenBytes; ++j) runLen |= (uint64_t)rl[i + j] << (8 * j);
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

// Find the run containing a given VCN using binary search.
static const RunEntry* find_run_for_vcn(const std::vector<RunEntry>& runs, uint64_t vcn) {
  if (runs.empty()) return nullptr;
  // Binary search: runs are sorted by vcn.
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

// Bulk-read MFT records from the device into a large buffer using the runlist.
// Reads from startRecord up to (startRecord + count) records.
// Returns number of records actually read (may be less at end of MFT).
static uint64_t bulk_read_mft(HANDLE hDev, const std::vector<RunEntry>& mftRuns,
                              uint32_t bytesPerCluster, uint32_t fileRecordSize,
                              uint64_t startRecord, uint64_t count,
                              std::vector<uint8_t>& buf) {
  uint64_t startByte = startRecord * fileRecordSize;
  uint64_t totalBytes = count * fileRecordSize;
  buf.resize((size_t)totalBytes, 0);

  uint64_t pos = startByte;
  uint64_t remaining = totalBytes;
  uint64_t bufOff = 0;

  while (remaining > 0) {
    uint64_t vcn = pos / bytesPerCluster;
    uint64_t vcnOff = pos % bytesPerCluster;
    const RunEntry* run = find_run_for_vcn(mftRuns, vcn);
    if (!run) break; // beyond mapped MFT data

    uint64_t runEnd = run->vcn + run->len;
    uint64_t bytesAvail = (runEnd - vcn) * bytesPerCluster - vcnOff;
    uint64_t take = (bytesAvail < remaining) ? bytesAvail : remaining;

    if (run->lcn >= 0) {
      uint64_t lcn = (uint64_t)run->lcn + (vcn - run->vcn);
      uint64_t absOff = lcn * bytesPerCluster + vcnOff;
      LARGE_INTEGER li;
      li.QuadPart = (LONGLONG)absOff;
      if (!SetFilePointerEx(hDev, li, nullptr, FILE_BEGIN)) break;

      // Read in sub-chunks to avoid single huge ReadFile calls.
      uint64_t readLeft = take;
      while (readLeft > 0) {
        DWORD chunk = (readLeft > 4u * 1024 * 1024) ? (4u * 1024 * 1024) : (DWORD)readLeft;
        DWORD br = 0;
        if (!ReadFile(hDev, buf.data() + (size_t)bufOff, chunk, &br, nullptr) || br != chunk) {
          // Partial read is OK; zero-fill the rest.
          break;
        }
        bufOff += chunk;
        readLeft -= chunk;
      }
      if (readLeft > 0) {
        bufOff += readLeft; // skip unread portion (already zero)
      }
    } else {
      // Sparse run: already zero-filled.
      bufOff += take;
    }
    pos += take;
    remaining -= take;
  }

  return count;
}

// --- Build catalog ---

bool BuildFileCatalog(const std::wstring& snapshotDevicePath, FileCatalog& out) {
  out = FileCatalog{};

  std::wstring dev = snapshotDevicePath;
  while (!dev.empty() && (dev.back() == L'\\' || dev.back() == L'/')) dev.pop_back();

  UniqueHandle hDev(CreateFileW(dev.c_str(), GENERIC_READ,
    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!hDev) return false;

  // Read NTFS boot sector.
  uint8_t boot[512] = {};
  {
    LARGE_INTEGER z{}; SetFilePointerEx(hDev.get(), z, nullptr, FILE_BEGIN);
    DWORD br = 0;
    if (!ReadFile(hDev.get(), boot, 512, &br, nullptr) || br != 512) return false;
  }
  if (!(boot[3] == 'N' && boot[4] == 'T' && boot[5] == 'F' && boot[6] == 'S')) return false;

  uint16_t bytesPerSector = rd16(boot + 0x0B);
  uint8_t sectorsPerCluster = boot[0x0D];
  if (bytesPerSector == 0 || sectorsPerCluster == 0) return false;
  uint32_t bytesPerCluster = (uint32_t)bytesPerSector * (uint32_t)sectorsPerCluster;
  uint64_t mftLcn = rd64(boot + 0x30);
  int32_t clustersPerFileRecord = (int8_t)boot[0x40];
  uint32_t fileRecordSize = calc_record_size(clustersPerFileRecord, bytesPerCluster);
  if (fileRecordSize < 512) return false;

  out.bytesPerCluster = bytesPerCluster;
  out.totalClusters = (uint64_t)rd64(boot + 0x28); // total sectors / spc
  out.totalClusters = rd64(boot + 0x28) / sectorsPerCluster;
  out.fileRecordSize = fileRecordSize;

  // Read MFT record 0 to get $MFT data runs.
  uint64_t mft0Off = mftLcn * bytesPerCluster;
  std::vector<uint8_t> rec0(fileRecordSize);
  {
    LARGE_INTEGER li; li.QuadPart = (LONGLONG)mft0Off;
    SetFilePointerEx(hDev.get(), li, nullptr, FILE_BEGIN);
    DWORD br = 0;
    if (!ReadFile(hDev.get(), rec0.data(), fileRecordSize, &br, nullptr) || br != fileRecordSize) return false;
  }
  if (!(rec0[0] == 'F' && rec0[1] == 'I' && rec0[2] == 'L' && rec0[3] == 'E')) return false;
  apply_usa_fixup(rec0.data(), fileRecordSize, bytesPerSector);

  // Parse $MFT $DATA attribute to get runlist.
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
  if (mftRuns.empty() || mftDataSize == 0) return false;

  uint64_t totalRecords = mftDataSize / fileRecordSize;
  out.mftRecordCount = totalRecords;
  Log::Info("catalog", "MFT has " + std::to_string(totalRecords) + " records (" +
            std::to_string(fileRecordSize) + " bytes each)");

  // Enumerate all MFT records using bulk reads for performance.
  // Read in batches of ~4 MB to minimize I/O calls.
  out.entries.reserve(std::min<uint64_t>(totalRecords, 2000000));
  uint64_t validCount = 0;
  uint64_t errorCount = 0;

  const uint64_t batchRecords = std::max<uint64_t>(1, (4u * 1024 * 1024) / fileRecordSize);
  std::vector<uint8_t> batchBuf;

  for (uint64_t batchStart = 0; batchStart < totalRecords; batchStart += batchRecords) {
    uint64_t count = std::min(batchRecords, totalRecords - batchStart);
    bulk_read_mft(hDev.get(), mftRuns, bytesPerCluster, fileRecordSize,
                  batchStart, count, batchBuf);

    for (uint64_t i = 0; i < count; ++i) {
      uint64_t recNum = batchStart + i;
      uint8_t* recBuf = batchBuf.data() + (size_t)(i * fileRecordSize);

      // Check FILE signature.
      if (!(recBuf[0] == 'F' && recBuf[1] == 'I' && recBuf[2] == 'L' && recBuf[3] == 'E')) continue;
      apply_usa_fixup(recBuf, fileRecordSize, bytesPerSector);

      // Check flags: bit 0 = in use.
      uint16_t flags = rd16(recBuf + 0x16);
      if (!(flags & 0x01)) continue; // not in use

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
          if ((uint32_t)voff + vlen <= len && vlen >= 66) {
            const uint8_t* fn = recBuf + off + voff;
            uint64_t parentRef = rd64(fn + 0) & 0x0000FFFFFFFFFFFFull;
            uint64_t modTime = rd64(fn + 24);
            uint8_t fnNameLen = fn[64];
            uint8_t fnNamespace = fn[65];
            if (66u + (uint32_t)fnNameLen * 2 <= vlen) {
              const wchar_t* w = reinterpret_cast<const wchar_t*>(fn + 66);
              std::wstring name(w, w + fnNameLen);
              // NTFS FILE_NAME namespaces: 0=POSIX, 1=Win32, 2=DOS(8.3), 3=Win32+DOS.
              // Always prefer a non-DOS name. Only accept a DOS name if nothing else found.
              bool isDos = (fnNamespace == 2);
              if (!haveFileName || !isDos) {
                entry.name = std::move(name);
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
          if ((uint32_t)voff + vlen <= len && vlen >= 32) {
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
                    (uint64_t)r.lcn * bytesPerCluster,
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

    if (batchStart > 0 && (batchStart % (batchRecords * 64)) < batchRecords) {
      Log::Info("catalog", "  enumerated " + std::to_string(batchStart) + " / " + std::to_string(totalRecords) + " MFT records...");
    }
  }

  Log::Info("catalog", "Catalog built: " + std::to_string(validCount) + " entries from " +
            std::to_string(totalRecords) + " records (" + std::to_string(errorCount) + " read errors)");
  return (validCount > 0);
}

// --- Path resolution ---

void ResolveCatalogPaths(const FileCatalog& cat,
                         std::unordered_map<uint64_t, std::wstring>& outPaths) {
  outPaths.clear();

  // Build mft -> entry index.
  std::unordered_map<uint64_t, size_t> byMft;
  byMft.reserve(cat.entries.size());
  for (size_t i = 0; i < cat.entries.size(); ++i)
    byMft[cat.entries[i].mftRecord] = i;

  // Resolve paths with cycle detection (max depth 128).
  for (const auto& e : cat.entries) {
    std::wstring path;
    uint64_t cur = e.mftRecord;
    std::vector<std::wstring> parts;
    int depth = 0;
    while (depth < 128) {
      auto it = byMft.find(cur);
      if (it == byMft.end()) break;
      const CatalogEntry& ce = cat.entries[it->second];
      if (cur == 5) break; // root directory
      parts.push_back(ce.name);
      if (ce.parentRecord == cur) break; // self-reference
      cur = ce.parentRecord;
      ++depth;
    }
    std::wstring fullPath = L"\\";
    for (auto rit = parts.rbegin(); rit != parts.rend(); ++rit) {
      fullPath += *rit;
      if (rit + 1 != parts.rend()) fullPath += L"\\";
    }
    outPaths[e.mftRecord] = fullPath;
  }
}

// --- Repo storage ---

fs::path RepoCatalogsDir(const fs::path& repoRoot) {
  return RepoManifestsDir(repoRoot) / "catalogs";
}

fs::path RepoCatalogPath(const fs::path& repoRoot, const std::wstring& manifestStem) {
  return RepoCatalogsDir(repoRoot) / (manifestStem + L".bscat");
}

// Catalog file format:
// Header (32 bytes):
//   char magic[16] = "BSAFE_CATALOG\0\0"
//   uint32_t version = 1
//   uint32_t bytesPerCluster
//   uint64_t entryCount
// Body:
//   Compressed JSON lines (one per entry)

static constexpr char kCatalogMagic[16] = "BSAFE_CATALOG";
static constexpr uint32_t kCatalogVersion = 1;

static std::string json_escape(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 4);
  for (char c : s) {
    switch (c) {
      case '"':  out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if ((unsigned char)c < 0x20) {
          char buf[8];
          sprintf_s(buf, "\\u%04x", (unsigned)c);
          out += buf;
        } else {
          out += c;
        }
    }
  }
  return out;
}

void SaveCatalogToRepo(const fs::path& repoRoot, const std::wstring& manifestStem, const FileCatalog& cat) {
  fs::path dir = RepoCatalogsDir(repoRoot);
  ensure_dir(dir);
  fs::path path = RepoCatalogPath(repoRoot, manifestStem);

  // Build JSON lines.
  std::ostringstream ss;
  for (const auto& e : cat.entries) {
    ss << "{\"r\":" << e.mftRecord
       << ",\"p\":" << e.parentRecord
       << ",\"n\":\"" << json_escape(narrow(e.name)) << "\""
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

  // Compress.
  std::vector<uint8_t> compressed;
  bool didCompress = false;
  if (jsonData.size() <= UINT32_MAX) {
    didCompress = CompressChunk(reinterpret_cast<const uint8_t*>(jsonData.data()),
                                (uint32_t)jsonData.size(), compressed);
  }
  const uint8_t* payload = didCompress ? compressed.data() : reinterpret_cast<const uint8_t*>(jsonData.data());
  uint64_t payloadSize = didCompress ? compressed.size() : jsonData.size();
  uint64_t uncompressedSize = jsonData.size();

  // Write file.
  fs::path tmp = path;
  tmp += L".tmp";
  UniqueHandle h(CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr,
    CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!h) throw std::runtime_error("SaveCatalog: create failed");

  uint8_t header[40] = {};
  memcpy(header, kCatalogMagic, 16);
  memcpy(header + 16, &kCatalogVersion, 4);
  memcpy(header + 20, &cat.bytesPerCluster, 4);
  uint64_t ec = cat.entries.size();
  memcpy(header + 24, &ec, 8);
  memcpy(header + 32, &uncompressedSize, 8);

  write_all(h.get(), header, 40);
  if (payloadSize > 0) {
    // Write compressed size prefix so we know how much to read.
    write_all(h.get(), reinterpret_cast<const uint8_t*>(&payloadSize), 8);
    write_all(h.get(), payload, (uint32_t)payloadSize);
  }
  flush_handle(h.get());
  h.reset();

  if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    throw std::runtime_error("SaveCatalog: rename failed");

  Log::Info("catalog", "Saved catalog (" + std::to_string(cat.entries.size()) + " entries, " +
            std::to_string(payloadSize) + " bytes compressed) to " + narrow(path.wstring()));
}

bool LoadCatalogFromRepo(const fs::path& repoRoot, const std::wstring& manifestStem, FileCatalog& out) {
  out = FileCatalog{};
  fs::path path = RepoCatalogPath(repoRoot, manifestStem);
  if (!fs::exists(path)) return false;

  UniqueHandle h(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!h) return false;

  uint8_t header[40] = {};
  DWORD br = 0;
  if (!ReadFile(h.get(), header, 40, &br, nullptr) || br != 40) return false;
  if (memcmp(header, kCatalogMagic, 14) != 0) return false;

  uint32_t ver = 0;
  memcpy(&ver, header + 16, 4);
  if (ver != kCatalogVersion) return false;

  memcpy(&out.bytesPerCluster, header + 20, 4);
  uint64_t entryCount = 0;
  memcpy(&entryCount, header + 24, 8);
  uint64_t uncompressedSize = 0;
  memcpy(&uncompressedSize, header + 32, 8);

  uint64_t compressedSize = 0;
  if (!ReadFile(h.get(), &compressedSize, 8, &br, nullptr) || br != 8) return false;

  std::vector<uint8_t> compressed((size_t)compressedSize);
  if (!ReadFile(h.get(), compressed.data(), (DWORD)compressedSize, &br, nullptr) || br != (DWORD)compressedSize)
    return false;

  // Decompress.
  std::string jsonData;
  if (compressedSize == uncompressedSize) {
    jsonData.assign(reinterpret_cast<const char*>(compressed.data()), (size_t)compressedSize);
  } else {
    jsonData.resize((size_t)uncompressedSize);
    if (!DecompressChunk(compressed.data(), (uint32_t)compressedSize,
                         reinterpret_cast<uint8_t*>(jsonData.data()), (uint32_t)uncompressedSize))
      return false;
  }

  // Parse JSON lines. Lightweight manual parsing (no JSON library dependency).
  out.entries.reserve((size_t)entryCount);
  std::istringstream iss(jsonData);
  std::string line;
  while (std::getline(iss, line)) {
    if (line.empty() || line[0] != '{') continue;
    CatalogEntry e{};

    // Parse "r":N
    auto findNum = [&](const std::string& key) -> uint64_t {
      std::string k = "\"" + key + "\":";
      auto pos = line.find(k);
      if (pos == std::string::npos) return 0;
      return std::stoull(line.substr(pos + k.size()));
    };

    auto findStr = [&](const std::string& key) -> std::string {
      std::string k = "\"" + key + "\":\"";
      auto pos = line.find(k);
      if (pos == std::string::npos) return "";
      size_t start = pos + k.size();
      size_t end = start;
      while (end < line.size()) {
        if (line[end] == '"' && (end == start || line[end - 1] != '\\')) break;
        ++end;
      }
      return line.substr(start, end - start);
    };

    e.mftRecord = findNum("r");
    e.parentRecord = findNum("p");
    std::string nameUtf8 = findStr("n");
    e.name = widen(nameUtf8);
    e.fileSize = findNum("s");
    e.isDirectory = (findNum("d") != 0);
    e.modifiedTime = findNum("m");

    // Parse extents array "e":[[off,len],[off,len],...]
    {
      std::string ekey = "\"e\":[";
      auto pos = line.find(ekey);
      if (pos != std::string::npos) {
        size_t p = pos + ekey.size();
        while (p < line.size() && line[p] == '[') {
          ++p;
          uint64_t off = std::stoull(line.substr(p));
          auto comma = line.find(',', p);
          if (comma == std::string::npos) break;
          uint64_t len = std::stoull(line.substr(comma + 1));
          e.extents.push_back({ off, len });
          auto rb = line.find(']', comma);
          if (rb == std::string::npos) break;
          p = rb + 1;
          if (p < line.size() && line[p] == ',') ++p;
        }
      }
    }

    out.entries.push_back(std::move(e));
  }

  return !out.entries.empty();
}

// --- Search ---

static std::wstring tolower_w(std::wstring s) {
  for (auto& c : s) c = (wchar_t)towlower(c);
  return s;
}

std::vector<size_t> FindInCatalog(const FileCatalog& cat,
                                  const std::unordered_map<uint64_t, std::wstring>& paths,
                                  const std::wstring& search) {
  std::vector<size_t> results;
  std::wstring q = tolower_w(search);

  // Normalize backslashes.
  for (auto& c : q) if (c == L'/') c = L'\\';

  bool isPath = (q.find(L'\\') != std::wstring::npos);
  bool isWildcard = (!q.empty() && q.back() == L'*');
  std::wstring prefix;
  if (isWildcard) prefix = q.substr(0, q.size() - 1);

  for (size_t i = 0; i < cat.entries.size(); ++i) {
    auto pit = paths.find(cat.entries[i].mftRecord);
    if (pit == paths.end()) continue;
    std::wstring lp = tolower_w(pit->second);

    if (isWildcard) {
      if (lp.substr(0, prefix.size()) == prefix) results.push_back(i);
    } else if (isPath) {
      if (lp == q) results.push_back(i);
    } else {
      // Filename-only search.
      std::wstring ln = tolower_w(cat.entries[i].name);
      if (ln == q) results.push_back(i);
    }
  }
  return results;
}

std::vector<size_t> ListDirectoryChildren(const FileCatalog& cat, uint64_t parentMftRecord) {
  std::vector<size_t> results;
  for (size_t i = 0; i < cat.entries.size(); ++i) {
    if (cat.entries[i].parentRecord == parentMftRecord)
      results.push_back(i);
  }
  return results;
}
