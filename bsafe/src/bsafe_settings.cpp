#include "bsafe_settings.h"
#include "bsafe_common.h"

#include <windows.h>
#include <wincred.h>
#include <wincrypt.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <stdexcept>
#include <vector>

#pragma comment(lib, "Advapi32.lib")
#pragma comment(lib, "Crypt32.lib")

namespace Settings {

namespace {

const wchar_t kRoot[] = L"SOFTWARE\\bsafe";
const wchar_t kConfig[] = L"Config";
const wchar_t kCredStoreSubkey[] = L"Credentials";
const wchar_t kCredPrefix[] = L"BSAFE:";
const char kDpapiEntropy[] = "BSAFE_Cred_DPAPI_v1";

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

// Safe registry subkey from target name (no backslash; max 255 chars). Used for DPAPI fallback.
static std::wstring CredRegKeyFromTarget(const std::wstring& targetName) {
  std::wstring out;
  out.reserve(std::min(targetName.size(), size_t(240)));
  for (wchar_t c : targetName) {
    if (c == L'\\') out += L'_';
    else if (c != L'\0') out += c;
    if (out.size() >= 240) break;
  }
  return out;
}

// Fallback: store in HKLM\SOFTWARE\bsafe\Credentials\<key> as DPAPI-encrypted REG_BINARY (user\0password).
static bool StoreCredentialsRegistryFallback(const std::wstring& targetName, const std::wstring& user, const std::wstring& password) {
  std::vector<wchar_t> raw;
  for (wchar_t c : user) raw.push_back(c);
  raw.push_back(L'\0');
  for (wchar_t c : password) raw.push_back(c);
  raw.push_back(L'\0');
  const BYTE* data = reinterpret_cast<const BYTE*>(raw.data());
  const DWORD dataLen = static_cast<DWORD>(raw.size() * sizeof(wchar_t));
  DATA_BLOB in = { dataLen, const_cast<BYTE*>(data) };
  DATA_BLOB entropy = {};
  entropy.cbData = sizeof(kDpapiEntropy) - 1;
  entropy.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(kDpapiEntropy));
  DATA_BLOB out = {};
  if (!CryptProtectData(&in, L"BSAFE", &entropy, nullptr, nullptr, 0, &out)) return false;
  HKEY root = OpenRoot(true);
  if (!root) { LocalFree(out.pbData); return false; }
  HKEY hCred = nullptr;
  LONG r = RegCreateKeyExW(root, kCredStoreSubkey, 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_READ | KEY_WRITE, nullptr, &hCred, nullptr);
  RegCloseKey(root);
  if (r != ERROR_SUCCESS) { LocalFree(out.pbData); return false; }
  std::wstring subkey = CredRegKeyFromTarget(targetName);
  if (subkey.empty()) { RegCloseKey(hCred); LocalFree(out.pbData); return false; }
  HKEY hSub = nullptr;
  r = RegCreateKeyExW(hCred, subkey.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_READ | KEY_WRITE, nullptr, &hSub, nullptr);
  RegCloseKey(hCred);
  if (r != ERROR_SUCCESS) { LocalFree(out.pbData); return false; }
  r = RegSetValueExW(hSub, L"Blob", 0, REG_BINARY, out.pbData, out.cbData);
  RegCloseKey(hSub);
  SecureZeroMemory(out.pbData, out.cbData);
  LocalFree(out.pbData);
  return (r == ERROR_SUCCESS);
}

static bool GetCredentialsRegistryFallback(const std::wstring& targetName, std::wstring& outUser, std::wstring& outPassword) {
  outUser.clear();
  outPassword.clear();
  HKEY root = OpenRoot(false);
  if (!root) return false;
  HKEY hCred = nullptr;
  if (RegOpenKeyExW(root, kCredStoreSubkey, 0, KEY_READ, &hCred) != ERROR_SUCCESS) { RegCloseKey(root); return false; }
  RegCloseKey(root);
  std::wstring subkey = CredRegKeyFromTarget(targetName);
  if (subkey.empty()) { RegCloseKey(hCred); return false; }
  HKEY hSub = nullptr;
  if (RegOpenKeyExW(hCred, subkey.c_str(), 0, KEY_READ, &hSub) != ERROR_SUCCESS) { RegCloseKey(hCred); return false; }
  RegCloseKey(hCred);
  DWORD size = 0, type = 0;
  if (RegQueryValueExW(hSub, L"Blob", nullptr, &type, nullptr, &size) != ERROR_SUCCESS || type != REG_BINARY || size == 0) {
    RegCloseKey(hSub);
    return false;
  }
  std::vector<BYTE> buf(size);
  if (RegQueryValueExW(hSub, L"Blob", nullptr, &type, buf.data(), &size) != ERROR_SUCCESS) { RegCloseKey(hSub); return false; }
  RegCloseKey(hSub);
  DATA_BLOB in = { size, buf.data() };
  DATA_BLOB entropy = {};
  entropy.cbData = sizeof(kDpapiEntropy) - 1;
  entropy.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(kDpapiEntropy));
  DATA_BLOB out = {};
  if (!CryptUnprotectData(&in, nullptr, &entropy, nullptr, nullptr, 0, &out)) return false;
  const wchar_t* p = reinterpret_cast<const wchar_t*>(out.pbData);
  const size_t len = out.cbData / sizeof(wchar_t);
  if (len == 0) { LocalFree(out.pbData); return false; }
  size_t i = 0;
  while (i < len && p[i] != L'\0') { outUser += p[i]; ++i; }
  if (i < len) ++i;
  while (i < len && p[i] != L'\0') { outPassword += p[i]; ++i; }
  SecureZeroMemory(out.pbData, out.cbData);
  LocalFree(out.pbData);
  return true;
}

static bool DeleteCredentialsRegistryFallback(const std::wstring& targetName) {
  std::wstring subkey = CredRegKeyFromTarget(targetName);
  if (subkey.empty()) return false;
  HKEY root = OpenRoot(false);
  if (!root) return false;
  HKEY hCred = nullptr;
  if (RegOpenKeyExW(root, kCredStoreSubkey, 0, KEY_READ | KEY_WRITE, &hCred) != ERROR_SUCCESS) { RegCloseKey(root); return false; }
  RegCloseKey(root);
  LONG r = RegDeleteKeyW(hCred, subkey.c_str());
  RegCloseKey(hCred);
  return (r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND);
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

  const BOOL credOk = CredWriteW(&cred, 0) != FALSE;
  SecureZeroMemory(blob.data(), blob.size());
  if (credOk) {
    // Also store in registry fallback so CLI (user) can read credentials stored by the service (SYSTEM).
    StoreCredentialsRegistryFallback(targetName, user, password);
    return true;
  }
  return StoreCredentialsRegistryFallback(targetName, user, password);
}

bool GetCredentials(const std::wstring& targetName, std::wstring& outUser, std::wstring& outPassword) {
  std::wstring target = CredTargetName(targetName);
  PCREDENTIALW cred = nullptr;
  if (CredReadW(target.c_str(), CRED_TYPE_GENERIC, 0, &cred)) {
    if (cred->UserName) outUser = cred->UserName;
    if (cred->CredentialBlob && cred->CredentialBlobSize > 0) {
      size_t len = cred->CredentialBlobSize / sizeof(wchar_t);
      if (len != 0) {
        const wchar_t* p = reinterpret_cast<const wchar_t*>(cred->CredentialBlob);
        outPassword.assign(p, (p[len - 1] == L'\0') ? len - 1 : len);
      }
    }
    CredFree(cred);
    return true;
  }
  return GetCredentialsRegistryFallback(targetName, outUser, outPassword);
}

bool DeleteCredentials(const std::wstring& targetName) {
  std::wstring target = CredTargetName(targetName);
  const bool credOk = (CredDeleteW(target.c_str(), CRED_TYPE_GENERIC, 0) != 0);
  DeleteCredentialsRegistryFallback(targetName);
  return credOk;
}

void DeleteAllBsafeCredentials() {
  // Audit W8.3: uninstall cleanup used to silently swallow every error,
  // so a credential-vault hiccup or a half-permissioned HKLM key would
  // leave residue on the customer's box and the MSI log would just say
  // "InstallFinalize succeeded". We now emit a one-line summary on
  // stderr (which msiexec captures in /l*v logs) so operators can spot
  // actual cleanup failures during an uninstall.
  DWORD count = 0;
  PCREDENTIALW* creds = nullptr;
  unsigned credsDeleted = 0;
  unsigned credsFailed = 0;
  if (CredEnumerateW(L"BSAFE*", 0, &count, &creds)) {
    for (DWORD i = 0; i < count; ++i) {
      if (creds[i] && creds[i]->TargetName) {
        if (CredDeleteW(creds[i]->TargetName, creds[i]->Type, 0)) {
          ++credsDeleted;
        } else {
          ++credsFailed;
        }
      }
    }
    CredFree(creds);
  } else {
    DWORD le = GetLastError();
    if (le != ERROR_NOT_FOUND) {
      ++credsFailed;
    }
  }
  unsigned regKeysDeleted = 0;
  unsigned regKeysFailed = 0;
  HKEY root = OpenRoot(false);
  if (root) {
    HKEY hCred = nullptr;
    if (RegOpenKeyExW(root, kCredStoreSubkey, 0, KEY_READ | KEY_WRITE, &hCred) == ERROR_SUCCESS) {
      wchar_t subkey[256];
      DWORD subkeySize;
      for (;;) {
        subkeySize = static_cast<DWORD>(sizeof(subkey) / sizeof(wchar_t));
        if (RegEnumKeyExW(hCred, 0, subkey, &subkeySize, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS)
          break;
        if (RegDeleteKeyW(hCred, subkey) == ERROR_SUCCESS) {
          ++regKeysDeleted;
        } else {
          ++regKeysFailed;
        }
      }
      RegCloseKey(hCred);
      RegDeleteKeyW(root, kCredStoreSubkey);
    }
    RegCloseKey(root);
  }
  std::fprintf(stderr,
               "bsafe.exe uninstall-cleanup: credentials deleted=%u, failed=%u; "
               "registry credstore keys deleted=%u, failed=%u\n",
               credsDeleted, credsFailed, regKeysDeleted, regKeysFailed);
  std::fflush(stderr);
}

} // namespace Settings
