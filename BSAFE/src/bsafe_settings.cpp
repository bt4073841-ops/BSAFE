#include "bsafe_settings.h"
#include "bsafe_common.h"

#include <windows.h>
#include <wincred.h>

#include <algorithm>
#include <cstring>
#include <sstream>
#include <stdexcept>

#pragma comment(lib, "Advapi32.lib")

namespace Settings {

namespace {

const wchar_t kRoot[] = L"SOFTWARE\\BSAFE";
const wchar_t kConfig[] = L"Config";
const wchar_t kCredPrefix[] = L"BSAFE:";

HKEY OpenRoot(bool create) {
  HKEY h = nullptr;
  LONG r = RegOpenKeyExW(HKEY_LOCAL_MACHINE, kRoot, 0, KEY_READ | (create ? KEY_WRITE : 0), &h);
  if (r == ERROR_FILE_NOT_FOUND && create) {
    r = RegCreateKeyExW(HKEY_LOCAL_MACHINE, kRoot, 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_READ | KEY_WRITE, nullptr, &h, nullptr);
  }
  return (r == ERROR_SUCCESS) ? h : nullptr;
}

HKEY OpenSubkey(HKEY parent, const wchar_t* subkey, bool create) {
  HKEY h = nullptr;
  LONG r = RegOpenKeyExW(parent, subkey, 0, KEY_READ | (create ? KEY_WRITE : 0), &h);
  if (r == ERROR_FILE_NOT_FOUND && create) {
    r = RegCreateKeyExW(parent, subkey, 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_READ | KEY_WRITE, nullptr, &h, nullptr);
  }
  return (r == ERROR_SUCCESS) ? h : nullptr;
}

bool GetDword(HKEY h, const wchar_t* valueName, DWORD& out) {
  DWORD data = 0, size = sizeof(data), type = 0;
  LONG r = RegGetValueW(h, nullptr, valueName, RRF_RT_REG_DWORD, &type, &data, &size);
  if (r != ERROR_SUCCESS) return false;
  out = data;
  return true;
}

bool GetString(HKEY h, const wchar_t* valueName, std::wstring& out) {
  wchar_t buf[4096];
  DWORD size = sizeof(buf), type = 0;
  LONG r = RegGetValueW(h, nullptr, valueName, RRF_RT_REG_SZ, &type, buf, &size);
  if (r != ERROR_SUCCESS) return false;
  out = buf;
  return true;
}

bool GetString(HKEY h, const wchar_t* valueName, std::string& out) {
  std::wstring w;
  if (!GetString(h, valueName, w)) return false;
  out = narrow(w);
  return true;
}

void SetDword(HKEY h, const wchar_t* valueName, DWORD value) {
  RegSetValueExW(h, valueName, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
}

void SetString(HKEY h, const wchar_t* valueName, const std::wstring& value) {
  if (value.empty()) {
    RegSetValueExW(h, valueName, 0, REG_SZ, reinterpret_cast<const BYTE*>(L""), 2);
    return;
  }
  DWORD bytes = static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t));
  RegSetValueExW(h, valueName, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()), bytes);
}

void SetString(HKEY h, const wchar_t* valueName, const std::string& value) {
  SetString(h, valueName, widen(value));
}

} // namespace

std::wstring GetRegistryRoot() {
  return std::wstring(L"HKEY_LOCAL_MACHINE\\") + kRoot;
}

bool LoadConfig(Config& out) {
  HKEY root = OpenRoot(false);
  if (!root) return false;
  HKEY h = OpenSubkey(root, kConfig, false);
  RegCloseKey(root);
  if (!h) return false;

  GetString(h, L"DefaultRepo", out.defaultRepo);
  DWORD dw = 0;
  if (GetDword(h, L"DefaultChunkKiB", dw)) {
    out.defaultChunkKiB = (dw >= 4 && dw <= 8192 && (dw % 4) == 0) ? static_cast<uint32_t>(dw) : 4096u;
  }
  if (GetDword(h, L"DefaultPackMiB", dw)) {
    out.defaultPackMiB = (dw >= 128 && dw <= 8192) ? static_cast<uint32_t>(dw) : 2048u;
  }
  if (GetDword(h, L"LogLevel", dw)) out.logLevel = (dw >= 0 && dw <= 3) ? static_cast<int>(dw) : 1;
  if (GetDword(h, L"LogRotationMB", dw)) out.logRotationMB = (dw >= 1 && dw <= 1024) ? static_cast<size_t>(dw) : 10;
  if (GetDword(h, L"LogBackupCount", dw)) out.logBackupCount = (dw >= 1 && dw <= 100) ? static_cast<size_t>(dw) : 5;

  RegCloseKey(h);
  return true;
}

// Credential Manager: target name = BSAFE: + normalized path (e.g. UNC)
static std::wstring CredTargetName(const std::wstring& targetName) {
  return std::wstring(kCredPrefix) + targetName;
}

bool StoreCredentials(const std::wstring& targetName, const std::wstring& user, const std::wstring& password) {
  std::wstring target = CredTargetName(targetName);
  std::vector<BYTE> blob((password.size() + 1) * sizeof(wchar_t));
  if (!password.empty()) {
    memcpy(blob.data(), password.data(), password.size() * sizeof(wchar_t));
  }
  reinterpret_cast<wchar_t*>(blob.data())[password.size()] = L'\0';

  CREDENTIALW cred = {};
  cred.Type = CRED_TYPE_GENERIC;
  cred.TargetName = const_cast<LPWSTR>(target.c_str());
  cred.CredentialBlobSize = static_cast<DWORD>(blob.size());
  cred.CredentialBlob = blob.data();
  cred.Persist = CRED_PERSIST_LOCAL_MACHINE;
  cred.UserName = const_cast<LPWSTR>(user.c_str());

  return CredWriteW(&cred, 0) != FALSE;
}

bool GetCredentials(const std::wstring& targetName, std::wstring& outUser, std::wstring& outPassword) {
  std::wstring target = CredTargetName(targetName);
  PCREDENTIALW cred = nullptr;
  if (!CredReadW(target.c_str(), CRED_TYPE_GENERIC, 0, &cred)) return false;
  if (cred->UserName) outUser = cred->UserName;
  if (cred->CredentialBlob && cred->CredentialBlobSize > 0) {
    size_t len = cred->CredentialBlobSize / sizeof(wchar_t);
    if (len == 0) { CredFree(cred); return false; }
    const wchar_t* p = reinterpret_cast<const wchar_t*>(cred->CredentialBlob);
    outPassword.assign(p, (p[len - 1] == L'\0') ? len - 1 : len);
  }
  CredFree(cred);
  return true;
}

bool DeleteCredentials(const std::wstring& targetName) {
  std::wstring target = CredTargetName(targetName);
  return CredDeleteW(target.c_str(), CRED_TYPE_GENERIC, 0) != 0;
}

} // namespace Settings
