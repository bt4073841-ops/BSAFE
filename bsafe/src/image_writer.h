#pragma once
#include "bsafe_common.h"

#include <cstdint>
#include <memory>
#include <string>

enum class ImageFormat {
  Raw,
  VhdFixed,
  VhdDynamic,
  VhdxStub,
  VhdxDynamic
};

struct ImageWriterConfig {
  ImageFormat format = ImageFormat::Raw;
  fs::path outPath;
  uint64_t sizeBytes = 0; // logical payload size
};

class IImageWriter {
public:
  virtual ~IImageWriter() = default;
  virtual void Create(const ImageWriterConfig& cfg) = 0;
  virtual void WriteAt(uint64_t off, const uint8_t* data, uint32_t len) = 0;
  virtual void Read(uint64_t logicalOff, uint8_t* buf, uint32_t len) = 0;
  virtual void Finalize() = 0;
};

ImageFormat ParseImageFormat(const std::string& s); // "raw","vhd","vhdx","vhd-dynamic","vhdx-dynamic"
std::unique_ptr<IImageWriter> CreateImageWriter(ImageFormat fmt);

// Implemented in per-format units
std::unique_ptr<IImageWriter> CreateRawWriter();
std::unique_ptr<IImageWriter> CreateVhdFixedWriter();
std::unique_ptr<IImageWriter> CreateVhdDynamicWriter();
std::unique_ptr<IImageWriter> CreateVhdxStubWriter();
std::unique_ptr<IImageWriter> CreateVhdxDynamicWriter();
