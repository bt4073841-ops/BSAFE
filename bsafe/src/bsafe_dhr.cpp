#include "bsafe_dhr.h"
#include "bsafe_log.h"

#include <initguid.h>
#include <virtdisk.h>
#include <setupapi.h>
#include <devguid.h>
#include <cfgmgr32.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <sstream>
#include <thread>

#pragma comment(lib, "virtdisk.lib")
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "cfgmgr32.lib")

namespace {

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static std::string lower(std::string s) {
  for (auto& c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}

static bool starts_with_ci(const std::wstring& s, const std::wstring& prefix) {
  if (s.size() < prefix.size()) return false;
  return _wcsnicmp(s.c_str(), prefix.c_str(), prefix.size()) == 0;
}

static bool is_physical_drive(const std::wstring& path) {
  return starts_with_ci(path, L"\\\\.\\PhysicalDrive");
}

static bool is_vhd_format(const std::string& fmt) {
  return fmt.find("vhd") != std::string::npos;
}

// Run a process and capture exit code + combined output.
struct RunResult {
  int exitCode = -1;
  std::string output;
};

static constexpr size_t kMaxDhrPipeCapture = 256u * 1024u;

static RunResult run_process(const std::wstring& cmdLine) {
  RunResult r;
  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;
  HANDLE hReadPipe = INVALID_HANDLE_VALUE, hWritePipe = INVALID_HANDLE_VALUE;
  if (!CreatePipe(&hReadPipe, &hWritePipe, &sa, 0)) {
    r.output = "CreatePipe failed: " + std::to_string(GetLastError());
    return r;
  }
  SetHandleInformation(hReadPipe, HANDLE_FLAG_INHERIT, 0);

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdOutput = hWritePipe;
  si.hStdError = hWritePipe;
  si.hStdInput = INVALID_HANDLE_VALUE;

  PROCESS_INFORMATION pi{};
  std::wstring cmd = cmdLine; // CreateProcessW needs mutable buffer
  BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE,
                           CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
  CloseHandle(hWritePipe);
  if (!ok) {
    r.output = "CreateProcess failed: " + std::to_string(GetLastError());
    CloseHandle(hReadPipe);
    return r;
  }

  std::string buf;
  char tmp[4096];
  DWORD got = 0;
  while (ReadFile(hReadPipe, tmp, sizeof(tmp), &got, nullptr) && got > 0) {
    if (buf.size() >= kMaxDhrPipeCapture) break;
    size_t take = got;
    if (buf.size() + take > kMaxDhrPipeCapture) take = kMaxDhrPipeCapture - buf.size();
    buf.append(tmp, take);
  }
  CloseHandle(hReadPipe);

  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD ec = 0;
  GetExitCodeProcess(pi.hProcess, &ec);
  CloseHandle(pi.hProcess);
  CloseHandle(pi.hThread);

  r.exitCode = (int)ec;
  r.output = std::move(buf);
  return r;
}

// ---------------------------------------------------------------------------
// Mount / unmount helpers
// ---------------------------------------------------------------------------

struct MountState {
  HANDLE vhdHandle = INVALID_HANDLE_VALUE;
  std::wstring assignedLetter;   // e.g. "D:"
  bool isVhd = false;
  bool isPhysicalDrive = false;
};

static std::wstring find_windows_volume_on_disk(const std::wstring& physPath) {
  // Get volume GUIDs and check each for \Windows\System32\config\SYSTEM.
  wchar_t volName[MAX_PATH]{};
  HANDLE hFind = FindFirstVolumeW(volName, MAX_PATH);
  if (hFind == INVALID_HANDLE_VALUE) return {};
  do {
    // Get the drive letter(s) for this volume.
    wchar_t pathNames[512]{};
    DWORD pathLen = 0;
    if (!GetVolumePathNamesForVolumeNameW(volName, pathNames, _countof(pathNames), &pathLen)) continue;
    std::wstring root(pathNames);
    if (root.empty() || root.back() != L'\\') continue;
    // Quick check: does this volume contain a Windows installation?
    std::wstring marker = root + L"Windows\\System32\\config\\SYSTEM";
    DWORD attr = GetFileAttributesW(marker.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
      FindVolumeClose(hFind);
      // Return just the drive letter part, e.g. "D:"
      if (root.size() >= 2 && root[1] == L':') return root.substr(0, 2);
      return root;
    }
  } while (FindNextVolumeW(hFind, volName, MAX_PATH));
  FindVolumeClose(hFind);
  return {};
}

// Assign a temporary drive letter to a volume that has none.
static std::wstring assign_temp_letter(const std::wstring& volumeGuid) {
  for (wchar_t letter = L'Z'; letter >= L'D'; --letter) {
    std::wstring root = std::wstring(1, letter) + L":\\";
    if (GetDriveTypeW(root.c_str()) == DRIVE_NO_ROOT_DIR) {
      std::wstring target = root;
      if (SetVolumeMountPointW(target.c_str(), volumeGuid.c_str())) {
        return std::wstring(1, letter) + L":";
      }
    }
  }
  return {};
}

static bool mount_vhd(const std::wstring& vhdPath, MountState& ms) {
  VIRTUAL_STORAGE_TYPE vst{};
  std::wstring ext = vhdPath.substr(vhdPath.rfind(L'.') + 1);
  for (auto& c : ext) c = (wchar_t)std::tolower((unsigned char)c);
  if (ext == L"vhd") {
    vst.DeviceId = VIRTUAL_STORAGE_TYPE_DEVICE_VHD;
  } else {
    vst.DeviceId = VIRTUAL_STORAGE_TYPE_DEVICE_VHDX;
  }
  vst.VendorId = VIRTUAL_STORAGE_TYPE_VENDOR_MICROSOFT;

  OPEN_VIRTUAL_DISK_PARAMETERS openParams{};
  openParams.Version = OPEN_VIRTUAL_DISK_VERSION_2;

  DWORD rc = OpenVirtualDisk(&vst, vhdPath.c_str(),
                             VIRTUAL_DISK_ACCESS_NONE,
                             OPEN_VIRTUAL_DISK_FLAG_NONE,
                             &openParams, &ms.vhdHandle);
  if (rc != ERROR_SUCCESS) {
    Log::Error("dhr", "OpenVirtualDisk failed: " + std::to_string(rc));
    return false;
  }

  ATTACH_VIRTUAL_DISK_PARAMETERS attachParams{};
  attachParams.Version = ATTACH_VIRTUAL_DISK_VERSION_1;
  rc = AttachVirtualDisk(ms.vhdHandle, nullptr,
                         ATTACH_VIRTUAL_DISK_FLAG_READ_ONLY | ATTACH_VIRTUAL_DISK_FLAG_NO_DRIVE_LETTER,
                         0, &attachParams, nullptr);
  if (rc != ERROR_SUCCESS) {
    Log::Error("dhr", "AttachVirtualDisk failed: " + std::to_string(rc));
    CloseHandle(ms.vhdHandle);
    ms.vhdHandle = INVALID_HANDLE_VALUE;
    return false;
  }

  // Give Windows a moment to surface the volumes.
  Sleep(1500);

  // Find the Windows volume on the newly attached disk and assign a drive letter.
  wchar_t physPathBuf[MAX_PATH]{};
  DWORD physLen = MAX_PATH;
  rc = GetVirtualDiskPhysicalPath(ms.vhdHandle, &physLen, physPathBuf);
  if (rc != ERROR_SUCCESS) {
    Log::Warn("dhr", "GetVirtualDiskPhysicalPath failed; scanning all volumes.");
  }

  // Enumerate volumes to find one with \Windows\System32\config\SYSTEM.
  wchar_t volName[MAX_PATH]{};
  HANDLE hFind = FindFirstVolumeW(volName, MAX_PATH);
  if (hFind == INVALID_HANDLE_VALUE) return false;
  do {
    // Check path names; volumes with no mount point are candidates from the attached VHD.
    wchar_t pathNames[512]{};
    DWORD pathLen = 0;
    GetVolumePathNamesForVolumeNameW(volName, pathNames, _countof(pathNames), &pathLen);
    std::wstring existingPath(pathNames);

    // Try to mount it temporarily to check for Windows.
    std::wstring volGuid(volName);
    std::wstring testLetter;
    bool needsUnmount = false;

    if (existingPath.empty()) {
      testLetter = assign_temp_letter(volGuid);
      if (testLetter.empty()) continue;
      needsUnmount = true;
    } else {
      if (existingPath.size() >= 2 && existingPath[1] == L':')
        testLetter = existingPath.substr(0, 2);
      else
        continue;
    }

    std::wstring marker = testLetter + L"\\Windows\\System32\\config\\SYSTEM";
    DWORD attr = GetFileAttributesW(marker.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
      ms.assignedLetter = testLetter;
      ms.isVhd = true;
      FindVolumeClose(hFind);
      Log::Info("dhr", "Mounted VHD volume at " + narrow(ms.assignedLetter));
      return true;
    }

    if (needsUnmount) {
      std::wstring mp = testLetter + L"\\";
      DeleteVolumeMountPointW(mp.c_str());
    }
  } while (FindNextVolumeW(hFind, volName, MAX_PATH));
  FindVolumeClose(hFind);

  Log::Error("dhr", "Could not find a Windows volume on the attached VHD.");
  return false;
}

static void unmount_vhd(MountState& ms) {
  if (!ms.assignedLetter.empty()) {
    std::wstring mp = ms.assignedLetter + L"\\";
    DeleteVolumeMountPointW(mp.c_str());
    ms.assignedLetter.clear();
  }
  if (ms.vhdHandle != INVALID_HANDLE_VALUE) {
    DetachVirtualDisk(ms.vhdHandle, DETACH_VIRTUAL_DISK_FLAG_NONE, 0);
    CloseHandle(ms.vhdHandle);
    ms.vhdHandle = INVALID_HANDLE_VALUE;
  }
}

// ---------------------------------------------------------------------------
// Detect target storage hardware PnP IDs
// ---------------------------------------------------------------------------

// SCSIAdapter and HDC device setup class GUIDs cover storage controllers.
static const GUID kSCSIAdapterClass = { 0x4D36E97B, 0xE325, 0x11CE, {0xBF,0xC1,0x08,0x00,0x2B,0xE1,0x03,0x18} };
static const GUID kHDCClass         = { 0x4D36E96A, 0xE325, 0x11CE, {0xBF,0xC1,0x08,0x00,0x2B,0xE1,0x03,0x18} };

static std::vector<std::string> detect_storage_hw_ids() {
  std::vector<std::string> ids;
  auto enumerate_class = [&](const GUID& classGuid) {
    HDEVINFO devInfo = SetupDiGetClassDevsW(&classGuid, nullptr, nullptr,
                                            DIGCF_PRESENT | DIGCF_ALLCLASSES);
    if (devInfo == INVALID_HANDLE_VALUE) {
      devInfo = SetupDiGetClassDevsW(&classGuid, nullptr, nullptr, DIGCF_PRESENT);
    }
    if (devInfo == INVALID_HANDLE_VALUE) return;

    SP_DEVINFO_DATA did{};
    did.cbSize = sizeof(did);
    for (DWORD i = 0; SetupDiEnumDeviceInfo(devInfo, i, &did); ++i) {
      wchar_t buf[1024]{};
      if (SetupDiGetDeviceRegistryPropertyW(devInfo, &did, SPDRP_HARDWAREID,
                                            nullptr, (BYTE*)buf, sizeof(buf), nullptr)) {
        // MULTI_SZ: take all strings.
        const wchar_t* p = buf;
        while (*p) {
          ids.push_back(lower(narrow(std::wstring(p))));
          p += wcslen(p) + 1;
        }
      }
    }
    SetupDiDestroyDeviceInfoList(devInfo);
  };
  enumerate_class(kSCSIAdapterClass);
  enumerate_class(kHDCClass);
  return ids;
}

// ---------------------------------------------------------------------------
// Find matching driver INFs in provided folders
// ---------------------------------------------------------------------------

static bool inf_matches_hw_ids(const fs::path& infPath, const std::vector<std::string>& hwIds) {
  std::ifstream f(infPath);
  if (!f) return false;
  bool inModels = false;
  std::string line;
  while (std::getline(f, line)) {
    // Strip trailing whitespace.
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' '))
      line.pop_back();
    if (line.empty()) continue;

    // Section headers.
    if (line.front() == '[') {
      std::string sec = lower(line);
      inModels = (sec.find("[models") != std::string::npos ||
                  sec.find(".ntamd64") != std::string::npos ||
                  sec.find(".ntarm64") != std::string::npos ||
                  sec.find(".ntx86") != std::string::npos);
      continue;
    }
    if (!inModels) continue;

    // Lines in [Models] look like:  Description = install-section, hwid1, hwid2
    std::string ll = lower(line);
    for (const auto& hwId : hwIds) {
      if (ll.find(hwId) != std::string::npos) return true;
    }
  }
  return false;
}

static std::vector<fs::path> find_matching_drivers(const std::vector<std::wstring>& driverFolders,
                                                   const std::vector<std::string>& hwIds) {
  std::vector<fs::path> matched;
  for (const auto& folder : driverFolders) {
    std::error_code ec;
    for (auto& entry : fs::recursive_directory_iterator(folder, fs::directory_options::skip_permission_denied, ec)) {
      if (!entry.is_regular_file()) continue;
      auto ext = entry.path().extension().wstring();
      for (auto& c : ext) c = (wchar_t)std::tolower((unsigned char)c);
      if (ext != L".inf") continue;
      if (inf_matches_hw_ids(entry.path(), hwIds)) {
        matched.push_back(entry.path());
        Log::Info("dhr", "Matched driver: " + entry.path().string());
      }
    }
  }
  return matched;
}

// ---------------------------------------------------------------------------
// Driver injection via DISM
// ---------------------------------------------------------------------------

static int inject_with_dism(const std::wstring& imagePath,
                            const std::vector<fs::path>& infPaths,
                            const std::vector<std::wstring>& driverFolders,
                            bool forceUnsigned) {
  int injected = 0;
  std::wstring forceFlag = forceUnsigned ? L" /ForceUnsigned" : L"";

  if (!infPaths.empty()) {
    // Inject each matched INF individually.
    for (const auto& inf : infPaths) {
      std::wstring cmd = L"dism.exe /Image:" + imagePath +
                         L" /Add-Driver /Driver:\"" + inf.wstring() + L"\"" +
                         forceFlag;
      Log::Info("dhr", "Running: " + narrow(cmd));
      auto r = run_process(cmd);
      if (r.exitCode == 0) {
        ++injected;
        Log::Info("dhr", "Injected: " + inf.string());
      } else {
        Log::Warn("dhr", "DISM returned " + std::to_string(r.exitCode) + " for " + inf.string() +
                  ": " + r.output);
      }
    }
  }

  // Fallback: if no individual INFs matched (or none were found), try /Recurse
  // on each driver folder to let DISM discover applicable drivers.
  if (injected == 0 && !driverFolders.empty()) {
    Log::Info("dhr", "No targeted matches; falling back to DISM /Recurse on driver folders.");
    for (const auto& folder : driverFolders) {
      std::wstring cmd = L"dism.exe /Image:" + imagePath +
                         L" /Add-Driver /Driver:\"" + folder + L"\" /Recurse" +
                         forceFlag;
      Log::Info("dhr", "Running: " + narrow(cmd));
      auto r = run_process(cmd);
      if (r.exitCode == 0) {
        ++injected;
        Log::Info("dhr", "Recursive inject succeeded for " + narrow(folder));
      } else {
        Log::Warn("dhr", "DISM /Recurse returned " + std::to_string(r.exitCode) +
                  " for " + narrow(folder) + ": " + r.output);
      }
    }
  }
  return injected;
}

// ---------------------------------------------------------------------------
// Resolve default driver paths
// ---------------------------------------------------------------------------

static bool is_safe_driver_path(const std::wstring& p) {
  if (p.find(L"..") != std::wstring::npos) return false;
  if (p.find(L'"') != std::wstring::npos) return false;
  if (p.find(L';') != std::wstring::npos) return false;
  if (p.find(L'|') != std::wstring::npos) return false;
  if (p.find(L'&') != std::wstring::npos) return false;
  // Allow % for env vars (e.g. %SystemRoot%\System32\drivers)
  return p.size() <= 260;
}

static std::vector<std::wstring> resolve_driver_paths(const std::vector<std::wstring>& userPaths) {
  if (!userPaths.empty()) {
    std::vector<std::wstring> out;
    for (const auto& p : userPaths) {
      if (is_safe_driver_path(p)) out.push_back(p);
      else Log::Warn("dhr", "Rejected unsafe driver path (contains .., \", ;, |, &, or too long): " + narrow(p));
    }
    if (!out.empty()) return out;
  }

  // Default: look for a "drivers" folder next to the running executable.
  wchar_t modPath[MAX_PATH]{};
  if (!GetModuleFileNameW(nullptr, modPath, MAX_PATH)) return {};
  fs::path exeDir = fs::path(modPath).parent_path();
  fs::path bundled = exeDir / L"drivers";
  if (fs::is_directory(bundled)) {
    Log::Info("dhr", "Using bundled driver folder: " + bundled.string());
    return { bundled.wstring() };
  }
  Log::Warn("dhr", "No --driver-path and no bundled drivers/ folder found next to " + exeDir.string());
  return {};
}

} // anonymous namespace

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

DhrResult PerformDhr(const std::wstring& outPath,
                     const std::string& format,
                     const std::vector<std::wstring>& driverPaths,
                     bool forceUnsigned) {
  DhrResult result;
  Log::Info("dhr", "DHR starting for " + narrow(outPath) + " (format=" + format + ")");

  // 1. Resolve driver folders.
  auto folders = resolve_driver_paths(driverPaths);
  if (folders.empty()) {
    result.message = "No driver folders available. Use --driver-path or install bundled drivers.";
    Log::Warn("dhr", result.message);
    return result;
  }

  // 2. Mount the restored volume.
  MountState ms;
  bool mounted = false;
  if (is_vhd_format(format)) {
    mounted = mount_vhd(outPath, ms);
  } else if (is_physical_drive(outPath)) {
    // Raw-to-disk: volume is already on disk; find the Windows partition.
    ms.isPhysicalDrive = true;
    ms.assignedLetter = find_windows_volume_on_disk(outPath);
    mounted = !ms.assignedLetter.empty();
    if (!mounted) Log::Error("dhr", "Could not find Windows volume on " + narrow(outPath));
  } else {
    result.message = "DHR is only supported for VHD/VHDX output or raw-to-disk (\\\\.\\.PhysicalDriveN).";
    Log::Warn("dhr", result.message);
    return result;
  }

  if (!mounted) {
    result.message = "Could not mount restored volume for driver injection.";
    Log::Warn("dhr", result.message);
    return result;
  }

  // 3. Detect storage hardware on the target machine.
  Log::Info("dhr", "Detecting target storage hardware...");
  auto hwIds = detect_storage_hw_ids();
  Log::Info("dhr", "Found " + std::to_string(hwIds.size()) + " storage hardware ID(s).");
  for (const auto& id : hwIds) Log::Debug("dhr", "  hwid: " + id);

  // 4. Find matching drivers.
  auto matchedInfs = find_matching_drivers(folders, hwIds);
  Log::Info("dhr", std::to_string(matchedInfs.size()) + " driver INF(s) matched target hardware.");

  // 5. Inject drivers via DISM.
  std::wstring imagePath = ms.assignedLetter + L"\\";
  int injected = inject_with_dism(imagePath, matchedInfs, folders, forceUnsigned);

  // 6. Unmount.
  if (ms.isVhd) {
    unmount_vhd(ms);
    Log::Info("dhr", "VHD unmounted.");
  }

  result.driversInjected = injected;
  if (injected > 0) {
    result.status = DhrStatus::Ok;
    result.ok = true;
    result.message = std::to_string(injected) + " driver(s) injected successfully.";
    Log::Info("dhr", result.message);
  } else {
    // Audit W11.3: do NOT silently report this as ok. The caller (W5.2
    // dhr_zero_drivers_is_fatal) decides whether to fail the restore based
    // on operator opt-out (--allow-no-drivers), but the engine result must
    // tell the truth: zero drivers landed, so this restore is *probably*
    // unbootable on dissimilar hardware. Logging at WARN, not INFO.
    result.status = DhrStatus::NoDriversInjected;
    result.ok = false;
    result.message = "DHR injected 0 drivers. Either the target hardware "
                     "already has compatible in-box drivers, or none of the "
                     "INFs in the driver folder(s) match the target. Boot "
                     "on dissimilar hardware will likely fail with "
                     "INACCESSIBLE_BOOT_DEVICE; pass --allow-no-drivers to "
                     "explicitly accept this risk.";
    Log::Warn("dhr", result.message);
  }
  return result;
}
