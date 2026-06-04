#include "args.h"

#include <cstdlib>
#include <iostream>
#include <stdexcept>

static std::wstring trim_w(std::wstring v) {
  size_t start = 0;
  while (start < v.size() && (v[start] == L' ' || v[start] == L'\t' || v[start] == L'\r' || v[start] == L'\n'))
    ++start;
  size_t end = v.size();
  while (end > start && (v[end - 1] == L' ' || v[end - 1] == L'\t' || v[end - 1] == L'\r' || v[end - 1] == L'\n'))
    --end;
  return v.substr(start, end - start);
}

static std::wstring norm_volume(std::wstring v) {
  if (v.size() >= 3 && (v[2] == L'\\' || v[2] == L'/')) v = v.substr(0, 2);
  if (v.size() != 2 || v[1] != L':') throw std::runtime_error("--volume must be like C:");
  return v;
}

static bool is_plan_volume_command(const std::string& cmd) {
  return cmd == "plan-add" || cmd == "plan-update";
}

// plan-add/plan-update: comma-separated C:,D: and/or disk:N (parsed in ApplyVolumeFieldToPlan).
static std::wstring parse_plan_volume_arg(std::wstring v) {
  v = trim_w(std::move(v));
  if (v.empty()) throw std::runtime_error("--volume must not be empty for plan add/update");
  return v;
}

static void parse_exclude_ids(const std::string& spec, std::vector<int>& out) {
  std::string cur;
  auto flush = [&]() {
    if (cur.empty()) return;
    int v = 0;
    try {
      v = std::stoi(cur);
    } catch (...) {
      throw std::runtime_error("Invalid --exclude value: " + cur + " (expected numeric id)");
    }
    out.push_back(v);
    cur.clear();
  };
  for (char c : spec) {
    if (c == ',' || c == ';') { flush(); continue; }
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
    cur.push_back(c);
  }
  flush();
}

static bool looks_like_exclude_path_spec(const std::string& v) {
  for (char c : v) {
    if (c == '\\' || c == '/' || c == ':' || c == '*' || c == '?') return true;
  }
  return false;
}

static void parse_exclude_value(const std::string& spec, std::vector<int>& idsOut, std::vector<std::string>& pathSpecsOut) {
  std::string s = spec;
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) s.pop_back();
  size_t i = 0;
  while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) ++i;
  if (i) s = s.substr(i);
  if (s.empty()) throw std::runtime_error("Invalid --exclude value: empty");

  if (looks_like_exclude_path_spec(s)) {
    if (s.find("..") != std::string::npos)
      throw std::runtime_error("Invalid --exclude path spec: '..' not allowed (path traversal)");
    pathSpecsOut.push_back(s);
    return;
  }

  for (char c : s) {
    const bool isNum = (c >= '0' && c <= '9');
    const bool isSep = (c == ',' || c == ';' || c == ' ' || c == '\t' || c == '\r' || c == '\n');
    if (!isNum && !isSep) {
      throw std::runtime_error("Invalid --exclude value: " + s + " (use ids like 1,2,5 or a path spec)");
    }
  }
  parse_exclude_ids(s, idsOut);
}

Args ParseArgs(int argc, char** argv) {
  if (argc < 2) {
    Args a;
    a.help = true;
    return a;
  }

  Args a;
  a.cmd = argv[1];

  int i = 2;
  // Support one positional subcommand for some commands, like: "diag vss --volume C:"
  if (a.cmd == "diag" && i < argc) {
    std::string s = argv[i];
    if (!s.empty() && s[0] != '-') {
      a.subcmd = s;
      i++;
    }
  }
  if (a.cmd == "recovery-kit" && i < argc) {
    std::string s = argv[i];
    if (!s.empty() && s[0] != '-') {
      a.subcmd = s;
      i++;
    }
  }
  // "bsafe.exe help <topic>" - capture the topic so main.cpp can dispatch
  // PrintCommandHelp(topic). Without this, the loop below would throw
  // "Unknown arg: <topic>" and operators would never see per-command help.
  if (a.cmd == "help" && i < argc) {
    std::string s = argv[i];
    if (!s.empty() && s[0] != '-') {
      a.subcmd = s;
      i++;
    }
  }

  for (; i < argc; ++i) {
    std::string k = argv[i];
    auto need = [&](const char* name) {
      if (i + 1 >= argc) throw std::runtime_error(std::string("Missing value for ") + name);
      return std::string(argv[++i]);
    };

    if (k == "--help" || k == "-h" || k == "/?") a.help = true;
    else if (k == "--repo") a.repo = widen(need("--repo"));
    else if (k == "--disk") { a.hasDisk = true; a.diskIndex = (uint32_t)parse_u64(widen(need("--disk"))); }
    else if (k == "--raw") a.rawDiskBackup = true;
    else if (k == "--volume") {
      std::wstring vol = widen(need("--volume"));
      a.volume = is_plan_volume_command(a.cmd) ? parse_plan_volume_arg(std::move(vol)) : norm_volume(std::move(vol));
    }
    else if (k == "--include-path") a.includePaths.push_back(widen(need("--include-path")));
    else if (k == "--include-cloud-folders") a.includeCloudFolders = true;
    else if (k == "--chunk-kib") a.chunkKiB = (uint32_t)parse_u64(widen(need("--chunk-kib")));
    else if (k == "--pack-mib") a.packMiB = (uint32_t)parse_u64(widen(need("--pack-mib")));
    else if (k == "--no-compress") a.noCompress = true;
    else if (k == "--verify-on-reuse") a.verifyOnReuse = true;
    else if (k == "--resume") a.resumeBackup = true;
    else if (k == "--rescue") a.rescueBackup = true;
    else if (k == "--full") a.fullBackup = true;
    else if (k == "--delta") a.deltaBackup = true;
    else if (k == "--usn") a.usnBackup = true;
    else if (k == "--synthetic-full-every") a.syntheticFullEvery = (uint32_t)parse_u64(widen(need("--synthetic-full-every")));
    else if (k == "--encrypt") { a.encrypt = true; a.encryptSpecified = true; }
    else if (k == "--no-encrypt") {
      a.encrypt = false;
      a.encryptSpecified = true;
      // Audit W5.4: An explicit --no-encrypt IS the operator's acknowledgment that they want a
      // plaintext repo. The double-confirmation via --allow-plaintext was a CLI UX papercut that
      // surfaced as a hard failure in the Agent/Manager UIs when the user chose "do not encrypt"
      // in the wizard. We now treat explicit opt-out as implicit allow-plaintext. The legacy
      // safety net (refuse to create a plaintext repo) still fires when neither --encrypt nor
      // --no-encrypt is passed, which catches the genuine "operator forgot a flag" mistake.
      a.allowPlaintextRepo = true;
    }
    else if (k == "--allow-plaintext") a.allowPlaintextRepo = true;
    else if (k == "--password") a.passwordSource = need("--password");
    else if (k == "--recovery-escrow" || k == "--escrow-file") {
      const char* flag = (k == "--escrow-file") ? "--escrow-file" : "--recovery-escrow";
      a.recoveryEscrowPath = widen(need(flag));
    }
    else if (k == "--recovery-password") a.recoveryPasswordSource = need("--recovery-password");
    else if (k == "--recovery-password-generate") a.recoveryPasswordGenerate = true;
    else if (k == "--recovery-label") a.recoveryKitLabel = need("--recovery-label");
    // PE recovery / cross-machine restore: the binding hash inside the
    // .bsescrow file is derived from repo.encrypted (salt + iterations) PLUS
    // the path string the agent used when creating the escrow. When the
    // recovery operator opens the same repo from a different mount point
    // (e.g. local USB copy at E:\backup vs the original \\nas\backup) the
    // wrap key would decrypt fine, but the binding check refuses. This flag
    // overrides the path used in the binding hash. Pass the
    // "Credential-normalized repo key" line from recovery_kit.txt verbatim.
    // Matches the Linux bsafe-recovery flag of the same name.
    else if (k == "--escrow-binding-repo-path") a.escrowBindingRepoPath = widen(need("--escrow-binding-repo-path"));
    else if (k == "--latest") a.useLatest = true;
    else if (k == "--manifest") a.manifestPath = widen(need("--manifest"));
    else if (k == "--path") a.filePath = widen(need("--path"));
    else if (k == "--list-dir") a.listDir = true;
    else if (k == "--out") a.outPath = widen(need("--out"));
    else if (k == "--format") a.format = need("--format");
    else if (k == "--disk-manifest") a.diskManifestPath = widen(need("--disk-manifest"));
    else if (k == "--check-seal") a.checkSeal = true;
    else if (k == "--quick") a.verifyQuick = true;
    else if (k == "--index-only") a.verifyIndexOnly = true;
    else if (k == "--quick-sample-pct") {
      uint64_t v = parse_u64(widen(need("--quick-sample-pct")));
      if (v > 100) throw std::runtime_error("--quick-sample-pct must be in [0, 100]");
      a.verifyQuickSamplePct = (uint32_t)v;
      a.verifyQuickSamplePctSet = true;
    }
    else if (k == "--pack-hash") a.verifyPackHash = true;
    else if (k == "--pack-hash-all") a.verifyPackHashAll = true;
    else if (k == "--at") a.at = need("--at");
    else if (k == "--filter-volume") a.filterVolume = norm_volume(widen(need("--filter-volume")));
    else if (k == "--list-disks") a.listDisks = true;
    else if (k == "--keep-days") { a.keepDays = (uint32_t)parse_u64(widen(need("--keep-days"))); a.keepDaysExplicit = true; }
    else if (k == "--keep-latest") a.keepLatest = true;
    else if (k == "--no-keep-latest") a.keepLatest = false;
    else if (k == "--connect") a.connectPath = widen(need("--connect"));
    else if (k == "--user") a.connectUser = widen(need("--user"));
    else if (k == "--pass") a.connectPass = widen(need("--pass"));
    else if (k == "--boot") a.bootableFromC = true;
    else if (k == "--best-effort") { a.bestEffort = true; a.allowPartial = true; }
    else if (k == "--allow-partial") { a.allowPartial = true; a.bestEffort = true; }
    else if (k == "--no-verify-chunks") a.noVerifyChunks = true;
    else if (k == "--no-repo-side-effects") a.noRepoSideEffects = true;
    else if (k == "--force") a.forceOverwrite = true;
    else if (k == "--restore-workers") a.restoreWorkers = (uint32_t)parse_u64(widen(need("--restore-workers")));
    else if (k == "--restore-pack-order") a.restorePackOrder = true;
    else if (k == "--wrap-volume-disk") a.restoreWrapVolumeDisk = true;
    else if (k == "--out-size") a.outSizeBytes = parse_size_bytes(widen(need("--out-size")));
    else if (k == "--extra-free") a.extraFreeBytes = parse_size_bytes(widen(need("--extra-free")));
    else if (k == "--destination") a.destination = need("--destination");
    else if (k == "--name") a.destinationName = need("--name");
    else if (k == "--no-reg") a.noReg = true;
    else if (k == "--telemetry" || k == "-t") a.telemetryOutput = true;
    else if (k == "--coexist") a.coexist = need("--coexist");
    else if (k == "--vss-timeout-sec") a.vssTimeoutSec = (uint32_t)parse_u64(widen(need("--vss-timeout-sec")));
    else if (k == "--vss-provider") a.vssProvider = need("--vss-provider");
    else if (k == "--vss-no-writers") a.vssNoWriters = true;
    else if (k == "--no-vss-auto-fallback-nowriters") a.vssAutoFallbackNoWriters = false;
    else if (k == "--no-vss") { a.noVss = true; a.noVssSpecified = true; }
    else if (k == "--cleanup-stale") a.cleanupStale = true;
    else if (k == "--plan-cleanup") a.planCleanup = true;
    else if (k == "--dry-run") { a.dryRun = true; a.gcDryRun = true; }
    else if (k == "--allow-empty-repo") a.allowEmptyRepo = true;
    else if (k == "--gc-after") a.gcAfter = true;
    else if (k == "--capture-pe-drivers") a.capturePeDrivers = true;
    else if (k == "--no-capture-pe-drivers") a.capturePeDrivers = false;
    else if (k == "--no-details") a.noDetails = true;
    else if (k == "--no-transient") { a.noTransientBackup = true; a.includeTransient = false; a.transientSettingSpecified = true; }
    else if (k == "--include-transient") { a.includeTransient = true; a.noTransientBackup = false; a.transientSettingSpecified = true; }
    else if (k == "--exclude") parse_exclude_value(need("--exclude"), a.excludeIds, a.excludePathSpecs);
    else if (k == "--no-console") a.noConsole = true;
    else if (k == "--count") a.reportCount = (uint32_t)parse_u64(widen(need("--count")));
    else if (k == "--api-key") a.serverApiKey = need("--api-key");
    else if (k == "--server-url") a.serverUrl = need("--server-url");
    else if (k == "--pairing-secret") a.serverPairingSecret = need("--pairing-secret");
    else if (k == "--dont-verify-cert") a.dontVerifyCert = true;
    else if (k == "--report-email-to") a.reportEmailTo = need("--report-email-to");
    else if (k == "--report-email-from") a.reportEmailFrom = need("--report-email-from");
    else if (k == "--report-smtp-host") a.reportSmtpHost = need("--report-smtp-host");
    else if (k == "--report-smtp-port") a.reportSmtpPort = need("--report-smtp-port");
    else if (k == "--report-smtp-user") a.reportSmtpUser = need("--report-smtp-user");
    else if (k == "--report-smtp-password") a.reportSmtpPassword = need("--report-smtp-password");
    else if (k == "--report-smtp-use-tls") a.reportSmtpUseTls = true;
    else if (k == "--report-smtp-no-tls") a.reportSmtpUseTls = false;
    else if (k == "--report-smtp-auth") a.reportSmtpAuth = need("--report-smtp-auth");
    else if (k == "--report-smtp-oauth-provider") a.reportSmtpOAuthProvider = need("--report-smtp-oauth-provider");
    else if (k == "--report-smtp-oauth-client-id") a.reportSmtpOAuthClientId = need("--report-smtp-oauth-client-id");
    else if (k == "--report-smtp-oauth-client-secret") a.reportSmtpOAuthClientSecret = need("--report-smtp-oauth-client-secret");
    else if (k == "--report-smtp-oauth-tenant-id") a.reportSmtpOAuthTenantId = need("--report-smtp-oauth-tenant-id");
    else if (k == "--license-server") a.licenseServerUrl = need("--license-server");
    else if (k == "--license-key") a.licenseKey = need("--license-key");
    else if (k == "--machine-id") a.licenseMachineId = need("--machine-id");
    else if (k == "--scheduler-catchup-minutes") { a.schedulerCatchupMinutes = (uint32_t)parse_u64(widen(need("--scheduler-catchup-minutes"))); a.schedulerCatchupMinutesSet = true; }
    else if (k == "--dhr") a.dhr = true;
    else if (k == "--driver-path") a.driverPaths.push_back(widen(need("--driver-path")));
    else if (k == "--dhr-force-unsigned") a.dhrForceUnsigned = true;
    else if (k == "--allow-no-drivers") a.dhrAllowNoDrivers = true;
    else if (k == "--recovery-mode") a.recoveryMode = true;
    else if (k == "--pe-backup-token") a.peBackupTokenSource = need("--pe-backup-token");
    else if (k == "--plan") a.planName = need("--plan");
    else if (k == "--plan-type") a.planType = need("--plan-type");
    else if (k == "--schedule-mode") a.scheduleMode = need("--schedule-mode");
    else if (k == "--schedule-time") a.scheduleTimeUtc = need("--schedule-time");
    else if (k == "--pause-token") a.pauseToken = need("--pause-token");
    else if (k == "--op-id") a.opId = need("--op-id");
    else throw std::runtime_error("Unknown arg: " + k);
  }

  // Correlation-id fallback: if the caller did not pass --op-id but
  // exported BSAFE_OP_ID (e.g. a future shell wrapper around bsafe), pick
  // it up so the id still flows. The final fallback (generate a fresh id
  // when neither is present) lives in main() so that test harnesses can
  // observe an empty `a.opId` here and inject their own. See bsafe::corr.
  // _dupenv_s instead of std::getenv: the codebase builds with /sdl which
  // makes the latter an error under MSVC.
  if (a.opId.empty()) {
    char* env = nullptr;
    size_t envLen = 0;
    if (_dupenv_s(&env, &envLen, "BSAFE_OP_ID") == 0 && env != nullptr) {
      if (envLen > 0 && env[0] != '\0') a.opId = env;
      free(env);
    }
  }

  if (a.chunkKiB != 0 && (a.chunkKiB < 4 || a.chunkKiB > 8192 || (a.chunkKiB % 4) != 0))
    throw std::runtime_error("--chunk-kib must be 4-8192 and multiple of 4");
  if (a.packMiB != 0 && (a.packMiB < 128 || a.packMiB > 8192))
    throw std::runtime_error("--pack-mib must be 128-8192");
  if (a.keepDaysExplicit && a.keepDays == 0)
    throw std::runtime_error("--keep-days must be >= 1 (use 1 to keep only today)");
  if (a.keepDaysExplicit && a.keepDays > 36500)
    throw std::runtime_error("--keep-days must be <= 36500");
  if (a.vssTimeoutSec != 0 && (a.vssTimeoutSec < 1 || a.vssTimeoutSec > 86400))
    throw std::runtime_error("--vss-timeout-sec must be 1-86400");

  return a;
}

void PrintHelp() {
#ifdef BSAFE_RECOVERY_PE
  std::cerr <<
R"(BSAFE Recovery - restore and browse (no backup in this build)

USAGE:
  bsafe_recovery.exe <command> [options]

COMMANDS:
  restore            Rebuild image from manifest/latest
  list               List restore points in a repo
  verify             Validate stored data against hashes
  get                Extract one file from a restore point
  browse             List directories / files inside a snapshot (with bsafe_recovery_ui)
  export-wim         Export a volume snapshot to WIM
  repo-preview       Print JSON summary of repo (machine identity, counts; for GUI)
  list-disk-volumes  List volumes inside a .bdm (requires --disk-manifest)
  recovery-kit       Export non-secret recovery checklist or create an offline escrow key file
  version            Show build/version info
  help               Show this help

COMMON:
  --repo <path>
  --no-reg           Do not use the registry (recommended in WinPE)
  --op-id <hex>      Correlation id (also reads BSAFE_OP_ID env var)
  --help

CONNECT (optional, for UNC repos):
  --connect \\server\share
  --user DOMAIN\user
  --pass <password>
)";
  return;
#endif
  std::cerr <<
R"(BSAFE v0.0.2 - deduplicated block backup

USAGE:
  bsafe.exe <command> [options]

COMMANDS:
  backup           Create VSS snapshot and store a restore point
  get              Extract a file from a restore point (no image/VHD)
  restore          Rebuild a raw disk image from a manifest
  verify           Validate stored data against hashes
  list             List restore points in a repo
  status           Show repo health and incomplete attempts
  version          Show build/version info
  diag             Diagnostics (e.g. VSS)
  mount            Run interactive command-line browser (ls, cd, find, get)
  save-efi         Extract ESP and MSR from a disk into ./boot for --boot
  show-machine-info  Print machine info (cores, arch, NICs/MACs, disks) from a manifest
  cleanup          Safe cleanup of stale/incomplete state
  gc               Apply retention and garbage-collect unreferenced packs
  repack           Rewrite packs to keep only live chunks
  recovery-kit    Export recovery checklist (no secrets) or create an offline escrow wrapping the repo crypto key
  put-details      Save machine identity (OS, IPs, NICs, GPUs, disks, etc.) to repo database (bsafe.bst)
  get-details      Retrieve and display all saved details (identity, OS, IPs, NICs, GPUs, disks, snapshots) from repo; use get-details --repo <path>
  store-bitlocker  Collect and store BitLocker recovery keys from local drives
  set-retention   Set retention (keep-days) in repo database (bsafe.bst); used by gc and backup --gc-after
  add-destination  Add named destination (--name <label> --repo <path>)
  delete-destination Delete a destination (--name <label>)
  list-destinations List stored destinations; use --destination <label> with backup/restore
  add-user         Add user for a UNC destination (--name <label> --user ...)
  set-repo-encrypt-password   Store repo encryption password in Credential Manager (--repo [--pass <password>]; omit --pass to read from stdin)
  delete-repo-encrypt-password Remove stored repo encryption password (--repo)
  report           Show recent operation reports (--repo, --count N)
  set-server       Configure dashboard server URL + API key (machine-level; optional --repo override; first connect needs --pairing-secret from manager admin)
  unset-server     Disconnect dashboard server (repo-level or machine-level) and unregister this agent
  plan-add         Add backup plan (--repo --name --plan-type [--schedule-mode --schedule-time])
  plan-update      Update backup plan (--repo --name ... [--schedule-mode --schedule-time])
  plan-delete      Delete backup plan (--repo --name)
  plan-list        List backup plans (--repo)
  plan-run         Run a backup plan now (--repo --name)
  scheduler-catchup-get  Show scheduler catch-up grace minutes (HKLM config)
  scheduler-catchup-set  Set scheduler catch-up grace minutes (HKLM config)
  license-activate Activate machine license and cache entitlement token (--license-server --license-key [--dont-verify-cert])
  license-refresh  Refresh cached machine entitlement token from licensing server [--license-server <url>] [--dont-verify-cert]
  license-status   Show cached machine license policy
  license-clear-cache  Remove cached machine license from registry
  --recovery-mode  Recovery allowlist (restore, backup, …); no license check for those commands
  --pe-backup-token <jwt|file:path|env:VAR>  Legacy; accepted but ignored (use --recovery-mode for unlicensed backup to an existing repo)
  help             Show this help

COMMON:
  bsafe.exe <command> --help
  --recovery-mode
  --pe-backup-token <jwt|file:path|env:VAR>

CONNECT (optional, for UNC repos):
  --connect \\server\share   Establish SMB connection before accessing --repo
  --user DOMAIN\user
  --pass <password>

  --no-reg   Do not read or write the registry (use in PE or when registry is unavailable; requires --repo)
  --telemetry  Line-based output for GUI/service (PROTO, PHASE, PROGRESS, STATS2, KEY, RESULT)
  --op-id <hex>  Correlation id for this invocation (auto-injected by the
                 service when spawning the CLI; also reads BSAFE_OP_ID env
                 var; otherwise a fresh 16-hex id is generated)

EXIT CODES: 0 = success, 1 = non-fatal (e.g. unknown command, audit issues), 2 = fatal error, 3 = verify found bad blocks or seal mismatch

EXAMPLES:
  bsafe.exe backup  --repo D:\BACKUP\ServerA --volume C:
  bsafe.exe verify  --repo D:\BACKUP\ServerA --latest
  bsafe.exe get     --repo D:\BACKUP\ServerA --latest --path \Windows\System32\drivers\etc\hosts --out D:\restore\hosts
  bsafe.exe restore --repo D:\BACKUP\ServerA --latest --out D:\restore\disk.img
  bsafe.exe status  --repo D:\BACKUP\ServerA
  bsafe.exe cleanup --repo D:\BACKUP\ServerA --dry-run
)";
}

void PrintCommandHelp(const std::string& cmd_in) {
  // restore-vhdx isn't a separate command (you call `restore --format vhdx`),
  // but operators frequently look up help by output format. Route them to the
  // restore help, which already documents --format vhdx and --force.
  std::string cmd = cmd_in;
  if (cmd == "restore-vhdx" || cmd == "restore-vhd" ||
      cmd == "restore-iso"  || cmd == "restore-img" ||
      cmd == "restore-raw") {
    cmd = "restore";
  }
#ifdef BSAFE_RECOVERY_PE
  if (cmd == "restore" || cmd == "list" || cmd == "verify" || cmd == "get" || cmd == "export-wim" || cmd == "browse" ||
      cmd == "repo-preview" || cmd == "list-disk-volumes" || cmd == "recovery-kit") {
    PrintHelp();
    return;
  }
  std::cerr << "Unknown command for help: " << cmd << "\n";
  return;
#endif
  if (cmd == "diag") {
    std::cerr <<
R"(DIAG

USAGE:
  bsafe.exe diag <subcommand> [options]

SUBCOMMANDS:
  vss            Test VSS snapshot (requires admin). Optional --volume C:
  selftest       Self-test: backup/verify/restore to temp dir (no admin)
  audit          Readiness checklist (elevated, VSS, repo health). Use --repo for repo checks.
  rebuild-index  Rebuild index.bsi from pack trailers (recovery; use with care)

OPTIONAL (per subcommand):
  --volume C:    (vss) Volume to test
  --repo <path>  (audit) Repo to check
  --telemetry      Structured output

)";
    return;
  }
  if (cmd == "cleanup") {
    std::cerr <<
R"(CLEANUP

USAGE:
  bsafe.exe cleanup --repo <path> [--dry-run] [--telemetry]

NOTES:
  - Refuses to run if repo.lock indicates an active process is using the repo.
  - Removes stale incomplete attempts under <repo>\manifests\incomplete that are not resumable.

)";
    return;
  }
  if (cmd == "status") {
    std::cerr <<
R"(STATUS

USAGE:
  bsafe.exe status --repo <path>

OUTPUT:
  Human-readable by default. With --telemetry: KEY lines (REPO, ENCRYPTED, LOCK, INDEX_BYTES, PACKS_*, INCOMPLETE_*, etc.).

OPTIONAL:
  --cleanup-stale   Remove incomplete attempts that are not resumable
  --plan-cleanup    Show what cleanup would delete (no changes)
  --telemetry         Telemetry (key-value lines) KEY and INCOMPLETE lines

)";
    return;
  }
  if (cmd == "backup") {
    std::cerr <<
R"(BACKUP

USAGE:
  bsafe.exe backup --repo <path> --volume <C:>
                   [--chunk-kib 4096]
                   [--pack-mib 4096]
                   [--resume]
                   [--rescue]
                   [--coexist strict|warn|force]
                   [--vss-timeout-sec 900]
                   [--vss-provider auto|microsoft|storagecraft|{GUID}]
                   [--vss-no-writers]
                   [--no-vss-auto-fallback-nowriters]

  OR
  bsafe.exe backup --repo <path> --disk <N>
                   [--chunk-kib 4096]
                   [--pack-mib 4096]
                   [--resume]
                   [--rescue]
                   [--coexist strict|warn|force]
                   [--vss-timeout-sec 900]
                   [--vss-provider auto|microsoft|storagecraft|{GUID}]
                   [--vss-no-writers]
                   [--no-vss-auto-fallback-nowriters]

REQUIRED:
  --repo       Target repo path (or use --destination <label> to pick a stored destination)
  At least one of:
  --volume     Volume to snapshot (C:, D:, etc) OR
  --disk       Full disk index (PhysicalDriveN) to back up all mounted volumes on that disk OR
  --include-path <path>  Add the volume containing this path (repeatable). Use for cloud-sync roots (OneDrive, Dropbox, etc.) OR
  --include-cloud-folders  Add volumes that contain standard cloud-sync folders under %USERPROFILE% (OneDrive, Dropbox, Box, Google Drive, iCloud)

OPTIONAL:
  --chunk-kib  Chunk size in KiB (default 4096)
  --pack-mib   Pack file size in MiB (default 4096)
  --no-compress  Store chunks uncompressed (default: compress with XPRESS)
  --verify-on-reuse  Re-read every dedup-reused chunk from packs and confirm SHA before
                     including it in the new manifest. Defense-in-depth against silent pack
                     corruption; adds a read per dedup hit.
  --encrypt      Store chunk payloads encrypted at rest (AES-256-GCM). Requires --password.
                 Audit W5.4: From v1.1, NEW repos default to encrypted. If the operator passes
                 neither --encrypt nor --no-encrypt, BSAFE refuses to create a new plaintext
                 repo (use --allow-plaintext to override that single case). Existing repos are
                 unaffected.
  --no-encrypt   Explicitly choose plaintext for a NEW repo (overrides any --encrypt that a
                 wrapper script may have passed). Because this is an explicit operator choice,
                 it implies --allow-plaintext: backups will run without the additional
                 confirmation flag.
  --allow-plaintext
                 Acknowledge that you really do want a plaintext repo. Only required when
                 the operator passed NO encryption flag at all and the destination is a new
                 repo. Implicit when --no-encrypt is passed or when a saved plan stores
                 encrypt=false. Existing plaintext repos keep working without the flag.
  --password S   Password: env:VARNAME, file:path, stdin, or literal (e.g. --password mysecret)
  --delta      Write delta-chain manifests (smaller incrementals). Restore will replay chain (or a synthetic full if present).
  --usn        Use NTFS USN journal to limit reads/hashes to changed files (NTFS only; falls back when unavailable)
  --synthetic-full-every N  When using --delta, after N delta runs write a synthetic full manifest to cap chain length
  --resume     Resume the newest incomplete backup attempt from <repo>\manifests\incomplete (same machine + volume/disk)
  --rescue     Continue on read errors by zero-filling unreadable blocks (slower, sequential)
  --raw        (disk backup only) Do not use VSS; read all volumes raw from disk. Use for damaged or spare disks.
  --full       Force a full backup: do not use previous manifest to skip unchanged chunks (default: incremental when bsafe.bst has latest for same volume)
  --coexist    Coexistence policy with snapshot/redirect software:
                strict (default): refuse unsafe environments (snapshot boot, redirected target, virtualized NTDS paths)
                warn:             log warnings but continue
                force:            ignore preflight failures and proceed (not recommended)
  --vss-timeout-sec  Timeout for VSS async operations like GatherWriterMetadata and DoSnapshotSet (default 900).
                     Set to 0 to disable timeout (not recommended).
  --vss-provider     Provider selection for AddToSnapshotSet:
                      auto:                      let VSS choose
                      microsoft:                 force Microsoft Software Shadow Copy provider
                      storagecraft:              force StorageCraft provider
                      prefer-storagecraft:       if StorageCraft provider exists, use it; else use Microsoft
                      prefer-microsoft (default):if Microsoft provider exists, use it; else let VSS choose
                      {GUID}:                    force a specific provider id
  --vss-no-writers   Skip GatherWriterMetadata and PrepareForBackup (crash-consistent snapshot).
                     Not safe for AD/SQL unless you explicitly force; intended only as a last-resort workaround
                     when VSS writer enumeration is wedged.
  --no-vss-auto-fallback-nowriters  Disable automatic retry with --vss-no-writers when VSS writer metadata hangs.
  --no-vss           Skip VSS; read volume live. Use for USB sticks and removable drives where VSS fails
                     (AddToSnapshotSet 0x8004230e). Backup is crash-consistent. --resume not supported.
  --no-reg       No registry (e.g. Windows PE); requires explicit --repo
  --gc-after     After success, run gc to apply retention (from repo bsafe.bst)
  --no-capture-pe-drivers  Skip exporting driver packages for WinPE (default is to export after backup)
  --capture-pe-drivers     Same as default; kept for compatibility
  --no-details   Do not write machine details to bsafe.bst (default: write at start of backup)
  --include-transient  Include built-in transient OS files (they are excluded by default):
                 1=\\pagefile.sys
                 2=\\hiberfil.sys
                 3=\\swapfile.sys
                 4=\\DumpStack.log.tmp
                 5=\\Windows\\Temp\\*
                 6=\\$Recycle.Bin\\*
                 7=\\Windows\\SoftwareDistribution\\Download\\*
                 8=\\System Volume Information\\*
  --no-transient (default, kept for backward compatibility)
  --exclude V       Exclude by numeric ids or path spec (repeatable):
                    ids: --exclude 1,2,5 or --exclude 6
                    path: --exclude "C:\Folder\subfolder\" or --exclude "\Windows\Temp\*"
                    successful backup saves this policy in bsafe.bst for successive runs
  --telemetry      Structured output for GUI/scripting
  --recovery-mode    Recovery allowlist; no license check for commands allowed in that mode.
  --pe-backup-token  Legacy; ignored by the agent (was a signed PE capability; no longer enforced).

RESULT:
  Writes machine details to bsafe.bst at the start (unless --no-details). Creates restore point (.bsm) in <repo>\\manifests; updates latest in bsafe.bst; writes chunks to packs and index. With --gc-after, applies retention after success.
)";
    return;
  }

  if (cmd == "restore") {
    std::cerr <<
R"(RESTORE

USAGE:
  bsafe.exe restore --repo <path> --manifest <file.bsm> --out <image> [--format raw|img|iso|vhd|vhd-dynamic|vhdx|vhdx-dynamic]
  bsafe.exe restore --repo <path> --latest --out <image> [--format raw|img|iso|vhd|vhd-dynamic|vhdx|vhdx-dynamic]
  bsafe.exe restore --repo <path> --disk-manifest <file.bdm> --out <image> [--format raw|img|iso|vhd|vhd-dynamic|vhdx|vhdx-dynamic]

REQUIRED:
  --repo       Repo path (or --destination <label> to pick a stored destination)
  --out        Output image path (or \\.\PhysicalDriveN for raw-to-disk; admin required)

CHOICE (one required):
  --manifest       Specific restore point file (.bsm)
  --latest         Restore point referenced by bsafe.bst
  --at <prefix>    Restore point at or before timestamp/prefix
  --disk-manifest  Full disk from a .bdm file

OPTIONAL:
  --password S    Required when repo is encrypted: env:VAR, file:path, stdin, or literal
  --recovery-escrow <file> | --escrow-file <file>  Offline escrow; envelope passphrase via --recovery-password or --password (see: bsafe.exe help recovery-kit)
  --format        Default vhdx-dynamic. Or raw, img, iso, vhd, vhd-dynamic, vhdx, vhdx-dynamic. Extension normalized to format.
  --out-size      Output size (e.g. 100G). Smaller only if data fits; larger adds free space. Omit = backup size.
  --extra-free    Add free space to volume size (e.g. 50G). Not allowed with --out-size. Volume/boot only.
  --boot          Build bootable GPT disk from C: manifest using esp.img/msr.img in boot folder (when only C: backed up).
  --allow-partial   Zero-fill missing or corrupt chunks instead of failing; reports gap counts and exits non-zero so callers know.
                    Replaces the older --best-effort flag (which is still accepted as an alias). Default OFF: any gap is a hard failure.
  --no-verify-chunks   DANGER. Skip per-chunk SHA verification on read. Default ON. Disable only when speed truly outweighs corruption detection.
  --no-repo-side-effects   Suppress run reports and bsafe.bst mutations against the repo during restore. Auto-enabled on Windows PE.
  --force         Allow overwriting an existing output image file. Default OFF (refuses to overwrite).
  --restore-workers N   Worker threads (default auto). Higher can help on fast local repos.
  --restore-pack-order  Restore in pack order (fewer seeks; often faster on UNC).
  --wrap-volume-disk    Single volume (e.g. C:): write GPT disk with one partition so Windows can mount it.
  --no-reg       No registry (e.g. Windows PE); requires explicit --repo

DIFFERENT HARDWARE RESTORE (DHR):
  --dhr                  Inject boot-critical storage drivers so the image boots on different hardware.
                         Uses DISM to add drivers to the offline volume after restore completes.
  --driver-path <folder> Driver folder to search (recursive). Repeatable. If omitted, uses bundled drivers.
  --dhr-force-unsigned   Allow unsigned drivers (maps to DISM /ForceUnsigned).
  --allow-no-drivers     Audit W5.2: do NOT fail when --dhr is requested but 0 drivers were
                         injected. Default behaviour in v1.1+ is to fail in that case (a
                         restored Windows volume that did not get any new storage drivers
                         is very likely to BSOD with INACCESSIBLE_BOOT_DEVICE on first
                         boot on different hardware). Use this when restoring to identical
                         hardware where DHR is not actually needed.

RESULT:
  - Rebuilds a full raw disk image from stored chunks.
  - By default: fails on first missing or corrupt chunk (strict integrity); refuses to overwrite an existing output file (use --force).
  - Per-chunk SHA verification is on by default; --no-verify-chunks disables it (NOT recommended).
  - With --allow-partial (formerly --best-effort): zero-fills missing or corrupt chunks and continues; reports chunks missing from index, chunks in missing packs, sha mismatches, and bytes zero-filled. Process exits non-zero so partial restores are not mistaken for success.
  - --no-repo-side-effects (auto on WinPE) keeps the restore from writing reports or mutating bsafe.bst inside the source repo.
)";
    return;
  }

  if (cmd == "get") {
    std::cerr <<
R"(GET (file extraction)

USAGE:
  bsafe.exe get --repo <path> --latest --path <\path\in\volume> --out <file>
  bsafe.exe get --repo <path> --manifest <file.bsm> --path <\path\in\volume> --out <file>
  bsafe.exe get --repo <path> --at <timestamp> --path <\path\in\volume> --out <file>

REQUIRED:
  --repo       Repo path (or --destination <label>)
  --path       NTFS path inside the volume (e.g. \Windows\NTDS\ntds.dit)
  --out        Output file path

CHOICE (one): --latest | --manifest <file> | --at <prefix>

OPTIONAL:
  --password S   Required when repo is encrypted: env:VAR, file:path, or stdin
  --recovery-escrow <file> | --escrow-file <file>  Offline escrow (see recovery-kit); passphrase via --recovery-password or --password
  --best-effort  Zero-fill missing/corrupt chunks and continue (partial recovery).

NOTES:
  - This is a read-only extraction path and does not require mounting a VHD.
  - Current implementation supports NTFS volumes and extracts the unnamed $DATA stream.

)";
    return;
  }

  if (cmd == "export-wim") {
    std::cerr <<
R"(EXPORT-WIM (capture backup to Windows Imaging Format)

USAGE:
  bsafe.exe export-wim --repo <path> --latest --out <path.wim>
  bsafe.exe export-wim --repo <path> --manifest <file.bsm> --out <path.wim>
  bsafe.exe export-wim --repo <path> --at <timestamp> --out <path.wim>

REQUIRED:
  --repo       Repo path (or --destination <label>)
  --out        Output WIM file path (e.g. C:\backup\image.wim)

CHOICE (one): --latest | --manifest <file> | --at <prefix>

OPTIONAL:
  --password S   Required when repo is encrypted: env:VAR, file:path, or stdin
  --recovery-escrow <file> | --escrow-file <file>  Offline escrow; passphrase via --recovery-password or --password
  --best-effort  Zero-fill missing/corrupt chunks and continue (partial recovery).
  --telemetry      Line-based telemetry output for automation

NOTES:
  - Extracts files from the backup using the same catalog as browse/get (no full disk restore).
  - Stages files to a temp directory and captures them into a WIM using the Windows Imaging API.
  - Supports NTFS volume manifests only. Requires a file catalog (.bscat) from the backup.

)";
    return;
  }

  if (cmd == "save-efi") {
    std::cerr <<
R"(SAVE-EFI

USAGE:
  bsafe.exe save-efi [--volume C:] [--disk <N>]

  Extracts the EFI System Partition (ESP) and Microsoft Reserved Partition (MSR) from a
  disk and writes esp.img and msr.img into a 'boot' folder next to bsafe.exe. Use these
  with restore --boot when you only backed up C: (e.g. from a vanilla Hyper-V
  install). Creates the boot folder if missing; overwrites existing files.

OPTIONAL:
  --volume C:   Use the disk that contains this volume to find ESP/MSR (default: C:)
  --disk N      Use PhysicalDriveN directly instead of resolving from a volume

RESULT:
  - boot\esp.img   ESP image (up to 100 MB)
  - boot\msr.img   MSR image if present (up to 16 MB)

)";
    return;
  }

  if (cmd == "show-machine-info") {
    std::cerr <<
R"(SHOW-MACHINE-INFO

USAGE:
  bsafe.exe show-machine-info --repo <path> [--latest | --manifest <file> | --at <prefix>]

  Prints machine_info from a manifest (cores, arch, computer name, NICs/MACs, disks/partitions/volumes). Use when creating a Hyper-V VM or planning a restore.

CHOICE (one): --latest | --manifest <file> | --at <prefix>

OPTIONAL:
  --telemetry    Emit KEY lines (MANIFEST, MACHINE_INFO) for scripting

)";
    return;
  }

  if (cmd == "verify") {
    std::cerr <<
R"(VERIFY

USAGE:
  bsafe.exe verify --repo <path> (--latest | --manifest <file> | --at <prefix>) [options]

CHOICE (one): --latest | --manifest <file> | --at <prefix>

OPTIONAL:
  --password S   Required when repo is encrypted: env:VAR, file:path, or stdin
  --recovery-escrow <file> | --escrow-file <file>  Offline escrow; passphrase via --recovery-password or --password
  --check-seal   Verify stream seal (if present in manifest). Delta manifests typically have no seal.
  --quick        Audit W5.3: metadata checks (index + pack trailer + range) PLUS payload-hash a
                 random sample of chunks (default 1%, configurable with --quick-sample-pct).
                 Catches corrupt pack bodies that --index-only would miss.
  --index-only   Old --quick behaviour: metadata only, no chunk payload reads at all.
                 Use only when you trust the storage and need the cheapest possible check.
  --quick-sample-pct N
                 Percent of chunks to payload-hash under --quick. 0 = no sampling
                 (equivalent to --index-only). Default 1.
  --pack-hash    Hash packs referenced by manifest; compare to trailer SHA-256 (sequential I/O)
  --pack-hash-all  Hash all packs in repo; compare to trailers. Incompatible with --check-seal and --quick.
  --telemetry      Structured output (PROGRESS, STATS2, RESULT)

EXIT: 0 OK, 3 missing/corrupt chunks or seal mismatch.

)";
    return;
  }

  if (cmd == "list") {
    std::cerr <<
R"(LIST

USAGE:
  bsafe.exe list --repo <path> [--filter-volume C:] [--list-disks]

OPTIONAL:
  --filter-volume   Show only manifests for this volume (C:, D:, ...)
  --list-disks      Include disk manifests from <repo>\disks

NOTE:
  Internal disk-backup .bsm files in manifests (names like *-disk0-meta-* and *-disk0-part2-*) are hidden; they are not separate restore points. Use --list-disks and the .bdm name for full-disk restore; use browse/get with a normal volume .bsm or follow disk restore documentation.

)";
    return;
  }

  if (cmd == "gc") {
    std::cerr <<
R"(GC (RETENTION + CLEANUP)

USAGE:
  bsafe.exe gc --repo <path> [--keep-days N] [--no-keep-latest]

Retention: Omit --keep-days to use <retention> in the repo database when present; otherwise the same plan pick as plan saves (single plan, else plan named default, else first enabled plan, else first listed plan), otherwise 90 days. Saving or deleting a plan refreshes <retention> from that pick. Use set-retention to override explicitly. Use --keep-days for this run only.

OPTIONAL:
  --keep-days N     Keep restore points newer than N days (overrides repo database)
  --no-keep-latest  Allow GC to prune the latest manifest if it is older than --keep-days
  --dry-run         Report what GC would delete without making any changes
  --allow-empty-repo Bypass the per-volume "never delete the last surviving snapshot" guard
  --no-keep-latest  Do not force-keep the manifest referenced as latest in bsafe.bst

RESULT:
  Deletes manifests and disk manifests older than the retention window; removes pack data no kept manifest references. Does not require --password for encrypted repos.
)";
    return;
  }

  if (cmd == "repack") {
    std::cerr <<
R"(REPACK

USAGE:
  bsafe.exe repack --repo <path> [--keep-days N] [--no-keep-latest] [--pack-mib 4096] [--password S]

Retention: Same as gc; omit --keep-days to use repo database (bsafe.bst). Use --keep-days N to override for this run.

OPTIONAL:
  --keep-days N     Keep manifests newer than N days (overrides repo database)
  --no-keep-latest  Do not force-keep the manifest referenced as latest in bsafe.bst
  --pack-mib N      Max pack size in MiB for new packs (default 4096)
  --password S      Required when repo is encrypted: env:VAR, file:path, stdin, or literal
  --recovery-escrow <file> | --escrow-file <file>  Offline escrow; passphrase via --recovery-password or --password

RESULT:
  Rewrites packs and index so only chunks referenced by kept manifests remain. Frees space.
)";
    return;
  }

  if (cmd == "put-details") {
    std::cerr <<
R"(PUT-DETAILS

USAGE:
  bsafe.exe put-details [--repo <path>]

OPTIONAL:
  --repo  Repo path (the backup database is bsafe.bst at repo root). If omitted, uses stored backup path (set-backup-path); use --no-reg to skip stored path so --repo is required.

RESULT:
  Saves machine identity to the repo database (bsafe.bst at repo root): computer name, domain, DNS hostname; OS (product name e.g. Windows 11 Pro or Server 2019, display version e.g. 23H2, build number); network adapters (description, MAC, IP addresses); GPUs; boot type (UEFI/BIOS, GPT/MBR); motherboard (manufacturer, product, serial); physical disks and volumes; system volume; EFI partition if UEFI. Details are not stored in the registry.
)";
    return;
  }

  if (cmd == "get-details") {
    std::cerr <<
R"(GET-DETAILS

USAGE:
  bsafe.exe get-details [--repo <path>]

  To retrieve all saved machine info (identity, OS, IPs, NICs, GPUs, disks, etc.):
  bsafe.exe get-details --repo <path>

OPTIONAL:
  --repo  Repo path (or use stored backup path when not using --no-reg).

RESULT:
  Loads and displays the repo database: machine identity (computer name, domain, DNS hostname); OS (product name, version, build); NICs with description, MAC, and IP addresses; GPUs; motherboard; boot type; system volume and EFI partition; physical disks and volumes; latest manifest; retention; repo size; and the list of every snapshot (volume and disk manifests) available to restore from.
)";
    return;
  }

  if (cmd == "store-bitlocker") {
    std::cerr <<
R"(STORE-BITLOCKER

USAGE:
  bsafe.exe store-bitlocker --repo <path>

REQUIRED:
  --repo  Repo path where the backup database file lives.

RESULT:
  Collects BitLocker recovery passwords from local drives and stores them in the
  repo database. In encrypted repos this is written into encrypted bsafe.bse.
  In non-encrypted repos this is written into plain-text bsafe.bst.
)";
    return;
  }

  if (cmd == "set-retention") {
    std::cerr <<
R"(SET-RETENTION

USAGE:
  bsafe.exe set-retention --repo <path> --keep-days <N> [--no-keep-latest]

REQUIRED:
  --repo       Repo path (e.g. C:\backup or \\server\share\backup)
  --keep-days  Keep restore points newer than N days

OPTIONAL:
  --no-keep-latest  Do not always retain the latest restore point regardless of age (default is to keep latest)

RESULT:
  Saves retention to the repo database (bsafe.bst or bsafe.bse). gc and backup --gc-after use it when --keep-days is not passed. Use get-details --repo to view.
)";
    return;
  }

  if (cmd == "set-backup-path") {
    std::cerr <<
R"(SET-BACKUP-PATH

USAGE:
  bsafe.exe set-backup-path [--repo <path>]

OPTIONAL:
  --repo  Path to backup/repo (local or UNC). Stored in HKLM\SOFTWARE\bsafe\RecoveryInfo\BackupPath.

RESULT:
  With --repo: saves path to registry so commands can omit --repo. Without --repo: prints stored path.
)";
    return;
  }

  if (cmd == "set-backup-credentials") {
    std::cerr <<
R"(SET-BACKUP-CREDENTIALS

USAGE:
  bsafe.exe set-backup-credentials --user <DOMAIN\user or .\user> [--pass <password>]

REQUIRED:
  --user  Domain or local account (e.g. DOMAIN\backupuser or .\LocalAdmin).

OPTIONAL:
  --pass  Password. If omitted, consider setting from environment for scripting.

RESULT:
  Stores credentials in Windows Credential Manager for the share root of the stored backup path. Run set-backup-path --repo <path> first.
)";
    return;
  }

  if (cmd == "set-repo-encrypt-password") {
    std::cerr <<
R"(SET-REPO-ENCRYPT-PASSWORD

USAGE:
  bsafe.exe set-repo-encrypt-password --repo <path> [--pass <password>]

REQUIRED:
  --repo  Backup repo path (local or UNC). Password is stored for this repo in Windows Credential Manager.

OPTIONAL:
  --pass  Encryption password. If omitted, reads one line from stdin (for scripting: echo mypass | bsafe set-repo-encrypt-password --repo E:\Backups).

RESULT:
  Stores the password in Windows Credential Manager. Backup and plan-run will use it when the repo is encrypted and --password is not supplied (e.g. scheduled backups, headless servers).
)";
    return;
  }

  if (cmd == "delete-repo-encrypt-password") {
    std::cerr <<
R"(DELETE-REPO-ENCRYPT-PASSWORD

USAGE:
  bsafe.exe delete-repo-encrypt-password --repo <path>

REQUIRED:
  --repo  Backup repo path. Removes the stored encryption password for this repo from Credential Manager.

RESULT:
  Removes the credential. Future backups to this repo will require --password or re-running set-repo-encrypt-password.
)";
    return;
  }

  if (cmd == "add-destination") {
    std::cerr <<
R"(ADD-DESTINATION

USAGE:
  bsafe.exe add-destination --name <label> --repo <path>

REQUIRED:
  --name  Label for this destination (e.g. E-Backups, NAS). No backslash.
  --repo  Backup/repo path (local or UNC, e.g. E:\Backups or \\server\share\backup).

RESULT:
  Stores under HKLM\SOFTWARE\bsafe\Destinations\<label>. For UNC destinations, run add-user --name <label> next.
)";
    return;
  }

  if (cmd == "delete-destination") {
    std::cerr <<
R"(DELETE-DESTINATION

USAGE:
  bsafe.exe delete-destination --name <label>

REQUIRED:
  --name  Label of the destination to remove (e.g. E-Backups).
)";
    return;
  }

  if (cmd == "list-destinations") {
    std::cerr <<
R"(LIST-DESTINATIONS

USAGE:
  bsafe.exe list-destinations

RESULT:
  Prints each destination name and path. Use --destination <label> with backup or restore to use one.
)";
    return;
  }

  if (cmd == "add-user") {
    std::cerr <<
R"(ADD-USER

USAGE:
  bsafe.exe add-user --name <destination> --user <DOMAIN\username or username> [--pass <password> | --password env:VAR | --password stdin]

REQUIRED:
  --name  Label of the UNC destination to add credentials for (from add-destination).
  --user  Domain and username (DOMAIN\user) or username only. Username only = local account (.\username).

OPTIONAL:
  --pass  Password for the account (avoid in scripts; use --password env:VAR or pipe to stdin).
  --password  env:VARNAME = read from environment; file:path = read from file; stdin = one line from stdin.
              If neither --pass nor --password given, reads one line from stdin (for: echo mypass | bsafe add-user --name NAS --user Admin).

RESULT:
  Stores credentials for that destination (used by backup, plan-run, and bsafe.exe --destination). Same store as GUI Manage > Destinations > Save.
)";
    return;
  }

  if (cmd == "uninstall-cleanup") {
    std::cerr <<
R"(UNINSTALL-CLEANUP

USAGE:
  bsafe.exe uninstall-cleanup

  Removes all BSAFE-stored credentials from Windows Credential Manager and the registry fallback.
  Used by the installer during uninstall; can also be run manually (e.g. before reinstall).
  Requires elevation. No options.
)";
    return;
  }

  if (cmd == "recovery-kit") {
    std::cerr <<
R"(RECOVERY-KIT

USAGE:
  bsafe.exe recovery-kit export --repo <path> --out <directory> [--recovery-label <note>]
  bsafe.exe recovery-kit escrow-create --repo <path> --out <file.bsescrow> --password <repo secret>
      [--recovery-password <vault secret> | --recovery-password-generate]

SUBCOMMANDS:
  export         Write recovery_kit.txt with public repo crypto parameters, normalized path key, and hints.
                 For encrypted repos use one of: --password (repo passphrase), Credential Manager, or
                 --recovery-escrow | --escrow-file <path>, with --recovery-password or --password (to read bsafe.bse for <latest> metadata).
  escrow-create  Wrap the 32-byte repo chunk/BSE symmetric key in an offline escrow protected by a
                 separate passphrase (PBKDF2 + AES-GCM, bound to this repo's repo.encrypted + path).

COMMON FLAGS:
  --repo <path>

ESCROW UNLOCK (runtime, for get/restore/verify/mount/export-wim/repack/etc.):
  --recovery-escrow <path.bsescrow> | --escrow-file <path>   Offline escrow file from escrow-create
  --recovery-password S   Envelope passphrase (env:, file:, stdin, literal). If omitted, --password is used as the envelope passphrase when an escrow file is set.
  --escrow-binding-repo-path "<text>"   Cross-machine / WinPE recovery: override the repo path string
                              mixed into the escrow binding hash. Pass the exact
                              "Credential-normalized repo key" line from the
                              original agent's recovery_kit.txt. Required only when
                              the recovery repo path differs from the path the
                              agent used at escrow-create time.

NOTES:
  - Keep the escrow file and its recovery passphrase strictly separate from the repo copy.
  - Repo encryption passphrase and recovery passphrase are independent; rotating one does not rotate the other.
  - The "Credential-normalized repo key" line is written to recovery_kit.txt by recovery-kit export and
    is the only correct input for --escrow-binding-repo-path.

)";
    return;
  }

  if (cmd == "mount") {
    std::cerr <<
R"(MOUNT

USAGE:
  bsafe.exe mount --repo <path> (--latest | --manifest <file> | --at <prefix>) [options]

  Runs an interactive command-line shell to browse and extract files from the backup
  (no full restore or temp VHDX). Use ls, cd, find, get, etc. No drive letter is mounted.
  For GUI-style browsing, use the Configurator Repo browser or "bsafe browse --list-dir".

CHOICE (one): --latest | --manifest <file> | --at <prefix>

OPTIONAL:
  --password S      Required when repo is encrypted: env:VAR, file:path, stdin, or literal
  --recovery-escrow <file> | --escrow-file <file>  Offline escrow; passphrase via --recovery-password or --password
  --best-effort     Zero-fill missing/corrupt chunks
  --no-console      Allocate a console when launched without one (e.g. from GUI)

INTERACTIVE SHELL COMMANDS:
  ls          List current directory
  cd <dir>    Change directory (cd .. to go up)
  find <pat>  Search for files by name
  get <f> <o> Extract file to local path
  info <file> Show file details
  pwd         Print current path
  tree        Show directory tree
  quit        Exit

RESULT:
  Interactive shell for browsing and extracting files.
)";
    return;
  }

  if (cmd == "browse") {
    std::cerr <<
R"(BROWSE

  Alias for: mount (interactive command-line browser).
  See: bsafe.exe mount --help
)";
    return;
  }

  if (cmd == "license-activate") {
    std::cerr <<
R"(LICENSE-ACTIVATE

USAGE:
  bsafe.exe license-activate --license-server <url> --license-key <key> [--machine-id <id>] [--dont-verify-cert]

REQUIRED:
  --license-server  Licensing server base URL (http:// or https://)
  --license-key     License key to activate

OPTIONAL:
  --machine-id        Override machine id sent to server (default: local computer name)
  --dont-verify-cert  DEV/TEST BUILDS ONLY. Skip TLS certificate verification for licensing HTTPS calls.
                      Honored only in builds compiled with -DBSAFE_DEV_TLS_BYPASS; release/production
                      binaries ignore this flag and always verify the licensing server certificate.

)";
    return;
  }

  if (cmd == "license-refresh") {
    std::cerr <<
R"(LICENSE-REFRESH

USAGE:
  bsafe.exe license-refresh [--license-server <url>] [--dont-verify-cert]

OPTIONAL:
  --license-server    Override cached licensing server URL for this refresh and cache update
  --dont-verify-cert  DEV/TEST BUILDS ONLY. Skip TLS certificate verification for licensing HTTPS calls.
                      Honored only in builds compiled with -DBSAFE_DEV_TLS_BYPASS; release/production
                      binaries ignore this flag and always verify the licensing server certificate.

)";
    return;
  }

  if (cmd == "scheduler-catchup-get") {
    std::cerr <<
R"(SCHEDULER-CATCHUP-GET

USAGE:
  bsafe.exe scheduler-catchup-get [--telemetry]

RESULT:
  Shows scheduler catch-up grace minutes used when a scheduled minute was briefly missed.
  Stored at HKLM\SOFTWARE\bsafe\Config\SchedulerCatchupMinutes.

)";
    return;
  }

  if (cmd == "scheduler-catchup-set") {
    std::cerr <<
R"(SCHEDULER-CATCHUP-SET

USAGE:
  bsafe.exe scheduler-catchup-set --scheduler-catchup-minutes <0-30> [--telemetry]

OPTIONS:
  --scheduler-catchup-minutes  0 disables catch-up (exact minute only).
                               1-30 allows delayed start within that many minutes.

RESULT:
  Writes HKLM\SOFTWARE\bsafe\Config\SchedulerCatchupMinutes.
  Restart service not required; scheduler reads it continuously.

)";
    return;
  }

  std::cerr << "Unknown command for help: " << cmd << "\n";
}
