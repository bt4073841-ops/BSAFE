#include "bsafe_net.h"
#include "bsafe_common.h"
#include "bsafe_recovery.h"

#include <windows.h>
#include <winnetwk.h>

#pragma comment(lib, "Mpr.lib")

void ConnectIfRequested(const Args& args) {
  if (args.connectPath.empty()) return;
  if (!IsUncPath(args.connectPath)) throw std::runtime_error("--connect must be a UNC path like \\\\server\\share");

  // If the share is already reachable (e.g. previous CLI invocation in the same
  // service session connected), skip reconnection to avoid 1219 credential conflicts.
  WIN32_FILE_ATTRIBUTE_DATA fa{};
  if (GetFileAttributesExW(args.connectPath.c_str(), GetFileExInfoStandard, &fa))
    return;

  WNetCancelConnection2W(args.connectPath.c_str(), 0, TRUE);

  NETRESOURCEW nr{};
  nr.dwType = RESOURCETYPE_DISK;
  nr.lpRemoteName = const_cast<LPWSTR>(args.connectPath.c_str());

  std::wstring connectUser = UncUserNameForWNet(args.connectPath, args.connectUser);
  const wchar_t* user = connectUser.empty() ? nullptr : connectUser.c_str();
  const wchar_t* pass = args.connectPass.empty() ? nullptr : args.connectPass.c_str();

  DWORD rc = WNetAddConnection2W(&nr, pass, user, 0);
  if (rc == NO_ERROR) return;
  if (rc == ERROR_ALREADY_ASSIGNED || rc == ERROR_DEVICE_ALREADY_REMEMBERED) return;

  if (rc == ERROR_SESSION_CREDENTIAL_CONFLICT) {
    WNetCancelConnection2W(args.connectPath.c_str(), 0, TRUE);
    // Also cancel server-level session (\\server) which may hold conflicting creds.
    auto pos = args.connectPath.find(L'\\', 2);
    if (pos != std::wstring::npos) {
      auto serverOnly = args.connectPath.substr(0, pos);
      WNetCancelConnection2W(serverOnly.c_str(), 0, TRUE);
    }
    Sleep(50);
    rc = WNetAddConnection2W(&nr, pass, user, 0);
    if (rc == NO_ERROR || rc == ERROR_ALREADY_ASSIGNED || rc == ERROR_DEVICE_ALREADY_REMEMBERED) return;
  }
  throw std::runtime_error("WNetAddConnection2 failed: " + std::to_string(rc));
}

void ResolveRepoAndConnect(Args& args) {
  if (args.noReg) {
    if (args.repo.empty() && !args.destination.empty())
      throw std::runtime_error("--no-reg requires explicit --repo (cannot use --destination)");
    if (args.repo.empty()) return;
    if (!IsUncPath(args.repo)) return;
    if (!args.connectPath.empty()) {
      ConnectIfRequested(args);
      return;
    }
    throw std::runtime_error("--no-reg with UNC repo requires explicit --connect (and --user/--pass if needed)");
  }
  if (args.repo.empty()) {
    if (!args.destination.empty())
      Recovery::GetDestinationPath(widen(args.destination), args.repo);
    if (args.repo.empty())
      Recovery::GetBackupPath(args.repo);
  }
  if (args.repo.empty()) return;
  if (!IsUncPath(args.repo)) return;
  if (!args.connectPath.empty()) {
    ConnectIfRequested(args);
    return;
  }
  std::wstring shareRoot = UncShareRoot(args.repo);
  if (shareRoot.empty()) return;
  std::wstring user, pass;
  if (!args.destination.empty() &&
      Recovery::GetCredentialsForDestination(widen(args.destination), user, pass)) {
    // Found by destination name (e.g. Dest:NAS); use it.
  } else if (!Recovery::GetCredentialsForShareRoot(shareRoot, user, pass) &&
             !Recovery::GetCredentialsForRepoPath(args.repo, user, pass) &&
             !Recovery::GetBackupCredentials(user, pass)) {
    return;
  }
  args.connectPath = shareRoot;
  args.connectUser = user;
  args.connectPass = pass;
  ConnectIfRequested(args);
}
