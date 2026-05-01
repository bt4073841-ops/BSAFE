#pragma once

// Tiny portable GUID generator for the Linux recovery binary.
//
// VHD/VHDX containers store opaque 16-byte GUIDs in headers and metadata
// (FileWriteGuid, DataWriteGuid, VirtualDiskId, etc.). The Windows build
// uses CoCreateGuid; on Linux we use /dev/urandom (RFC 4122 v4 layout).

#include <array>
#include <cstdint>

namespace bsafe::guid {

// Fill 16 random bytes formatted as a UUID v4 (variant 1).
// Returns the bytes in the same on-disk order Windows would produce: bytes 0-3
// are the "Data1" little-endian field, bytes 4-5 "Data2", bytes 6-7 "Data3",
// bytes 8-15 "Data4". Callers writing into VHD/VHDX containers can copy these
// 16 bytes verbatim.
std::array<uint8_t, 16> Generate();

} // namespace bsafe::guid
