#include "cmd_get_boot_data.h"
#include "bsafe_common.h"
#include "bsafe_log.h"
#include "disk_enum.h"

#include <windows.h>
#include <fstream>
#include <stdexcept>

namespace fs = std::filesystem;

// Match restore limits so extracted images are valid for --boot
static const uint64_t kSectorSize = 512;
static const uint64_t kEspMaxBytes = 204800ULL * kSectorSize;   // 100 MB
static const uint64_t kMsrMaxBytes = 32768ULL * kSectorSize;   // 16 MB

static fs::path get_exe_dir() {
  wchar_t buf[MAX_PATH] = {};
  if (GetModuleFileNameW(nullptr, buf, (DWORD)std::size(buf)) == 0) return fs::path();
  fs::path p(buf);
  return p.remove_filename();
}

static bool write_file_overwrite(const fs::path& path, const uint8_t* data, size_t size) {
  std::ofstream f(path, std::ios::binary | std::ios::trunc);
  if (!f) return false;
  f.write(reinterpret_cast<const char*>(data), (std::streamsize)size);
  return f.good();
}

int cmd_get_boot_data(const Args& args) {
  fs::path exeDir = get_exe_dir();
  if (exeDir.empty())
    throw std::runtime_error("Could not get bsafe.exe directory.");
  fs::path bootDir = exeDir / "boot";
  ensure_dir(bootDir);

  uint32_t diskIndex = 0;
  if (args.hasDisk) {
    diskIndex = args.diskIndex;
  } else {
    std::wstring vol = args.volume.empty() ? L"C:" : args.volume;
    std::wstring volRoot = vol;
    if (volRoot.size() == 2 && volRoot[1] == L':') volRoot += L"\\";
    if (!GetDiskIndexForVolume(volRoot, diskIndex))
      throw std::runtime_error("Could not get disk for volume " + narrow(vol) + ". Use --disk <N> to specify PhysicalDriveN.");
  }

  uint64_t espOffset = 0, espLength = 0;
  if (!FindEspPartition(diskIndex, espOffset, espLength))
    throw std::runtime_error("No EFI System Partition found on disk " + std::to_string(diskIndex) + ".");

  uint64_t espRead = (espLength > kEspMaxBytes) ? kEspMaxBytes : espLength;
  std::vector<uint8_t> espBuf;
  if (!ReadDiskRegion(diskIndex, espOffset, espRead, espBuf))
    throw std::runtime_error("Failed to read ESP from disk " + std::to_string(diskIndex) + ".");

  fs::path espPath = bootDir / "esp.img";
  if (!write_file_overwrite(espPath, espBuf.data(), espBuf.size()))
    throw std::runtime_error("Failed to write " + narrow(espPath.wstring()) + ".");

  Log::Info("save-efi", "Wrote " + narrow(espPath.wstring()) + " (" + std::to_string(espBuf.size()) + " bytes).");
  if (!args.telemetryOutput) std::cout << "Wrote " << narrow(espPath.wstring()) << " (" << espBuf.size() << " bytes).\n";

  uint64_t msrOffset = 0, msrLength = 0;
  if (FindMsrPartition(diskIndex, msrOffset, msrLength)) {
    uint64_t msrRead = (msrLength > kMsrMaxBytes) ? kMsrMaxBytes : msrLength;
    std::vector<uint8_t> msrBuf;
    if (ReadDiskRegion(diskIndex, msrOffset, msrRead, msrBuf)) {
      fs::path msrPath = bootDir / "msr.img";
      if (write_file_overwrite(msrPath, msrBuf.data(), msrBuf.size())) {
        Log::Info("save-efi", "Wrote " + narrow(msrPath.wstring()) + " (" + std::to_string(msrBuf.size()) + " bytes).");
        if (!args.telemetryOutput) std::cout << "Wrote " << narrow(msrPath.wstring()) << " (" << msrBuf.size() << " bytes).\n";
      }
    }
  }

  if (!args.telemetryOutput) std::cout << "Boot data is in " << narrow(bootDir.wstring()) << ". Use with restore --boot.\n";
  return 0;
}
