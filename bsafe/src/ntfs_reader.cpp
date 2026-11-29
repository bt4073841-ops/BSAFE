#include "ntfs_reader.h"

#include "bsafe_common.h"
#include "bsafe_log.h"

#include <algorithm>
#include <fstream>
#include <stdexcept>

namespace Ntfs {

// NTFS on-disk constants
static constexpr uint32_t ATTR_TYPE_STANDARD_INFORMATION = 0x10;
static constexpr uint32_t ATTR_TYPE_ATTRIBUTE_LIST      = 0x20;
static constexpr uint32_t ATTR_TYPE_FILE_NAME           = 0x30;
static constexpr uint32_t ATTR_TYPE_DATA                = 0x80;
static constexpr uint32_t ATTR_TYPE_INDEX_ROOT          = 0x90;
static constexpr uint32_t ATTR_TYPE_INDEX_ALLOCATION    = 0xA0;
static constexpr uint32_t ATTR_TYPE_BITMAP              = 0xB0;
static constexpr uint32_t ATTR_TYPE_END                 = 0xFFFFFFFFu;

static uint16_t rd16(const uint8_t* p) { uint16_t v; memcpy(&v, p, 2); return v; }
static uint32_t rd32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t rd64(const uint8_t* p) { uint64_t v; memcpy(&v, p, 8); return v; }

static int64_t rd_signed_le(const uint8_t* p, size_t nbytes) {
  int64_t v = 0;
  for (size_t i = 0; i < nbytes; ++i) v |= (int64_t)p[i] << (8 * i);
  // sign extend
  const int shift = (int)(64 - (nbytes * 8));
  v = (v << shift) >> shift;
  return v;
}

static std::wstring tolower_w(std::wstring s) {
  for (auto& c : s) c = (wchar_t)towlower(c);
  return s;
}

bool Volume::ieq_w(const std::wstring& a, const std::wstring& b) {
  return tolower_w(a) == tolower_w(b);
}

std::wstring Volume::normalize_path(std::wstring p) {
  if (p.empty()) return L"\\";
  for (auto& c : p) if (c == L'/') c = L'\\';
  // Strip drive prefix like "C:\"
  if (p.size() >= 3 && p[1] == L':' && p[2] == L'\\') p = p.substr(2);
  if (p.empty() || p[0] != L'\\') p.insert(p.begin(), L'\\');
  // Remove trailing slashes (except root)
  while (p.size() > 1 && p.back() == L'\\') p.pop_back();
  return p;
}

// Apply Update Sequence Array (USA) fixups for FILE/INDX records.
void Volume::apply_usa_fixup(uint8_t* buf, uint32_t bytes, uint16_t bytesPerSector) {
  if (!buf || bytes < 64 || bytesPerSector == 0) return;

  // Offsets are common between FILE and INDX:
  // 0x04: USA offset (u16), 0x06: USA count (u16)
  const uint16_t usaOff = rd16(buf + 0x04);
  const uint16_t usaCount = rd16(buf + 0x06);
  if (usaOff == 0 || usaCount < 2) return;
  if ((uint32_t)usaOff + (uint32_t)usaCount * 2 > bytes) throw std::runtime_error("NTFS: USA out of bounds");

  const uint16_t usn = rd16(buf + usaOff);
  const uint8_t* usa = buf + usaOff + 2;
  const uint32_t sectors = bytes / bytesPerSector;
  if (sectors + 1 != usaCount) throw std::runtime_error("NTFS: USA count mismatch");

  for (uint32_t i = 0; i < sectors; ++i) {
    uint32_t end = (i + 1) * bytesPerSector;
    if (end < 2 || end > bytes) throw std::runtime_error("NTFS: sector end out of bounds");
    uint16_t* last = reinterpret_cast<uint16_t*>(buf + end - 2);
    if (*last != usn) throw std::runtime_error("NTFS: USA signature mismatch");
    uint16_t fix = rd16(usa + (i * 2));
    *last = fix;
  }
}

static uint32_t calc_record_size(int32_t clustersPer, uint32_t bytesPerCluster) {
  if (clustersPer == 0) return 0;
  if (clustersPer > 0) return (uint32_t)clustersPer * bytesPerCluster;
  // negative means 2^abs(n)
  uint32_t shift = (uint32_t)(-clustersPer);
  if (shift >= 31) return 0;
  return 1u << shift;
}

Volume::Volume(VirtualVolume& vv) : vv_(vv) {
  read_boot();
  init_mft();
}

void Volume::read_boot() {
  uint8_t b[512] = {};
  vv_.ReadAt(0, b, 512);
  if (!(b[3] == 'N' && b[4] == 'T' && b[5] == 'F' && b[6] == 'S')) {
    throw std::runtime_error("NTFS: boot sector signature not found");
  }
  boot_.bytesPerSector = rd16(b + 0x0B);
  boot_.sectorsPerCluster = b[0x0D];
  if (boot_.bytesPerSector == 0 || boot_.sectorsPerCluster == 0) throw std::runtime_error("NTFS: invalid bps/spc");
  boot_.bytesPerCluster = (uint32_t)boot_.bytesPerSector * (uint32_t)boot_.sectorsPerCluster;
  boot_.totalSectors = rd64(b + 0x28);
  boot_.mftLcn = rd64(b + 0x30);
  boot_.clustersPerFileRecord = (int8_t)b[0x40];
  boot_.clustersPerIndexBlock = (int8_t)b[0x44];
  boot_.fileRecordSize = calc_record_size(boot_.clustersPerFileRecord, boot_.bytesPerCluster);
  boot_.indexBlockSize = calc_record_size(boot_.clustersPerIndexBlock, boot_.bytesPerCluster);
  if (boot_.fileRecordSize < 512 || (boot_.fileRecordSize % boot_.bytesPerSector) != 0) {
    throw std::runtime_error("NTFS: invalid file record size");
  }
  if (boot_.indexBlockSize < 512 || (boot_.indexBlockSize % boot_.bytesPerSector) != 0) {
    // Some volumes use 4096; tolerate missing and compute later from INDEX_ROOT.
    boot_.indexBlockSize = 4096;
  }
}

static std::vector<Ntfs::DataStream::Run> parse_runlist(const uint8_t* rl, uint32_t bytes, uint64_t startVcn) {
  std::vector<Ntfs::DataStream::Run> runs;
  uint32_t i = 0;
  int64_t curLcn = 0;
  uint64_t vcn = startVcn;
  while (i < bytes) {
    uint8_t hdr = rl[i++];
    if (hdr == 0) break;
    uint8_t lenBytes = hdr & 0x0F;
    uint8_t offBytes = (hdr >> 4) & 0x0F;
    if (lenBytes == 0 || lenBytes > 8 || offBytes > 8) throw std::runtime_error("NTFS: bad runlist header");
    if (i + lenBytes + offBytes > bytes) throw std::runtime_error("NTFS: runlist truncated");
    uint64_t runLen = 0;
    for (uint8_t j = 0; j < lenBytes; ++j) runLen |= (uint64_t)rl[i + j] << (8 * j);
    i += lenBytes;
    int64_t relOff = 0;
    bool sparse = false;
    if (offBytes > 0) {
      relOff = rd_signed_le(rl + i, offBytes);
      i += offBytes;
      curLcn += relOff;
    } else {
      // sparse
      sparse = true;
    }
    Ntfs::DataStream::Run r{};
    r.vcn = vcn;
    r.len = runLen;
    r.lcn = sparse ? -1 : curLcn;
    runs.push_back(r);
    if (vcn > UINT64_MAX - runLen) throw std::runtime_error("NTFS: VCN overflow in runlist");
    vcn += runLen;
  }
  return runs;
}

// Find and parse an attribute by type. When requireUnnamed is true (default), only match
// unnamed attributes (nameLen==0); when false, match the first attribute of the given type
// regardless of name (needed for INDEX_ROOT/INDEX_ALLOCATION which are named "$I30").
static Ntfs::DataStream parse_attr_data(const uint8_t* rec, uint32_t recSize,
                                        uint32_t attrType, bool requireUnnamed) {
  uint16_t attrOff = rd16(rec + 0x14);
  if (attrOff < 0x30 || attrOff >= recSize) throw std::runtime_error("NTFS: bad attr offset");

  uint32_t off = attrOff;
  while (off + 8 <= recSize) {
    uint32_t type = rd32(rec + off);
    if (type == ATTR_TYPE_END) break;
    uint32_t len = rd32(rec + off + 4);
    if (len < 24 || off + len > recSize) throw std::runtime_error("NTFS: bad attr length");
    uint8_t nonres = rec[off + 8];
    uint8_t nameLen = rec[off + 9];
    if (type == attrType && (!requireUnnamed || nameLen == 0)) {
      Ntfs::DataStream ds{};
      if (nonres == 0) {
        uint32_t vlen = rd32(rec + off + 16);
        uint16_t voff = rd16(rec + off + 20);
        if ((uint32_t)voff + vlen > len) throw std::runtime_error("NTFS: resident value OOB");
        ds.resident = true;
        ds.residentData.assign(rec + off + voff, rec + off + voff + vlen);
        ds.dataSize = vlen;
        return ds;
      } else {
        uint64_t startVcn = rd64(rec + off + 16);
        uint64_t lastVcn = rd64(rec + off + 24);
        (void)lastVcn;
        uint16_t rlOff = rd16(rec + off + 32);
        uint64_t dataSize = rd64(rec + off + 48);
        uint64_t initSize = rd64(rec + off + 56);
        (void)initSize;
        if (rlOff >= len) throw std::runtime_error("NTFS: runlist offset OOB");
        const uint8_t* rl = rec + off + rlOff;
        uint32_t rlBytes = len - rlOff;
        ds.resident = false;
        ds.runs = parse_runlist(rl, rlBytes, startVcn);
        ds.dataSize = dataSize;
        return ds;
      }
    }
    off += len;
  }

  throw std::runtime_error("NTFS: required attribute not found");
}

static Ntfs::DataStream parse_unnamed_attr_data(const uint8_t* rec, uint32_t recSize, uint32_t attrType) {
  return parse_attr_data(rec, recSize, attrType, true);
}

void Volume::init_mft() {
  // Read record 0 from boot.mftLcn directly.
  const uint64_t mft0ByteOff = boot_.mftLcn * (uint64_t)boot_.bytesPerCluster;
  std::vector<uint8_t> rec0(boot_.fileRecordSize);
  vv_.ReadAt(mft0ByteOff, rec0.data(), (uint32_t)rec0.size());
  if (!(rec0[0] == 'F' && rec0[1] == 'I' && rec0[2] == 'L' && rec0[3] == 'E')) {
    throw std::runtime_error("NTFS: MFT record 0 missing FILE signature");
  }
  apply_usa_fixup(rec0.data(), (uint32_t)rec0.size(), boot_.bytesPerSector);

  // Parse $MFT $DATA runlist
  FileRecord fr{};
  fr.number = 0;
  fr.buf = std::move(rec0);
  mft_ = parse_unnamed_data_stream(fr);
  if (mft_.resident) throw std::runtime_error("NTFS: unexpected resident $MFT");
  mftReady_ = true;
}

Volume::FileRecord Volume::read_file_record(uint64_t recordNumber) {
  if (!mftReady_) init_mft();
  const uint64_t recSize = boot_.fileRecordSize;
  const uint64_t off = recordNumber * recSize;
  std::vector<uint8_t> buf(recSize);
  read_nonresident(mft_, off, buf.data(), (uint32_t)buf.size());
  if (!(buf[0] == 'F' && buf[1] == 'I' && buf[2] == 'L' && buf[3] == 'E')) {
    throw std::runtime_error("NTFS: file record missing FILE signature (record " + std::to_string(recordNumber) + ")");
  }
  apply_usa_fixup(buf.data(), (uint32_t)buf.size(), boot_.bytesPerSector);
  FileRecord fr{};
  fr.number = recordNumber;
  fr.buf = std::move(buf);
  return fr;
}

// Forward declaration (defined below, after parse_index_entries_from_header).
static std::vector<std::pair<uint32_t, uint64_t>> parse_attribute_list_entries(
    const uint8_t* data, uint32_t dataLen, uint64_t baseRecNum);

Ntfs::DataStream Volume::parse_unnamed_data_stream(const FileRecord& rec) {
  const uint8_t* buf = rec.buf.data();
  const uint32_t bufSize = (uint32_t)rec.buf.size();

  // First try the base record directly.
  uint16_t attrOff = rd16(buf + 0x14);
  uint32_t off = attrOff;
  bool foundData = false;
  bool foundAttrList = false;
  while (off + 8 <= bufSize) {
    uint32_t type = rd32(buf + off);
    if (type == ATTR_TYPE_END) break;
    uint32_t len = rd32(buf + off + 4);
    if (len < 24 || off + len > bufSize) break;
    if (type == ATTR_TYPE_DATA && buf[off + 9] == 0) { foundData = true; break; }
    if (type == ATTR_TYPE_ATTRIBUTE_LIST && buf[off + 9] == 0) foundAttrList = true;
    off += len;
  }

  if (foundData)
    return parse_unnamed_attr_data(buf, bufSize, ATTR_TYPE_DATA);

  // DATA not in base record; check ATTRIBUTE_LIST for extension records.
  if (foundAttrList) {
    std::vector<uint8_t> attrListData;
    uint32_t alOff = attrOff;
    while (alOff + 8 <= bufSize) {
      uint32_t type = rd32(buf + alOff);
      if (type == ATTR_TYPE_END) break;
      uint32_t len = rd32(buf + alOff + 4);
      if (len < 24 || alOff + len > bufSize) break;
      if (type == ATTR_TYPE_ATTRIBUTE_LIST && buf[alOff + 9] == 0) {
        uint8_t nonres = buf[alOff + 8];
        if (nonres == 0) {
          uint32_t vlen = rd32(buf + alOff + 16);
          uint16_t voff = rd16(buf + alOff + 20);
          if ((uint32_t)voff + vlen <= len)
            attrListData.assign(buf + alOff + voff, buf + alOff + voff + vlen);
        } else {
          DataStream als = parse_unnamed_attr_data(buf, bufSize, ATTR_TYPE_ATTRIBUTE_LIST);
          if (!als.resident && als.dataSize > 0 && als.dataSize < 4 * 1024 * 1024) {
            attrListData.resize((size_t)als.dataSize);
            read_nonresident(als, 0, attrListData.data(), (uint32_t)attrListData.size());
          } else if (als.resident) {
            attrListData = std::move(als.residentData);
          }
        }
        break;
      }
      alOff += len;
    }
    if (!attrListData.empty()) {
      auto entries = parse_attribute_list_entries(attrListData.data(), (uint32_t)attrListData.size(), rec.number);
      for (size_t ei = 0; ei < entries.size(); ++ei) {
        uint32_t atype = entries[ei].first;
        uint64_t mftNum = entries[ei].second;
        if (atype != ATTR_TYPE_DATA) continue;
        FileRecord extRec = read_file_record(mftNum);
        const uint8_t* erec = extRec.buf.data();
        const uint32_t erecSize = (uint32_t)extRec.buf.size();
        uint16_t eoff0 = rd16(erec + 0x14);
        uint32_t eoff = eoff0;
        while (eoff + 8 <= erecSize) {
          uint32_t etype = rd32(erec + eoff);
          if (etype == ATTR_TYPE_END) break;
          uint32_t elen = rd32(erec + eoff + 4);
          if (elen < 24 || eoff + elen > erecSize) break;
          if (etype == ATTR_TYPE_DATA && erec[eoff + 9] == 0)
            return parse_unnamed_attr_data(erec, erecSize, ATTR_TYPE_DATA);
          eoff += elen;
        }
      }
    }
  }

  throw std::runtime_error("NTFS: required attribute not found (DATA, including extension records)");
}

// Read from non-resident stream (cluster runs). Sparse runs return zeros.
void Volume::read_nonresident(const DataStream& s, uint64_t offset, uint8_t* out, uint32_t len) {
  if (!out || len == 0) return;
  std::memset(out, 0, len);
  if (s.resident) throw std::runtime_error("NTFS: read_nonresident called on resident stream");
  if (s.runs.empty()) return;

  const uint64_t clusterSize = boot_.bytesPerCluster;
  uint64_t pos = offset;
  uint32_t left = len;
  while (left > 0) {
    uint64_t vcn = pos / clusterSize;
    uint64_t vcnOff = pos % clusterSize;

    const DataStream::Run* run = nullptr;
    for (size_t i = 0; i < s.runs.size(); ++i) {
      const auto& r = s.runs[i];
      if (vcn >= r.vcn && vcn < r.vcn + r.len) { run = &r; break; }
    }
    if (!run) {
      // beyond mapped data; remain zero
      return;
    }

    if (run->vcn > UINT64_MAX - run->len) throw std::runtime_error("NTFS: run VCN overflow");
    uint64_t runVcnEnd = run->vcn + run->len;
    uint64_t bytesAvailClusters = (runVcnEnd - vcn) * clusterSize;
    uint64_t bytesAvail = bytesAvailClusters - vcnOff;
    uint32_t take = (bytesAvail < left) ? (uint32_t)bytesAvail : left;

    if (run->lcn >= 0) {
      uint64_t lcn = (uint64_t)run->lcn + (vcn - run->vcn);
      if (clusterSize == 0) throw std::runtime_error("NTFS: invalid cluster size");
      if (lcn > UINT64_MAX / clusterSize) throw std::runtime_error("NTFS: LCN overflow");
      uint64_t base = lcn * clusterSize;
      if (base > UINT64_MAX - vcnOff) throw std::runtime_error("NTFS: LCN offset overflow");
      uint64_t abs = base + vcnOff;
      vv_.ReadAt(abs, out + (pos - offset), take);
    } else {
      // sparse: already zero
    }

    pos += take;
    left -= take;
  }
}

// Parse directory index entries from an INDEX_ROOT value.
static bool ieq_name(const std::wstring& a, const std::wstring& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    wchar_t ca = (wchar_t)towlower(a[i]);
    wchar_t cb = (wchar_t)towlower(b[i]);
    if (ca != cb) return false;
  }
  return true;
}

static void parse_index_entries_from_header(const uint8_t* base, uint32_t bytes,
                                            std::vector<std::pair<std::wstring, uint64_t>>* out,
                                            const std::wstring* wantName,
                                            uint64_t* foundRecord)
{
  if (bytes < 0x20) return;
  uint32_t entryOff = rd32(base + 0x00);
  uint32_t total = rd32(base + 0x04);
  uint32_t alloc = rd32(base + 0x08);
  (void)alloc;
  if (entryOff > bytes || total > bytes) return;

  uint32_t p = entryOff;
  while (p + 16 <= bytes && p < total) {
    uint64_t fileRef = rd64(base + p);
    uint16_t entryLen = rd16(base + p + 8);
    uint16_t streamLen = rd16(base + p + 10);
    uint16_t flags = rd16(base + p + 12);
    if (entryLen < 16 || entryLen == 0 || p + entryLen > bytes) break;
    if (streamLen > entryLen - 16) break;

    // FILE_NAME attribute is at p+16; parse name length at offset 64, name at offset 66
    const uint8_t* fn = base + p + 16;
    if (streamLen >= 66) {
      uint8_t nameLen = fn[64];
      uint16_t nameBytes = (uint16_t)nameLen * 2;
      if (66u + nameBytes <= streamLen) {
        const wchar_t* w = reinterpret_cast<const wchar_t*>(fn + 66);
        std::wstring name(w, w + nameLen);
        if (wantName && ieq_name(name, *wantName)) {
          if (foundRecord) *foundRecord = (fileRef & 0x0000FFFFFFFFFFFFull);
          return;
        }
        if (out) out->emplace_back(std::move(name), (fileRef & 0x0000FFFFFFFFFFFFull));
      }
    }

    if (flags & 0x02) break; // last entry
    p += entryLen;
  }
}

// Parse ATTRIBUTE_LIST entries from raw bytes. Returns a list of (attrType, mftRecordNumber)
// for each entry whose attribute name length is 0 (unnamed). Skips entries that reference
// the base record itself (baseRecNum).
static std::vector<std::pair<uint32_t, uint64_t>> parse_attribute_list_entries(
    const uint8_t* data, uint32_t dataLen, uint64_t baseRecNum)
{
  std::vector<std::pair<uint32_t, uint64_t>> out;
  uint32_t pos = 0;
  while (pos + 26 <= dataLen) {
    uint32_t attrType = rd32(data + pos);
    uint16_t entryLen = rd16(data + pos + 4);
    if (entryLen < 26 || pos + entryLen > dataLen) break;
    uint64_t mftRef = rd64(data + pos + 16) & 0x0000FFFFFFFFFFFF;
    if (mftRef != baseRecNum)
      out.push_back({attrType, mftRef});
    pos += entryLen;
  }
  return out;
}

uint64_t Volume::find_child_in_directory(const FileRecord& dirRec, const std::wstring& name) {
  // Parse INDEX_ROOT and optionally INDEX_ALLOCATION from base record,
  // with ATTRIBUTE_LIST fallback for multi-record MFT entries.
  const uint8_t* rec = dirRec.buf.data();
  const uint32_t recSize = (uint32_t)dirRec.buf.size();
  uint16_t attrOff = rd16(rec + 0x14);
  uint32_t off = attrOff;

  std::vector<uint8_t> indexRoot;
  DataStream indexAlloc{};
  bool haveIndexRoot = false;
  bool haveIndexAlloc = false;
  std::vector<uint8_t> attrListData;
  bool haveAttrList = false;

  while (off + 8 <= recSize) {
    uint32_t type = rd32(rec + off);
    if (type == ATTR_TYPE_END) break;
    uint32_t len = rd32(rec + off + 4);
    if (len < 24 || off + len > recSize) break;
    uint8_t nonres = rec[off + 8];
    uint8_t nameLen = rec[off + 9];
    if (type == ATTR_TYPE_INDEX_ROOT && !haveIndexRoot) {
      // INDEX_ROOT for directory contents is named "$I30" (nameLen=4); accept any name.
      if (nonres != 0) throw std::runtime_error("NTFS: INDEX_ROOT nonresident");
      uint32_t vlen = rd32(rec + off + 16);
      uint16_t voff = rd16(rec + off + 20);
      if ((uint32_t)voff + vlen > len) throw std::runtime_error("NTFS: INDEX_ROOT OOB");
      indexRoot.assign(rec + off + voff, rec + off + voff + vlen);
      haveIndexRoot = true;
    } else if (type == ATTR_TYPE_INDEX_ALLOCATION && !haveIndexAlloc) {
      if (nonres == 0) throw std::runtime_error("NTFS: INDEX_ALLOCATION resident");
      indexAlloc = parse_attr_data(rec, recSize, ATTR_TYPE_INDEX_ALLOCATION, false);
      haveIndexAlloc = true;
    } else if (type == ATTR_TYPE_ATTRIBUTE_LIST && !haveAttrList) {
      if (nonres == 0) {
        uint32_t vlen = rd32(rec + off + 16);
        uint16_t voff = rd16(rec + off + 20);
        if ((uint32_t)voff + vlen <= len)
          attrListData.assign(rec + off + voff, rec + off + voff + vlen);
      } else {
        DataStream als = parse_unnamed_attr_data(rec, recSize, ATTR_TYPE_ATTRIBUTE_LIST);
        if (!als.resident && als.dataSize > 0 && als.dataSize < 4 * 1024 * 1024) {
          attrListData.resize((size_t)als.dataSize);
          read_nonresident(als, 0, attrListData.data(), (uint32_t)attrListData.size());
        } else if (als.resident) {
          attrListData = std::move(als.residentData);
        }
      }
      haveAttrList = !attrListData.empty();
    }
    off += len;
  }

  // If INDEX_ROOT not found in base record, check extension records via ATTRIBUTE_LIST.
  if (!haveIndexRoot && haveAttrList) {
    auto entries = parse_attribute_list_entries(attrListData.data(), (uint32_t)attrListData.size(), dirRec.number);
    for (size_t ei = 0; ei < entries.size(); ++ei) {
      if (haveIndexRoot && haveIndexAlloc) break;
      uint32_t atype = entries[ei].first;
      uint64_t mftNum = entries[ei].second;
      if (atype != ATTR_TYPE_INDEX_ROOT && atype != ATTR_TYPE_INDEX_ALLOCATION) continue;
      FileRecord extRec = read_file_record(mftNum);
      const uint8_t* erec = extRec.buf.data();
      const uint32_t erecSize = (uint32_t)extRec.buf.size();
      uint16_t eoff0 = rd16(erec + 0x14);
      uint32_t eoff = eoff0;
      while (eoff + 8 <= erecSize) {
        uint32_t etype = rd32(erec + eoff);
        if (etype == ATTR_TYPE_END) break;
        uint32_t elen = rd32(erec + eoff + 4);
        if (elen < 24 || eoff + elen > erecSize) break;
        uint8_t enonres = erec[eoff + 8];
        uint8_t enameLen = erec[eoff + 9];
        if (etype == ATTR_TYPE_INDEX_ROOT && !haveIndexRoot) {
          if (enonres != 0) throw std::runtime_error("NTFS: INDEX_ROOT nonresident (ext)");
          uint32_t vlen = rd32(erec + eoff + 16);
          uint16_t voff = rd16(erec + eoff + 20);
          if ((uint32_t)voff + vlen > elen) throw std::runtime_error("NTFS: INDEX_ROOT OOB (ext)");
          indexRoot.assign(erec + eoff + voff, erec + eoff + voff + vlen);
          haveIndexRoot = true;
        } else if (etype == ATTR_TYPE_INDEX_ALLOCATION && !haveIndexAlloc) {
          if (enonres == 0) throw std::runtime_error("NTFS: INDEX_ALLOCATION resident (ext)");
          indexAlloc = parse_attr_data(erec, erecSize, ATTR_TYPE_INDEX_ALLOCATION, false);
          haveIndexAlloc = true;
        }
        eoff += elen;
      }
    }
  }

  if (!haveIndexRoot) throw std::runtime_error("NTFS: directory INDEX_ROOT missing");

  // INDEX_ROOT value begins with INDEX_ROOT header (16 bytes), then INDEX_HEADER (16 bytes)
  if (indexRoot.size() < 32) throw std::runtime_error("NTFS: INDEX_ROOT too small");
  const uint8_t* idxHdr = indexRoot.data() + 16;
  uint64_t found = 0;
  parse_index_entries_from_header(idxHdr, (uint32_t)indexRoot.size() - 16, nullptr, &name, &found);
  if (found != 0) return found;

  if (!haveIndexAlloc) {
    throw std::runtime_error("NTFS: entry not found in directory index: " + narrow(name));
  }

  // Scan index blocks from INDEX_ALLOCATION and search entries.
  const uint32_t blk = boot_.indexBlockSize;
  if (blk < 512) throw std::runtime_error("NTFS: bad index block size");

  uint64_t blocks = (indexAlloc.dataSize + blk - 1) / blk;
  std::vector<uint8_t> buf(blk);
  for (uint64_t i = 0; i < blocks; ++i) {
    read_nonresident(indexAlloc, i * (uint64_t)blk, buf.data(), blk);
    if (!(buf[0] == 'I' && buf[1] == 'N' && buf[2] == 'D' && buf[3] == 'X')) continue;
    apply_usa_fixup(buf.data(), blk, boot_.bytesPerSector);
    // INDX header: INDEX_HEADER at offset 0x18
    if (blk < 0x20) continue;
    const uint8_t* ih = buf.data() + 0x18;
    uint64_t foundRec = 0;
    parse_index_entries_from_header(ih, blk - 0x18, nullptr, &name, &foundRec);
    if (foundRec != 0) return foundRec;
  }

  throw std::runtime_error("NTFS: entry not found in directory index: " + narrow(name));
}

void Volume::ExtractFileByPath(const std::wstring& ntPath, const fs::path& outPath) {
  std::wstring p = normalize_path(ntPath);
  if (p == L"\\") throw std::runtime_error("NTFS: path refers to root directory");

  // Split components
  std::vector<std::wstring> parts;
  std::wstring cur;
  for (size_t i = 1; i <= p.size(); ++i) {
    wchar_t c = (i < p.size()) ? p[i] : L'\\';
    if (c == L'\\') {
      if (!cur.empty()) { parts.push_back(cur); cur.clear(); }
    } else {
      cur.push_back(c);
    }
  }
  if (parts.empty()) throw std::runtime_error("NTFS: empty path");

  uint64_t recNum = 5; // root directory
  for (size_t i = 0; i < parts.size(); ++i) {
    FileRecord rec = read_file_record(recNum);
    recNum = find_child_in_directory(rec, parts[i]);
  }

  FileRecord fileRec = read_file_record(recNum);
  DataStream data = parse_unnamed_data_stream(fileRec);

  // Write out: normalize output path so trailing slashes don't make parent_path() include the filename (which would create a directory instead of a file).
  fs::path outFile = outPath;
  {
    std::wstring s = outFile.wstring();
    while (s.size() > 1 && (s.back() == L'\\' || s.back() == L'/')) s.pop_back();
    outFile = fs::path(s);
  }
  ensure_parent_dir(outFile);
  UniqueHandle h(CreateFileW(outFile.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!h) {
    DWORD e = GetLastError();
    throw std::runtime_error("Failed to create output file: " + narrow(outFile.wstring()) + " : " + narrow(winerr(e)));
  }

  const uint64_t total = data.dataSize;
  const uint32_t chunk = 1024u * 1024u;
  std::vector<uint8_t> buf(chunk);
  uint64_t off = 0;
  while (off < total) {
    uint32_t toRead = (uint32_t)std::min<uint64_t>(chunk, total - off);
    if (data.resident) {
      if (off >= data.residentData.size()) break;
      uint32_t avail = (uint32_t)std::min<uint64_t>(toRead, data.residentData.size() - (size_t)off);
      memcpy(buf.data(), data.residentData.data() + (size_t)off, avail);
      if (avail < toRead) memset(buf.data() + avail, 0, toRead - avail);
    } else {
      read_nonresident(data, off, buf.data(), toRead);
    }
    write_all(h.get(), buf.data(), toRead);
    off += toRead;
  }
  flush_handle(h.get());
}

uint64_t Volume::ResolvePathToRecord(const std::wstring& ntPath) {
  std::wstring p = normalize_path(ntPath);
  if (p == L"\\") return 5; // root directory

  std::vector<std::wstring> parts;
  std::wstring cur;
  for (size_t i = 1; i <= p.size(); ++i) {
    wchar_t c = (i < p.size()) ? p[i] : L'\\';
    if (c == L'\\') {
      if (!cur.empty()) { parts.push_back(cur); cur.clear(); }
    } else {
      cur.push_back(c);
    }
  }
  if (parts.empty()) return 5;

  uint64_t recNum = 5;
  for (size_t i = 0; i < parts.size(); ++i) {
    FileRecord rec = read_file_record(recNum);
    recNum = find_child_in_directory(rec, parts[i]);
  }
  return recNum;
}

uint64_t Volume::ReadFileRangeByRecord(uint64_t recordNumber, uint64_t offset, uint8_t* out, uint32_t length, uint64_t& outTotalSize) {
  FileRecord fileRec = read_file_record(recordNumber);
  DataStream data = parse_unnamed_data_stream(fileRec);
  outTotalSize = data.dataSize;

  if (offset >= data.dataSize) return 0;
  uint64_t avail = data.dataSize - offset;
  uint32_t toRead = (avail < length) ? (uint32_t)avail : length;

  if (data.resident) {
    if (offset >= data.residentData.size()) {
      std::memset(out, 0, toRead);
    } else {
      uint32_t resAvail = (uint32_t)std::min<uint64_t>(toRead, data.residentData.size() - (size_t)offset);
      std::memcpy(out, data.residentData.data() + (size_t)offset, resAvail);
      if (resAvail < toRead) std::memset(out + resAvail, 0, toRead - resAvail);
    }
  } else {
    read_nonresident(data, offset, out, toRead);
  }
  return toRead;
}

uint64_t Volume::ReadFileRange(const std::wstring& ntPath, uint64_t offset, uint8_t* out, uint32_t length, uint64_t& outTotalSize) {
  uint64_t recNum = ResolvePathToRecord(ntPath);
  return ReadFileRangeByRecord(recNum, offset, out, length, outTotalSize);
}

} // namespace Ntfs

