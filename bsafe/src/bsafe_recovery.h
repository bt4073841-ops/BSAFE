#pragma once

#include "bsafe_common.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace Recovery {

// Same UNC/path normalization Windows Credential Manager uses for RepoEncrypt keys (escrow binding + docs).
std::wstring NormalizeRepoRootCredKeyUtf16(const std::wstring& repoPath);
// Process-wide decrypted repo chunk/BSE key from escrow (32 bytes); cleared explicitly or on Clear.
void PushRepoDecryptKeyOverride(const uint8_t* key32);
void ClearRepoDecryptKeyOverride();
/** Copies override key into out when active (thread-safe); returns whether override is installed. */
bool PeekRepoDecryptKeyOverride(std::array<uint8_t, 32>& out);

// Named destination: name -> path (local or UNC). Stored under HKLM\SOFTWARE\bsafe\Destinations\<Name>.
struct StoredDestination {
  std::wstring name;
  std::wstring path;
};

struct BackupPlan {
  std::string name;           // unique in repo (default, daily-c, rescue-data, ...)
  std::string type;           // bare_metal | incremental
  std::wstring repoPath;      // effective repo for this plan
  bool hasDisk = false;       // bare_metal target by disk
  uint32_t diskIndex = 0;     // first PhysicalDriveN index when hasDisk=true (legacy)
  std::vector<uint32_t> diskIndices; // bare_metal: one or more PhysicalDrive indices
  std::wstring volume;        // incremental: C:,D:  bare_metal: disk:0,disk:1
  uint32_t keepDays = 90;
  bool keepLatest = true;
  bool enabled = true;
  bool encrypt = false;       // store chunk payloads encrypted at rest (AES-256-GCM)
  bool noVss = false;         // skip VSS; read volume live (for USB/removable drives)
  bool includeTransient = false; // include transient OS files/paths normally excluded from backups
  std::string scheduleMode;   // none | daily | weekly
  std::string scheduleTimeUtc; // HH:MM or day@HH:MM (weekly: mon@02:00)
};

// Parse/normalize plan.volume (comma-separated C:,D: or disk:0,disk:1).
void ApplyVolumeFieldToPlan(BackupPlan& p);
std::vector<uint32_t> GetPlanDiskIndices(const BackupPlan& p);

struct BackupExcludePolicy {
  bool noTransient = false;
  std::vector<int> excludeIds;
  std::vector<std::string> excludePaths;
};

struct MachineDetails {
  std::wstring computerName;
  std::wstring computerNamePhysicalNetBIOS;
  std::wstring domainName;
  std::wstring dnsHostName;
  std::wstring captureTimeIso;
  std::wstring osProductName;   // RtlGetVersion + EditionID / ProductName (accurate generation + edition for bsafe.bst)
  std::wstring osDisplayVersion; // e.g. "23H2", "22H2"
  std::wstring osBuild;         // e.g. "22631.2715" (CurrentBuild.UBR)
  std::wstring networkAdapters;  // newline-separated lines: "description\tMAC\tip1,ip2,..." per adapter
  std::wstring gpus;             // newline-separated lines: "name\ttype" per GPU (type = vendor e.g. NVIDIA, AMD, Intel)
  std::wstring bootType;        // "Firmware\tDiskStyle" e.g. "UEFI\tGPT" or "BIOS\tMBR" (boot volume's disk)
  // Physical disks, volumes, system volume, EFI partition (always captured by put-details)
  std::wstring physicalDisks;   // newline-separated "Index\tStyle\tSize\tMounts" e.g. "0\tGPT\t512G\tC:, D:"
  std::wstring volumes;         // newline-separated "Mount\tFS\tSizeBytes\tDiskIndex" e.g. "C:\tNTFS\t256G\t0"
  std::wstring systemVolume;    // drive/volume where Windows lives e.g. "C:"
  std::wstring efiPartition;    // if UEFI: "DiskN PartM" or mount; empty if BIOS
  std::wstring motherboardManufacturer;
  std::wstring motherboardProduct;   // model
  std::wstring motherboardSerial;
  std::wstring latestManifest;       // when loading from bsafe.bst: manifest filename from <latest> (e.g. MACHINE-C_-20260212.bsm)
};

// Capture current machine identity (computer name, domain, network adapters with MAC and IP, GPUs, boot type).
// When includeDisks is true (always for put-details), also captures physical disks, volumes, system volume, and EFI partition.
bool CaptureMachineDetails(MachineDetails& out, bool includeDisks = false);

// Save/load details only in repo (bsafe.bst at repo root). Not stored in registry.
// Save to repo as bsafe.bst at repo root (XML: latest, identity, motherboard, boot, NICs, GPUs, disks, volumes).
// If backupState is non-empty (e.g. "backing_up"), writes <backup_state> so bst reflects backup progress.
bool SaveDetailsToRepo(const fs::path& repoRoot, const MachineDetails& d, const std::string& backupState = "");
bool LoadDetailsFromRepo(const fs::path& repoRoot, MachineDetails& out);
fs::path RepoDatabasePath(const fs::path& repoRoot);
bool ReadRepoDatabaseXml(const fs::path& repoRoot, std::string& xmlOut);
bool WriteRepoDatabaseXml(const fs::path& repoRoot, const std::string& xml);
void SetRepoPasswordSourceForBst(const std::string& passwordSource);
bool ReadBitLockerKeysFromRepo(const fs::path& repoRoot, std::vector<std::string>& outEntries);
bool UpdateBitLockerKeysInRepo(const fs::path& repoRoot, const std::vector<std::string>& entries);

// bsafe.bst is the backup repo's database: the place to put and get details. Latest manifest pointer and retention live here; backup/restore use it.
// Read latest manifest filename from bsafe.bst <latest>; empty if bst missing or no <latest>.
std::wstring ReadLatestFromBst(const fs::path& repoRoot);
// Update <latest> in bsafe.bst (creates minimal bst if missing). manifestFileName is path or filename.
bool UpdateLatestInBst(const fs::path& repoRoot, const fs::path& manifestFileName);

// Backup state in bsafe.bst: "backing_up" (started), "complete" (last backup finished). Empty if not set.
std::string ReadBackupStateFromBst(const fs::path& repoRoot);
bool UpdateBackupStateInBst(const fs::path& repoRoot, const std::string& state);

// Retention (keep-days, keep-latest). Stored in bsafe.bst <retention>; not in registry.
// Returns true if bst had a <retention> section; out params unchanged if false. Default when false: 90 days, keepLatest true.
bool ReadRetentionFromBst(const fs::path& repoRoot, uint32_t& keepDaysOut, bool& keepLatestOut);
// For gc, repack, and backup --gc-after: use <retention> when present; otherwise one plan's keepDays:
// single plan, else plan named "default", else first enabled plan, else first listed plan; if no plans,
// 90 days / keep-latest true. Same bst/bse path as ReadRetentionFromBst. Plan save uses the same pick to refresh <retention>.
bool ReadEffectiveRepoRetention(const fs::path& repoRoot, uint32_t& keepDaysOut, bool& keepLatestOut);
// Write retention to bsafe.bst (creates minimal bst if missing).
bool UpdateRetentionInBst(const fs::path& repoRoot, uint32_t keepDays, bool keepLatest);

// Backup exclusion policy (transient/id/path excludes). Stored in bsafe.bst <backup_exclude>.
// Returns true when section exists and parsed; false when missing or invalid.
bool ReadBackupExcludeFromBst(const fs::path& repoRoot, BackupExcludePolicy& out);
bool UpdateBackupExcludeInBst(const fs::path& repoRoot, const BackupExcludePolicy& policy);

// USN journal state per volume. Stored in bsafe.bst <usn><vol name="..."> section.
// safeVolumeName is the filename-safe volume label (e.g. "C_" or "Volume__GUID_").
bool ReadUsnStateFromBst(const fs::path& repoRoot, const std::wstring& safeVolumeName,
                         uint64_t& journalIdOut, uint64_t& nextUsnOut);
bool UpdateUsnStateInBst(const fs::path& repoRoot, const std::wstring& safeVolumeName,
                         uint64_t journalId, uint64_t nextUsn);

// Repo/volume space (for get-details). Size is recursive directory size; volume space is for the volume containing the path.
uint64_t GetRepoDirectorySizeBytes(const fs::path& repoRoot);
bool GetVolumeSpaceForPath(const fs::path& path, uint64_t& freeBytesOut, uint64_t& totalBytesOut);

// Compare current machine to saved details; print diff to stdout, return 0 if match else 1.
int VerifyDetails(const MachineDetails& saved);

// Create HKLM\SOFTWARE\bsafe\RecoveryInfo on first run (call early in main; requires admin).
void EnsureRecoveryRegistryKeys();

// Stored backup path and credentials (for network share access). Path in registry; credentials in Credential Manager.
bool GetBackupPath(std::wstring& out);
bool SetBackupPath(const std::wstring& path);
bool SetBackupCredentials(const std::wstring& credentialTarget, const std::wstring& user, const std::wstring& password);
bool GetBackupCredentials(std::wstring& outUser, std::wstring& outPassword);

// Credentials by share root (for UNC). Used when connecting to a named destination.
bool GetCredentialsForShareRoot(const std::wstring& shareRoot, std::wstring& outUser, std::wstring& outPassword);

// Credentials by destination name (one key per destination; works for UNC, FTP, cloud).
bool GetCredentialsForDestination(const std::wstring& destinationName, std::wstring& outUser, std::wstring& outPassword);
// Resolve repo path/URL to a destination and return its credentials (for UNC: match by share root).
bool GetCredentialsForRepoPath(const std::wstring& repoPath, std::wstring& outUser, std::wstring& outPassword);

// Repo encryption password (Windows Credential Manager). Used for scheduled encrypted backups.
bool SetRepoEncryptPassword(const std::wstring& repoPath, const std::wstring& password);
bool GetRepoEncryptPassword(const std::wstring& repoPath, std::wstring& outPassword);
bool HasRepoEncryptPassword(const std::wstring& repoPath);
bool DeleteRepoEncryptPassword(const std::wstring& repoPath);

// Named destinations (multiple). Registry: HKLM\SOFTWARE\bsafe\Destinations\<Name> = Path.
std::vector<StoredDestination> ListDestinations();
// Repo paths from Scheduler\Repos and RecoveryInfo\BackupPath not already in Destinations (reinstall recovery).
std::vector<StoredDestination> ListRememberedRepoPaths();
bool GetDestinationPath(const std::wstring& name, std::wstring& outPath);
bool AddDestination(const std::wstring& name, const std::wstring& path);
bool DeleteDestination(const std::wstring& name);
bool SetDestinationCredentials(const std::wstring& destinationName, const std::wstring& user, const std::wstring& password);

// Multi-plan support in repo database (bsafe.bst <plans> section).
bool ListPlansFromRepo(const fs::path& repoRoot, std::vector<BackupPlan>& outPlans);
bool GetPlanFromRepo(const fs::path& repoRoot, const std::string& planName, BackupPlan& outPlan);
// Same plan pick as retention/gc when --plan is omitted: single plan, else "default",
// else first enabled, else first listed; falls back to "default" when repo has no plans.
std::string ResolvePrimaryPlanName(const fs::path& repoRoot, const std::string& explicitPlan = "");
bool UpsertPlanInRepo(const fs::path& repoRoot, const BackupPlan& plan);
bool PlanExistsInRepo(const fs::path& repoRoot, const std::string& planName);
std::string GenerateUniquePlanName(const fs::path& repoRoot, const std::string& baseName = "default");
bool DeletePlanFromRepo(const fs::path& repoRoot, const std::string& planName);
bool EnsureDefaultPlanInRepo(const fs::path& repoRoot, BackupPlan* outDefaultPlan = nullptr);

// Connect to UNC share root using stored credentials (destination credentials). Call before read/write on UNC repo when process may not have drive mapped (e.g. bsafe.exe spawned by service).
bool ConnectUncRepoIfNeeded(const fs::path& repoRoot);

} // namespace Recovery
