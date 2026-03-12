#include "image_writer.h"

#include <algorithm>

ImageFormat ParseImageFormat(const std::string& s) {
  std::string t = s;
  std::transform(t.begin(), t.end(), t.begin(), [](unsigned char c){ return (char)tolower(c); });
  if (t == "raw" || t == "img" || t == "iso") return ImageFormat::Raw;
  if (t == "vhd") return ImageFormat::VhdFixed;
  if (t == "vhd-dynamic") return ImageFormat::VhdDynamic;
  if (t == "vhdx") return ImageFormat::VhdxStub;
  if (t == "vhdx-dynamic") return ImageFormat::VhdxDynamic;
  throw std::runtime_error("Unknown --format: " + s);
}

std::unique_ptr<IImageWriter> CreateImageWriter(ImageFormat fmt) {
  if (fmt == ImageFormat::Raw) return CreateRawWriter();
  if (fmt == ImageFormat::VhdFixed) return CreateVhdFixedWriter();
  if (fmt == ImageFormat::VhdDynamic) return CreateVhdDynamicWriter();
  if (fmt == ImageFormat::VhdxStub) return CreateVhdxStubWriter();
  if (fmt == ImageFormat::VhdxDynamic) return CreateVhdxDynamicWriter();
  throw std::runtime_error("Unknown image format");
}
