// Helper for BSAFE installer "Remove" flow: uninstall the existing product after the
// new installer UI exits (avoids MSI global mutex / "another installation" deadlock).
//
// IMPORTANT: MSI runs binary custom actions inside a job object. Child CreateProcess calls
// often stay in that job and are KILLED when the CA returns (even with BREAKAWAY if the
// job disallows breakaway). This EXE is built as Windows subsystem (no console flash).
// Primary: copy self to %ProgramData%\BSAFE\BSAFE_UninstallDefer.exe, then WMI
// Win32_Process.Create on that path so wmiprvse starts outside the CA job. The deferred
// copy waits for parent msiexec, then runs msiexec /x {code} /passive (normal Installer UI).
// Fallback: CreateProcess the same copy with CREATE_BREAKAWAY_FROM_JOB.
//
// --launch-deferred [optional product code in quotes]
//   Called from MSI immediate custom action. Returns quickly after queueing the deferred copy.
//
// --internal-deferred <parentPid> "<ProductCode>"
//   Waits for parent msiexec to exit, then runs msiexec /passive (retries on 1618).
//
#include <windows.h>
#include <msi.h>
#include <tlhelp32.h>
#include <Wbemidl.h>
#include <string>
#include <vector>
#include <stdlib.h>
#include <stdio.h>
#pragma comment(lib, "msi.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "wbemuuid.lib")

#ifndef CREATE_BREAKAWAY_FROM_JOB
#define CREATE_BREAKAWAY_FROM_JOB 0x01000000
#endif

static const wchar_t kRegKey[] = L"SOFTWARE\\bsafe\\Installer";
static const wchar_t kRegValue[] = L"ProductCode";
static const wchar_t kUpgradeCode[] = L"{5888B865-6A70-4532-9398-10C6BE5AB430}";

static const wchar_t kDeferCopyName[] = L"BSAFE_UninstallDefer.exe";

// Starts commandLine via WMI (not a child of the MSI custom action process; survives CA exit).
static bool LaunchCmdLineViaWmi(const wchar_t* commandLine) {
  bool didCoinit = false;
  HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  if (SUCCEEDED(hr))
    didCoinit = true;
  else if (hr != RPC_E_CHANGED_MODE)
    return false;

  (void)CoInitializeSecurity(nullptr, -1, nullptr, nullptr, RPC_C_AUTHN_LEVEL_DEFAULT,
      RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE, nullptr);

  IWbemLocator* pLoc = nullptr;
  IWbemServices* pSvc = nullptr;
  IWbemClassObject* pClass = nullptr;
  IWbemClassObject* pInParamsDef = nullptr;
  IWbemClassObject* pInParams = nullptr;
  IWbemClassObject* pOut = nullptr;
  bool ok = false;

  hr = CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER, IID_IWbemLocator,
      reinterpret_cast<void**>(&pLoc));
  if (FAILED(hr))
    goto done;

  {
    BSTR ns = SysAllocString(L"ROOT\\CIMV2");
    hr = pLoc->ConnectServer(ns, nullptr, nullptr, nullptr, 0, nullptr, nullptr, &pSvc);
    SysFreeString(ns);
  }
  if (FAILED(hr))
    goto done;

  hr = CoSetProxyBlanket(pSvc, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr,
      RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE);
  if (FAILED(hr))
    goto done;

  {
    BSTR path = SysAllocString(L"Win32_Process");
    hr = pSvc->GetObject(path, 0, nullptr, &pClass, nullptr);
    SysFreeString(path);
  }
  if (FAILED(hr))
    goto done;

  hr = pClass->GetMethod(L"Create", 0, &pInParamsDef, nullptr);
  if (FAILED(hr))
    goto done;

  hr = pInParamsDef->SpawnInstance(0, &pInParams);
  if (FAILED(hr))
    goto done;

  {
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_BSTR;
    v.bstrVal = SysAllocString(commandLine);
    hr = pInParams->Put(L"CommandLine", 0, &v, 0);
    VariantClear(&v);
  }
  if (FAILED(hr))
    goto done;

  {
    BSTR cls = SysAllocString(L"Win32_Process");
    BSTR mtd = SysAllocString(L"Create");
    hr = pSvc->ExecMethod(cls, mtd, 0, nullptr, pInParams, &pOut, nullptr);
    SysFreeString(mtd);
    SysFreeString(cls);
  }
  if (FAILED(hr))
    goto done;

  if (pOut) {
    VARIANT v;
    VariantInit(&v);
    if (SUCCEEDED(pOut->Get(L"ReturnValue", 0, &v, nullptr, nullptr))) {
      if (v.vt == VT_I4 && v.intVal == 0)
        ok = true;
      else if (v.vt == VT_UI4 && v.ulVal == 0)
        ok = true;
    }
    VariantClear(&v);
  }

done:
  if (pOut)
    pOut->Release();
  if (pInParams)
    pInParams->Release();
  if (pInParamsDef)
    pInParamsDef->Release();
  if (pClass)
    pClass->Release();
  if (pSvc)
    pSvc->Release();
  if (pLoc)
    pLoc->Release();
  if (didCoinit)
    CoUninitialize();
  return ok;
}

static void LogLine(const wchar_t* message) {
  wchar_t dir[MAX_PATH] = {};
  if (ExpandEnvironmentStringsW(L"%ProgramData%\\BSAFE", dir, MAX_PATH) == 0)
    return;
  CreateDirectoryW(dir, nullptr);
  std::wstring path = std::wstring(dir) + L"\\uninstall_helper.log";
  HANDLE f = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
      OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f == INVALID_HANDLE_VALUE)
    return;
  SYSTEMTIME st = {};
  GetLocalTime(&st);
  wchar_t line[2048] = {};
  swprintf_s(line, L"[%04u-%02u-%02u %02u:%02u:%02u] %ls\r\n",
      (unsigned)st.wYear, (unsigned)st.wMonth, (unsigned)st.wDay,
      (unsigned)st.wHour, (unsigned)st.wMinute, (unsigned)st.wSecond,
      message);
  auto utf8 = std::string();
  int n = WideCharToMultiByte(CP_UTF8, 0, line, -1, nullptr, 0, nullptr, nullptr);
  if (n > 1) {
    utf8.resize((size_t)n);
    WideCharToMultiByte(CP_UTF8, 0, line, -1, utf8.data(), n, nullptr, nullptr);
    utf8.pop_back();
  }
  DWORD written = 0;
  WriteFile(f, utf8.data(), (DWORD)utf8.size(), &written, nullptr);
  CloseHandle(f);
}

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

static bool ResolveProductCodeForUninstall(const std::wstring& fromMsiProperty, std::wstring& out) {
  std::wstring byUpgrade;
  const bool haveEnum = FindProductByUpgradeCode(byUpgrade);

  if (!fromMsiProperty.empty()) {
    if (haveEnum && _wcsicmp(fromMsiProperty.c_str(), byUpgrade.c_str()) == 0) {
      out = byUpgrade;
      return true;
    }
    if (haveEnum) {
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
  exe += L"bsafe.exe";
  if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) return;
  std::wstring cmd = L"\"" + exe + L"\" uninstall-cleanup";
  std::vector<wchar_t> buf(cmd.begin(), cmd.end());
  buf.push_back(L'\0');
  STARTUPINFOW si = { sizeof(si) };
  si.dwFlags = STARTF_USESHOWWINDOW;
  si.wShowWindow = SW_HIDE;
  PROCESS_INFORMATION pi = {};
  DWORD flags = CREATE_NO_WINDOW | CREATE_BREAKAWAY_FROM_JOB;
  if (!CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, flags, nullptr, nullptr, &si, &pi))
    CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
  if (pi.hProcess) {
    WaitForSingleObject(pi.hProcess, 10000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
  }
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

static bool ParentIsMsiexec() {
  DWORD pid = GetParentProcessId();
  if (pid == 0) return false;
  HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!h) return false;
  wchar_t path[MAX_PATH] = {};
  DWORD sz = MAX_PATH;
  bool ok = QueryFullProcessImageNameW(h, 0, path, &sz);
  CloseHandle(h);
  if (!ok) return false;
  const wchar_t* name = wcsrchr(path, L'\\');
  name = name ? name + 1 : path;
  return _wcsicmp(name, L"msiexec.exe") == 0;
}

static bool CreateProcessMaybeBreakaway(const wchar_t* appName, wchar_t* cmdLine, DWORD extraFlags,
    PROCESS_INFORMATION* outPi) {
  STARTUPINFOW si = { sizeof(si) };
  DWORD flags = CREATE_BREAKAWAY_FROM_JOB | extraFlags;
  if (CreateProcessW(appName, cmdLine, nullptr, nullptr, FALSE, flags, nullptr, nullptr, &si, outPi))
    return true;
  return CreateProcessW(appName, cmdLine, nullptr, nullptr, FALSE, extraFlags, nullptr, nullptr, &si, outPi) != 0;
}

static bool CopyDeferExeToProgramData(std::wstring& outFullPath) {
  wchar_t src[MAX_PATH] = {};
  if (GetModuleFileNameW(nullptr, src, MAX_PATH) == 0 || src[0] == L'\0')
    return false;
  wchar_t dir[MAX_PATH] = {};
  if (ExpandEnvironmentStringsW(L"%ProgramData%\\BSAFE", dir, MAX_PATH) == 0 || dir[0] == L'\0')
    return false;
  CreateDirectoryW(dir, nullptr);
  outFullPath.assign(dir);
  if (!outFullPath.empty() && outFullPath.back() != L'\\')
    outFullPath += L'\\';
  outFullPath += kDeferCopyName;
  if (!CopyFileW(src, outFullPath.c_str(), FALSE)) {
    wchar_t err[160] = {};
    swprintf_s(err, L"CopyFileW to ProgramData failed le=%lu", GetLastError());
    LogLine(err);
    return false;
  }
  return true;
}

static bool LaunchUninstallViaMsiexecInteractive(const wchar_t* productCode, DWORD* exitOut) {
  wchar_t sysDir[MAX_PATH] = {};
  if (GetSystemDirectoryW(sysDir, MAX_PATH) == 0)
    return false;
  std::wstring msiexec = std::wstring(sysDir) + L"\\msiexec.exe";
  std::wstring cmd = L"\"" + msiexec + L"\" /x " + std::wstring(productCode) + L" /passive";
  std::vector<wchar_t> buf(cmd.begin(), cmd.end());
  buf.push_back(L'\0');
  STARTUPINFOW si = { sizeof(si) };
  PROCESS_INFORMATION pi = {};
  DWORD flags = CREATE_BREAKAWAY_FROM_JOB;
  if (!CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, flags, nullptr, nullptr, &si, &pi))
    CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi);
  if (!pi.hProcess)
    return false;
  CloseHandle(pi.hThread);
  constexpr DWORD kWaitMs = 2U * 60U * 60U * 1000U;
  WaitForSingleObject(pi.hProcess, kWaitMs);
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  CloseHandle(pi.hProcess);
  if (exitOut)
    *exitOut = code;
  return true;
}

static bool LaunchDeferredPrimary(DWORD parentPid, const std::wstring& productCode) {
  std::wstring deferPath;
  if (!CopyDeferExeToProgramData(deferPath))
    return false;

  std::wstring cmdLine = L"\"";
  cmdLine += deferPath;
  cmdLine += L"\" --internal-deferred ";
  cmdLine += std::to_wstring(parentPid);
  cmdLine += L" \"";
  cmdLine += productCode;
  cmdLine += L"\"";

  std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end());
  cmdBuf.push_back(L'\0');

  LogLine(L"Deferred uninstall: WMI Win32_Process.Create (defer helper)");
  if (LaunchCmdLineViaWmi(cmdBuf.data())) {
    LogLine(L"WMI deferred helper launched OK");
    return true;
  }
  LogLine(L"WMI failed; fallback breakaway CreateProcess");
  PROCESS_INFORMATION pi = {};
  if (!CreateProcessMaybeBreakaway(deferPath.c_str(), cmdBuf.data(), 0, &pi)) {
    wchar_t err[128] = {};
    swprintf_s(err, L"CreateProcess deferred worker failed le=%lu", GetLastError());
    LogLine(err);
    return false;
  }
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return true;
}

static void CleanupProgramDataLeftovers() {
  wchar_t dir[MAX_PATH] = {};
  if (ExpandEnvironmentStringsW(L"%ProgramData%\\BSAFE", dir, MAX_PATH) == 0 || dir[0] == L'\0')
    return;
  std::wstring logPath = std::wstring(dir) + L"\\uninstall_helper.log";
  DeleteFileW(logPath.c_str());

  std::wstring selfPath = std::wstring(dir) + L"\\" + kDeferCopyName;
  if (!DeleteFileW(selfPath.c_str()))
    MoveFileExW(selfPath.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);

  RemoveDirectoryW(dir);
}

static void RunInternalDeferred(DWORD parentPid, const std::wstring& productCode) {
  wchar_t msg[512] = {};
  swprintf_s(msg, L"internal-deferred start pid=%lu pc=%ls", (unsigned long)parentPid, productCode.c_str());
  LogLine(msg);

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

  for (int attempt = 0; attempt < 8; attempt++) {
    DWORD exitCode = 1;
    if (!LaunchUninstallViaMsiexecInteractive(productCode.c_str(), &exitCode)) {
      wchar_t line[128] = {};
      swprintf_s(line, L"msiexec /passive spawn failed attempt %d", attempt + 1);
      LogLine(line);
      Sleep(4000);
      continue;
    }
    wchar_t line[160] = {};
    swprintf_s(line, L"msiexec /passive exit=%lu", (unsigned long)exitCode);
    LogLine(line);
    if (exitCode == 0 || exitCode == 3010) {
      CleanupProgramDataLeftovers();
      return;
    }
    if (exitCode == 1618) {
      Sleep(4000);
      continue;
    }
    break;
  }
  LogLine(L"Uninstall finished with failure or non-retry exit code");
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
        if (!next.empty() && (next[0] == L'{' || next[0] == L'"')) {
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
    if (wcscmp(argv[i], L"--deferred") == 0) {
      internalDeferred = true;
      if (i + 1 < argc)
        internalParentPid = (DWORD)_wtoi(argv[i + 1]);
      ++i;
      break;
    }
  }

  // WiX / MSI may invoke the binary CA with no ExeCommand (argc == 1). If parent is
  // msiexec, always use deferred uninstall (never run msiexec from inside the CA).
  if (!launchDeferred && !internalDeferred && argc == 1 && ParentIsMsiexec()) {
    LogLine(L"argc==1 and parent is msiexec; using deferred uninstall path");
    launchDeferred = true;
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
    if (!ResolveProductCodeForUninstall(msiPropertyProductCode, productCode)) {
      LogLine(L"ResolveProductCodeForUninstall failed");
      return 1;
    }
    RunCleanupHidden();
    DWORD parentPid = GetParentProcessId();
    wchar_t line[160] = {};
    swprintf_s(line, L"launch-deferred parentPid=%lu product=%ls", (unsigned long)parentPid, productCode.c_str());
    LogLine(line);
    if (!LaunchDeferredPrimary(parentPid, productCode))
      return 3;
    LogLine(L"Deferred uninstall queued OK");
    return 0;
  }

  std::wstring productCode;
  if (!ResolveProductCodeForUninstall(L"", productCode))
    return 1;
  RunCleanupHidden();
  for (int attempt = 0; attempt < 8; attempt++) {
    DWORD exitCode = 1;
    if (!LaunchUninstallViaMsiexecInteractive(productCode.c_str(), &exitCode)) {
      Sleep(4000);
      continue;
    }
    if (exitCode == 0 || exitCode == 3010)
      return 0;
    if (exitCode == 1618) {
      Sleep(4000);
      continue;
    }
    return 2;
  }
  return 2;
}
