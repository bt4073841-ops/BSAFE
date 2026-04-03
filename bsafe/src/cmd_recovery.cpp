#include "cmd_recovery.h"
#include "args.h"
#include "bsafe_common.h"
#include "bsafe_format.h"
#include "bsafe_log.h"
#include "bsafe_machine_output.h"
#include "bsafe_recovery.h"
#include "bsafe_repo.h"
#include "bsafe_settings.h"
#include "cmd_backup.h"

#include <iostream>
#include <vector>
#include <algorithm>
#include <fstream>
#include <set>
#include <regex>
#include <sstream>
#include <windows.h>
#include <shlobj.h>

static std::string format_size_bytes(uint64_t bytes) {
  if (bytes >= 1024ULL * 1024 * 1024 * 1024) {
    uint64_t t = bytes / (1024ULL * 1024 * 1024 * 1024);
    return std::to_string(t) + " TiB";
  }
  if (bytes >= 1024ULL * 1024 * 1024) {
    uint64_t g = bytes / (1024ULL * 1024 * 1024);
    return std::to_string(g) + " GiB";
  }
  if (bytes >= 1024ULL * 1024) {
    uint64_t m = bytes / (1024ULL * 1024);
    return std::to_string(m) + " MiB";
  }
  return std::to_string(bytes) + " B";
}

static constexpr size_t kMaxRecoveryPipeCapture = 256u * 1024u;

static void append_recovery_capped(std::string& dst, const char* p, size_t len) {
  if (len == 0 || dst.size() >= kMaxRecoveryPipeCapture) return;
  size_t take = len;
  if (dst.size() + take > kMaxRecoveryPipeCapture) take = kMaxRecoveryPipeCapture - dst.size();
  dst.append(p, take);
}

static bool run_process_capture_stdout(const std::wstring& commandLine, std::string& outText) {
  outText.clear();
  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;
  sa.lpSecurityDescriptor = nullptr;

  HANDLE hRead = nullptr, hWrite = nullptr;
  if (!CreatePipe(&hRead, &hWrite, &sa, 0)) return false;
  SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdOutput = hWrite;
  si.hStdError = hWrite;
  si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

  PROCESS_INFORMATION pi{};
  std::wstring cmdMut = commandLine;
  BOOL ok = CreateProcessW(nullptr, &cmdMut[0], nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
  CloseHandle(hWrite);
  if (!ok) {
    CloseHandle(hRead);
    return false;
  }

  const ULONGLONG deadline = GetTickCount64() + 120000ULL;
  bool timedOut = false;
  bool readError = false;
  char buf[4096];
  for (;;) {
    DWORD avail = 0;
    if (!PeekNamedPipe(hRead, nullptr, 0, nullptr, &avail, nullptr)) {
      break;
    }
    if (avail > 0) {
      DWORD got = 0;
      if (!ReadFile(hRead, buf, sizeof(buf), &got, nullptr)) {
        readError = true;
        break;
      }
      if (got > 0) append_recovery_capped(outText, buf, got);
      continue;
    }

    if (GetTickCount64() >= deadline) {
      timedOut = true;
      break;
    }

    DWORD wr = WaitForSingleObject(pi.hProcess, 50);
    if (wr == WAIT_OBJECT_0) {
      // Process exited, drain any final buffered data.
      for (;;) {
        DWORD tailAvail = 0;
        if (!PeekNamedPipe(hRead, nullptr, 0, nullptr, &tailAvail, nullptr) || tailAvail == 0) break;
        DWORD got = 0;
        if (!ReadFile(hRead, buf, sizeof(buf), &got, nullptr) || got == 0) break;
        append_recovery_capped(outText, buf, got);
      }
      break;
    }
    if (wr == WAIT_FAILED) {
      readError = true;
      break;
    }
  }

  if (timedOut) {
    TerminateProcess(pi.hProcess, 124);
    WaitForSingleObject(pi.hProcess, 5000);
  } else {
    WaitForSingleObject(pi.hProcess, 5000);
  }
  CloseHandle(hRead);
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return !timedOut && !readError;
}

static std::vector<std::string> collect_bitlocker_keys_all_drives() {
  std::set<std::string> uniq;
  DWORD mask = GetLogicalDrives();
  std::regex keyRe("\\b\\d{6}(?:-\\d{6}){7}\\b");
  for (int i = 0; i < 26; ++i) {
    if ((mask & (1u << i)) == 0) continue;
    wchar_t root[4] = { (wchar_t)(L'A' + i), L':', L'\\', L'\0' };
    UINT dt = GetDriveTypeW(root);
    if (dt != DRIVE_FIXED && dt != DRIVE_REMOVABLE) continue;
    std::wstring drive = std::wstring(1, (wchar_t)(L'A' + i)) + L":";
    std::wstring cmd = L"cmd.exe /C manage-bde -protectors -get " + drive;
    std::string out;
    if (!run_process_capture_stdout(cmd, out)) continue;
    auto it = std::sregex_iterator(out.begin(), out.end(), keyRe);
    auto end = std::sregex_iterator();
    for (; it != end; ++it) {
      uniq.insert(std::string(1, (char)('A' + i)) + ":\t" + it->str());
    }
  }
  return std::vector<std::string>(uniq.begin(), uniq.end());
}

int cmd_put_details(const Args& args) {
  std::wstring repoPath = args.repo;
  if (repoPath.empty() && !args.noReg) {
    Recovery::GetBackupPath(repoPath);
  }
  if (repoPath.empty()) {
    std::cerr << "put-details needs a repo: use --repo <path> or set-backup-path --repo (and run without --no-reg to use stored path).\n";
    return 2;
  }
  Recovery::MachineDetails d;
  if (!Recovery::CaptureMachineDetails(d, true)) {
    Log::Error("put-details", "Failed to capture machine details");
    return 2;
  }
  ensure_dir(fs::path(repoPath));
  if (!Recovery::SaveDetailsToRepo(fs::path(repoPath), d)) {
    Log::Error("put-details", "Failed to save to repo");
    std::cerr << "Failed to write " << narrow(Recovery::RepoDatabasePath(fs::path(repoPath)).wstring()) << "\n";
    return 2;
  }
  size_t nicCount = 0;
  for (wchar_t c : d.networkAdapters) if (c == L'\n') ++nicCount;
  if (!d.networkAdapters.empty()) ++nicCount;
  std::cout << "Saved to repo: " << narrow(Recovery::RepoDatabasePath(fs::path(repoPath)).wstring())
    << " ComputerName=" << narrow(d.computerName) << " Domain=" << narrow(d.domainName);
  if (nicCount) std::cout << " NICs=" << nicCount << " (MAC+IP)";
  std::cout << "\n";
  return 0;
}

int cmd_get_details(const Args& args) {
  std::wstring repoPath = args.repo;
  if (repoPath.empty() && !args.noReg) {
    Recovery::GetBackupPath(repoPath);
  }
  if (repoPath.empty()) {
    std::cerr << "get-details needs a repo: use --repo <path> or set-backup-path --repo (and run without --no-reg to use stored path).\n";
    return 2;
  }
  Recovery::MachineDetails d;
  if (!Recovery::LoadDetailsFromRepo(fs::path(repoPath), d)) {
    Log::Error("get-details", "No saved details in repo");
    std::cerr << "No repo database file at repo root. Use put-details --repo first.\n";
    return 2;
  }
  size_t nicCount = 0;
  for (wchar_t c : d.networkAdapters) if (c == L'\n') ++nicCount;
  if (!d.networkAdapters.empty()) ++nicCount;
  std::cout << "Saved details (captured): ComputerName=" << narrow(d.computerName)
    << " Domain=" << narrow(d.domainName) << " DnsHostName=" << narrow(d.dnsHostName);
  if (nicCount) std::cout << " NICs=" << nicCount;
  if (!d.captureTimeIso.empty()) std::cout << " Captured=" << narrow(d.captureTimeIso);
  if (!d.latestManifest.empty()) std::cout << " Latest=" << narrow(d.latestManifest);
  std::cout << "\n";
  if (!d.osProductName.empty() || !d.osDisplayVersion.empty() || !d.osBuild.empty()) {
    std::cout << "  OS: " << narrow(d.osProductName);
    if (!d.osDisplayVersion.empty()) std::cout << "  Version=" << narrow(d.osDisplayVersion);
    if (!d.osBuild.empty()) std::cout << "  Build=" << narrow(d.osBuild);
    std::cout << "\n";
  }
  if (!d.networkAdapters.empty()) {
    std::cout << "  NICs (description\\tMAC\\tIPs):\n";
    std::wstring line;
    for (wchar_t c : d.networkAdapters) {
      if (c == L'\n') {
        if (!line.empty()) { std::cout << "    " << narrow(line) << "\n"; line.clear(); }
      } else line += c;
    }
    if (!line.empty()) std::cout << "    " << narrow(line) << "\n";
  }
  if (!d.gpus.empty()) {
    std::cout << "  GPUs (name\ttype):\n";
    std::wstring line;
    for (wchar_t c : d.gpus) {
      if (c == L'\n') {
        if (!line.empty()) { std::cout << "    " << narrow(line) << "\n"; line.clear(); }
      } else line += c;
    }
    if (!line.empty()) std::cout << "    " << narrow(line) << "\n";
  }
  if (!d.motherboardManufacturer.empty() || !d.motherboardProduct.empty() || !d.motherboardSerial.empty()) {
    std::cout << "  Motherboard:";
    if (!d.motherboardManufacturer.empty()) std::cout << " " << narrow(d.motherboardManufacturer);
    if (!d.motherboardProduct.empty()) std::cout << " " << narrow(d.motherboardProduct);
    if (!d.motherboardSerial.empty()) std::cout << " Serial=" << narrow(d.motherboardSerial);
    std::cout << "\n";
  }
  if (!d.bootType.empty()) {
    std::wstring firmware, diskStyle;
    size_t tab = d.bootType.find(L'\t');
    if (tab != std::wstring::npos) {
      firmware = d.bootType.substr(0, tab);
      diskStyle = d.bootType.substr(tab + 1);
    } else {
      firmware = d.bootType;
    }
    std::cout << "  Boot: " << narrow(firmware);
    if (!diskStyle.empty()) std::cout << "  Disk: " << narrow(diskStyle);
    std::cout << "\n";
  }
  if (!d.systemVolume.empty()) {
    std::cout << "  System volume (Windows): " << narrow(d.systemVolume) << "\n";
  }
  if (!d.efiPartition.empty()) {
    std::cout << "  EFI system partition: " << narrow(d.efiPartition) << "\n";
  }
  if (!d.physicalDisks.empty()) {
    std::cout << "  Physical disks (Index\tStyle\tSize\tMounts):\n";
    std::wstring line;
    for (wchar_t c : d.physicalDisks) {
      if (c == L'\n') {
        if (!line.empty()) { std::cout << "    " << narrow(line) << "\n"; line.clear(); }
      } else line += c;
    }
    if (!line.empty()) std::cout << "    " << narrow(line) << "\n";
  }
  if (!d.volumes.empty()) {
    std::cout << "  Volumes (Mount\tFS\tSize\tDisk):\n";
    std::wstring line;
    for (wchar_t c : d.volumes) {
      if (c == L'\n') {
        if (!line.empty()) { std::cout << "    " << narrow(line) << "\n"; line.clear(); }
      } else line += c;
    }
    if (!line.empty()) std::cout << "    " << narrow(line) << "\n";
  }
  uint32_t keepDays = 90;
  bool keepLatest = true;
  if (Recovery::ReadRetentionFromBst(fs::path(repoPath), keepDays, keepLatest)) {
    std::cout << "  Retention: keep-days=" << keepDays << "  keep-latest=" << (keepLatest ? "yes" : "no") << "\n";
  }
  std::string backupState = Recovery::ReadBackupStateFromBst(fs::path(repoPath));
  if (!backupState.empty()) {
    std::cout << "  Backup state: " << backupState << "\n";
  }
  std::vector<std::string> bitlockerEntries;
  if (Recovery::ReadBitLockerKeysFromRepo(fs::path(repoPath), bitlockerEntries) && !bitlockerEntries.empty()) {
    std::cout << "  BitLocker recovery keys:\n";
    for (const auto& e : bitlockerEntries) std::cout << "    " << e << "\n";
  }
  uint64_t repoBytes = Recovery::GetRepoDirectorySizeBytes(fs::path(repoPath));
  uint64_t volFree = 0, volTotal = 0;
  bool haveVol = Recovery::GetVolumeSpaceForPath(fs::path(repoPath), volFree, volTotal);
  std::cout << "  Repo (backup) size: " << format_size_bytes(repoBytes);
  if (haveVol) std::cout << "  Volume free: " << format_size_bytes(volFree) << "  Volume total: " << format_size_bytes(volTotal);
  std::cout << "\n";

  fs::path manDir = RepoManifestsDir(fs::path(repoPath));
  std::error_code ec;
  if (fs::exists(manDir, ec)) {
    std::vector<fs::path> manifests;
    for (const auto& de : fs::directory_iterator(manDir, ec)) {
      if (ec) break;
      if (!de.is_regular_file()) continue;
      auto p = de.path();
      if (p.extension() == ".bsm") manifests.push_back(p);
    }
    if (!ec && !manifests.empty()) {
      std::sort(manifests.begin(), manifests.end());
      std::cout << "  Snapshots (restore points):\n";
      for (const auto& p : manifests) {
        ManifestMeta m = ReadManifestMeta(p);
        std::string fn = narrow(p.filename().wstring());
        std::cout << "    " << fn;
        if (!m.ts.empty()) std::cout << "  " << m.ts;
        if (!m.volume.empty()) std::cout << "  " << m.volume;
        if (!m.machine.empty()) std::cout << "  " << m.machine;
        std::cout << "\n";
      }
    }
  }
  fs::path disksDir = fs::path(repoPath) / "disks";
  if (fs::exists(disksDir, ec)) {
    std::vector<fs::path> disks;
    for (const auto& de : fs::directory_iterator(disksDir, ec)) {
      if (ec) break;
      if (!de.is_regular_file()) continue;
      if (de.path().extension() == ".bdm") disks.push_back(de.path());
    }
    if (!ec && !disks.empty()) {
      std::sort(disks.begin(), disks.end());
      std::cout << "  Disk manifests:\n";
      for (const auto& p : disks)
        std::cout << "    " << narrow(p.filename().wstring()) << "\n";
    }
  }

  return 0;
}

int cmd_store_bitlocker(const Args& args) {
  fs::path repoRoot(args.repo);
  if (repoRoot.empty()) {
    std::cerr << "store-bitlocker requires --repo <path>.\n";
    return 1;
  }
  ensure_dir(repoRoot);

  std::vector<std::string> entries = collect_bitlocker_keys_all_drives();
  if (entries.empty()) {
    std::cerr << "No BitLocker recovery keys found on local drives.\n";
    return 2;
  }

  if (!Recovery::UpdateBitLockerKeysInRepo(repoRoot, entries)) {
    std::cerr << "Failed to store BitLocker keys in repo database file.\n";
    return 2;
  }

  std::cout << "Stored " << entries.size() << " BitLocker recovery key entr";
  std::cout << (entries.size() == 1 ? "y" : "ies");
  std::cout << " in " << narrow(Recovery::RepoDatabasePath(repoRoot).wstring()) << "\n";
  return 0;
}

// Username only -> ".\username" (local); "DOMAIN\user" unchanged.
static std::wstring normalize_credential_user(const std::wstring& user) {
  if (user.find(L'\\') != std::wstring::npos) return user;
  if (user.empty()) return user;
  return L".\\" + user;
}

int cmd_set_retention(const Args& args) {
  if (args.repo.empty()) {
    std::cerr << "set-retention requires --repo <path>. Example: bsafe.exe set-retention --repo \"\\\\server\\share\\backup\" --keep-days 30\n";
    return 1;
  }
  if (!args.keepDaysExplicit) {
    std::cerr << "set-retention requires --keep-days <N>. Example: bsafe.exe set-retention --repo <path> --keep-days 30\n";
    return 1;
  }
  ensure_dir(fs::path(args.repo));
  if (!Recovery::UpdateRetentionInBst(fs::path(args.repo), args.keepDays, true)) {
    Log::Error("set-retention", "Failed to save retention to repo database");
    std::cerr << "Failed to write retention to repo database file.\n";
    return 2;
  }
  std::cout << "Retention set to " << args.keepDays << " days in repo database file.\n";
  std::cout << "gc and backup --gc-after will use this value when --keep-days is not passed. Use get-details --repo to see it.\n";
  return 0;
}

int cmd_set_backup_path(const Args& args) {
  if (args.noReg) {
    std::cerr << "set-backup-path writes to the registry; use without --no-reg.\n";
    return 2;
  }
  if (args.repo.empty()) {
    std::wstring current;
    if (Recovery::GetBackupPath(current)) {
      std::cout << "Backup path: " << narrow(current) << "\n";
    } else {
      std::cerr << "No backup path stored. Use: bsafe.exe set-backup-path --repo <path>\n";
      return 1;
    }
    return 0;
  }
  if (!Recovery::SetBackupPath(args.repo)) {
    Log::Error("set-backup-path", "Failed to save to registry");
    std::cerr << "Failed to save backup path to HKLM\\SOFTWARE\\bsafe\\RecoveryInfo.\n";
    return 2;
  }
  std::cout << "Saved backup path: " << narrow(args.repo) << "\n";
  return 0;
}

int cmd_set_backup_credentials(const Args& args) {
  if (args.noReg) {
    std::cerr << "set-backup-credentials uses the registry; use without --no-reg.\n";
    return 2;
  }
  std::wstring backupPath;
  if (!Recovery::GetBackupPath(backupPath) || backupPath.empty()) {
    std::cerr << "No backup path set. Run set-backup-path --repo <path> first.\n";
    return 2;
  }
  if (!IsUncPath(backupPath)) {
    std::cerr << "Backup path is not a network path. Credentials are only for UNC (e.g. \\\\server\\share).\n";
    return 2;
  }
  std::wstring user = normalize_credential_user(args.connectUser);
  std::wstring pass = args.connectPass;
  if (user.empty() || user == L".\\") {
    std::cerr << "Use --user DOMAIN\\user or --user username (username only = local account).\n";
    return 2;
  }
  std::wstring shareRoot = UncShareRoot(backupPath);
  if (!Recovery::SetBackupCredentials(shareRoot, user, pass)) {
    Log::Error("set-backup-credentials", "Failed to store credentials");
    std::cerr << "Failed to store credentials (Credential Manager).\n";
    return 2;
  }
  std::cout << "Stored credentials for " << narrow(shareRoot) << " (user: " << narrow(user) << ").\n";
  return 0;
}

int cmd_set_repo_encrypt_password(const Args& args) {
  if (args.repo.empty()) {
    std::cerr << "set-repo-encrypt-password requires --repo <path>.\n";
    return 1;
  }
  std::wstring password = args.connectPass;
  if (password.empty()) {
    std::string line;
    if (!std::getline(std::cin, line)) {
      std::cerr << "Password required. Use --pass <password> or pipe from stdin.\n";
      return 2;
    }
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
    password = widen(line);
  }
  if (!Recovery::SetRepoEncryptPassword(args.repo, password)) {
    Log::Error("set-repo-encrypt-password", "Failed to store in Credential Manager");
    std::cerr << "Failed to store encryption password in Windows Credential Manager.\n";
    return 2;
  }
  std::cout << "Stored encryption password for repo " << narrow(args.repo) << " in Windows Credential Manager.\n";
  return 0;
}

int cmd_delete_repo_encrypt_password(const Args& args) {
  if (args.repo.empty()) {
    std::cerr << "delete-repo-encrypt-password requires --repo <path>.\n";
    return 1;
  }
  if (!Recovery::DeleteRepoEncryptPassword(args.repo)) {
    std::cerr << "No stored encryption password for that repo (or delete failed).\n";
    return 1;
  }
  std::cout << "Removed encryption password for repo " << narrow(args.repo) << " from Credential Manager.\n";
  return 0;
}

int cmd_add_destination(const Args& args) {
  if (args.noReg) {
    std::cerr << "add-destination writes to the registry; use without --no-reg.\n";
    return 2;
  }
  Recovery::EnsureRecoveryRegistryKeys();
  std::wstring name = widen(args.destinationName);
  if (name.empty()) {
    std::cerr << "Use --name <label> and --repo <path> to add a backup destination (e.g. --name E-Backups --repo E:\\Backups).\n";
    return 1;
  }
  if (name.find(L'\\') != std::wstring::npos) {
    std::cerr << "Destination name cannot contain backslash. Use a label like E-Backups or NAS.\n";
    return 2;
  }
  if (args.repo.empty()) {
    std::cerr << "Use --repo <path> (local or UNC).\n";
    return 1;
  }
  if (!Recovery::AddDestination(name, args.repo)) {
    Log::Error("add-destination", "Failed to save to registry");
    std::cerr << "Failed to add destination to HKLM\\SOFTWARE\\bsafe\\Destinations.\n";
    return 2;
  }
  std::cout << "Added destination \"" << args.destinationName << "\": " << narrow(args.repo) << "\n";
  return 0;
}

int cmd_delete_destination(const Args& args) {
  if (args.noReg) {
    std::cerr << "delete-destination uses the registry; use without --no-reg.\n";
    return 2;
  }
  std::wstring name = widen(args.destinationName);
  if (name.empty()) {
    std::cerr << "Use --name <label> to delete a destination (e.g. --name E-Backups).\n";
    return 1;
  }
  if (!Recovery::DeleteDestination(name)) {
    Log::Error("delete-destination", "Failed to delete");
    std::cerr << "Failed to delete destination \"" << args.destinationName << "\" (or it did not exist).\n";
    return 2;
  }
  std::cout << "Deleted destination \"" << args.destinationName << "\".\n";
  return 0;
}

int cmd_list_destinations(const Args& args) {
  if (args.noReg) {
    std::cerr << "list-destinations reads from the registry; use without --no-reg.\n";
    return 2;
  }
  std::vector<Recovery::StoredDestination> list = Recovery::ListDestinations();
  if (args.telemetryOutput) {
    Machine::line(true, "PROTO", "2");
    Machine::key(true, "DESTINATION_COUNT", (uint64_t)list.size());
    for (const auto& d : list) {
      std::string nameUtf8 = narrow(d.name);
      std::string pathUtf8 = narrow(d.path);
      Machine::line(true, "DESTINATION", "name=" + nameUtf8 + "\tpath=" + pathUtf8);
    }
    Machine::result_ok(true);
    return 0;
  }
  if (list.empty()) {
    std::cout << "No destinations stored. Use add-destination --name <label> --repo <path>.\n";
    return 0;
  }
  for (const auto& d : list)
    std::cout << "  " << narrow(d.name) << "  " << narrow(d.path) << "\n";
  return 0;
}

int cmd_add_user(const Args& args) {
  if (args.noReg) {
    std::cerr << "add-user uses the registry; use without --no-reg.\n";
    return 2;
  }
  Recovery::EnsureRecoveryRegistryKeys();
  std::wstring name = widen(args.destinationName);
  if (name.empty()) {
    std::cerr << "Use --name <destination> to add credentials for that UNC destination (e.g. --name NAS).\n";
    return 2;
  }
  std::wstring backupPath;
  if (!Recovery::GetDestinationPath(name, backupPath) || backupPath.empty()) {
    std::cerr << "No destination named \"" << args.destinationName << "\". Run add-destination --name " << args.destinationName << " --repo <path> first.\n";
    return 2;
  }
  if (!IsUncPath(backupPath)) {
    std::cerr << "Destination \"" << args.destinationName << "\" is not a network path. Credentials are only for UNC.\n";
    return 2;
  }
  std::wstring user = normalize_credential_user(args.connectUser);
  std::wstring pass = args.connectPass;
  if (pass.empty() && !args.passwordSource.empty())
    pass = widen(GetPasswordFromSource(args.passwordSource));
  if (pass.empty()) {
    std::string line;
    if (std::getline(std::cin, line)) {
      while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
      pass = widen(line);
    }
  }
  if (user.empty() || user == L".\\") {
    std::cerr << "Use --user <DOMAIN\\username> or --user <username> (username only = local account on share).\n";
    return 2;
  }
  if (!Recovery::SetDestinationCredentials(name, user, pass)) {
    Log::Error("add-user", "Failed to store credentials");
    std::cerr << "Failed to store credentials (Credential Manager).\n";
    return 2;
  }
  std::wstring shareRoot = UncShareRoot(backupPath);
  std::cout << "Added user for \"" << args.destinationName << "\" (" << narrow(shareRoot) << "): " << narrow(user) << "\n";
  return 0;
}

int cmd_uninstall_cleanup(const Args& args) {
  (void)args;
  if (args.noReg) {
    std::cerr << "uninstall-cleanup uses Credential Manager and registry; use without --no-reg.\n";
    return 2;
  }
  Settings::DeleteAllBsafeCredentials();
  return 0;
}

static std::string normalize_plan_type(std::string t) {
  for (char& c : t) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
  if (t == "bare-metal") t = "bare_metal";
  return t;
}

static bool validate_plan_type(const std::string& t) {
  return t == "incremental" || t == "bare_metal";
}

static std::string lower_ascii(std::string v) {
  for (char& c : v) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  return v;
}

static std::string trim_copy(const std::string& s) {
  size_t b = 0;
  while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) b++;
  size_t e = s.size();
  while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) e--;
  return s.substr(b, e - b);
}

static bool is_hhmm_utc(const std::string& s) {
  if (s.size() != 5 || s[2] != ':') return false;
  if (s[0] < '0' || s[0] > '2' || s[1] < '0' || s[1] > '9' ||
      s[3] < '0' || s[3] > '5' || s[4] < '0' || s[4] > '9') return false;
  const int hh = (s[0] - '0') * 10 + (s[1] - '0');
  return hh >= 0 && hh <= 23;
}

static bool is_weekly_spec_utc(const std::string& s) {
  const size_t at = s.find('@');
  if (at == std::string::npos) return false;
  const std::string day = lower_ascii(s.substr(0, at));
  const std::string timePart = s.substr(at + 1);
  if (!(day == "mon" || day == "tue" || day == "wed" || day == "thu" ||
        day == "fri" || day == "sat" || day == "sun")) {
    return false;
  }
  return is_hhmm_utc(timePart);
}

static bool is_custom_spec_utc(const std::string& s) {
  const size_t at1 = s.find('@');
  if (at1 == std::string::npos) return false;
  const size_t at2 = s.find('@', at1 + 1);
  if (at2 == std::string::npos) return false;
  const std::string daysStr = lower_ascii(s.substr(0, at1));
  const std::string interval = lower_ascii(s.substr(at1 + 1, at2 - (at1 + 1)));
  const std::string window = s.substr(at2 + 1);
  if (daysStr.empty()) return false;
  static const char* const weekdays[] = { "mon", "tue", "wed", "thu", "fri", "sat", "sun" };
  std::string d = daysStr;
  size_t pos = 0;
  bool any = false;
  while (pos < d.size()) {
    size_t comma = d.find(',', pos);
    std::string part = (comma == std::string::npos) ? d.substr(pos) : d.substr(pos, comma - pos);
    while (!part.empty() && part.back() == ' ') part.pop_back();
    while (!part.empty() && part.front() == ' ') part.erase(0, 1);
    bool ok = false;
    for (const char* w : weekdays) if (part == w) { ok = true; any = true; break; }
    if (!ok && !part.empty()) return false;
    pos = (comma == std::string::npos) ? d.size() : comma + 1;
  }
  if (!any) return false;
  if (interval != "1h" && interval != "2h" && interval != "4h" && interval != "6h" &&
      interval != "12h" && interval != "24h") return false;
  const size_t dash = window.find('-');
  if (dash == std::string::npos || dash == 0 || dash + 1 >= window.size()) return false;
  return is_hhmm_utc(trim_copy(window.substr(0, dash))) && is_hhmm_utc(trim_copy(window.substr(dash + 1)));
}

static bool apply_schedule_args_to_plan(const Args& args, Recovery::BackupPlan& p, bool isUpdate) {
  const bool hasMode = !args.scheduleMode.empty();
  const bool hasTime = !args.scheduleTimeUtc.empty();
  if (!hasMode && !hasTime) return true;

  std::string mode = hasMode ? lower_ascii(args.scheduleMode) : lower_ascii(p.scheduleMode);
  std::string timeSpec = hasTime ? args.scheduleTimeUtc : p.scheduleTimeUtc;
  if (mode.empty()) mode = "none";

  if (mode == "none") {
    timeSpec.clear();
  } else if (mode == "daily") {
    if (!is_hhmm_utc(timeSpec)) {
      std::cerr << (isUpdate ? "plan-update" : "plan-add")
                << " daily schedule requires --schedule-time HH:MM (UTC).\n";
      return false;
    }
  } else if (mode == "weekly") {
    if (!is_weekly_spec_utc(timeSpec)) {
      std::cerr << (isUpdate ? "plan-update" : "plan-add")
                << " weekly schedule requires --schedule-time day@HH:MM (UTC), e.g. mon@02:30.\n";
      return false;
    }
  } else if (mode == "custom") {
    if (!is_custom_spec_utc(timeSpec)) {
      std::cerr << (isUpdate ? "plan-update" : "plan-add")
                << " custom schedule requires --schedule-time days@interval@HH:MM-HH:MM (e.g. mon,tue@2h@06:00-18:00).\n";
      return false;
    }
  } else {
    std::cerr << (isUpdate ? "plan-update" : "plan-add")
              << " --schedule-mode must be one of: none, daily, weekly, custom.\n";
    return false;
  }

  p.scheduleMode = mode;
  p.scheduleTimeUtc = timeSpec;
  return true;
}

static void remember_scheduler_repo(const fs::path& repoRoot) {
  const wchar_t* schedulerPath = L"SOFTWARE\\bsafe\\Scheduler";
  const wchar_t* reposPath = L"SOFTWARE\\bsafe\\Scheduler\\Repos";
  const std::wstring normalized = repoRoot.wstring();
  if (normalized.empty()) return;

  std::set<std::wstring> existing;
  {
    HKEY h = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, reposPath, 0, KEY_READ, &h) == ERROR_SUCCESS) {
      wchar_t buf[32768] = {};
      DWORD type = 0, cb = sizeof(buf);
      if (RegQueryValueExW(h, L"Repos", nullptr, &type, (BYTE*)buf, &cb) == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ)) {
        std::wistringstream in(buf);
        std::wstring line;
        while (std::getline(in, line)) {
          while (!line.empty() && (line.back() == L'\r' || line.back() == L'\n' || line.back() == L' ' || line.back() == L'\t')) line.pop_back();
          while (!line.empty() && (line.front() == L' ' || line.front() == L'\t')) line.erase(0, 1);
          if (!line.empty()) existing.insert(line);
        }
      }
      RegCloseKey(h);
    }
  }
  if (existing.find(normalized) != existing.end()) return;

  existing.insert(normalized);
  std::wostringstream o;
  for (const auto& r : existing) o << r << L"\n";
  std::wstring val = o.str();

  HKEY hScheduler = nullptr;
  if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, schedulerPath, 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr, &hScheduler, nullptr) != ERROR_SUCCESS) return;
  RegCloseKey(hScheduler);

  HKEY h = nullptr;
  if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, reposPath, 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr, &h, nullptr) != ERROR_SUCCESS) return;
  RegSetValueExW(h, L"Repos", 0, REG_SZ, (const BYTE*)val.c_str(), (DWORD)((val.size() + 1) * sizeof(wchar_t)));
  RegCloseKey(h);
}

static bool load_or_create_default_plan(const fs::path& repoRoot) {
  Recovery::BackupPlan def;
  return Recovery::EnsureDefaultPlanInRepo(repoRoot, &def);
}

int cmd_plan_add(const Args& args) {
  fs::path repoRoot(args.repo);
  if (repoRoot.empty()) {
    std::cerr << "plan-add requires --repo <path>.\n";
    return 1;
  }
  if (!Recovery::ConnectUncRepoIfNeeded(repoRoot)) {
    std::cerr << "Cannot access repo (UNC path requires credentials).\n";
    return 1;
  }
  std::string planType = normalize_plan_type(args.planType.empty() ? "incremental" : args.planType);
  if (!validate_plan_type(planType)) {
    std::cerr << "Unknown --plan-type. Use incremental or bare_metal.\n";
    return 1;
  }
  ensure_dir(repoRoot);
  (void)load_or_create_default_plan(repoRoot);

  std::string planName = args.destinationName;
  if (planName.empty()) {
    planName = Recovery::GenerateUniquePlanName(repoRoot, "default");
  } else if (Recovery::PlanExistsInRepo(repoRoot, planName)) {
    std::cerr << "A plan named \"" << planName << "\" already exists in this repo. Choose a different name.\n";
    return 1;
  }

  Recovery::BackupPlan p;
  p.name = planName;
  p.type = planType;
  p.keepDays = args.keepDaysExplicit ? args.keepDays : 90;
  p.keepLatest = args.keepLatest;
  p.enabled = true;
  p.encrypt = args.encrypt;
  p.noVss = args.noVss;
  p.includeTransient = args.includeTransient;
  p.hasDisk = args.hasDisk;
  p.diskIndex = args.diskIndex;
  p.volume = args.volume;
  p.repoPath = repoRoot.wstring();
  if (!apply_schedule_args_to_plan(args, p, false)) return 1;
  if (p.type == "bare_metal" && !p.hasDisk) {
    std::cerr << "bare_metal plan requires --disk <N>.\n";
    return 1;
  }
  if (!Recovery::UpsertPlanInRepo(repoRoot, p)) {
    std::cerr << "Failed to save plan to repo database file.\n";
    return 2;
  }
  remember_scheduler_repo(repoRoot);
  std::cout << "Added plan \"" << p.name << "\" type=" << p.type
            << " repo=" << narrow(p.repoPath) << "\n";
  return 0;
}

int cmd_plan_update(const Args& args) {
  fs::path repoRoot(args.repo);
  if (repoRoot.empty()) {
    std::cerr << "plan-update requires --repo <path>.\n";
    return 1;
  }
  if (args.destinationName.empty()) {
    std::cerr << "plan-update requires --name <plan-name>.\n";
    return 1;
  }
  if (!Recovery::ConnectUncRepoIfNeeded(repoRoot)) {
    std::cerr << "Cannot access repo (UNC path requires credentials).\n";
    return 1;
  }
  Recovery::BackupPlan p;
  if (!Recovery::GetPlanFromRepo(repoRoot, args.destinationName, p)) {
    std::cerr << "Plan \"" << args.destinationName << "\" not found.\n";
    return 1;
  }
  if (!args.planType.empty()) {
    std::string t = normalize_plan_type(args.planType);
    if (!validate_plan_type(t)) {
      std::cerr << "Unknown --plan-type. Use incremental or bare_metal.\n";
      return 1;
    }
    p.type = t;
  }
  if (args.keepDaysExplicit) p.keepDays = args.keepDays;
  if (args.hasDisk) { p.hasDisk = true; p.diskIndex = args.diskIndex; }
  if (!args.volume.empty()) p.volume = args.volume;
  if (args.encryptSpecified) p.encrypt = args.encrypt;
  if (args.noVssSpecified) p.noVss = args.noVss;
  if (args.transientSettingSpecified) p.includeTransient = args.includeTransient;
  if (!apply_schedule_args_to_plan(args, p, true)) return 1;
  if (p.type == "bare_metal" && !p.hasDisk) {
    std::cerr << "bare_metal plan requires --disk <N>.\n";
    return 1;
  }
  if (!Recovery::UpsertPlanInRepo(repoRoot, p)) {
    std::cerr << "Failed to update plan.\n";
    return 2;
  }
  remember_scheduler_repo(repoRoot);
  std::cout << "Updated plan \"" << p.name << "\".\n";
  return 0;
}

int cmd_plan_delete(const Args& args) {
  fs::path repoRoot(args.repo);
  if (repoRoot.empty()) {
    std::cerr << "plan-delete requires --repo <path>.\n";
    return 1;
  }
  if (args.destinationName.empty()) {
    std::cerr << "plan-delete requires --name <plan-name>.\n";
    return 1;
  }
  if (!Recovery::ConnectUncRepoIfNeeded(repoRoot)) {
    std::cerr << "Cannot access repo (UNC path requires credentials). Run add-user --name <destination> --user <user> [--pass <pass>] for this share, or set credentials in the GUI (Manage > Destinations).\n";
    return 1;
  }
  if (!Recovery::DeletePlanFromRepo(repoRoot, args.destinationName)) {
    std::cerr << "Plan \"" << args.destinationName << "\" not found or could not be removed (repo database unreadable or plan name mismatch).\n";
    return 1;
  }
  std::cout << "Deleted plan \"" << args.destinationName << "\".\n";
  return 0;
}

int cmd_plan_list(const Args& args) {
  fs::path repoRoot(args.repo);
  if (repoRoot.empty()) {
    std::cerr << "plan-list requires --repo <path>.\n";
    return 1;
  }
  if (!Recovery::ConnectUncRepoIfNeeded(repoRoot)) {
    std::cerr << "Cannot access repo (UNC path requires credentials).\n";
    return 1;
  }
  std::vector<Recovery::BackupPlan> plans;
  bool listOk = Recovery::ListPlansFromRepo(repoRoot, plans);
  if (!listOk) {
    if (args.telemetryOutput) {
      Machine::line(true, "PROTO", "2");
      Machine::key(true, "PLAN_COUNT", (uint64_t)0);
      Machine::result_fail(true, "Could not read repo database.");
    } else {
      std::cerr << "Could not read repo database.\n";
    }
    return 1;
  }
  if (args.telemetryOutput) {
    Machine::line(true, "PROTO", "2");
    Machine::key(true, "REPO", narrow(repoRoot.wstring()));
    Machine::key(true, "PLAN_COUNT", (uint64_t)plans.size());
    for (const auto& p : plans) {
      std::ostringstream rest;
      rest << "name=" << p.name
           << "\trepo=" << narrow(p.repoPath)
           << "\tenabled=" << (p.enabled ? "1" : "0")
           << "\ttype=" << p.type
           << "\tschedule_mode=" << (p.scheduleMode.empty() ? "none" : p.scheduleMode)
           << "\tschedule_time_utc=" << (p.scheduleTimeUtc.empty() ? "" : p.scheduleTimeUtc)
           << "\tvolume=" << (p.volume.empty() ? "" : narrow(p.volume))
           << "\tdisk=" << (p.hasDisk ? std::to_string(p.diskIndex) : "")
           << "\tkeep_days=" << p.keepDays
           << "\tkeep_latest=" << (p.keepLatest ? "1" : "0")
           << "\tencrypt=" << (p.encrypt ? "1" : "0")
           << "\tinclude_transient=" << (p.includeTransient ? "1" : "0");
      Machine::line(true, "PLAN", rest.str());
    }
    Machine::result_ok(true);
    return 0;
  }
  if (plans.empty()) {
    std::cout << "No plans configured.\n";
    return 0;
  }
  for (const auto& p : plans) {
    std::cout << "  " << p.name << "  type=" << p.type
              << "  repo=" << narrow(p.repoPath)
              << "  enabled=" << (p.enabled ? "yes" : "no") << "\n";
    std::cout << "    schedule: mode=" << (p.scheduleMode.empty() ? "none" : p.scheduleMode)
              << " time_utc=" << (p.scheduleTimeUtc.empty() ? "-" : p.scheduleTimeUtc) << "\n";
    if (p.hasDisk) std::cout << "    disk: " << p.diskIndex << "\n";
    if (!p.volume.empty()) std::cout << "    volume: " << narrow(p.volume) << "\n";
    std::cout << "    transient files: " << (p.includeTransient ? "included" : "excluded") << "\n";
  }
  return 0;
}

int cmd_plan_run(const Args& args) {
  fs::path repoRoot(args.repo);
  if (repoRoot.empty()) {
    std::cerr << "plan-run requires --repo <path>.\n";
    return 1;
  }
  if (args.destinationName.empty() && args.planName.empty()) {
    std::cerr << "plan-run requires --name <plan-name> or --plan <plan-name>.\n";
    return 1;
  }
  std::string name = args.destinationName.empty() ? args.planName : args.destinationName;
  Recovery::BackupPlan p;
  if (!Recovery::GetPlanFromRepo(repoRoot, name, p)) {
    std::cerr << "Plan \"" << name << "\" not found.\n";
    return 1;
  }
  Args runArgs = args;
  runArgs.planName = p.name;
  runArgs.repo = p.repoPath.empty() ? repoRoot.wstring() : p.repoPath;
  runArgs.hasDisk = p.hasDisk;
  runArgs.diskIndex = p.diskIndex;
  if (!p.volume.empty()) runArgs.volume = p.volume;
  runArgs.keepDays = p.keepDays;
  runArgs.keepLatest = p.keepLatest;
  runArgs.keepDaysExplicit = true;
  return cmd_backup(runArgs);
}
