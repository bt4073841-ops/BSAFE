#include "image_writer_linux.hpp"

#include "raw_image_writer_linux.hpp"

#include <algorithm>
#include <cctype>
#include <stdexcept>
#include <string>

namespace bsafe::image_writer {

// Forward declarations of the format-specific factories implemented in the
// per-format translation units. Keeping them out of the header avoids leaking
// VHD/VHDX internals to other compilation units.
std::unique_ptr<IImageWriter> CreateVhdFixedWriterLinux();
std::unique_ptr<IImageWriter> CreateVhdDynamicWriterLinux();
std::unique_ptr<IImageWriter> CreateVhdxFixedWriterLinux();
std::unique_ptr<IImageWriter> CreateVhdxDynamicWriterLinux();

namespace {

std::string lower_copy(const std::string& s) {
  std::string t = s;
  std::transform(t.begin(), t.end(), t.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return t;
}

} // namespace

Format ParseFormat(const std::string& s) {
  std::string t = lower_copy(s);
  if (t == "raw" || t == "img") return Format::Raw;
  if (t == "vhd" || t == "vhd-fixed") return Format::VhdFixed;
  if (t == "vhd-dynamic" || t == "vhddyn") return Format::VhdDynamic;
  if (t == "vhdx" || t == "vhdx-fixed") return Format::VhdxFixed;
  if (t == "vhdx-dynamic" || t == "vhdxdyn") return Format::VhdxDynamic;
  throw std::runtime_error("Unknown --format value '" + s +
                           "'. Use one of: raw, vhd, vhd-dynamic, vhdx, vhdx-dynamic.");
}

const char* FormatName(Format f) {
  switch (f) {
    case Format::Raw:         return "raw";
    case Format::VhdFixed:    return "vhd";
    case Format::VhdDynamic:  return "vhd-dynamic";
    case Format::VhdxFixed:   return "vhdx";
    case Format::VhdxDynamic: return "vhdx-dynamic";
  }
  return "raw";
}

bool FormatAllowsBlockDevice(Format f) {
  return f == Format::Raw;
}

std::unique_ptr<IImageWriter> CreateWriter(Format fmt) {
  switch (fmt) {
    case Format::Raw:         return std::make_unique<bsafe::raw_writer::RawImageWriter>();
    case Format::VhdFixed:    return CreateVhdFixedWriterLinux();
    case Format::VhdDynamic:  return CreateVhdDynamicWriterLinux();
    case Format::VhdxFixed:   return CreateVhdxFixedWriterLinux();
    case Format::VhdxDynamic: return CreateVhdxDynamicWriterLinux();
  }
  throw std::runtime_error("Unknown image format");
}

} // namespace bsafe::image_writer
