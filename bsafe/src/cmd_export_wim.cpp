#include "cmd_export_wim.h"

#include "bsafe_catalog.h"
#include "bsafe_common.h"
#include "bsafe_crypto.h"
#include "bsafe_format.h"
#include "bsafe_log.h"
#include "bsafe_machine_output.h"
#include "bsafe_net.h"
#include "bsafe_recovery.h"
#include "bsafe_repo.h"
#include "bsafe_virtual_volume.h"
#include "cmd_escrow_helpers.h"
#include "ntfs_reader.h"

#include <windows.h>

#include <iostream>
#include <sstream>
#include <stdexcept>

// WIM API via dynamic loading (wimgapi.dll); avoids requiring Windows ADK/SDK wimgapi.h at compile time.
namespace WimApi {
  static HANDLE (WINAPI* pWimCreateFile)(LPCWSTR, DWORD, DWORD, DWORD, DWORD, PDWORD);
  static HANDLE (WINAPI* pWimCaptureImage)(HANDLE, LPCWSTR, DWORD);
  static BOOL   (WINAPI* pWimCloseHandle)(HANDLE);

  static const DWORD WIM_GENERIC_WRITE  = 0x40000000u;
  static const DWORD WIM_CREATE_ALWAYS  = 2;
  static const DWORD WIM_COMPRESS_LZX   = 2;

  static bool load() {
    static bool tried = false;
    static bool ok = false;
    if (tried) return ok;
    tried = true;
    HMODULE h = LoadLibraryW(L"wimgapi.dll");
    if (!h) return false;
    pWimCreateFile     = (decltype(pWimCreateFile))GetProcAddress(h, "WIMCreateFile");
    pWimCaptureImage   = (decltype(pWimCaptureImage))GetProcAddress(h, "WIMCaptureImage");
    pWimCloseHandle    = (decltype(pWimCloseHandle))GetProcAddress(h, "WIMCloseHandle");
    ok = pWimCreateFile && pWimCaptureImage && pWimCloseHandle;
    return ok;
  }
}

static bool ieq_ascii(const std::string& a, const std::string& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    char ca = a[i], cb = b[i];
    if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
    if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
    if (ca != cb) return false;
  }
  return true;
}

// Create a unique temp directory for WIM capture staging.
static std::wstring create_temp_capture_root() {
  wchar_t base[MAX_PATH];
  if (GetTempPathW((DWORD)std::size(base), base) == 0)
    throw std::runtime_error("GetTempPath failed");
  std::wostringstream o;
  o << base << L"bsafe_wim_" << GetTickCount64();
  std::wstring path = o.str();
  if (!CreateDirectoryW(path.c_str(), nullptr)) {
    DWORD e = GetLastError();
    if (e != ERROR_ALREADY_EXISTS)
      throw std::runtime_error("CreateDirectory failed: " + narrow(winerr(e)));
  }
  if (path.back() != L'\\') path += L'\\';
  return path;
}

int cmd_export_wim(const Args& args) {
  try {
    ConnectIfRequested(args);
    InstallConsoleCancelHandler();

    if (args.repo.empty()) throw std::runtime_error(kRepoRequiredMsg);
    if (args.outPath.empty()) throw std::runtime_error("export-wim requires --out <path.wim>");

    fs::path repoRoot(args.repo);
    auto escrowUnlock = CmdEscrow::OpenUnlockIfRequested(args, repoRoot);
    fs::path manifestPath = ResolveManifestPath(repoRoot, args.manifestPath, args.at, args.useLatest);

    const bool markerEncrypted = IsRepoEncrypted(repoRoot);
    const bool encryptedChunks = RepoHasEncryptedChunksBestEffort(repoRoot);
    if (encryptedChunks && !markerEncrypted) {
      throw std::runtime_error("Repo appears to contain encrypted chunks but repo.encrypted marker is missing or invalid.");
    }
    std::string passwordSource = args.passwordSource;
    if (markerEncrypted && passwordSource.empty() && !escrowUnlock.has_value()) {
      std::wstring storedPass;
      if (Recovery::GetRepoEncryptPassword(repoRoot.wstring(), storedPass) && !storedPass.empty()) {
        passwordSource = narrow(storedPass);
        SecureZeroMemory(storedPass.data(), storedPass.size() * sizeof(wchar_t));
        Log::Info("export-wim", "Using encryption password from Windows Credential Manager.");
      }
    }

    if (markerEncrypted && passwordSource.empty() && !escrowUnlock.has_value()) {
      throw std::runtime_error(
        "Repo is encrypted but no decryption key supplied (missing --password). "
        "Use --password env:VAR, --password file:path, --password stdin, or --password <literal>, "
        "or offline unlock with --recovery-escrow (--escrow-file) and --recovery-password, or the same passphrase via --password.");
    }

    DecryptionKeyGuard keyGuard;
    const uint8_t* decryptionKey = LoadDecryptionKeyIfNeeded(repoRoot, passwordSource, keyGuard) ? keyGuard.key.data() : nullptr;

    std::wstring manifestStem = manifestPath.stem().wstring();
    FileCatalog cat;
    if (!LoadCatalogFromRepo(repoRoot, manifestStem, cat)) {
      throw std::runtime_error("No file catalog (.bscat) found for this backup. Re-run the backup to generate a catalog.");
    }

    std::unordered_map<uint64_t, std::wstring> paths;
    ResolveCatalogPaths(cat, paths);

    if (!args.telemetryOutput) {
      std::wcout << L"Exporting to WIM from manifest: " << manifestPath.wstring() << L"\n";
      std::wcout << L"Catalog entries: " << cat.entries.size() << L"\n";
      std::wcout << L"Output: " << args.outPath << L"\n";
    }

    VirtualVolume::Options opt{};
    opt.bestEffort = args.bestEffort;
    opt.cacheChunks = 16;
    opt.decryptionKey = decryptionKey;
    VirtualVolume vv(repoRoot, manifestPath, opt);

    if (!ieq_ascii(vv.meta().fs, "NTFS")) {
      throw std::runtime_error("export-wim currently supports NTFS manifests only (manifest fs=" + vv.meta().fs + ")");
    }

    Ntfs::Volume nt(vv);

    std::wstring tempRoot = create_temp_capture_root();
    std::error_code ec;
    auto cleanup = [&tempRoot, &ec]() {
      std::wstring dir = tempRoot;
      while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) dir.pop_back();
      if (!dir.empty()) fs::remove_all(fs::path(dir), ec);
    };

    size_t fileCount = 0;
    size_t skipCount = 0;
    for (size_t i = 0; i < cat.entries.size(); ++i) {
      const auto& e = cat.entries[i];
      if (e.isDirectory) continue;

      auto pit = paths.find(e.mftRecord);
      if (pit == paths.end()) { ++skipCount; continue; }
      const std::wstring& ntPath = pit->second;
      if (ntPath.empty() || ntPath[0] != L'\\') { ++skipCount; continue; }

      std::wstring rel(ntPath.substr(1));
      fs::path outPath = fs::path(tempRoot) / rel;

      try {
        nt.ExtractFileByPath(ntPath, outPath);
        ++fileCount;
      } catch (const std::exception& ex) {
        Log::Warn("export-wim", "Skip " + narrow(ntPath) + ": " + ex.what());
        ++skipCount;
      }
    }

    if (!args.telemetryOutput) {
      std::wcout << L"Extracted " << fileCount << L" files to temp; capturing to WIM...\n";
    }

    if (!WimApi::load()) {
      cleanup();
      throw std::runtime_error("WIM API (wimgapi.dll) is not available. Install Windows ADK or ensure wimgapi.dll is present.");
    }

    HANDLE hWim = WimApi::pWimCreateFile(
      args.outPath.c_str(),
      WimApi::WIM_GENERIC_WRITE,
      WimApi::WIM_CREATE_ALWAYS,
      0,
      WimApi::WIM_COMPRESS_LZX,
      nullptr);
    if (!hWim) {
      DWORD e = GetLastError();
      cleanup();
      throw std::runtime_error("WIMCreateFile failed: " + narrow(winerr(e)));
    }

    HANDLE hImage = WimApi::pWimCaptureImage(hWim, tempRoot.c_str(), 0);
    if (!hImage) {
      DWORD e = GetLastError();
      WimApi::pWimCloseHandle(hWim);
      cleanup();
      throw std::runtime_error("WIMCaptureImage failed: " + narrow(winerr(e)));
    }
    WimApi::pWimCloseHandle(hImage);
    WimApi::pWimCloseHandle(hWim);
    cleanup();

    Log::Info("export-wim", "WIM written: " + narrow(args.outPath) + " (" + std::to_string(fileCount) + " files)");
    if (args.telemetryOutput) {
      Machine::result_ok(true);
      Machine::key(true, "OUT", narrow(args.outPath));
      Machine::key(true, "FILES", (uint64_t)fileCount);
    } else {
      std::cout << "WIM written: " << narrow(args.outPath) << " (" << fileCount << " files)\n";
    }
    return 0;
  } catch (const std::exception& ex) {
    Log::Error("export-wim", ex.what());
    if (args.telemetryOutput) Machine::result_fail(true, ex.what());
    else std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}
