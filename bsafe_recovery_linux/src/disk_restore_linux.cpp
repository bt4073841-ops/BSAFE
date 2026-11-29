#include "disk_restore_linux.hpp"

#include "bdm_manifest_parse_linux.hpp"
#include "crc32_linux.hpp"
#include "image_writer_linux.hpp"
#include "manifest_meta.h"
#include "raw_image_writer_linux.hpp"
#include "repo_paths.hpp"
#include "restore_engine_linux.hpp"
#include "volume_reader_linux.hpp"

#include <algorithm>
#include <cstring>
#include <functional>
#include <iostream>
#include <limits>
#include <regex>
#include <stdexcept>
#include <vector>

namespace fs = std::filesystem;

namespace bsafe::disk_restore {

namespace {

constexpr uint64_t kSectorSize = 512;

struct DiskVolEntry {
  std::string volume;
  std::string fs;
  uint64_t start = 0;
  uint64_t length = 0;
  std::string manifestFileName; // basename under manifests/
};

struct DiskManifestV2 {
  std::string diskMetaManifest; // basename under manifests/
  uint64_t diskBytes = 0;
  bool isGpt = true;
  std::vector<DiskVolEntry> vols;
};

static DiskManifestV2 ReadDiskManifestV2(const fs::path& repoRoot, const fs::path& diskManifestPath) {
  DiskManifestV2 dm{};
  std::string txt = bsafe::bdm_parse::SlurpBdmText(diskManifestPath);

  auto get_string = [&](const char* key) -> std::string {
    std::regex rg(std::string("\"") + key + "\"\\s*:\\s*\"([^\"]*)\"");
    std::smatch m;
    if (!std::regex_search(txt, m, rg)) return "";
    return m[1].str();
  };

  std::string diskmeta = get_string("diskmeta_manifest");
  if (diskmeta.empty()) throw std::runtime_error("disk manifest missing diskmeta_manifest");
  // diskmeta_manifest comes from file content; only allow a basename under manifests/.
  {
    fs::path metaP(diskmeta);
    std::string base = metaP.filename().string();
    if (base.empty() || base == "." || base == "..")
      throw std::runtime_error("disk manifest has invalid diskmeta_manifest");
    dm.diskMetaManifest = std::move(base);
  }

  std::regex isGptRg("\"is_gpt\"\\s*:\\s*(true|false)");
  std::smatch isGptM;
  if (std::regex_search(txt, isGptM, isGptRg))
    dm.isGpt = (isGptM[1].str() == "true");

  for (const auto& ex : bsafe::bdm_parse::ParseBdmVolumeExtents(txt)) {
    DiskVolEntry e{};
    e.volume = ex.volume;
    e.fs = ex.fs;
    e.start = ex.start;
    e.length = ex.length;
    e.manifestFileName = ex.manifestBasename;
    if (e.manifestFileName.empty()) continue;
    dm.vols.push_back(std::move(e));
  }

  fs::path diskmetaPath = bsafe::repo::RepoManifestsDir(repoRoot) / dm.diskMetaManifest;
  bsafe::manifest::ManifestMeta meta = bsafe::manifest::ReadManifestMeta(diskmetaPath);
  dm.diskBytes = meta.size;
  if (dm.diskBytes == 0) throw std::runtime_error("diskmeta manifest size was 0");

  return dm;
}

static void patch_disk_gpt_for_size(bsafe::image_writer::IImageWriter& writer, uint64_t newSizeBytes, uint64_t oldSizeBytes) {
  const uint64_t kGptPrimarySectors = 34;
  const uint64_t kGptPrimaryBytes = kGptPrimarySectors * kSectorSize;
  const uint64_t oldTotalSectors = oldSizeBytes / kSectorSize;
  const uint64_t newTotalSectors = newSizeBytes / kSectorSize;
  if (newTotalSectors < 34) throw std::runtime_error("New disk size too small for GPT");

  std::vector<uint8_t> buf(kGptPrimaryBytes);
  writer.read_at(0, buf.data(), static_cast<uint32_t>(buf.size()));

  uint8_t* mbr = buf.data();
  uint8_t* hdr = buf.data() + 512;
  uint8_t* entries = buf.data() + 1024;

  uint32_t sizeSec = (newTotalSectors > 0xFFFFFFFFull) ? 0xFFFFFFFFu : static_cast<uint32_t>(newTotalSectors - 1);
  mbr[0x1CA] = static_cast<uint8_t>((sizeSec >> 0) & 0xFF);
  mbr[0x1CB] = static_cast<uint8_t>((sizeSec >> 8) & 0xFF);
  mbr[0x1CC] = static_cast<uint8_t>((sizeSec >> 16) & 0xFF);
  mbr[0x1CD] = static_cast<uint8_t>((sizeSec >> 24) & 0xFF);

  *reinterpret_cast<uint64_t*>(hdr + 24) = 1;
  *reinterpret_cast<uint64_t*>(hdr + 32) = newTotalSectors - 1;
  *reinterpret_cast<uint64_t*>(hdr + 40) = 34;
  *reinterpret_cast<uint64_t*>(hdr + 48) = newTotalSectors - 34;

  const uint64_t oldLastLba = oldTotalSectors - 1;
  const uint64_t newLastLba = newTotalSectors - 1;
  const uint32_t numEntriesRaw = *reinterpret_cast<uint32_t*>(hdr + 80);
  const uint32_t entrySize = *reinterpret_cast<uint32_t*>(hdr + 84);
  // UEFI GPT uses 128-byte entries; refuse to walk unknown layouts (corrupt or hostile).
  if (entrySize != 128) throw std::runtime_error("GPT patch: unsupported partition entry size (expected 128 bytes)");
  // Primary GPT partition entry array: 32 sectors immediately after the header.
  constexpr size_t kGptEntryArrayBytes = 32 * static_cast<size_t>(kSectorSize);
  const uint32_t maxEntries = static_cast<uint32_t>(kGptEntryArrayBytes / entrySize);
  const uint32_t numEntries = std::min(numEntriesRaw, maxEntries);
  for (uint32_t i = 0; i < numEntries; ++i) {
    const size_t off = static_cast<size_t>(i) * entrySize;
    if (off + entrySize > kGptEntryArrayBytes) break;
    uint8_t* ent = entries + off;
    uint64_t endLba = *reinterpret_cast<uint64_t*>(ent + 40);
    if (endLba == oldLastLba) *reinterpret_cast<uint64_t*>(ent + 40) = newLastLba;
  }

  *reinterpret_cast<uint32_t*>(hdr + 16) = 0;
  *reinterpret_cast<uint32_t*>(hdr + 88) = 0;
  uint32_t entryArraySize = numEntries * entrySize;
  if (entryArraySize > kGptEntryArrayBytes) entryArraySize = static_cast<uint32_t>(kGptEntryArrayBytes);
  *reinterpret_cast<uint32_t*>(hdr + 88) = bsafe::crc32::compute(entries, entryArraySize);
  *reinterpret_cast<uint32_t*>(hdr + 16) = bsafe::crc32::compute(hdr, 92);

  writer.write_at(0, buf.data(), static_cast<uint32_t>(buf.size()));

  std::vector<uint8_t> backupEntries(32 * kSectorSize, 0);
  size_t copyEntries = (static_cast<size_t>(numEntries) * entrySize <= 32 * kSectorSize)
                         ? static_cast<size_t>(numEntries) * entrySize
                         : 32 * kSectorSize;
  std::memcpy(backupEntries.data(), entries, copyEntries);
  writer.write_at((newTotalSectors - 33) * kSectorSize, backupEntries.data(),
                  static_cast<uint32_t>(backupEntries.size()));

  uint8_t backupHeader[512];
  std::memset(backupHeader, 0, sizeof(backupHeader));
  std::memcpy(backupHeader, hdr, 92);
  *reinterpret_cast<uint32_t*>(backupHeader + 16) = 0;
  *reinterpret_cast<uint64_t*>(backupHeader + 24) = newTotalSectors - 1;
  *reinterpret_cast<uint64_t*>(backupHeader + 32) = 1;
  *reinterpret_cast<uint64_t*>(backupHeader + 72) = newTotalSectors - 33;
  *reinterpret_cast<uint32_t*>(backupHeader + 16) = bsafe::crc32::compute(backupHeader, 92);
  writer.write_at((newTotalSectors - 1) * kSectorSize, backupHeader, 512);
}

static void report_best_effort_gaps(const bsafe::restore::RestoreResult& r) {
  if (r.chunksMissing == 0 && r.chunksPackMissing == 0) return;
  uint64_t totalGaps = r.chunksMissing + r.chunksPackMissing;
  std::cerr << "WARNING: Best-effort: " << totalGaps << " chunks zero-filled (" << r.chunksMissing
            << " missing from index, " << r.chunksPackMissing << " unreadable pack), " << r.bytesZeroFilled
            << " bytes zeroed\n";
}

} // namespace (anonymous)

int RestoreDiskFromManifest(const LinuxRecoveryArgs& args, const fs::path& repoRoot, const fs::path& diskManifestPath,
                            const uint8_t* decryptionKey) {
  if (args.outPath.empty()) throw std::runtime_error("--out is required for disk restore");
  if (args.extraFreeBytes != 0) throw std::runtime_error("--extra-free is not supported for whole-disk restore");

  DiskManifestV2 dm = ReadDiskManifestV2(repoRoot, diskManifestPath);

  uint64_t usedBytes = 0;
  for (const auto& v : dm.vols) {
    if (v.start > UINT64_MAX - v.length) throw std::runtime_error("Volume extent overflow");
    uint64_t end = v.start + v.length;
    if (end > usedBytes) usedBytes = end;
  }
  if (dm.diskBytes > usedBytes) usedBytes = dm.diskBytes;

  uint64_t sizeBytes = dm.diskBytes;
  if (args.outSizeBytes != 0) {
    if (args.outSizeBytes < usedBytes) {
      throw std::runtime_error("--out-size (" + std::to_string(args.outSizeBytes) + ") is smaller than disk data (need at least " +
                               std::to_string(usedBytes) + " bytes)");
    }
    sizeBytes = args.outSizeBytes;
  }
  sizeBytes = ((sizeBytes + kSectorSize - 1) / kSectorSize) * kSectorSize;
  if (sizeBytes == 0) throw std::runtime_error("Output disk size would be 0");

  const fs::path outPath(args.outPath);
  const bool blockDev = bsafe::raw_writer::OutputIsBlockDevice(outPath);
  if (blockDev && !args.iKnowThisWillEraseTheDisk) {
    throw std::runtime_error(
        "Refusing to write to a block device without --i-know-this-will-erase-the-disk "
        "(this would destroy data on that disk).");
  }

  bsafe::image_writer::Format fmt = bsafe::image_writer::Format::Raw;
  if (!args.format.empty()) {
    fmt = bsafe::image_writer::ParseFormat(args.format);
  } else if (!blockDev) {
    std::string ext = outPath.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (ext == ".vhdx") fmt = bsafe::image_writer::Format::VhdxFixed;
    else if (ext == ".vhd") fmt = bsafe::image_writer::Format::VhdFixed;
  }
  if (blockDev && !bsafe::image_writer::FormatAllowsBlockDevice(fmt)) {
    throw std::runtime_error(
        std::string("Format '") + bsafe::image_writer::FormatName(fmt) +
        "' cannot be written to a block device. Use --format raw for /dev/... targets.");
  }

  bsafe::image_writer::ImageWriterConfig wcfg{};
  wcfg.outPath = outPath;
  wcfg.sizeBytes = sizeBytes;
  wcfg.blockDevice = blockDev;
  auto writer = bsafe::image_writer::CreateWriter(fmt);
  writer->create(wcfg);

  fs::path diskMetaPath = bsafe::repo::RepoManifestsDir(repoRoot) / dm.diskMetaManifest;
  if (!args.telemetry) std::cout << "Restoring disk metadata...\n";
  {
    bsafe::restore::RestoreManifestOptions ro{};
    ro.repoRoot = repoRoot;
    ro.manifestPath = diskMetaPath;
    ro.baseOffset = 0;
    ro.maxVolumeBytes = 0;
    ro.progressEveryBytes = args.telemetry ? 0 : (512ull * 1024ull * 1024ull);
    ro.bestEffort = args.bestEffort;
    ro.workers = args.restoreWorkers;
    ro.packOrder = args.restorePackOrder;
    ro.decryptionKey = decryptionKey;

    std::function<void(uint64_t, uint64_t)> onProgress;
    uint64_t restoreProgressStep = 0;
    if (!args.telemetry) {
      onProgress = [&restoreProgressStep](uint64_t cur, uint64_t tot) {
        if (tot == 0) return;
        uint64_t step = cur / (512ull * 1024ull * 1024ull);
        if (step != restoreProgressStep) {
          restoreProgressStep = step;
          std::cout << "Restored metadata " << (cur / (1024ull * 1024ull)) << " MiB / " << (tot / (1024ull * 1024ull))
                    << " MiB\n";
        }
      };
    }
    bsafe::restore::RestoreResult rr = bsafe::restore::RestoreManifestToRaw(
        ro, *writer, onProgress ? onProgress : std::function<void(uint64_t, uint64_t)>());
    report_best_effort_gaps(rr);

    if (sizeBytes != dm.diskBytes) {
      if (dm.isGpt) {
        if (!args.telemetry) std::cout << "Patching GPT for new disk size...\n";
        patch_disk_gpt_for_size(*writer, sizeBytes, dm.diskBytes);
      } else {
        if (!args.telemetry)
          std::cout << "WARNING: MBR disk restored to different size; partition table not updated.\n";
      }
    }
  }

  for (const auto& v : dm.vols) {
    fs::path mp = bsafe::repo::RepoManifestsDir(repoRoot) / v.manifestFileName;
    if (!args.telemetry)
      std::cout << "Restoring volume at offset " << v.start << " : " << v.volume << " (" << mp.filename().string() << ")\n";

    bsafe::restore::RestoreManifestOptions ro{};
    ro.repoRoot = repoRoot;
    ro.manifestPath = mp;
    ro.baseOffset = v.start;
    ro.maxVolumeBytes = v.length;
    ro.progressEveryBytes = args.telemetry ? 0 : (512ull * 1024ull * 1024ull);
    ro.bestEffort = args.bestEffort;
    ro.workers = args.restoreWorkers;
    ro.packOrder = args.restorePackOrder;
    ro.decryptionKey = decryptionKey;

    std::function<void(uint64_t, uint64_t)> onProgress;
    uint64_t restoreProgressStep = 0;
    if (!args.telemetry) {
      onProgress = [&restoreProgressStep, &v](uint64_t cur, uint64_t tot) {
        if (tot == 0) return;
        uint64_t step = cur / (512ull * 1024ull * 1024ull);
        if (step != restoreProgressStep) {
          restoreProgressStep = step;
          std::cout << "  " << v.volume << " " << (cur / (1024ull * 1024ull)) << " MiB / " << (tot / (1024ull * 1024ull))
                    << " MiB\n";
        }
      };
    }
    bsafe::restore::RestoreResult rr = bsafe::restore::RestoreManifestToRaw(
        ro, *writer, onProgress ? onProgress : std::function<void(uint64_t, uint64_t)>());
    report_best_effort_gaps(rr);

    std::string fsLower = v.fs;
    for (auto& c : fsLower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (fsLower == "ntfs") {
      try {
        bsafe::volume::VolumeImageReader vol(repoRoot, mp, decryptionKey, false);
        std::vector<uint8_t> bs(512);
        vol.read_at(0, bs.data(), 512);
        const uint64_t partSectors = v.length / kSectorSize;
        const uint64_t hidden64 = v.start / kSectorSize;
        if (hidden64 > static_cast<uint64_t>(std::numeric_limits<uint32_t>::max())) {
          throw std::runtime_error("NTFS boot patch: partition start exceeds boot sector hidden-sectors field");
        }
        const uint32_t hidden = static_cast<uint32_t>(hidden64);
        bsafe::restore::PatchNtfsBootSector(bs.data(), hidden, partSectors);
        writer->write_at(v.start, bs.data(), 512);
        if (partSectors > 0) {
          vol.read_at((partSectors - 1) * kSectorSize, bs.data(), 512);
          bsafe::restore::PatchNtfsBootSector(bs.data(), hidden, partSectors);
          writer->write_at(v.start + (partSectors - 1) * kSectorSize, bs.data(), 512);
        }
      } catch (const std::exception& ex) {
        std::cerr << "WARNING: NTFS boot sector patch skipped for " << v.volume << ": " << ex.what() << "\n";
      }
    }
  }

  writer->finalize();

  std::cout << "Disk restore complete: " << outPath.string() << " (format=" << bsafe::image_writer::FormatName(fmt) << ")\n";
  return 0;
}

} // namespace bsafe::disk_restore
