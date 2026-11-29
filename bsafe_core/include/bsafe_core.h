#pragma once

#include <cstdint>
#include <functional>
#include <memory>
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
ExecResult LicenseRefresh(const std::wstring& repo, const std::wstring& serverUrl, bool dontVerifyCert,
                          bool* outServerRejected = nullptr);
ExecResult LicenseStatus(const std::wstring& repo);
struct LicensePolicySnapshot {
  bool activated = true;
  std::string planId = "community";
  std::string planName = "Community";
  bool canRemoteCommand = true;
  bool canBareMetal = true;
  bool canDelta = true;
  bool canEncryption = true;
  uint64_t maxRepoBytes = 0;
  std::string renewalDate;
  // Real license expiry distinct from the short-lived token expiry. Empty
  // when license has no expiry (perpetual / active subscription). Used by
  // the agent UI to render "Trial expires in N days" banners.
  std::string licenseExpiresAt;
  // From licensing site activate/refresh JSON (Admin → Check interval).
  std::string nextCheckAtUtc;
  uint32_t checkIntervalHours = 0;
};
LicensePolicySnapshot GetLicensePolicy(const std::wstring& repo);
// Same gate backup/scheduler use (strict token + grace). UI badge must match this.
bool IsLicenseEnforcementPassing(const std::wstring& repo, std::string* outError = nullptr);
bool IsLicenseRefreshDue(const std::wstring& repo);
ExecResult LicenseClearCache();
ExecResult AddDestination(const std::wstring& name, const std::wstring& repoPath);
ExecResult ListDestinations();
bool DeleteDestination(const std::wstring& name);
bool SetDestinationCredentials(const std::wstring& name, const std::wstring& user, const std::wstring& password);
bool GetDestinationCredentialsUser(const std::wstring& name, std::string& outUser);
ExecResult PlanAdd(const std::wstring& repo, const std::wstring& name, const std::wstring& type, int keepDays, const std::wstring& volume,
                   const std::wstring& scheduleMode, const std::wstring& scheduleTimeUtc, bool encrypt = false, bool noVss = false, bool includeTransient = false);
ExecResult PlanList(const std::wstring& repo);
ExecResult PlanDelete(const std::wstring& repo, const std::wstring& name);

// For plan_run IPC: ensures UNC/local repo is reachable and the named plan exists in bsafe.bst before reporting success.
// On failure, outError is a user-facing message (same themes as PlanList / plan-add).
bool ValidatePlanRunPrerequisites(const std::wstring& repo, const std::string& planNameUtf8, std::string& outError);

// Ensures the current process has a network connection to a UNC repo (using stored credentials).
// If uncUser is non-empty, uses uncUser/uncPassword for the share root (Recover IPC); otherwise stored credentials.
// Returns true if repo is local, or connection succeeded or was already present. Call before PlanList for UNC repos.
bool EnsureRepoConnected(const std::wstring& repo, const std::wstring& uncUser = L"",
                         const std::wstring& uncPassword = L"");

// Recover IPC: merge explicit unc_user/pass, named backup destination, then repo-path / share-root stored creds.
void ResolveUncCredentials(const std::wstring& repo, const std::wstring& explicitUser,
                           const std::wstring& explicitPass, const std::wstring& destinationName,
                           std::wstring& outUser, std::wstring& outPass);

// RAII: install in-process repo DB password for encrypted bsafe.bse reads (service IPC / preview).
class RepoEncryptPasswordScope {
 public:
  RepoEncryptPasswordScope(const std::wstring& repo, const std::string& passwordUtf8 = {});
  ~RepoEncryptPasswordScope();
  bool active() const { return active_; }

 private:
  bool active_ = false;
};

// Optional repo password and/or offline recovery escrow (.bsescrow + recovery passphrase).
struct RepoCryptoUnlockParams {
  std::string passwordUtf8;
  std::wstring escrowFilePath;
  std::string recoveryPasswordUtf8;
  std::wstring escrowBindingRepoPath;
};

// Applies escrow unlock when escrowFilePath is set; otherwise password / stored Credential Manager password.
class RepoCryptoUnlockScope {
 public:
  RepoCryptoUnlockScope(const std::wstring& repo, const RepoCryptoUnlockParams& params = {});
  ~RepoCryptoUnlockScope();
  RepoCryptoUnlockScope(const RepoCryptoUnlockScope&) = delete;
  RepoCryptoUnlockScope& operator=(const RepoCryptoUnlockScope&) = delete;
  bool active() const { return active_; }

 private:
  bool active_ = false;
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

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

// Result of a destination access test run IN THE SERVICE PROCESS (Local System),
// i.e. the same security context that scheduled backups run under. This is the
// truthful test: the interactive desktop user may be able to reach a UNC share
// that the service cannot (or vice versa), which is a common "the backup ran
// once but now the app can't see the repo" failure. Each field is independently
// meaningful so the UI can show a checklist.
struct DestinationTestResult {
  bool reachable = false;          // path exists / UNC share connected with creds
  bool writable = false;           // created + wrote + read back + deleted a temp file
  bool isExistingRepo = false;     // bsafe.bst or bsafe.bse already present
  bool encrypted = false;          // repo.encrypted marker present
  bool hasStoredPassword = false;  // an encryption password is stored for this repo
  bool encryptionUnlockOk = false; // stored password actually decrypts the repo DB
  std::string message;             // single-line human summary
};

// Test whether THIS machine's service account can reach, write to, and (if
// encrypted) unlock the repo at `repo`. uncUser/uncPassword are optional
// overrides for UNC shares; when empty, stored destination/share credentials
// are used (same resolution order as a real backup).
DestinationTestResult TestDestinationAccess(const std::wstring& repo,
                                            const std::wstring& uncUser = L"",
                                            const std::wstring& uncPassword = L"");

// Record a backup outcome into the repo's bsafe.bst <last_run> summary WITHOUT
// triggering any JSON report, Event Log, HTTP push, or email. The service calls
// this after it has to terminate a backup child (watchdog kill): the engine was
// force-killed before it could write its own report, so the repo's last-run
// record would otherwise keep showing the previous successful run. Existing
// machine/volume/planType fields are preserved when not supplied. Returns true
// on success. result is typically "failure".
bool RecordBackupOutcomeToBst(const std::wstring& repo, const std::string& operation,
                              const std::string& result, const std::string& planName,
                              const std::string& volume, const std::string& startedUtc,
                              const std::string& finishedUtc, uint64_t durationSeconds,
                              uint64_t bytesProcessed, const std::string& errorMessage);

// Push the repo's persisted <last_run> to the Manager (HTTP POST /api/report).
// Returns 1 when a report was pushed, 0 when skipped or failed.
int PushLastRunReportHttp(const std::wstring& repo);

// Push <last_run> for every repo in repos. Returns count of reports pushed.
int PushLastRunReportsForRepos(const std::vector<std::wstring>& repos);

// JSON for Recover UI: identity + latest manifest meta + GetRepoStatus. Read in the service process (e.g. Local System).
// On failure returns {"ok":false,"error":"..."}; on success {"ok":true,...} with optional string fields.
std::string GetRecoverRepoPreviewJson(const std::wstring& repo, const std::wstring& uncUser = L"",
                                      const std::wstring& uncPassword = L"",
                                      const RepoCryptoUnlockParams& crypto = {});

// List snapshots in-process (no CLI spawn). Returns ENTRY/DISK lines in same format as list --telemetry.
// Use when run_cli may fail (e.g. service vs user drive mapping). includeDisks=true adds disk manifests.
std::string ListSnapshots(const std::wstring& repo, bool includeDisks = true, const std::wstring& uncUser = L"",
                          const std::wstring& uncPassword = L"", const RepoCryptoUnlockParams& crypto = {});

// List volumes contained in a disk manifest (.bdm). Returns tab-separated lines:
//   VOL\t<manifest_bsm>\t<volume_label>\t<fs>\t<start>\t<source_size>\t<backup_stored>
std::string ListDiskVolumes(const std::wstring& repo, const std::string& bdmFilename,
                            const std::wstring& uncUser = L"", const std::wstring& uncPassword = L"",
                            const RepoCryptoUnlockParams& crypto = {});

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
