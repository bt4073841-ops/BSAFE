#pragma once

#include "bsafe_virtual_volume.h"

#include <cstdint>
#include <string>
#include <vector>

// Minimal read-only NTFS reader for file extraction.
// Supports path traversal using directory indexes and reading unnamed $DATA streams.
namespace Ntfs {

struct BootInfo {
  uint16_t bytesPerSector = 0;
  uint8_t sectorsPerCluster = 0;
  uint32_t bytesPerCluster = 0;
  uint64_t totalSectors = 0;
  uint64_t mftLcn = 0;
  int32_t clustersPerFileRecord = 0; // can be negative
  int32_t clustersPerIndexBlock = 0; // can be negative

  uint32_t fileRecordSize = 0;
  uint32_t indexBlockSize = 0;
};

struct DataStream {
  bool resident = false;
  std::vector<uint8_t> residentData;
  // For non-resident streams:
  struct Run {
    int64_t lcn = 0;      // absolute LCN (can be -1 for sparse)
    uint64_t vcn = 0;     // starting VCN
    uint64_t len = 0;     // clusters
  };
  std::vector<Run> runs;
  uint64_t dataSize = 0;
};

class Volume {
public:
  explicit Volume(VirtualVolume& vv);

  const BootInfo& boot() const { return boot_; }

  // Extract file by NTFS path (e.g. "\Windows\System32\drivers\etc\hosts") into outPath.
  // Throws on failures unless vv was created with bestEffort, in which case missing chunks are treated as zeros.
  void ExtractFileByPath(const std::wstring& ntPath, const fs::path& outPath);

  // Read a byte range of a file identified by NTFS path into a buffer.
  // Returns total file size via outTotalSize. Reads min(length, fileSize - offset) bytes.
  // Returns the number of bytes actually read.
  uint64_t ReadFileRange(const std::wstring& ntPath, uint64_t offset, uint8_t* out, uint32_t length, uint64_t& outTotalSize);

  // Resolve an NTFS path to its MFT record number (for caching). Returns 0 if not found.
  uint64_t ResolvePathToRecord(const std::wstring& ntPath);

  // Read a byte range from a file given its MFT record number.
  uint64_t ReadFileRangeByRecord(uint64_t recordNumber, uint64_t offset, uint8_t* out, uint32_t length, uint64_t& outTotalSize);

private:
  VirtualVolume& vv_;
  BootInfo boot_{};

  // $MFT runlist extracted from record 0
  DataStream mft_{};
  bool mftReady_ = false;

  struct FileRecord {
    uint64_t number = 0;
    std::vector<uint8_t> buf; // full file record bytes (fixed up)
  };

  static std::wstring normalize_path(std::wstring p);
  static bool ieq_w(const std::wstring& a, const std::wstring& b);

  void read_boot();
  void init_mft();

  FileRecord read_file_record(uint64_t recordNumber);

  // Directory search: returns file record number for a child name, or throws if not found.
  uint64_t find_child_in_directory(const FileRecord& dirRec, const std::wstring& name);

  // Parse unnamed $DATA stream from a file record.
  DataStream parse_unnamed_data_stream(const FileRecord& rec);

  // Read from a non-resident stream into out (byte offset within stream).
  void read_nonresident(const DataStream& s, uint64_t offset, uint8_t* out, uint32_t len);

  // Utility: apply NTFS USA fixup to a record or INDX block.
  static void apply_usa_fixup(uint8_t* buf, uint32_t bytes, uint16_t bytesPerSector);
};

} // namespace Ntfs

