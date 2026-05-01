#include "cmd_restore_local.h"

#include "disk_restore_linux.hpp"
#include "image_writer_linux.hpp"
#include "index_map_linux.hpp"
#include "manifest_io_linux.hpp"
#include "manifest_meta.h"
#include "manifest_resolve.h"
#include "parse_args.h"
#include "raw_image_writer_linux.hpp"
#include "repo_crypto_linux.hpp"
#include "repo_paths.hpp"
#include "restore_engine_linux.hpp"
#include "volume_reader_linux.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;

namespace {

constexpr uint64_t kSectorSize = 512;

void report_best_effort_gaps(const bsafe::restore::RestoreResult& r) {
  if (r.chunksMissing == 0 && r.chunksPackMissing == 0) return;
  const uint64_t totalGaps = r.chunksMissing + r.chunksPackMissing;
  std::cerr << "WARNING: Best-effort: " << totalGaps << " chunks zero-filled (" << r.chunksMissing
            << " missing from index, " << r.chunksPackMissing << " unreadable pack), " << r.bytesZeroFilled
            << " bytes zeroed\n";
}

// Pick a default container format from the output filename when --format is
// not supplied. We're conservative: only known image extensions trigger
// non-raw output, and unknown extensions stay raw to match the long-standing
// "no surprises" behavior of the Linux ISO.
bsafe::image_writer::Format format_from_extension(const fs::path& outPath) {
  std::string ext = outPath.extension().string();
  std::transform(ext.begin(), ext.end(), ext.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  if (ext == ".vhdx") return bsafe::image_writer::Format::VhdxFixed;
  if (ext == ".vhd") return bsafe::image_writer::Format::VhdFixed;
  return bsafe::image_writer::Format::Raw;
}

bsafe::image_writer::Format resolve_format(const LinuxRecoveryArgs& args, const fs::path& outPath) {
  if (!args.format.empty()) return bsafe::image_writer::ParseFormat(args.format);
  return format_from_extension(outPath);
}

} // namespace

int CmdRestoreLocal(const LinuxRecoveryArgs& args) {
  try {
    if (args.repo.empty()) throw std::runtime_error("restore requires --repo <path>");
    if (args.outPath.empty()) throw std::runtime_error("restore requires --out <image or block device>");

    const bool haveDisk = !args.diskManifestArg.empty();
    const bool haveVolSel = !args.manifestArg.empty() || !args.atPrefix.empty() || args.useLatest;
    if (!haveDisk && !haveVolSel)
      throw std::runtime_error("restore requires one of --disk-manifest, or (--manifest | --at | --latest)");
    if (haveDisk && haveVolSel)
      throw std::runtime_error("restore: use only one of --disk-manifest or (--manifest, --at, --latest)");

    if (args.outSizeBytes != 0 && args.extraFreeBytes != 0)
      throw std::runtime_error("--out-size and --extra-free cannot be used together");

    fs::path repoRoot(args.repo);
    bsafe::repo::ValidateExistingRepoDirectory(repoRoot);

    const bool markerEncrypted = bsafe::repo_crypto::IsRepoEncrypted(repoRoot);
    const bool encryptedChunks = bsafe::index_map::RepoHasEncryptedChunksBestEffort(repoRoot);
    if (encryptedChunks && !markerEncrypted) {
      throw std::runtime_error(
          "Repo appears to contain encrypted chunks but repo.encrypted marker is missing or invalid. Repo is inconsistent "
          "and cannot be safely restored.");
    }
    if (markerEncrypted && args.passwordSource.empty()) {
      throw std::runtime_error(
          "Repo is encrypted but no decryption key supplied (missing --password). "
          "Use --password env:VAR, file:path, stdin, or a literal after --password.");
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
      bsafe::repo_crypto::RepoEncryptionParams ep{};
      if (!bsafe::repo_crypto::ReadRepoEncryptionParams(repoRoot, ep))
        throw std::runtime_error("Repo encryption marker missing or invalid");
      std::string pw = bsafe::repo_crypto::PasswordFromSource(args.passwordSource);
      if (pw.empty()) throw std::runtime_error("Empty password from --password source");
      keyHolder.key = bsafe::repo_crypto::DeriveKeyPbkdf2Sha256(pw.data(), pw.size(), ep.salt.data(), ep.salt.size(),
                                                                ep.iterations);
      keyHolder.loaded = true;
      bsafe::repo_crypto::SecureZero(pw.data(), pw.size());
      decKey = keyHolder.key.data();
    }

    if (haveDisk) {
      fs::path bdm = bsafe::repo::RepoDisksDir(repoRoot) / fs::path(args.diskManifestArg).filename();
      std::error_code ec;
      if (!fs::exists(bdm, ec)) bdm = fs::path(args.diskManifestArg);
      if (!fs::exists(bdm, ec))
        throw std::runtime_error("Disk manifest not found: " + args.diskManifestArg);
      return bsafe::disk_restore::RestoreDiskFromManifest(args, repoRoot, bdm, decKey);
    }

    fs::path manifestPath =
        *bsafe::manifest::ResolveManifestSelection(repoRoot, args.manifestArg, args.atPrefix, args.useLatest);
    bsafe::manifest::EnsureVolumeManifestSupported(manifestPath, "restore");
    bsafe::manifest::ManifestMeta meta = bsafe::manifest::ReadManifestMeta(manifestPath);

    const uint64_t usedBytes = bsafe::manifest_io::ManifestUsedBytes(repoRoot, manifestPath);
    uint64_t volumeBytes = meta.size;
    if (args.extraFreeBytes != 0) {
      if (volumeBytes > UINT64_MAX - args.extraFreeBytes) throw std::runtime_error("Size overflow for --extra-free");
      volumeBytes += args.extraFreeBytes;
    }
    if (args.outSizeBytes != 0) {
      if (args.outSizeBytes < usedBytes) {
        throw std::runtime_error("--out-size (" + std::to_string(args.outSizeBytes) + ") is smaller than backup data (need at least " +
                               std::to_string(usedBytes) + " bytes)");
      }
      volumeBytes = args.outSizeBytes;
    }
    volumeBytes = ((volumeBytes + kSectorSize - 1) / kSectorSize) * kSectorSize;
    if (volumeBytes == 0) throw std::runtime_error("Output volume size would be 0");

    const fs::path outPath(args.outPath);
    const bool blockDev = bsafe::raw_writer::OutputIsBlockDevice(outPath);
    if (blockDev && !args.iKnowThisWillEraseTheDisk) {
      throw std::runtime_error(
          "Refusing to write to a block device without --i-know-this-will-erase-the-disk "
          "(this would destroy data on that disk).");
    }

    bsafe::image_writer::Format fmt = resolve_format(args, outPath);
    if (blockDev && !bsafe::image_writer::FormatAllowsBlockDevice(fmt)) {
      throw std::runtime_error(
          std::string("Format '") + bsafe::image_writer::FormatName(fmt) +
          "' cannot be written to a block device. Use --format raw for /dev/... targets, "
          "or pick a regular file path for VHD/VHDX output.");
    }

    bsafe::image_writer::ImageWriterConfig wcfg{};
    wcfg.outPath = outPath;
    wcfg.sizeBytes = volumeBytes;
    wcfg.blockDevice = blockDev;
    auto writer = bsafe::image_writer::CreateWriter(fmt);
    writer->create(wcfg);

    bsafe::restore::RestoreManifestOptions ro{};
    ro.repoRoot = repoRoot;
    ro.manifestPath = manifestPath;
    ro.baseOffset = 0;
    ro.maxVolumeBytes = 0;
    ro.progressEveryBytes = args.telemetry ? 0 : (512ull * 1024ull * 1024ull);
    ro.bestEffort = args.bestEffort;
    ro.workers = args.restoreWorkers;
    ro.packOrder = args.restorePackOrder;
    ro.decryptionKey = decKey;

    std::function<void(uint64_t, uint64_t)> onProgress;
    uint64_t restoreProgressStep = 0;
    if (!args.telemetry) {
      onProgress = [&restoreProgressStep](uint64_t cur, uint64_t tot) {
        if (tot == 0) return;
        const uint64_t step = cur / (512ull * 1024ull * 1024ull);
        if (step != restoreProgressStep) {
          restoreProgressStep = step;
          std::cout << "Restored " << (cur / (1024ull * 1024ull)) << " MiB / " << (tot / (1024ull * 1024ull))
                    << " MiB\n";
        }
      };
    }

    bsafe::restore::RestoreResult rr = bsafe::restore::RestoreManifestToRaw(
        ro, *writer, onProgress ? onProgress : std::function<void(uint64_t, uint64_t)>());

    std::string fsLower = meta.fs;
    for (auto& c : fsLower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (fsLower == "ntfs") {
      try {
        bsafe::volume::VolumeImageReader vol(repoRoot, manifestPath, decKey, false);
        std::vector<uint8_t> bs(512);
        vol.read_at(0, bs.data(), 512);
        const uint64_t fsSectors = volumeBytes / kSectorSize;
        bsafe::restore::PatchNtfsBootSector(bs.data(), 0, fsSectors);
        writer->write_at(0, bs.data(), 512);
        if (fsSectors > 0) {
          vol.read_at((fsSectors - 1) * kSectorSize, bs.data(), 512);
          bsafe::restore::PatchNtfsBootSector(bs.data(), 0, fsSectors);
          writer->write_at((fsSectors - 1) * kSectorSize, bs.data(), 512);
        }
      } catch (const std::exception& ex) {
        std::cerr << "WARNING: Boot sector patch skipped: " << ex.what() << "\n";
      }
    }

    writer->finalize();

    report_best_effort_gaps(rr);

    std::cout << "Restore complete: " << outPath.string()
              << " (format=" << bsafe::image_writer::FormatName(fmt) << ")";
    if (args.outSizeBytes != 0) std::cout << " (size " << volumeBytes << " bytes)";
    std::cout << "\n";
    return 0;
  } catch (const std::exception& ex) {
    std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}
