#include "cmd_build_recovery_media.h"
#include "args.h"
#include "bsafe_common.h"

#include <windows.h>

#include <cctype>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static bool is_regular_file_path(const fs::path& p) {
  std::error_code ec;
  return fs::is_regular_file(p, ec);
}

static fs::path find_build_script(const Args& a) {
  if (!a.bsafeRootOverride.empty()) {
    fs::path root(widen(a.bsafeRootOverride));
    fs::path script = root / L"tools" / L"Build-RecoveryIso.ps1";
    if (is_regular_file_path(script)) return script;
    throw std::runtime_error("Build-RecoveryIso.ps1 not found under --bsafe-root.");
  }
  wchar_t envBuf[32768];
  DWORD envLen = GetEnvironmentVariableW(L"BSAFE_REPO_ROOT", envBuf, (DWORD)std::size(envBuf));
  if (envLen > 0 && envLen < std::size(envBuf)) {
    fs::path root(envBuf);
    fs::path script = root / L"tools" / L"Build-RecoveryIso.ps1";
    if (is_regular_file_path(script)) return script;
    throw std::runtime_error("Build-RecoveryIso.ps1 not found under BSAFE_REPO_ROOT.");
  }

  wchar_t mod[MAX_PATH];
  DWORD mn = GetModuleFileNameW(nullptr, mod, MAX_PATH);
  if (mn == 0 || mn >= MAX_PATH) throw std::runtime_error("GetModuleFileNameW failed.");
  fs::path dir = fs::path(mod).parent_path();
  for (int depth = 0; depth < 24; ++depth) {
    fs::path script = dir / L"tools" / L"Build-RecoveryIso.ps1";
    if (is_regular_file_path(script)) return script;
    if (!dir.has_parent_path()) break;
    fs::path parent = dir.parent_path();
    if (parent == dir) break;
    dir = std::move(parent);
  }
  throw std::runtime_error(
      "Could not find tools\\Build-RecoveryIso.ps1. Use a full BSAFE source checkout, set BSAFE_REPO_ROOT, or pass "
      "--bsafe-root <path>. Microsoft WinPE .cab files come from your installed Windows ADK only; they are not shipped "
      "inside BSAFE.");
}

static std::wstring quote_for_cmd_line(const std::wstring& s) {
  if (s.find_first_of(L" \t\"") == std::wstring::npos) return s;
  std::wstring o = L"\"";
  for (wchar_t c : s) {
    if (c == L'"') o += L"\"\"";
    else o += c;
  }
  o += L"\"";
  return o;
}

int cmd_build_recovery_media(const Args& args) {
  if (args.cmd == "build-recovery-usb") {
    if (args.recoveryUsbDrive.empty()) {
      throw std::runtime_error(
          "build-recovery-usb writes a bootable USB stick. Install the Windows ADK (Deployment Tools + WinPE add-on), "
          "then run: bsafe.exe build-recovery-usb --usb-drive <letter> (example: I). That drive will be formatted.");
    }
    if (args.recoveryPublishOnly) {
      throw std::runtime_error(
          "build-recovery-usb cannot be combined with --publish-only. Use build-recovery-media --publish-only for "
          "MSBuild/publish only.");
    }
  }

  const fs::path scriptPath = find_build_script(args);
  const fs::path repoRoot = scriptPath.parent_path().parent_path();

  std::wstring psExe = L"C:\\Windows\\System32\\WindowsPowerShell\\v1.0\\powershell.exe";
  if (!is_regular_file_path(fs::path(psExe))) psExe = L"powershell.exe";

  std::wstring psArgs = L"-NoProfile -ExecutionPolicy Bypass -File " + quote_for_cmd_line(scriptPath.wstring());
  if (args.recoveryPublishOnly) psArgs += L" -SkipIso";
  if (args.recoveryForceMedia) psArgs += L" -ForceMedia";
  if (!args.recoveryUsbDrive.empty()) {
    std::string d = args.recoveryUsbDrive;
    while (!d.empty() && (d.back() == ' ' || d.back() == '\t')) d.pop_back();
    if (!d.empty() && (d.back() == ':' || d.back() == '/')) d.pop_back();
    if (d.size() != 1 || !std::isalpha(static_cast<unsigned char>(d[0])))
      throw std::runtime_error("--usb-drive must be a single drive letter (example: I).");
    psArgs += L" -UsbDrive ";
    psArgs += wchar_t(std::toupper(static_cast<unsigned char>(d[0])));
  }

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};

  std::vector<wchar_t> cmdMutable(psArgs.begin(), psArgs.end());
  cmdMutable.push_back(L'\0');

  if (!CreateProcessW(psExe.c_str(), cmdMutable.data(), nullptr, nullptr, FALSE, 0, nullptr,
                       repoRoot.c_str(), &si, &pi)) {
    throw std::runtime_error("CreateProcessW failed for PowerShell (is PowerShell installed?).");
  }
  CloseHandle(pi.hThread);
  DWORD wait = WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD exitCode = 1;
  if (wait != WAIT_OBJECT_0 || !GetExitCodeProcess(pi.hProcess, &exitCode)) exitCode = 1;
  CloseHandle(pi.hProcess);

  if (exitCode != 0) {
    std::cerr << args.cmd << ": PowerShell exited with code " << exitCode << ".\n";
    std::cerr << "If DISM or copype failed, run elevated (UAC) and ensure Windows ADK (Deployment Tools + WinPE) is "
                 "installed. Build-RecoveryIso.ps1 adds ADK Oscdimg to PATH from the Windows Kits registry when needed.\n";
  }
  return static_cast<int>(exitCode);
}
