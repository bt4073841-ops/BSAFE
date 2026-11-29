// Copyright (C) BSAFE Software
// Win11 File Explorer context menu (IExplorerCommand) for BSAFE LiveGuard.
//
// The top-level entry expands into a submenu of restore points. Versions are
// read straight from the LiveGuard store (see liveguard_versions.cpp); the
// restore itself is handed to bsafe_liveguard.exe, which is the only process
// the service trusts for liveguard_* verbs.

#define WIN32_LEAN_AND_MEAN
#define INITGUID
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>

#include <new>
#include <string>
#include <vector>

#include "liveguard_versions.h"

#pragma comment(lib, "Shlwapi.lib")
#pragma comment(lib, "Ole32.lib")
#pragma comment(lib, "Shell32.lib")

// {7E4F8A21-3C5B-4D9E-A1F2-8B6C0D5E4F3A}
static const CLSID CLSID_LiveGuardExplorerCommand = {
    0x7e4f8a21, 0x3c5b, 0x4d9e, {0xa1, 0xf2, 0x8b, 0x6c, 0x0d, 0x5e, 0x4f, 0x3a}};

namespace {

constexpr wchar_t kTitle[] = L"BSAFE LiveGuard";
constexpr wchar_t kExeName[] = L"bsafe_liveguard.exe";
constexpr wchar_t kInstalledKey[] = L"SOFTWARE\\bsafe\\LiveGuard";
constexpr size_t kMaxRestoreEntries = 5;

std::wstring QuoteArg(const std::wstring& arg) {
  if (arg.find_first_of(L" \\\"") == std::wstring::npos) return arg;
  std::wstring out;
  out.push_back(L'"');
  for (size_t i = 0; i < arg.size(); ++i) {
    if (arg[i] == L'\\') {
      size_t run = 1;
      while (i + run < arg.size() && arg[i + run] == L'\\') ++run;
      const bool escape = (i + run == arg.size()) || (arg[i + run] == L'"');
      out.append(escape ? run * 2 : run, L'\\');
      i += run - 1;
    } else if (arg[i] == L'"') {
      out.append(L"\\\"");
    } else {
      out.push_back(arg[i]);
    }
  }
  out.push_back(L'"');
  return out;
}

static HMODULE g_module = nullptr;

std::wstring ModuleDir() {
  wchar_t buf[MAX_PATH] = {};
  HMODULE mod = g_module;
  if (!mod) {
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&ModuleDir), &mod);
  }
  const DWORD n = GetModuleFileNameW(mod, buf, MAX_PATH);
  if (n == 0 || n >= MAX_PATH) return {};
  std::wstring path(buf, buf + n);
  const auto pos = path.find_last_of(L"\\/");
  if (pos == std::wstring::npos) return {};
  return path.substr(0, pos);
}

bool LiveGuardInstalled() {
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kInstalledKey, 0, KEY_READ | KEY_WOW64_64KEY, &key) !=
      ERROR_SUCCESS) {
    return false;
  }
  DWORD val = 0;
  DWORD size = sizeof(val);
  DWORD type = 0;
  const LONG rc =
      RegQueryValueExW(key, L"Installed", nullptr, &type, reinterpret_cast<LPBYTE>(&val), &size);
  RegCloseKey(key);
  return rc == ERROR_SUCCESS && type == REG_DWORD && val != 0;
}

bool ItemIsRegularFile(IShellItem* item) {
  if (!item) return false;
  SFGAOF attrs = 0;
  if (FAILED(item->GetAttributes(SFGAO_FOLDER | SFGAO_FILESYSTEM, &attrs))) return false;
  if (attrs & SFGAO_FOLDER) return false;
  return (attrs & SFGAO_FILESYSTEM) != 0;
}

// Single filesystem path when exactly one regular file is selected, else empty.
std::wstring SingleFilePath(IShellItemArray* items) {
  if (!items) return {};
  DWORD count = 0;
  if (FAILED(items->GetCount(&count)) || count != 1) return {};
  IShellItem* item = nullptr;
  if (FAILED(items->GetItemAt(0, &item)) || !item) return {};
  std::wstring result;
  if (ItemIsRegularFile(item)) {
    PWSTR path = nullptr;
    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
      result.assign(path);
      CoTaskMemFree(path);
    }
  }
  item->Release();
  return result;
}

bool LaunchLiveGuard(const std::wstring& args) {
  const std::wstring exe = ModuleDir() + L"\\" + kExeName;
  const HINSTANCE ret =
      ShellExecuteW(nullptr, L"open", exe.c_str(), args.c_str(), ModuleDir().c_str(), SW_SHOW);
  return reinterpret_cast<INT_PTR>(ret) > 32;
}

// One entry inside the BSAFE LiveGuard submenu.
class LiveGuardSubCommand final : public IExplorerCommand {
 public:
  LiveGuardSubCommand(std::wstring title, std::wstring args)
      : title_(std::move(title)), args_(std::move(args)) {}

  IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (riid == IID_IUnknown || riid == IID_IExplorerCommand) {
      *ppv = static_cast<IExplorerCommand*>(this);
      AddRef();
      return S_OK;
    }
    return E_NOINTERFACE;
  }

  IFACEMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&ref_); }

  IFACEMETHODIMP_(ULONG) Release() override {
    const ULONG n = InterlockedDecrement(&ref_);
    if (n == 0) delete this;
    return n;
  }

  IFACEMETHODIMP GetTitle(IShellItemArray*, LPWSTR* name) override {
    return SHStrDupW(title_.c_str(), name);
  }

  IFACEMETHODIMP GetIcon(IShellItemArray*, LPWSTR* icon) override {
    *icon = nullptr;
    return E_NOTIMPL;
  }

  IFACEMETHODIMP GetToolTip(IShellItemArray*, LPWSTR* infoTip) override {
    *infoTip = nullptr;
    return E_NOTIMPL;
  }

  IFACEMETHODIMP GetCanonicalName(GUID* guidCommandName) override {
    if (!guidCommandName) return E_POINTER;
    *guidCommandName = {};
    return S_OK;
  }

  IFACEMETHODIMP GetState(IShellItemArray*, BOOL, EXPCMDSTATE* cmdState) override {
    *cmdState = ECS_ENABLED;
    return S_OK;
  }

  IFACEMETHODIMP GetFlags(EXPCMDFLAGS* flags) override {
    *flags = ECF_DEFAULT;
    return S_OK;
  }

  IFACEMETHODIMP EnumSubCommands(IEnumExplorerCommand** enumCommands) override {
    *enumCommands = nullptr;
    return E_NOTIMPL;
  }

  IFACEMETHODIMP Invoke(IShellItemArray*, IBindCtx*) override {
    if (!LaunchLiveGuard(args_)) return HRESULT_FROM_WIN32(GetLastError());
    return S_OK;
  }

 private:
  std::wstring title_;
  std::wstring args_;
  long ref_ = 1;
};

class LiveGuardSubCommandEnum final : public IEnumExplorerCommand {
 public:
  explicit LiveGuardSubCommandEnum(std::vector<IExplorerCommand*> commands)
      : commands_(std::move(commands)) {}

  IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (riid == IID_IUnknown || riid == IID_IEnumExplorerCommand) {
      *ppv = static_cast<IEnumExplorerCommand*>(this);
      AddRef();
      return S_OK;
    }
    return E_NOINTERFACE;
  }

  IFACEMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&ref_); }

  IFACEMETHODIMP_(ULONG) Release() override {
    const ULONG n = InterlockedDecrement(&ref_);
    if (n == 0) delete this;
    return n;
  }

  IFACEMETHODIMP Next(ULONG celt, IExplorerCommand** commands, ULONG* fetched) override {
    ULONG made = 0;
    for (; made < celt && cursor_ < commands_.size(); ++made, ++cursor_) {
      commands_[cursor_]->AddRef();
      commands[made] = commands_[cursor_];
    }
    if (fetched) *fetched = made;
    return made == celt ? S_OK : S_FALSE;
  }

  IFACEMETHODIMP Skip(ULONG celt) override {
    cursor_ += celt;
    if (cursor_ > commands_.size()) {
      cursor_ = commands_.size();
      return S_FALSE;
    }
    return S_OK;
  }

  IFACEMETHODIMP Reset() override {
    cursor_ = 0;
    return S_OK;
  }

  IFACEMETHODIMP Clone(IEnumExplorerCommand**) override { return E_NOTIMPL; }

 private:
  ~LiveGuardSubCommandEnum() {
    for (auto* c : commands_) c->Release();
  }

  std::vector<IExplorerCommand*> commands_;
  size_t cursor_ = 0;
  long ref_ = 1;
};

class LiveGuardExplorerCommand final : public IExplorerCommand {
 public:
  LiveGuardExplorerCommand() = default;

  IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (riid == IID_IUnknown || riid == IID_IExplorerCommand) {
      *ppv = static_cast<IExplorerCommand*>(this);
      AddRef();
      return S_OK;
    }
    return E_NOINTERFACE;
  }

  IFACEMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&ref_); }

  IFACEMETHODIMP_(ULONG) Release() override {
    const ULONG n = InterlockedDecrement(&ref_);
    if (n == 0) delete this;
    return n;
  }

  IFACEMETHODIMP GetTitle(IShellItemArray* items, LPWSTR* name) override {
    RememberSelection(items);
    return SHStrDupW(kTitle, name);
  }

  IFACEMETHODIMP GetIcon(IShellItemArray*, LPWSTR* icon) override {
    return SHStrDupW((ModuleDir() + L"\\" + kExeName).c_str(), icon);
  }

  IFACEMETHODIMP GetToolTip(IShellItemArray*, LPWSTR* infoTip) override {
    *infoTip = nullptr;
    return E_NOTIMPL;
  }

  IFACEMETHODIMP GetCanonicalName(GUID* guidCommandName) override {
    if (!guidCommandName) return E_POINTER;
    *guidCommandName = {};
    return S_OK;
  }

  IFACEMETHODIMP GetState(IShellItemArray* items, BOOL, EXPCMDSTATE* cmdState) override {
    *cmdState = ECS_HIDDEN;
    RememberSelection(items);
    if (!items) return S_OK;
    // Prefer Installed marker from MSI; also enable if our EXE sits next to this DLL
    // (ExternalLocation sparse layout) so a valid package still shows after repair races.
    const std::wstring exe = ModuleDir() + L"\\" + kExeName;
    const bool haveExe = GetFileAttributesW(exe.c_str()) != INVALID_FILE_ATTRIBUTES;
    if (!LiveGuardInstalled() && !haveExe) return S_OK;
    if (selected_path_.empty()) return S_OK;
    *cmdState = ECS_ENABLED;
    return S_OK;
  }

  IFACEMETHODIMP GetFlags(EXPCMDFLAGS* flags) override {
    *flags = ECF_HASSUBCOMMANDS;
    return S_OK;
  }

  IFACEMETHODIMP EnumSubCommands(IEnumExplorerCommand** enumCommands) override {
    if (!enumCommands) return E_POINTER;
    *enumCommands = nullptr;
    const std::wstring path = selected_path_;
    if (path.empty()) return E_FAIL;

    const std::wstring quoted = QuoteArg(path);
    std::vector<IExplorerCommand*> commands;

    const auto versions = bsafe::shell::ListLiveGuardVersions(path, kMaxRestoreEntries);
    for (const auto& v : versions) {
      std::wstring title = L"Restore: " + bsafe::shell::DescribeVersion(v);
      std::wstring args = L"--restore " + v.kind + L" " + std::to_wstring(v.index) + L" " + quoted;
      auto* cmd = new (std::nothrow) LiveGuardSubCommand(std::move(title), std::move(args));
      if (cmd) commands.push_back(cmd);
    }

    if (versions.empty()) {
      auto* cmd = new (std::nothrow)
          LiveGuardSubCommand(L"No saved copies yet - set up LiveGuard...", quoted);
      if (cmd) commands.push_back(cmd);
    } else {
      auto* cmd = new (std::nothrow) LiveGuardSubCommand(L"LiveGuard settings...", quoted);
      if (cmd) commands.push_back(cmd);
    }

    if (commands.empty()) return E_OUTOFMEMORY;
    auto* e = new (std::nothrow) LiveGuardSubCommandEnum(std::move(commands));
    if (!e) return E_OUTOFMEMORY;
    *enumCommands = e;
    return S_OK;
  }

  IFACEMETHODIMP Invoke(IShellItemArray* items, IBindCtx*) override {
    // Explorer normally opens the submenu instead of invoking the parent; this
    // keeps the classic behaviour working if it does invoke it.
    RememberSelection(items);
    if (selected_path_.empty()) return S_OK;
    if (!LaunchLiveGuard(QuoteArg(selected_path_))) return HRESULT_FROM_WIN32(GetLastError());
    return S_OK;
  }

 private:
  // EnumSubCommands gets no IShellItemArray, so cache what Explorer passed to
  // the immediately preceding GetTitle / GetState call on this instance.
  void RememberSelection(IShellItemArray* items) {
    if (!items) return;
    selected_path_ = SingleFilePath(items);
  }

  std::wstring selected_path_;
  long ref_ = 1;
};

class LiveGuardClassFactory final : public IClassFactory {
 public:
  LiveGuardClassFactory() = default;

  IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (riid == IID_IUnknown || riid == IID_IClassFactory) {
      *ppv = static_cast<IClassFactory*>(this);
      AddRef();
      return S_OK;
    }
    return E_NOINTERFACE;
  }

  IFACEMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&ref_); }

  IFACEMETHODIMP_(ULONG) Release() override {
    const ULONG n = InterlockedDecrement(&ref_);
    if (n == 0) delete this;
    return n;
  }

  IFACEMETHODIMP CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (outer) return CLASS_E_NOAGGREGATION;
    LiveGuardExplorerCommand* cmd = new (std::nothrow) LiveGuardExplorerCommand();
    if (!cmd) return E_OUTOFMEMORY;
    const HRESULT hr = cmd->QueryInterface(riid, ppv);
    cmd->Release();
    return hr;
  }

  IFACEMETHODIMP LockServer(BOOL) override { return S_OK; }

 private:
  long ref_ = 1;
};

}  // namespace

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, void** ppv) {
  if (!ppv) return E_POINTER;
  *ppv = nullptr;
  if (!IsEqualCLSID(rclsid, CLSID_LiveGuardExplorerCommand)) return CLASS_E_CLASSNOTAVAILABLE;
  static LiveGuardClassFactory factory;
  return factory.QueryInterface(riid, ppv);
}

STDAPI DllCanUnloadNow() { return S_OK; }

extern "C" BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
  if (reason == DLL_PROCESS_ATTACH) {
    g_module = instance;
    DisableThreadLibraryCalls(instance);
  }
  return TRUE;
}
