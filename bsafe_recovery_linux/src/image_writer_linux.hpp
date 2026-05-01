#pragma once

// Portable image-writer interface and factory for the Linux recovery binary.
//
// The Windows build (bsafe.exe) uses image_writer.h with WinPE-only writers
// for raw/VHD/VHDX. The Linux ISO previously only supported raw output, so
// "Restore to image" silently produced raw bytes regardless of the file
// extension. This header defines the same writer abstraction on Linux so we
// can ship VHD fixed/dynamic and VHDX fixed/dynamic writers that use plain
// POSIX I/O and a /dev/urandom-backed GUID generator (no Win32 dependency).
//
// Each writer accepts logical disk offsets in [0, sizeBytes) and translates to
// the underlying file layout (header/footer/BAT). Block-device output is only
// valid for Format::Raw.

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

namespace bsafe::image_writer {

enum class Format {
  Raw,
  VhdFixed,
  VhdDynamic,
  VhdxFixed,
  VhdxDynamic,
};

// Parse "raw"|"img"|"vhd"|"vhd-dynamic"|"vhdx"|"vhdx-dynamic" (case insensitive).
// Throws std::runtime_error on unknown values.
Format ParseFormat(const std::string& s);

// Stable lowercase name used in CLI/help and telemetry.
const char* FormatName(Format f);

// Block devices (e.g. /dev/sdX) must use Format::Raw; all other formats need a
// regular file because they store an on-disk container that grows past the
// logical size.
bool FormatAllowsBlockDevice(Format f);

struct ImageWriterConfig {
  std::filesystem::path outPath;
  uint64_t sizeBytes = 0; // logical virtual disk size in bytes (multiple of 512)
  bool blockDevice = false; // raw to /dev/... (existing device, must be >= sizeBytes)
};

class IImageWriter {
 public:
  virtual ~IImageWriter() = default;

  // Open / create the output. May throw on I/O failure or invalid config.
  virtual void create(const ImageWriterConfig& cfg) = 0;

  // Write `len` bytes at logical offset `off` within the virtual disk.
  // Implementations must be safe to call from a single thread; concurrent
  // writes from multiple threads are not required (the Linux restore engine
  // already serializes writes via the writer's internal mutex).
  virtual void write_at(uint64_t off, const uint8_t* data, uint32_t len) = 0;

  // Optional read of previously written logical bytes. Used by code that
  // patches the boot sector after restore. Implementations may throw if read
  // is not supported (raw + VHD-fixed always support it).
  virtual void read_at(uint64_t off, uint8_t* buf, uint32_t len) = 0;

  // Flush headers, footers, BATs, and fsync the file.
  virtual void finalize() = 0;
};

// Factory: pick the right writer for the chosen format.
std::unique_ptr<IImageWriter> CreateWriter(Format fmt);

} // namespace bsafe::image_writer
