// Minimal helper run from BSAFE installer Remove flow. Finds installed BSAFE ProductCode
// (registry or MsiEnumRelatedProducts) and launches msiexec /x {code} /qn so only the
// new installer's finish screen is shown (no second finish from the old uninstaller).
#include <windows.h>
#include <msi.h>
#include <string>
#include <vector>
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

static bool LaunchUninstall(const wchar_t* productCode) {
  std::wstring cmd = L"msiexec.exe /x ";
  cmd += productCode;
  cmd += L" /qn";
  std::vector<wchar_t> buf(cmd.begin(), cmd.end());
  buf.push_back(L'\0');
  STARTUPINFOW si = { sizeof(si) };
  PROCESS_INFORMATION pi = {};
  if (!CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi))
    return false;
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return true;
}

int wmain() {
  std::wstring productCode;
  if (!GetProductCodeFromRegistry(productCode) && !FindProductByUpgradeCode(productCode))
    return 1;
  if (!LaunchUninstall(productCode.c_str()))
    return 2;
  return 0;
}
