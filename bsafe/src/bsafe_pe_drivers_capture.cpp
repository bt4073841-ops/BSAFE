#include "bsafe_pe_drivers_capture.h"
#include "bsafe_format.h"
#include "bsafe_log.h"
#include "bsafe_common.h"

#include <initguid.h>
#include <devguid.h>
#include <devpkey.h>
#include <setupapi.h>

#include <fstream>
#include <set>
#include <string>

#include <system_error>

#pragma comment(lib, "setupapi.lib")

namespace {

// Driver-store style INF names only (passed to pnputil /export-driver).
static bool is_safe_published_inf_name(const std::wstring& s) {
  if (s.size() < 5 || s.size() > 240)
    return false;
  if (s.compare(s.size() - 4, 4, L".inf") != 0)
    return false;
  for (size_t i = 0; i + 4 < s.size(); ++i) {
    const wchar_t c = s[i];
    if ((c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9') || c == L'_' || c == L'-' || c == L'.')
      continue;
    return false;
  }
  return true;
}

static bool export_dir_lexically_under_packages(const fs::path& packagesDir, const fs::path& exportDir) {
  fs::path rel = exportDir.lexically_relative(packagesDir);
  if (rel.empty() || rel == L".")
    return false;
  for (const fs::path& comp : rel) {
    const std::wstring c = comp.wstring();
    if (c == L"." || c == L".." || c == L"/" || c == L"\\")
      return false;
  }
  return true;
}

static const size_t kMaxPnputilCaptureBytes = 256 * 1024;

static const GUID* const kPeDriverClassGuids[] = {
  &GUID_DEVCLASS_NET,
  &GUID_DEVCLASS_SCSIADAPTER,
  &GUID_DEVCLASS_HDC,
  &GUID_DEVCLASS_DISKDRIVE,
  &GUID_DEVCLASS_USB,
  &GUID_DEVCLASS_SYSTEM,
  &GUID_DEVCLASS_COMPUTER,
  &GUID_DEVCLASS_DISPLAY,
  &GUID_DEVCLASS_PROCESSOR,
};

static std::wstring published_inf_basename(const std::wstring& driverInfPath) {
  if (driverInfPath.empty()) return {};
  size_t end = driverInfPath.size();
  while (end > 0 && (driverInfPath[end - 1] == L' ' || driverInfPath[end - 1] == L'\t'))
    --end;
  if (end == 0) return {};
  size_t slash = driverInfPath.find_last_of(L"\\/", end - 1);
  std::wstring base = (slash == std::wstring::npos) ? driverInfPath.substr(0, end)
                                                      : driverInfPath.substr(slash + 1, end - slash - 1);
  for (auto& c : base) {
    if (c >= L'A' && c <= L'Z') c = (wchar_t)(c - L'A' + L'a');
  }
  if (base.size() < 5 || base.compare(base.size() - 4, 4, L".inf") != 0) return {};
  return base;
}

// DriverInfPath is often the FileRepository copy (e.g. nv_disp.inf); pnputil /export-driver needs the
// published store name (e.g. oem12.inf). SetupGetInfPublishedName maps between them.
static std::wstring trim_trailing_ws(std::wstring s) {
  while (!s.empty() && (s.back() == L' ' || s.back() == L'\t'))
    s.pop_back();
  return s;
}

static std::wstring resolve_pnputil_export_inf_name(const std::wstring& driverInfPathRaw) {
  std::wstring driverInfPath = trim_trailing_ws(driverInfPathRaw);
  if (driverInfPath.empty())
    return {};

  // DEVPKEY_Device_DriverInfPath is often just "oem12.inf". SetupGetInfPublishedNameW expects a full path.
  if (driverInfPath.find_first_of(L"\\/") == std::wstring::npos) {
    WCHAR winDir[MAX_PATH]{};
    if (GetWindowsDirectoryW(winDir, MAX_PATH) != 0) {
      fs::path infInSystem = fs::path(winDir) / L"INF" / driverInfPath;
      WCHAR published[MAX_PATH]{};
      std::error_code ec;
      if (fs::is_regular_file(infInSystem, ec) &&
          SetupGetInfPublishedNameW(infInSystem.c_str(), published, MAX_PATH, nullptr)) {
        return published_inf_basename(published);
      }
    }
  }

  WCHAR published[MAX_PATH]{};
  if (SetupGetInfPublishedNameW(driverInfPath.c_str(), published, MAX_PATH, nullptr)) {
    return published_inf_basename(published);
  }
  return published_inf_basename(driverInfPath);
}

// Inbox/built-in drivers (acpi.inf, disk.inf, hal.inf, ...) cannot be exported by
// pnputil /export-driver (exit 87 = ERROR_INVALID_PARAMETER).  Only third-party
// drivers published as oemNN.inf are exportable and relevant for recovery PE.
static bool is_oem_inf(const std::wstring& name) {
  if (name.size() < 8) return false; // "oem0.inf"
  if (name[0] != L'o' || name[1] != L'e' || name[2] != L'm') return false;
  size_t dotPos = name.size() - 4;
  if (name.compare(dotPos, 4, L".inf") != 0) return false;
  if (dotPos <= 3) return false;
  for (size_t i = 3; i < dotPos; ++i) {
    if (name[i] < L'0' || name[i] > L'9') return false;
  }
  return true;
}

static void collect_published_infs(std::set<std::wstring>& out) {
  for (const GUID* cls : kPeDriverClassGuids) {
    HDEVINFO devInfo = SetupDiGetClassDevsW(cls, nullptr, nullptr, DIGCF_PRESENT);
    if (devInfo == INVALID_HANDLE_VALUE) continue;

    SP_DEVINFO_DATA devData{};
    devData.cbSize = sizeof(devData);
    for (DWORD idx = 0; SetupDiEnumDeviceInfo(devInfo, idx, &devData); ++idx) {
      WCHAR buf[1024];
      DEVPROPTYPE propType = 0;
      if (!SetupDiGetDevicePropertyW(devInfo, &devData, &DEVPKEY_Device_DriverInfPath, &propType,
                                     reinterpret_cast<PBYTE>(buf), sizeof(buf), nullptr, 0))
        continue;
      if (propType != DEVPROP_TYPE_STRING)
        continue;
      std::wstring published = resolve_pnputil_export_inf_name(buf);
      if (!published.empty() && is_safe_published_inf_name(published) && is_oem_inf(published))
        out.insert(std::move(published));
    }
    SetupDiDestroyDeviceInfoList(devInfo);
  }
}

static int run_process_capture(const std::wstring& cmdLine, std::string& combinedOut) {
  combinedOut.clear();
  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;
  HANDLE hRead = INVALID_HANDLE_VALUE, hWrite = INVALID_HANDLE_VALUE;
  if (!CreatePipe(&hRead, &hWrite, &sa, 0)) return -1;
  SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdOutput = hWrite;
  si.hStdError = hWrite;
  si.hStdInput = INVALID_HANDLE_VALUE;

  PROCESS_INFORMATION pi{};
  std::wstring cmd = cmdLine;
  BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
  CloseHandle(hWrite);
  if (!ok) {
    CloseHandle(hRead);
    return -1;
  }

  char tmp[4096];
  DWORD got = 0;
  while (ReadFile(hRead, tmp, sizeof(tmp), &got, nullptr) && got > 0) {
    if (combinedOut.size() >= kMaxPnputilCaptureBytes)
      break;
    size_t take = got;
    if (combinedOut.size() + take > kMaxPnputilCaptureBytes)
      take = kMaxPnputilCaptureBytes - combinedOut.size();
    combinedOut.append(tmp, take);
  }
  CloseHandle(hRead);

  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD ec = 1;
  GetExitCodeProcess(pi.hProcess, &ec);
  CloseHandle(pi.hProcess);
  CloseHandle(pi.hThread);
  return (int)ec;
}

static bool resolve_pnputil(std::wstring& outExe) {
  wchar_t sysDir[MAX_PATH]{};
  UINT n = GetSystemDirectoryW(sysDir, MAX_PATH);
  if (n == 0 || n >= MAX_PATH) return false;
  fs::path p = fs::path(sysDir) / L"pnputil.exe";
  if (!fs::is_regular_file(p)) return false;
  outExe = p.wstring();
  return true;
}

static void write_readme(const fs::path& root) {
  try {
    fs::path readme = root / "README.txt";
    std::ofstream f(readme, std::ios::binary);
    if (!f) return;
    f << "WinPE driver packages from this backup. Copy folders under packages\\ into the USB BSAFE-PE-Drivers folder.\r\n"
         "amd64, match your ADK WinPE. See tools/recovery-pe/BSAFE-PE-Drivers-README.txt\r\n";
  } catch (...) {}
}

} // namespace

void CapturePeDriversToRepo(const fs::path& repoRoot) {
  try {
    std::set<std::wstring> published;
    collect_published_infs(published);
    if (published.empty()) {
      // Inbox-driver-only systems (cloud guests, Hyper-V, vanilla VMs) legitimately have
      // no third-party oemNN.inf packages in NIC/storage/USB/HDC classes. WinPE will boot
      // with its own inbox driver set; nothing is missing from the backup. This was
      // historically logged as WARN, which made the operator chase a non-issue (and made
      // the agent's daily report look like a failure for VM workloads). Keep it at INFO.
      Log::Info("backup", "pe-drivers: no third-party (oemNN.inf) NIC/storage/USB packages "
                          "on this system; WinPE recovery will use inbox drivers only");
      return;
    }

    std::wstring pnputilExe;
    if (!resolve_pnputil(pnputilExe)) {
      Log::Warn("backup", "pe-drivers: pnputil.exe not found");
      return;
    }

    fs::path root = RepoPeDriversDir(repoRoot);
    fs::path pkgs = root / "packages";
    std::error_code ec;
    fs::remove_all(pkgs, ec);
    ensure_dir(root);
    ensure_dir(pkgs);

    // pnputil often cannot export directly to a UNC path; stage under %TEMP% then copy into the repo.
    bool stageLocally = IsUncPath(pkgs.wstring());
    fs::path stagingBase;
    if (stageLocally) {
      wchar_t tp[MAX_PATH]{};
      DWORD tn = GetTempPathW(MAX_PATH, tp);
      if (tn == 0 || tn >= MAX_PATH) {
        Log::Warn("backup", "pe-drivers: GetTempPathW failed; trying direct export to repo");
        stageLocally = false;
      } else {
        stagingBase = fs::path(std::wstring(tp)) / (L"bsafe-pe-drivers-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                                                      std::to_wstring(GetTickCount64()));
        fs::remove_all(stagingBase, ec);
        ensure_dir(stagingBase);
        Log::Info("backup", "pe-drivers: staging exports under " + narrow(stagingBase.wstring()) + " (UNC repo)");
      }
    }

    int okCount = 0;
    int failCount = 0;
    for (const std::wstring& infName : published) {
      std::wstring stem = infName;
      if (stem.size() > 4) stem.resize(stem.size() - 4);
      fs::path destDir = pkgs / SanitizeFilenameComponent(stem);
      if (!export_dir_lexically_under_packages(pkgs, destDir)) {
        Log::Warn("backup", "pe-drivers: invalid export path for " + narrow(infName));
        continue;
      }
      const fs::path workDir = stageLocally ? (stagingBase / SanitizeFilenameComponent(stem)) : destDir;
      if (stageLocally) fs::remove_all(workDir, ec);
      std::wstring cmd = L"\"" + pnputilExe + L"\" /export-driver " + infName + L" \"" + workDir.wstring() + L"\"";
      std::string out;
      int rc = run_process_capture(cmd, out);
      if (rc == 0) {
        if (stageLocally) {
          std::error_code copyEc;
          fs::remove_all(destDir, copyEc);
          ensure_parent_dir(destDir);
          fs::copy(workDir, destDir, fs::copy_options::recursive | fs::copy_options::overwrite_existing, copyEc);
          fs::remove_all(workDir, ec);
          if (copyEc) {
            ++failCount;
            Log::Warn("backup", "pe-drivers: copy to repo failed for " + narrow(infName) + ": " + copyEc.message());
            fs::remove_all(destDir, ec);
            continue;
          }
        }
        ++okCount;
        Log::Info("backup", "pe-drivers: exported " + narrow(infName));
      } else {
        ++failCount;
        Log::Warn("backup", "pe-drivers: pnputil exit " + std::to_string(rc) + " " + narrow(infName));
        if (!out.empty()) Log::Debug("backup", out);
        fs::remove_all(destDir, ec);
        if (stageLocally) fs::remove_all(workDir, ec);
      }
    }

    if (stageLocally && !stagingBase.empty()) fs::remove_all(stagingBase, ec);

    write_readme(root);
    Log::Info("backup", "pe-drivers: " + std::to_string(okCount) + " ok, " + std::to_string(failCount) + " failed -> " +
                        narrow(root.wstring()));
  } catch (const std::exception& ex) {
    Log::Warn("backup", std::string("pe-drivers: ") + ex.what());
  }
}
