// Minimal helper run from BSAFE installer Remove flow. Finds installed BSAFE ProductCode
// (registry or MsiEnumRelatedProducts) and launches msiexec /x {code} /qn.
// --launch-deferred: spawn self with --deferred <parent_pid> (no window, detached), then exit immediately.
//   Used so the MSI custom action does not block; the spawned process waits for msiexec to exit then runs uninstall.
// --deferred [pid]: wait for given PID (or parent if no pid) to exit, then run uninstall.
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

static bool LaunchDeferredHelper(DWORD waitPid) {
  wchar_t selfPath[MAX_PATH] = {};
  if (GetModuleFileNameW(nullptr, selfPath, (DWORD)std::size(selfPath)) == 0) return false;
  std::wstring cmd = L"\"";
  cmd += selfPath;
  cmd += L"\" --deferred ";
  cmd += std::to_wstring(waitPid);
  std::vector<wchar_t> buf(cmd.begin(), cmd.end());
  buf.push_back(L'\0');
  STARTUPINFOW si = { sizeof(si) };
  si.dwFlags = STARTF_USESHOWWINDOW;
  si.wShowWindow = SW_HIDE;
  PROCESS_INFORMATION pi = {};
  DWORD flags = CREATE_NO_WINDOW;
  if (!CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, flags, nullptr, nullptr, &si, &pi))
    return false;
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
    DWORD parentPid = GetParentProcessId();
    if (parentPid == 0 || !LaunchDeferredHelper(parentPid)) return 3;
    return 0;
  }
  if (deferred) {
    DWORD waitPid = (deferredWaitPid != 0) ? deferredWaitPid : GetParentProcessId();
    if (waitPid != 0) {
      HANDLE hParent = OpenProcess(SYNCHRONIZE, FALSE, waitPid);
      if (hParent && hParent != INVALID_HANDLE_VALUE) {
        WaitForSingleObject(hParent, INFINITE);
        CloseHandle(hParent);
      }
    }
  }
  std::wstring productCode;
  if (!GetProductCodeFromRegistry(productCode) && !FindProductByUpgradeCode(productCode))
    return 1;
  RunCleanupHidden();
  if (!LaunchUninstall(productCode.c_str()))
    return 2;
  return 0;
}
