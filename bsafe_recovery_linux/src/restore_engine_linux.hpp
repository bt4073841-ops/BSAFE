#pragma once

#include "raw_image_writer_linux.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>

namespace bsafe::restore {

struct RestoreManifestOptions {
  std::filesystem::path repoRoot;
  std::filesystem::path manifestPath;
  uint64_t baseOffset = 0;
  uint64_t maxVolumeBytes = 0; // 0 = no cap
  uint64_t progressEveryBytes = 512ull * 1024ull * 1024ull;
  bool bestEffort = false;
  uint32_t workers = 0;
  bool packOrder = false;
  const uint8_t* decryptionKey = nullptr;
};

struct RestoreResult {
  uint64_t chunksOk = 0;
  uint64_t chunksMissing = 0;
  uint64_t chunksPackMissing = 0;
  uint64_t bytesWritten = 0;
  uint64_t bytesZeroFilled = 0;
};

// Writes manifest chain into a raw image at baseOffset (like Windows Engine::RestoreManifestIntoWriter).
RestoreResult RestoreManifestToRaw(const RestoreManifestOptions& opt, raw_writer::RawImageWriter& out,
                                   const std::function<void(uint64_t current, uint64_t total)>& onProgress);

void PatchNtfsBootSector(uint8_t* sec512, uint32_t hiddenSectors, uint64_t totalSectors);

} // namespace bsafe::restore
