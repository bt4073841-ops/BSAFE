#include <winsock2.h>

#include "bsafe_machine_inventory.h"
#include "bsafe_common.h"
#include "disk_enum.h"

#include <windows.h>
#include <winioctl.h>
#include <iphlpapi.h>

#include <sstream>
#include <stdexcept>

#pragma comment(lib, "iphlpapi.lib")

namespace {

static std::string json_escape(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (unsigned char c : s) {
    if (c == '"') out += "\\\"";
    else if (c == '\\') out += "\\\\";
    else if (c == '\n') out += "\\n";
    else if (c == '\r') out += "\\r";
    else if (c == '\t') out += "\\t";
    else if (c < 32) out += " "; // drop other controls
    else out += (char)c;
  }
  return out;
}

static std::string json_escape(const std::wstring& w) {
  return json_escape(narrow(w));
}

static const char* processor_arch_name(WORD w) {
  switch (w) {
    case PROCESSOR_ARCHITECTURE_AMD64: return "x64";
    case PROCESSOR_ARCHITECTURE_INTEL: return "x86";
    case PROCESSOR_ARCHITECTURE_ARM:   return "arm";
    case PROCESSOR_ARCHITECTURE_ARM64: return "arm64";
    default: return "unknown";
  }
}

static void gather_cpu_and_machine(std::ostringstream& out) {
  SYSTEM_INFO si = {};
  GetNativeSystemInfo(&si);
  out << "\"cores\":" << si.dwNumberOfProcessors
      << ",\"arch\":\"" << processor_arch_name(si.wProcessorArchitecture) << "\"";

  wchar_t buf[256] = {};
  DWORD len = (DWORD)std::size(buf);
  if (GetComputerNameExW(ComputerNameNetBIOS, buf, &len))
    out << ",\"computer_name\":\"" << json_escape(std::wstring(buf)) << "\"";
  len = (DWORD)std::size(buf);
  if (GetComputerNameExW(ComputerNameDnsHostname, buf, &len))
    out << ",\"dns_hostname\":\"" << json_escape(std::wstring(buf)) << "\"";
  len = (DWORD)std::size(buf);
  if (GetComputerNameExW(ComputerNameDnsDomain, buf, &len))
    out << ",\"dns_domain\":\"" << json_escape(std::wstring(buf)) << "\"";
}

static void gather_network_adapters(std::ostringstream& out) {
  out << ",\"network_adapters\":[";
  ULONG size = 0;
  if (GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_PREFIX, nullptr, nullptr, &size) != ERROR_BUFFER_OVERFLOW) {
    out << "]";
    return;
  }
  std::vector<uint8_t> buf(size);
  PIP_ADAPTER_ADDRESSES adapters = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buf.data());
  if (GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_PREFIX, nullptr, adapters, &size) != NO_ERROR) {
    out << "]";
    return;
  }

  bool first = true;
  for (PIP_ADAPTER_ADDRESSES a = adapters; a; a = a->Next) {
    if (a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
    if (!first) out << ",";
    first = false;

    std::wstring desc = (a->FriendlyName && a->FriendlyName[0])
      ? std::wstring(a->FriendlyName)
      : (a->Description && a->Description[0] ? std::wstring(a->Description) : L"");
    std::string mac;
    if (a->PhysicalAddressLength > 0) {
      for (ULONG i = 0; i < a->PhysicalAddressLength; ++i) {
        if (i) mac += "-";
        char b[4];
        sprintf_s(b, "%02X", (unsigned)a->PhysicalAddress[i]);
        mac += b;
      }
    }

    out << "{\"description\":\"" << json_escape(desc)
        << "\",\"mac\":\"" << json_escape(mac) << "\"}";
  }
  out << "]";
}

static void gather_disks_volumes(std::ostringstream& out) {
  out << ",\"disks\":[";
  bool firstDisk = true;
  for (uint32_t i = 0; i < 64; ++i) {
    std::wstring path = L"\\\\.\\PhysicalDrive" + std::to_wstring(i);
    UniqueHandle h(CreateFileW(path.c_str(), 0, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!h) break;

    DiskLayout layout;
    try {
      layout = ReadDiskLayout(i);
    } catch (...) {
      if (!firstDisk) out << ",";
      firstDisk = false;
      out << "{\"index\":" << i << ",\"error\":\"layout_failed\"}";
      continue;
    }

    if (!firstDisk) out << ",";
    firstDisk = false;

    out << "{\"index\":" << i
        << ",\"sector_size\":" << layout.sectorSize
        << ",\"gpt\":" << (layout.isGpt ? "true" : "false")
        << ",\"partitions\":[";
    for (size_t p = 0; p < layout.parts.size(); ++p) {
      const auto& part = layout.parts[p];
      if (p) out << ",";
      out << "{\"number\":" << part.number
          << ",\"start\":" << part.startOffset
          << ",\"length\":" << part.length;
      if (!part.gptTypeGuid.empty())
        out << ",\"type_guid\":\"" << json_escape(part.gptTypeGuid) << "\"";
      if (!part.name.empty())
        out << ",\"name\":\"" << json_escape(part.name) << "\"";
      out << "}";
    }
    out << "],\"volumes\":[";

    std::vector<std::wstring> vols = EnumerateVolumesOnDisk(i);
    for (size_t v = 0; v < vols.size(); ++v) {
      if (v) out << ",";
      std::wstring vol = vols[v];
      std::wstring fsName;
      uint64_t totalBytes = 0;
      if (GetVolumeInfo(vol, fsName, totalBytes))
        out << "{\"path\":\"" << json_escape(vol) << "\",\"fs\":\"" << json_escape(fsName) << "\",\"size\":" << totalBytes << "}";
      else
        out << "{\"path\":\"" << json_escape(vol) << "\"}";
    }
    out << "]}";
  }
  out << "]";
}

} // namespace

std::string BuildMachineInfoJsonLine() {
  try {
    std::ostringstream out;
    out << "{\"machine_info\":{";
    gather_cpu_and_machine(out);
    gather_network_adapters(out);
    gather_disks_volumes(out);
    out << "}}\n";
    return out.str();
  } catch (const std::exception&) {
    return "";
  }
}
