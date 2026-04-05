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

  WCHAR published[MAX_PATH]{};
  if (SetupGetInfPublishedNameW(driverInfPath.c_str(), published, MAX_PATH, nullptr)) {
    return published_inf_basename(published);
  }
  return published_inf_basename(driverInfPath);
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
      if (!published.empty() && is_safe_published_inf_name(published))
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
      Log::Warn("backup", "pe-drivers: no packages from PnP list");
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
      std::wstring cmd = L"\"" + pnputilExe + L"\" /export-driver " + infName + L" \"" + destDir.wstring() + L"\"";
      std::string out;
      int rc = run_process_capture(cmd, out);
      if (rc == 0) {
        ++okCount;
        Log::Info("backup", "pe-drivers: exported " + narrow(infName));
      } else {
        ++failCount;
        Log::Warn("backup", "pe-drivers: pnputil exit " + std::to_string(rc) + " " + narrow(infName));
        if (!out.empty()) Log::Debug("backup", out);
        fs::remove_all(destDir, ec);
      }
    }

    write_readme(root);
    Log::Info("backup", "pe-drivers: " + std::to_string(okCount) + " ok, " + std::to_string(failCount) + " failed -> " +
                        narrow(root.wstring()));
  } catch (const std::exception& ex) {
    Log::Warn("backup", std::string("pe-drivers: ") + ex.what());
  }
}
