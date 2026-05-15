#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace BsafeCore {

struct ExecResult {
  int exitCode = -1;
  std::string output;
  std::string error;
  bool timedOut = false;
};

std::wstring GetBsafeExePath();
ExecResult RunBsafe(const std::vector<std::wstring>& args, uint32_t timeoutMs = 300000);
ExecResult RunBsafeStream(const std::vector<std::wstring>& args,
                          const std::function<void(const std::string&)>& onStdoutLine,
                          uint32_t timeoutMs = 300000,
                          const std::function<bool()>& shouldCancel = {});

// Convenience wrappers for common management flows.
ExecResult SetServer(const std::wstring& serverUrl, const std::wstring& apiKey, bool dontVerifyCert);
ExecResult LicenseActivate(const std::wstring& repo, const std::wstring& serverUrl, const std::wstring& licenseKey, bool dontVerifyCert);
ExecResult LicenseRefresh(const std::wstring& repo, const std::wstring& serverUrl, bool dontVerifyCert);
ExecResult LicenseStatus(const std::wstring& repo);
struct LicensePolicySnapshot {
  bool activated = false;
  std::string planId;
  std::string planName;
  bool canRemoteCommand = false;
  bool canBareMetal = false;
  bool canDelta = false;
  bool canEncryption = false;
  uint64_t maxRepoBytes = 0;
  std::string renewalDate;
  // Real license expiry distinct from the short-lived token expiry. Empty
  // when license has no expiry (perpetual / active subscription). Used by
  // the agent UI to render "Trial expires in N days" banners.
  std::string licenseExpiresAt;
};
LicensePolicySnapshot GetLicensePolicy(const std::wstring& repo);
ExecResult LicenseClearCache();
ExecResult AddDestination(const std::wstring& name, const std::wstring& repoPath);
ExecResult ListDestinations();
bool DeleteDestination(const std::wstring& name);
bool SetDestinationCredentials(const std::wstring& name, const std::wstring& user, const std::wstring& password);
bool GetDestinationCredentialsUser(const std::wstring& name, std::string& outUser);
ExecResult PlanAdd(const std::wstring& repo, const std::wstring& name, const std::wstring& type, int keepDays, const std::wstring& volume,
                   const std::wstring& scheduleMode, const std::wstring& scheduleTimeUtc, bool encrypt = false, bool noVss = false, bool includeTransient = false);
ExecResult PlanList(const std::wstring& repo);

// For plan_run IPC: ensures UNC/local repo is reachable and the named plan exists in bsafe.bst before reporting success.
// On failure, outError is a user-facing message (same themes as PlanList / plan-add).
bool ValidatePlanRunPrerequisites(const std::wstring& repo, const std::string& planNameUtf8, std::string& outError);

// Ensures the current process has a network connection to a UNC repo (using stored credentials).
// If uncUser is non-empty, uses uncUser/uncPassword for the share root (Recover IPC); otherwise stored credentials.
// Returns true if repo is local, or connection succeeded or was already present. Call before PlanList for UNC repos.
bool EnsureRepoConnected(const std::wstring& repo, const std::wstring& uncUser = L"",
                         const std::wstring& uncPassword = L"");

// Repo status in-process (no CLI spawn). Same data as "status --repo <path> --telemetry" for GUI: manifest count and last run.
struct RepoStatusResult {
  bool ok = false;
  std::string errorMessage;
  uint64_t manifestCount = 0;
  uint64_t diskManifestCount = 0;
  std::string lastOp;
  std::string lastResult;
  std::string lastStarted;
  std::string lastFinished;
  std::string lastDuration;
  std::string lastError;
};
RepoStatusResult GetRepoStatus(const std::wstring& repo, const std::wstring& uncUser = L"",
                               const std::wstring& uncPassword = L"");

// JSON for Recover UI: identity + latest manifest meta + GetRepoStatus. Read in the service process (e.g. Local System).
// On failure returns {"ok":false,"error":"..."}; on success {"ok":true,...} with optional string fields.
std::string GetRecoverRepoPreviewJson(const std::wstring& repo, const std::wstring& uncUser = L"",
                                      const std::wstring& uncPassword = L"");

// List snapshots in-process (no CLI spawn). Returns ENTRY/DISK lines in same format as list --telemetry.
// Use when run_cli may fail (e.g. service vs user drive mapping). includeDisks=true adds disk manifests.
std::string ListSnapshots(const std::wstring& repo, bool includeDisks = true, const std::wstring& uncUser = L"",
                          const std::wstring& uncPassword = L"");

// List volumes contained in a disk manifest (.bdm). Returns tab-separated lines:
//   VOL\t<manifest_bsm>\t<volume_label>\t<fs>\t<start>\t<source_size>\t<backup_stored>
std::string ListDiskVolumes(const std::wstring& repo, const std::string& bdmFilename,
                            const std::wstring& uncUser = L"", const std::wstring& uncPassword = L"");

// Enumerate this machine's mounted drives and optional physical disk indices (for Manager plan UI).
// JSON array of objects: {"value":"C:","label":"C: (NTFS) ~100 GB"}, {"value":"disk:0","label":"Physical disk 0"}, ...
std::string ListLocalMountedVolumesJson();

// Stored backup path (registry) and share credentials (Credential Manager).
std::string GetBackupPath();
bool SetBackupPath(const std::wstring& path);
bool SetBackupCredentials(const std::wstring& user, const std::wstring& password);
bool GetBackupCredentialsUser(std::string& outUser);  // user only; password not returned for security

// True when repo has the repo.encrypted marker (chunk encryption at rest / encrypted DB).
bool RepoHasEncryptionMarker(const std::wstring& repoRoot);

// Repo encryption password (Windows Credential Manager + registry DPAPI fallback). For scheduled encrypted backups.
// GetRepoEncryptPassword returns plaintext into outPassword on success; callers that handle secrets should
// wipe the buffer after use (e.g. SecureZeroMemory on wchar_t data).
bool GetRepoEncryptPassword(const std::wstring& repoPath, std::wstring& outPassword);
bool SetRepoEncryptPassword(const std::wstring& repoPath, const std::wstring& password);
bool HasRepoEncryptPassword(const std::wstring& repoPath);
bool DeleteRepoEncryptPassword(const std::wstring& repoPath);

}  // namespace BsafeCore
