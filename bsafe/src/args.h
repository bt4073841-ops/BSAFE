#pragma once
#include "bsafe_common.h"
#include <string>
#include <vector>

struct Args {
  std::string cmd;
  std::string subcmd; // used by commands that take a positional subcommand (e.g. "diag vss")

  std::wstring repo;
  std::string destination;  // pick named destination for backup/restore (--destination)
  std::string destinationName;  // name when adding/deleting destination (--name)

  // disk backup
  bool hasDisk = false;
  uint32_t diskIndex = 0;
  std::vector<uint32_t> diskIndices; // bare_metal plan: multiple PhysicalDrive indices
  bool rawDiskBackup = false;  // --raw: do not use VSS; read all volumes/partitions raw from disk (for damaged or spare disks)

  // backup
  bool noCompress = false;  // default: use compression
  // Defense in depth: re-read every dedup-reused chunk and confirm SHA before letting
  // a new manifest reference it. Off by default; enable with --verify-on-reuse.
  bool verifyOnReuse = false;
  bool resumeBackup = false; // resume newest incomplete attempt for this volume/disk
  bool rescueBackup = false; // continue on read errors by zero-filling unreadable blocks
  bool fullBackup = false;   // --full: do not use previous manifest for incremental (write all chunks again)
  bool encrypt = false;      // store chunk payloads encrypted at rest (AES-256-GCM)
  bool encryptSpecified = false; // true when --encrypt or --no-encrypt was explicitly passed
  // Audit W5.4: From v1.1, BSAFE refuses to create a NEW plaintext repo without
  // an explicit acknowledgement. The flag exists so operators with very
  // specific compliance/perf requirements can still opt in, but they have to
  // do so deliberately. Existing plaintext repos keep working unchanged.
  bool allowPlaintextRepo = false; // --allow-plaintext: I really do want a plaintext repo
  std::string passwordSource; // --password env:VAR | file:path | stdin (required when using --encrypt or opening encrypted repo)
  std::wstring recoveryEscrowPath;      // --recovery-escrow | --escrow-file
  std::string recoveryPasswordSource;   // --recovery-password (env:, file:, stdin, literal)
  bool recoveryPasswordGenerate = false; // --recovery-password-generate (recovery-kit escrow-create)
  std::string recoveryKitLabel;         // recovery-kit export --recovery-label
  // Override for the path string mixed into the escrow binding hash (paired
  // with --recovery-escrow / --escrow-file). Necessary when the operator
  // restores from PE / a copy at a different mount path than the one the
  // agent used when the .bsescrow was created. Use the
  // "Credential-normalized repo key" line from recovery_kit.txt verbatim.
  // Matches the Linux bsafe-recovery --escrow-binding-repo-path flag.
  std::wstring escrowBindingRepoPath;
  bool deltaBackup = false;   // --delta: write delta-chain manifests (small incrementals; restore replays chain or synthetic full)
  bool usnBackup = false;     // --usn: use NTFS USN journal to limit reads/hashes to changed files (requires NTFS)
  uint32_t syntheticFullEvery = 0; // --synthetic-full-every N: after N delta runs, write a synthetic full manifest
  std::wstring volume; // "C:"
  std::vector<std::wstring> includePaths;  // backup: additional paths (e.g. OneDrive, Dropbox); resolved to volumes
  bool includeCloudFolders = false;        // backup: add standard cloud-sync folders (OneDrive, Dropbox, etc.)
  uint32_t chunkKiB = 4096;
  uint32_t packMiB  = 4096;

  // restore/verify
  bool checkSeal = false;
  // Audit W5.3: Historically --quick was a metadata-only verify (index lookup
  // + pack trailer CRC) and silently shipped customers a "verify OK" without
  // reading any chunk bytes. v1.1+ keeps the cheap metadata check but ALSO
  // payload-hashes a random sample of chunks so a corrupt pack body cannot
  // pass verify --quick. Use --index-only for the old "do not read pack
  // bytes at all" behaviour, and --quick-sample-pct N to dial the sample
  // rate (0 disables sampling, 100 = full verify; default = 1).
  bool verifyQuick = false; // verify --quick: metadata + sampled payload SHA
  bool verifyIndexOnly = false; // verify --index-only: metadata only, no payload reads
  bool verifyQuickSamplePctSet = false;
  uint32_t verifyQuickSamplePct = 1; // percent of chunks to payload-hash under --quick
  bool verifyPackHash = false; // verify --pack-hash: hash pack payloads and compare trailer SHA-256
  bool verifyPackHashAll = false; // verify --pack-hash-all: hash all packs in repo
 // verify stream hash seal
  bool useLatest = false;
  std::wstring manifestPath;

  // restore
  std::wstring outPath;
  // get (file extraction)
  std::wstring filePath; // path inside NTFS volume, e.g. \Windows\System32\drivers\etc\hosts
  bool listDir = false;  // browse: one-shot list directory at --path (for GUI browser)

  // mount (interactive shell only)
  bool noConsole = false;  // --no-console: allocate console when launched without one (e.g. from GUI)

  // restore options
  std::string format = "raw"; // raw|vhd|vhdx
  std::wstring diskManifestPath; // .bdm for disk restore
  bool bootableFromC = false;  // create GPT+ESP+MSR+Windows from single C: manifest using boot images
  uint64_t outSizeBytes = 0;   // if set, restore to this size (smaller = must fit data; larger = use full disk)
  uint64_t extraFreeBytes = 0; // restore --extra-free: add extra free space to target volume/partition
  bool bestEffort = false;     // restore --best-effort: deprecated alias for --allow-partial (kept for backwards compatibility)
  bool allowPartial = false;   // restore --allow-partial: zero-fill missing/corrupt chunks but exit non-zero with explicit acknowledgement
  bool noVerifyChunks = false; // restore --no-verify-chunks: skip per-chunk SHA verification (NOT recommended)
  bool noRepoSideEffects = false; // restore --no-repo-side-effects: do not write reports / mutate bsafe.bst during restore
  bool forceOverwrite = false; // restore --force: allow overwriting existing image output files
  uint32_t restoreWorkers = 0; // restore --restore-workers: 0=auto (use hardware concurrency)
  bool restorePackOrder = false; // restore --restore-pack-order: group tasks by pack to reduce seeks
  bool restoreWrapVolumeDisk = false; // restore --wrap-volume-disk: write GPT + single partition so Windows can mount

  // list
  std::wstring filterVolume; // e.g. C:
  bool listDisks = false;

  // restore selection
  std::string at; // timestamp prefix to choose manifest

  // gc / retention
  uint32_t keepDays = 90;
  bool keepLatest = true;
  bool keepDaysExplicit = false;  // true if user passed --keep-days (gc/repack then do not use config)
  bool gcAfter = false;           // backup: run gc after success using config retention
  // gc options
  bool gcDryRun = false;          // gc --dry-run: report only; do not delete anything
  bool allowEmptyRepo = false;    // gc --allow-empty-repo: bypass last-snapshot guard
  bool capturePeDrivers = true; // backup: export NIC/storage/USB/system driver packages for WinPE USB folder (disable with --no-capture-pe-drivers)
  bool noDetails = false;         // backup: do not save machine details to bsafe.bst (default: save)
  bool noTransientBackup = true;  // backup: exclude built-in transient OS files/paths (default: on)
  bool includeTransient = false;  // backup: override to include transient files
  bool transientSettingSpecified = false; // true when caller explicitly chose include/no-transient
  std::vector<int> excludeIds;    // backup: numeric exclusion rule ids (repeatable or comma-separated)
  std::vector<std::string> excludePathSpecs; // backup: user path excludes via --exclude "C:\path\*" or "\path\"

  // network share connect (optional)
  std::wstring connectPath; // \\server\share
  std::wstring connectUser;
  std::wstring connectPass;

  // Skip all registry access (e.g. when running in Windows PE or first-time backup where registry is not available)
  bool noReg = false;

  // Line-based telemetry output for GUI/service (no JSON): PROTO, PROGRESS, RESULT, KEY lines
  bool telemetryOutput = false;

  // Coexistence policy with snapshot/redirect software: strict|warn|force
  // strict: refuse unsafe environments (snapshot boot, redirected target, virtualized NTDS paths)
  // warn:   log warnings but continue
  // force:  ignore preflight safety failures and proceed
  std::string coexist = "strict";

  // VSS async operation timeout (seconds). Prevents indefinite hangs in GatherWriterMetadata/DoSnapshotSet.
  // 0 = no timeout (not recommended).
  uint32_t vssTimeoutSec = 900;

  // VSS provider selection for AddToSnapshotSet.
  // auto: let VSS choose (default)
  // microsoft: Microsoft Software Shadow Copy provider
  // storagecraft: StorageCraft provider (if installed)
  // or a GUID string like "{b5946137-7b9f-4925-af80-51abd60b20d5}"
  //
  // NOTE: In mixed environments, letting VSS pick can route snapshots through third-party providers.
  // Default to preferring the Microsoft provider for stability.
  std::string vssProvider = "prefer-microsoft";

  // Skip writer metadata and PrepareForBackup. This can work around writer enumeration hangs,
  // but it produces crash-consistent snapshots and is NOT safe for AD/SQL unless you explicitly force.
  bool vssNoWriters = false;

  // Auto fallback: if GatherWriterMetadata times out, retry snapshot creation in no-writers mode
  // using the Microsoft provider. This improves "just works" behavior on systems with broken
  // VSS writer enumeration. BSAFE will refuse this fallback when AD/SQL are detected unless
  // you explicitly use --coexist force.
  bool vssAutoFallbackNoWriters = true;

  // Skip VSS entirely; read volume live. Use for USB sticks and removable drives where VSS
  // does not work (AddToSnapshotSet fails with VSS_E_VOLUME_NOT_SUPPORTED_BY_PROVIDER).
  // Backup is crash-consistent (files may change during read). --resume not supported.
  bool noVss = false;
  bool noVssSpecified = false; // true when --no-vss was explicitly passed

  // status
  bool cleanupStale = false; // status --cleanup-stale
  bool planCleanup = false;  // status --plan-cleanup

  // cleanup
  bool dryRun = false; // cleanup --dry-run

  // report
  uint32_t reportCount = 0; // report --count N

  // set-server (configure agent to push reports to bsafe_manager)
  std::string serverApiKey;       // set-server --api-key
  std::string serverUrl;          // set-server --server-url
  std::string serverPairingSecret;// set-server --pairing-secret (W2.2: one-shot enrollment)
  bool dontVerifyCert = false;    // optional HTTPS bypass for dev/testing: --dont-verify-cert

  // report-email-set (email/SMTP for report notifications)
  std::string reportEmailTo;
  std::string reportEmailFrom;
  std::string reportSmtpHost;
  std::string reportSmtpPort;
  std::string reportSmtpUser;
  std::string reportSmtpPassword;
  bool reportSmtpUseTls = true;
  std::string reportSmtpAuth;            // "password" (default) or "oauth2"
  std::string reportSmtpOAuthProvider;   // "microsoft" or "google"
  std::string reportSmtpOAuthClientId;
  std::string reportSmtpOAuthClientSecret;
  std::string reportSmtpOAuthTenantId;   // Azure AD tenant ID (M365 only)

  // scheduler-catchup-set
  uint32_t schedulerCatchupMinutes = 0;
  bool schedulerCatchupMinutesSet = false;

  // licensing
  std::string licenseServerUrl;    // license-activate --license-server
  std::string licenseKey;          // license-activate --license-key
  std::string licenseMachineId;    // optional override: --machine-id
  bool recoveryMode = false;       // --recovery-mode: recovery command allowlist + no license check for those commands
  std::string peBackupTokenSource; // --pe-backup-token (legacy; accepted, unused)

  // plan support (multi-plan + high rescue)
  std::string planName;           // --plan <name> or plan-* --name <name>
  std::string planType;           // --plan-type incremental|bare_metal
  std::string scheduleMode;       // --schedule-mode none|daily|weekly
  std::string scheduleTimeUtc;    // --schedule-time HH:MM or day@HH:MM (UTC)

  // Pause/resume (used when backup is launched by service with --pause-token <guid>)
  std::string pauseToken;

  // Different Hardware Restore (DHR): inject boot-critical storage drivers into the restored volume
  bool dhr = false;
  std::vector<std::wstring> driverPaths; // --driver-path folders (searched recursively); repeatable
  bool dhrForceUnsigned = false;
  // Audit W5.2: When DHR is requested but injects 0 drivers, the restore is
  // very likely to BSOD with INACCESSIBLE_BOOT_DEVICE on first boot. Default
  // behaviour in v1.1+ is therefore to FAIL the restore in that case so the
  // operator notices before they ship the image to a customer. Set
  // --allow-no-drivers to keep the previous (silently-OK) behaviour, e.g. when
  // restoring to identical hardware where no DHR is actually needed.
  bool dhrAllowNoDrivers = false;

  // Correlation id propagated from the caller (service IPC scope, GUI button
  // click, manager remote command) so a single grep of the same id stitches
  // together UI events, service audit log, CLI stdout/stderr, and any
  // downstream HTTP/WS body the CLI later emits. Optional; if empty,
  // `main()` falls back to the `BSAFE_OP_ID` environment variable and, as a
  // last resort, generates a fresh id so even ad-hoc invocations end up in
  // logs with a coherent opId. See `bsafe::corr` (bsafe_service_common/
  // bsafe_corr.h) and `docs/developer/SERVICE_ARCHITECTURE.md` ("Correlation
  // IDs"). BENDOC Task 8e.
  std::string opId;

  bool help = false;
};

Args ParseArgs(int argc, char** argv);
void PrintHelp();
void PrintCommandHelp(const std::string& cmd);
