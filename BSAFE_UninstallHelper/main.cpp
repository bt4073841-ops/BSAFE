// Helper for BSAFE installer "Remove" flow: uninstall the existing product after the
// new installer UI exits (avoids MSI global mutex / "another installation" deadlock).
//
// --launch-deferred [optional product code in quotes]
//   Called from MSI immediate custom action. Must return quickly: msiexec waits for CA.
//   Resolves product code, runs cleanup, copies this EXE to %TEMP%, spawns the copy with
//   --internal-deferred, then exits. The MSI-extracted CA binary can be deleted safely;
//   the copy in %TEMP% keeps running.
//
// --internal-deferred <parentPid> "<ProductCode>"
//   Waits for parent msiexec to exit, then removes the product via MsiConfigureProductW
//   (retries on 1618). Falls back to CreateProcess msiexec /x if needed.
//
#include <windows.h>
#include <msi.h>
#include <tlhelp32.h>
#include <string>
#include <vector>
#include <stdlib.h>
#pragma comment(lib, "msi.lib")

static const wchar_t kRegKey[] = L"SOFTWARE\\BSAFE\\Installer";
static const wchar_t kRegValue[] = L"ProductCode";
static const wchar_t kUpgradeCode[] = L"{5888B865-6A70-4532-9398-10C6BE5AB430}";

static const wchar_t kDeferCopyName[] = L"BSAFE_UninstallDefer.exe";

static bool GetProductCodeFromRegistry(std::wstring& out) {
  HKEY hk = nullptr;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kRegKey, 0, KEY_READ | KEY_WOW64_64KEY, &hk) != ERROR_SUCCESS)
    return false;
  wchar_t buf[64] = {};
  DWORD type = 0, size = sizeof(buf);
  bool ok = (RegQueryValueExW(hk, kRegValue, nullptr, &type, (LPBYTE)buf, &size) == ERROR_SUCCESS && type == REG_SZ);
  RegCloseKey(hk);
  if (ok && buf[0]) out = buf;
  return ok && !out.empty();
}

static bool FindProductByUpgradeCode(std::wstring& out) {
  wchar_t productCode[40] = {};
  for (DWORD i = 0;; i++) {
    if (MsiEnumRelatedProductsW(kUpgradeCode, 0, i, productCode) != ERROR_SUCCESS)
      break;
    out = productCode;
    return true;
  }
  return false;
}

// Prefer enumeration: authoritative for what Windows Installer has registered.
static bool ResolveProductCodeForUninstall(const std::wstring& fromMsiProperty, std::wstring& out) {
  std::wstring byUpgrade;
  const bool haveEnum = FindProductByUpgradeCode(byUpgrade);

  if (!fromMsiProperty.empty()) {
    if (haveEnum && _wcsicmp(fromMsiProperty.c_str(), byUpgrade.c_str()) == 0) {
      out = byUpgrade;
      return true;
    }
    if (haveEnum) {
      // Registry/property disagrees with MSI product list; trust enumeration.
      out = byUpgrade;
      return true;
    }
    out = fromMsiProperty;
    return true;
  }

  if (haveEnum) {
    out = byUpgrade;
    return true;
  }

  return GetProductCodeFromRegistry(out);
}

static void RunCleanupHidden() {
  wchar_t installDir[MAX_PATH] = {};
  GetEnvironmentVariableW(L"BSAFE_INSTALL_DIR", installDir, MAX_PATH);
  if (installDir[0] == L'\0') {
    wchar_t progFiles[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"ProgramFiles", progFiles, MAX_PATH) > 0) {
      wsprintfW(installDir, L"%s\\BSAFE", progFiles);
    }
  }
  if (installDir[0] == L'\0') return;
  std::wstring exe = installDir;
  if (exe.back() != L'\\') exe += L'\\';
  exe += L"BSAFE.exe";
  if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) return;
  std::wstring cmd = L"\"" + exe + L"\" uninstall-cleanup";
  std::vector<wchar_t> buf(cmd.begin(), cmd.end());
  buf.push_back(L'\0');
  STARTUPINFOW si = { sizeof(si) };
  si.dwFlags = STARTF_USESHOWWINDOW;
  si.wShowWindow = SW_HIDE;
  PROCESS_INFORMATION pi = {};
  if (CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
    WaitForSingleObject(pi.hProcess, 10000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
  }
}

static bool LaunchUninstallViaMsiexec(const wchar_t* productCode) {
  wchar_t sysDir[MAX_PATH] = {};
  GetSystemDirectoryW(sysDir, MAX_PATH);
  std::wstring msiexec = sysDir;
  msiexec += L"\\msiexec.exe";
  std::wstring cmd = L"\"" + msiexec + L"\" /x " + std::wstring(productCode) + L" /qn";
  std::vector<wchar_t> buf(cmd.begin(), cmd.end());
  buf.push_back(L'\0');
  STARTUPINFOW si = { sizeof(si) };
  si.dwFlags = STARTF_USESHOWWINDOW;
  si.wShowWindow = SW_HIDE;
  PROCESS_INFORMATION pi = {};
  if (!CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
    return false;
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return true;
}

static DWORD GetParentProcessId() {
  DWORD self = GetCurrentProcessId();
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE) return 0;
  PROCESSENTRY32W pe = { sizeof(pe) };
  if (!Process32FirstW(snap, &pe)) { CloseHandle(snap); return 0; }
  do {
    if (pe.th32ProcessID == self) {
      DWORD parent = pe.th32ParentProcessID;
      CloseHandle(snap);
      return parent;
    }
  } while (Process32NextW(snap, &pe));
  CloseHandle(snap);
  return 0;
}

static UINT UninstallProductConfigure(const wchar_t* productCode) {
  MsiSetInternalUI(INSTALLUILEVEL_NONE, nullptr);
  return MsiConfigureProductW(productCode, INSTALLLEVEL_DEFAULT, INSTALLSTATE_ABSENT);
}

static bool LaunchDeferredCopyAndSpawn(DWORD parentPid, const std::wstring& productCode) {
  wchar_t src[MAX_PATH] = {};
  if (GetModuleFileNameW(nullptr, src, MAX_PATH) == 0 || src[0] == L'\0')
    return false;

  wchar_t tempDir[MAX_PATH] = {};
  if (GetTempPathW(MAX_PATH, tempDir) == 0)
    return false;

  std::wstring dest = std::wstring(tempDir) + kDeferCopyName;
  if (!CopyFileW(src, dest.c_str(), FALSE))
    return false;

  // Command line: "dest" --internal-deferred <pid> "{product-code}"
  std::wstring cmdLine = L"\"";
  cmdLine += dest;
  cmdLine += L"\" --internal-deferred ";
  cmdLine += std::to_wstring(parentPid);
  cmdLine += L" \"";
  cmdLine += productCode;
  cmdLine += L"\"";

  std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end());
  cmdBuf.push_back(L'\0');

  STARTUPINFOW si = { sizeof(si) };
  si.dwFlags = STARTF_USESHOWWINDOW;
  si.wShowWindow = SW_HIDE;
  PROCESS_INFORMATION pi = {};
  if (!CreateProcessW(dest.c_str(), cmdBuf.data(), nullptr, nullptr, FALSE,
          CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
    DeleteFileW(dest.c_str());
    return false;
  }
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return true;
}

static void RunInternalDeferred(DWORD parentPid, const std::wstring& productCode) {
  constexpr DWORD kParentWaitMs = 120000;
  constexpr DWORD kMutexSettleMs = 4000;

  if (parentPid != 0) {
    HANDLE hParent = OpenProcess(SYNCHRONIZE, FALSE, parentPid);
    if (hParent) {
      WaitForSingleObject(hParent, kParentWaitMs);
      CloseHandle(hParent);
    } else {
      Sleep(15000);
    }
  } else {
    Sleep(15000);
  }

  Sleep(kMutexSettleMs);

  // Retry removal while another install holds the global mutex (1618).
  for (int attempt = 0; attempt < 8; attempt++) {
    UINT r = UninstallProductConfigure(productCode.c_str());
    if (r == ERROR_SUCCESS || r == ERROR_SUCCESS_REBOOT_REQUIRED)
      return;
    if (r == ERROR_INSTALL_ALREADY_RUNNING || r == ERROR_INSTALL_SERVICE_SAFEBOOT) {
      Sleep(4000);
      continue;
    }
    break;
  }

  for (int attempt = 0; attempt < 3; attempt++) {
    if (LaunchUninstallViaMsiexec(productCode.c_str()))
      return;
    Sleep(3000);
  }
}

static std::wstring TrimQuotes(std::wstring s) {
  while (!s.empty() && (s.front() == L'"' || s.front() == L' '))
    s.erase(s.begin());
  while (!s.empty() && (s.back() == L'"' || s.back() == L' '))
    s.pop_back();
  return s;
}

int wmain(int argc, wchar_t** argv) {
  bool launchDeferred = false;
  bool internalDeferred = false;
  std::wstring msiPropertyProductCode;
  DWORD internalParentPid = 0;
  std::wstring internalProductCode;

  for (int i = 1; i < argc; i++) {
    if (wcscmp(argv[i], L"--launch-deferred") == 0) {
      launchDeferred = true;
      if (i + 1 < argc) {
        std::wstring next = argv[i + 1];
        if (!next.empty() && next[0] == L'{') {
          msiPropertyProductCode = TrimQuotes(next);
          ++i;
        }
      }
      break;
    }
    if (wcscmp(argv[i], L"--internal-deferred") == 0 && i + 2 < argc) {
      internalDeferred = true;
      internalParentPid = (DWORD)_wtoi(argv[i + 1]);
      internalProductCode = TrimQuotes(argv[i + 2]);
      i += 2;
      break;
    }
    // Legacy entry used by older packages / manual testing
    if (wcscmp(argv[i], L"--deferred") == 0) {
      internalDeferred = true;
      if (i + 1 < argc)
        internalParentPid = (DWORD)_wtoi(argv[i + 1]);
      ++i;
      break;
    }
  }

  if (internalDeferred) {
    if (internalProductCode.empty()) {
      if (!ResolveProductCodeForUninstall(L"", internalProductCode))
        return 1;
      RunCleanupHidden();
    }
    if (internalProductCode.empty())
      return 1;
    RunInternalDeferred(internalParentPid, internalProductCode);
    return 0;
  }

  if (launchDeferred) {
    std::wstring productCode;
    if (!ResolveProductCodeForUninstall(msiPropertyProductCode, productCode))
      return 1;
    RunCleanupHidden();
    DWORD parentPid = GetParentProcessId();
    if (!LaunchDeferredCopyAndSpawn(parentPid, productCode))
      return 3;
    return 0;
  }

  // Direct run (no args): uninstall now
  std::wstring productCode;
  if (!ResolveProductCodeForUninstall(L"", productCode))
    return 1;
  RunCleanupHidden();
  UINT r = UninstallProductConfigure(productCode.c_str());
  if (r != ERROR_SUCCESS && r != ERROR_SUCCESS_REBOOT_REQUIRED) {
    if (!LaunchUninstallViaMsiexec(productCode.c_str()))
      return 2;
  }
  return 0;
}
