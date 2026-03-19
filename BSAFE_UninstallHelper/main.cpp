// Minimal helper run from BSAFE installer Remove flow. Finds installed BSAFE ProductCode
// (registry or MsiEnumRelatedProducts) and launches msiexec /x {code} /qn.
//
// --launch-deferred  (called from MSI custom action)
//   Resolves the product code, runs credential cleanup, then spawns a hidden
//   cmd.exe that waits for the installer (msiexec) process to exit before
//   invoking msiexec /x. The helper itself exits immediately so the MSI
//   custom action returns quickly and EndDialog=Exit can close the installer.
//
//   Previous versions re-spawned from the MSI-extracted temp path. That was
//   fragile because MSI deletes the temp file after the CA process exits and
//   the deferred child could race with the deletion. The cmd.exe approach
//   avoids this entirely: cmd.exe is a permanent system binary.
//
// --deferred [pid]   (legacy / direct invocation)
//   Waits for the given PID to exit, then resolves the product code, runs
//   cleanup, and launches msiexec /x.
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

static bool LaunchUninstall(const wchar_t* productCode) {
  std::wstring cmd = L"msiexec.exe /x ";
  cmd += productCode;
  cmd += L" /qn";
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

// Spawn a hidden cmd.exe that polls until the installer process exits, then
// runs msiexec /x with a retry if the MSI mutex has not yet been released.
static bool LaunchDeferredViaCmdExe(DWORD waitPid, const std::wstring& productCode) {
  wchar_t sysDir[MAX_PATH] = {};
  GetSystemDirectoryW(sysDir, MAX_PATH);
  std::wstring cmdExe = sysDir;
  cmdExe += L"\\cmd.exe";

  // Build a batch script that:
  //  1. Polls with tasklist until the msiexec PID is gone (up to ~60s)
  //  2. Runs msiexec /x ... /qn
  //  3. On failure (e.g. mutex still held) waits 10s more and retries once
  //  4. Deletes itself
  std::wstring pid = std::to_wstring(waitPid);
  std::wstring script;
  script += L"@echo off\r\nset /a c=0\r\n:w\r\n";
  script += L"tasklist /fi \"PID eq " + pid + L"\" /nh 2>nul | findstr /r /c:\"[0-9]\" >nul || goto u\r\n";
  script += L"set /a c+=1\r\nif %c% geq 60 goto u\r\n";
  script += L"ping -n 2 127.0.0.1 >nul\r\ngoto w\r\n";
  script += L":u\r\n";
  script += L"msiexec.exe /x " + productCode + L" /qn\r\n";
  script += L"if errorlevel 1 (ping -n 11 127.0.0.1 >nul & msiexec.exe /x " + productCode + L" /qn)\r\n";
  script += L"del \"%~f0\"\r\n";

  // Write a small batch file to %TEMP% so the logic is not limited by
  // cmd.exe /c single-line quoting rules.
  wchar_t tempDir[MAX_PATH] = {};
  GetTempPathW(MAX_PATH, tempDir);
  std::wstring batPath = tempDir;
  batPath += L"bsafe_deferred_uninstall.cmd";

  HANDLE hFile = CreateFileW(batPath.c_str(), GENERIC_WRITE, 0, nullptr,
      CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (hFile == INVALID_HANDLE_VALUE) return false;
  // Write as narrow (ASCII) - cmd.exe handles it fine
  std::string narrow;
  for (auto wc : script) narrow += (char)wc;
  DWORD written = 0;
  WriteFile(hFile, narrow.data(), (DWORD)narrow.size(), &written, nullptr);
  CloseHandle(hFile);

  std::wstring cmdLine = L"\"" + cmdExe + L"\" /c \"" + batPath + L"\"";
  std::vector<wchar_t> buf(cmdLine.begin(), cmdLine.end());
  buf.push_back(L'\0');
  STARTUPINFOW si = { sizeof(si) };
  si.dwFlags = STARTF_USESHOWWINDOW;
  si.wShowWindow = SW_HIDE;
  PROCESS_INFORMATION pi = {};
  if (!CreateProcessW(cmdExe.c_str(), buf.data(), nullptr, nullptr, FALSE,
      CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
    DeleteFileW(batPath.c_str());
    return false;
  }
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return true;
}

int wmain(int argc, wchar_t** argv) {
  bool launchDeferred = false;
  bool deferred = false;
  DWORD deferredWaitPid = 0;
  for (int i = 1; i < argc; i++) {
    if (wcscmp(argv[i], L"--launch-deferred") == 0) {
      launchDeferred = true;
      break;
    }
    if (wcscmp(argv[i], L"--deferred") == 0) {
      deferred = true;
      if (i + 1 < argc) {
        deferredWaitPid = (DWORD)_wtoi(argv[i + 1]);
        if (deferredWaitPid != 0) ++i;
      }
      break;
    }
  }

  if (launchDeferred) {
    std::wstring productCode;
    if (!GetProductCodeFromRegistry(productCode) && !FindProductByUpgradeCode(productCode))
      return 1;
    RunCleanupHidden();
    DWORD parentPid = GetParentProcessId();
    if (parentPid == 0 || !LaunchDeferredViaCmdExe(parentPid, productCode))
      return 3;
    return 0;
  }

  if (deferred) {
    DWORD waitPid = (deferredWaitPid != 0) ? deferredWaitPid : GetParentProcessId();
    if (waitPid != 0) {
      HANDLE hParent = OpenProcess(SYNCHRONIZE, FALSE, waitPid);
      if (hParent && hParent != INVALID_HANDLE_VALUE) {
        WaitForSingleObject(hParent, 60000);
        CloseHandle(hParent);
      } else {
        Sleep(5000);
      }
    }
    Sleep(2000);
  }

  std::wstring productCode;
  if (!GetProductCodeFromRegistry(productCode) && !FindProductByUpgradeCode(productCode))
    return 1;
  RunCleanupHidden();
  if (!LaunchUninstall(productCode.c_str()))
    return 2;
  return 0;
}
