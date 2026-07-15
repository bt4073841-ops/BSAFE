#include "bsafe_core.h"

#include <windows.h>
#include <winnetwk.h>

#include "../../bsafe/src/bsafe_common.h"
#include "../../bsafe/src/bsafe_format.h"
#include "../../bsafe/src/args.h"
#include "../../bsafe/src/bsafe_license.h"
#include "../../bsafe/src/bsafe_recovery.h"
#include "../../bsafe/src/bsafe_report.h"
#include "../../bsafe/src/bsafe_repo.h"
#include "../../bsafe/src/repo_recovery_escrow.h"
#include "../../bsafe/src/schedule_plan_spec.h"
// BENDOC Task 8e: propagate the current correlation id from the parent
// process (service IPC scope, UpdaterService Scope, etc) into every CLI
// subprocess we spawn so logs stitch end-to-end without per-command code
// changes.
#include "../../bsafe_service_common/bsafe_corr.h"
#include "../../bsafe_service_common/registry_secret.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <regex>
#include <sstream>

namespace fs = std::filesystem;

namespace {

std::string narrow_utf8(const std::wstring& w) {
  if (w.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  std::string s(n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
  return s;
}

std::wstring quote_arg(const std::wstring& s) {
  if (s.find_first_of(L" \t\"") == std::wstring::npos) return s;
  std::wstring out = L"\"";
  for (size_t i = 0; i < s.size(); ++i) {
    size_t numBackslashes = 0;
    while (i < s.size() && s[i] == L'\\') { ++i; ++numBackslashes; }
    if (i == s.size()) {
      out.append(numBackslashes * 2, L'\\');
      break;
    } else if (s[i] == L'"') {
      out.append(numBackslashes * 2 + 1, L'\\');
      out += L'"';
    } else {
      out.append(numBackslashes, L'\\');
      out += s[i];
    }
  }
  out += L"\"";
  return out;
}

std::wstring build_cmdline(const std::wstring& exe, const std::vector<std::wstring>& args) {
  std::wstring cmd = quote_arg(exe);
  for (const auto& a : args) {
    cmd += L" ";
    cmd += quote_arg(a);
  }
  return cmd;
}

// Returns `args`, possibly with `--op-id <bsafe::corr::Current()>` appended
// so the child CLI inherits the parent's correlation scope. We do NOT
// override an explicit caller-supplied --op-id (the caller is the
// authority on what id this particular subprocess should advertise; the
// service's run_cli verb, for instance, may want to use the requestId from
// the IPC message), and we do NOT inject anything when there is no active
// Scope on the calling thread (Current() returns ""). The injection is the
// single source of truth for service -> CLI correlation, which removes the
// need for every cmd_*.cpp to remember to forward the id.
std::vector<std::wstring> with_propagated_op_id(const std::vector<std::wstring>& args) {
  const std::string& cur = bsafe::corr::Current();
  if (cur.empty()) return args;
  for (const auto& a : args) {
    if (a == L"--op-id") return args;
  }
  std::vector<std::wstring> out = args;
  out.push_back(L"--op-id");
  out.emplace_back(cur.begin(), cur.end());
  return out;
}

bool write_machine_server_config(const Report::ServerConfig& cfg, std::string& errOut) {
  HKEY hRoot = nullptr;
  LONG r = RegCreateKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", 0, nullptr,
                           REG_OPTION_NON_VOLATILE, KEY_READ | KEY_WRITE, nullptr, &hRoot, nullptr);
  if (r != ERROR_SUCCESS || !hRoot) {
    errOut = "Failed to open HKLM\\SOFTWARE\\bsafe\\Config for write.";
    return false;
  }

  auto close = [&]() { RegCloseKey(hRoot); };
  const std::wstring wUrl = widen(cfg.url);
  const std::wstring wKey = widen(cfg.apiKey);
  const DWORD oneOrZero = cfg.skipCertVerify ? 1u : 0u;

  bool ok = true;
  ok = ok && (RegSetValueExW(hRoot, L"ManagerServerUrl", 0, REG_SZ,
                             (const BYTE*)wUrl.c_str(), (DWORD)((wUrl.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS);
  ok = ok && (RegSetValueExW(hRoot, L"ManagerApiKey", 0, REG_SZ,
                             (const BYTE*)wKey.c_str(), (DWORD)((wKey.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS);
  ok = ok && (RegSetValueExW(hRoot, L"ManagerSkipCertVerify", 0, REG_DWORD,
                             (const BYTE*)&oneOrZero, sizeof(oneOrZero)) == ERROR_SUCCESS);

  // Clear stale pairing secret from any previous enrollment. Store the freshly
  // issued token when /api/register returned one; otherwise clear stale tokens
  // so the heartbeat/WS loop can recover with a bootstrap heartbeat.
  //
  // Audit follow-up: AgentToken and PairingSecret go through the
  // DPAPI-wrapped helper (bsafe_service_common/registry_secret.h)
  // so the persisted bytes are never plaintext. The helpers also
  // wipe any pre-existing legacy plaintext value of the same name
  // as part of the write/delete, which is exactly what this code
  // path expects for the "clear stale" semantics.
  if (!cfg.agentToken.empty()) {
    ok = ok && bsafe::service::secret::WriteProtectedString(
                   HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config",
                   L"AgentToken", cfg.agentToken);
  } else {
    bsafe::service::secret::DeleteProtectedString(
        HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"AgentToken");
  }
  bsafe::service::secret::DeleteProtectedString(
      HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"PairingSecret");

  close();
  if (!ok) errOut = "Failed to write one or more Manager* registry values.";
  return ok;
}

static std::string trunc_utf8(const std::string& s, size_t maxBytes) {
  if (s.size() <= maxBytes) return s;
  size_t pos = maxBytes;
  while (pos > 0 && (s[pos] & 0xC0) == 0x80) --pos;
  return s.substr(0, pos) + "...";
}

static std::string json_escape_str(const std::string& s) {
  std::string o;
  o.reserve(s.size() + 8);
  for (unsigned char c : s) {
    switch (c) {
      case '"':
        o += "\\\"";
        break;
      case '\\':
        o += "\\\\";
        break;
      case '\b':
        o += "\\b";
        break;
      case '\f':
        o += "\\f";
        break;
      case '\n':
        o += "\\n";
        break;
      case '\r':
        o += "\\r";
        break;
      case '\t':
        o += "\\t";
        break;
      default:
        if (c < 0x20) {
          static const char* hx = "0123456789abcdef";
          o += "\\u00";
          o.push_back(hx[c >> 4]);
          o.push_back(hx[c & 0xf]);
        } else {
          o.push_back(static_cast<char>(c));
        }
    }
  }
  return o;
}

static constexpr size_t kMaxChildPipeCapture = 256u * 1024u;

static void terminate_process_and_wait(HANDLE process, UINT exitCode) {
  if (!process) return;
  TerminateProcess(process, exitCode);
  WaitForSingleObject(process, 30000);
}

static void append_capped(std::string& dst, const char* p, size_t len) {
  if (len == 0 || dst.size() >= kMaxChildPipeCapture) return;
  size_t take = len;
  if (dst.size() + take > kMaxChildPipeCapture) take = kMaxChildPipeCapture - dst.size();
  dst.append(p, take);
}

}  // namespace

namespace BsafeCore {

std::wstring GetBsafeExePath() {
  wchar_t modPath[MAX_PATH] = {};
  if (!GetModuleFileNameW(nullptr, modPath, MAX_PATH)) return L"bsafe.exe";
  fs::path p(modPath);
  // Service/GUI live beside BSAFE in the same install folder.
  return (p.parent_path() / L"bsafe.exe").wstring();
}

ExecResult RunBsafe(const std::vector<std::wstring>& args, uint32_t timeoutMs) {
  ExecResult r;
  std::wstring exe = GetBsafeExePath();
  std::wstring cmdLine = build_cmdline(exe, with_propagated_op_id(args));
  std::wstring cmdLineMutable = cmdLine;

  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;

  HANDLE outRead = nullptr, outWrite = nullptr;
  HANDLE errRead = nullptr, errWrite = nullptr;
  if (!CreatePipe(&outRead, &outWrite, &sa, 0)) {
    r.error = "CreatePipe stdout failed";
    return r;
  }
  if (!CreatePipe(&errRead, &errWrite, &sa, 0)) {
    CloseHandle(outRead);
    CloseHandle(outWrite);
    r.error = "CreatePipe stderr failed";
    return r;
  }
  SetHandleInformation(outRead, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(errRead, HANDLE_FLAG_INHERIT, 0);

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  si.hStdOutput = outWrite;
  si.hStdError = errWrite;

  PROCESS_INFORMATION pi{};
  BOOL ok = CreateProcessW(nullptr, &cmdLineMutable[0], nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
  CloseHandle(outWrite);
  CloseHandle(errWrite);
  if (!ok) {
    r.error = "CreateProcessW failed: " + std::to_string((int)GetLastError());
    CloseHandle(outRead);
    CloseHandle(errRead);
    return r;
  }

  DWORD waitRc = WaitForSingleObject(pi.hProcess, timeoutMs);
  if (waitRc == WAIT_TIMEOUT) {
    terminate_process_and_wait(pi.hProcess, 124);
    r.timedOut = true;
  }

  DWORD exitCode = 1;
  GetExitCodeProcess(pi.hProcess, &exitCode);
  r.exitCode = (int)exitCode;

  char buf[4096];
  DWORD n = 0;
  while (ReadFile(outRead, buf, sizeof(buf), &n, nullptr) && n > 0) append_capped(r.output, buf, n);
  while (ReadFile(errRead, buf, sizeof(buf), &n, nullptr) && n > 0) append_capped(r.error, buf, n);

  CloseHandle(outRead);
  CloseHandle(errRead);
  CloseHandle(pi.hProcess);
  CloseHandle(pi.hThread);
  return r;
}

ExecResult RunBsafeStream(const std::vector<std::wstring>& args,
                          const std::function<void(const std::string&)>& onStdoutLine,
                          uint32_t timeoutMs,
                          const std::function<bool()>& shouldCancel) {
  ExecResult r;
  std::wstring exe = GetBsafeExePath();
  std::wstring cmdLine = build_cmdline(exe, with_propagated_op_id(args));
  std::wstring cmdLineMutable = cmdLine;

  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;

  HANDLE outRead = nullptr, outWrite = nullptr;
  HANDLE errRead = nullptr, errWrite = nullptr;
  if (!CreatePipe(&outRead, &outWrite, &sa, 0)) {
    r.error = "CreatePipe stdout failed";
    return r;
  }
  if (!CreatePipe(&errRead, &errWrite, &sa, 0)) {
    CloseHandle(outRead);
    CloseHandle(outWrite);
    r.error = "CreatePipe stderr failed";
    return r;
  }
  SetHandleInformation(outRead, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(errRead, HANDLE_FLAG_INHERIT, 0);

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  si.hStdOutput = outWrite;
  si.hStdError = errWrite;

  PROCESS_INFORMATION pi{};
  BOOL ok = CreateProcessW(nullptr, &cmdLineMutable[0], nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
  CloseHandle(outWrite);
  CloseHandle(errWrite);
  if (!ok) {
    r.error = "CreateProcessW failed: " + std::to_string((int)GetLastError());
    CloseHandle(outRead);
    CloseHandle(errRead);
    return r;
  }

  std::string stdoutLineBuf;
  auto pump_pipe = [&](HANDLE h, std::string& dst, bool callbacks, bool flush = false) {
    char buf[2048];
    DWORD n = 0, avail = 0;
    while (PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
      if (!ReadFile(h, buf, sizeof(buf), &n, nullptr) || n == 0) break;
      append_capped(dst, buf, n);
      if (callbacks && onStdoutLine) {
        append_capped(stdoutLineBuf, buf, n);
        size_t p = 0;
        for (;;) {
          size_t eol = stdoutLineBuf.find('\n', p);
          if (eol == std::string::npos) break;
          std::string line = stdoutLineBuf.substr(p, eol - p);
          if (!line.empty() && line.back() == '\r') line.pop_back();
          onStdoutLine(line);
          p = eol + 1;
        }
        if (p > 0) stdoutLineBuf.erase(0, p);
      }
    }
    if (flush && callbacks && onStdoutLine && !stdoutLineBuf.empty()) {
      onStdoutLine(stdoutLineBuf);
      stdoutLineBuf.clear();
    }
  };

  const ULONGLONG start = GetTickCount64();
  for (;;) {
    pump_pipe(outRead, r.output, true);
    pump_pipe(errRead, r.error, false);
    DWORD wr = WaitForSingleObject(pi.hProcess, 100);
    if (wr == WAIT_OBJECT_0) break;
    if (shouldCancel && shouldCancel()) {
      terminate_process_and_wait(pi.hProcess, 130);
      break;
    }
    if (timeoutMs > 0 && (GetTickCount64() - start) > timeoutMs) {
      terminate_process_and_wait(pi.hProcess, 124);
      r.timedOut = true;
      break;
    }
  }

  pump_pipe(outRead, r.output, true, true);
  pump_pipe(errRead, r.error, false);

  DWORD exitCode = 1;
  GetExitCodeProcess(pi.hProcess, &exitCode);
  r.exitCode = (int)exitCode;

  CloseHandle(outRead);
  CloseHandle(errRead);
  CloseHandle(pi.hProcess);
  CloseHandle(pi.hThread);
  return r;
}

ExecResult SetServer(const std::wstring& serverUrl, const std::wstring& apiKey, bool dontVerifyCert) {
  ExecResult r;
  Report::ServerConfig cfg;
  cfg.url = narrow_utf8(serverUrl);
  cfg.apiKey = narrow_utf8(apiKey);
  cfg.skipCertVerify = dontVerifyCert;
  if (cfg.url.empty() || cfg.apiKey.empty()) {
    r.exitCode = 2;
    r.error = "server-url and api-key are required.";
    return r;
  }

  // Include existing agent token so re-registration succeeds on a manager
  // that already has this machine enrolled.
  //
  // Audit follow-up: route through the DPAPI-wrapped helper so this
  // call site no longer relies on REG_SZ plaintext. The first read
  // after an upgrade also opportunistically rewrites any legacy
  // plaintext value as encrypted, which closes the migration loop
  // for installs that have not yet executed the service-side seam.
  {
    std::string existing = bsafe::service::secret::ReadProtectedString(
        HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"AgentToken", "");
    if (!existing.empty()) cfg.agentToken = existing;
  }

  auto reg = Report::TestAndRegister(cfg, "", "default", "incremental");
  if (!reg.ok) {
    r.exitCode = 2;
    r.error = "Server connection failed: " + reg.errorMsg;
    return r;
  }
  if (!reg.agentToken.empty()) cfg.agentToken = reg.agentToken;
  std::string err;
  if (!write_machine_server_config(cfg, err)) {
    r.exitCode = 2;
    r.error = err;
    return r;
  }
  r.exitCode = 0;
  r.output = "Dashboard server configured.\nURL: " + cfg.url + "\n";
  return r;
}

ExecResult LicenseActivate(const std::wstring& repo, const std::wstring& serverUrl, const std::wstring& licenseKey, bool dontVerifyCert) {
  ExecResult r;
  fs::path repoRoot(repo);
  std::string machineName = narrow(get_machine_name());
  if (machineName.empty()) machineName = "unknown-machine";
  std::string machineId = get_stable_machine_id();
  if (machineId.empty()) machineId = machineName;
  License::Policy p;
  std::string err;
  if (!License::ActivateAndCache(repoRoot, narrow_utf8(serverUrl), narrow_utf8(licenseKey), machineId, machineName,
                                 dontVerifyCert, err, &p)) {
    r.exitCode = 2;
    r.error = err;
    return r;
  }
  r.exitCode = 0;
  r.output = "License activated.\nPlan: " + p.planName + " (" + p.planId + ")";
  return r;
}

ExecResult LicenseRefresh(const std::wstring& repo, const std::wstring& serverUrl, bool dontVerifyCert,
                          bool* outServerRejected) {
  ExecResult r;
  if (outServerRejected) *outServerRejected = false;
  fs::path repoRoot(repo);
  License::Policy p;
  std::string err;
  bool serverRejected = false;
  if (!License::RefreshAndCache(repoRoot, narrow_utf8(serverUrl), dontVerifyCert, err, &p, &serverRejected)) {
    r.exitCode = 2;
    r.error = err;
    if (outServerRejected) *outServerRejected = serverRejected;
    return r;
  }
  r.exitCode = 0;
  r.output = "License refreshed.\nPlan: " + p.planName + " (" + p.planId + ")";
  return r;
}

ExecResult LicenseStatus(const std::wstring& repo) {
  ExecResult r;
  fs::path repoRoot(repo);
  License::Policy p;
  if (!License::ReadCachedPolicy(repoRoot, p) && !License::ReadCachedPolicy(repoRoot, p, true)) {
    p = License::Policy{};
  }
  std::ostringstream o;
  o << "License status\n"
    << "  Activated: " << (p.activated ? "yes" : "no") << "\n"
    << "  Plan: " << p.planName << " (" << p.planId << ")\n"
    << "  Server: " << p.serverUrl << "\n"
    << "  Machine ID: " << p.machineId << "\n"
    << "  Max repo bytes: " << p.maxRepoBytes << "\n"
    << "  Features: remote=" << (p.canRemoteCommand ? "yes" : "no")
    << " bare_metal=" << (p.canBareMetal ? "yes" : "no")
    << " delta=" << (p.canDelta ? "yes" : "no")
    << " encryption=" << (p.canEncryption ? "yes" : "no") << "\n";
  if (!p.tokenExpiryUtc.empty()) o << "  Token expiry: " << p.tokenExpiryUtc << "\n";
  if (p.checkIntervalHours > 0) o << "  Check interval (hours, from server): " << p.checkIntervalHours << "\n";
  if (p.nextCheckAtEpoch > 0) o << "  Next check: " << License::FormatEpochUtc(p.nextCheckAtEpoch) << "\n";
  r.exitCode = 0;
  r.output = o.str();
  return r;
}

LicensePolicySnapshot GetLicensePolicy(const std::wstring& repo) {
  LicensePolicySnapshot s;
  fs::path repoRoot(repo);
  License::Policy p;
  if (!License::ReadCachedPolicy(repoRoot, p) && !License::ReadCachedPolicy(repoRoot, p, true)) {
    p = License::Policy{};
  }
  s.activated = p.activated;
  s.planId = p.planId;
  s.planName = p.planName;
  s.canRemoteCommand = p.canRemoteCommand;
  s.canBareMetal = p.canBareMetal;
  s.canDelta = p.canDelta;
  s.canEncryption = p.canEncryption;
  s.maxRepoBytes = p.maxRepoBytes;
  // renewalDate historically points at the JWT expiry (short-lived). Prefer
  // the real license expiry (e.g. trial deadline) when present, so users
  // see when their license actually ends, not when the next refresh fires.
  s.renewalDate = !p.licenseExpiryUtc.empty() ? p.licenseExpiryUtc : p.tokenExpiryUtc;
  s.licenseExpiresAt = p.licenseExpiryUtc;
  if (p.nextCheckAtEpoch > 0) s.nextCheckAtUtc = License::FormatEpochUtc(p.nextCheckAtEpoch);
  s.checkIntervalHours = p.checkIntervalHours;
  return s;
}

bool IsLicenseEnforcementPassing(const std::wstring& repo, std::string* outError) {
  if (outError) outError->clear();
  Args a{};
  a.cmd = "backup";
  if (!repo.empty()) a.repo = repo;
  std::string err;
  License::Policy pol;
  const bool ok = License::EnforceCommandPolicy(a, err, &pol);
  if (!ok && outError) *outError = err;
  return ok;
}

bool IsLicenseRefreshDue(const std::wstring& repo) {
  return License::IsRefreshDue(fs::path(repo));
}

ExecResult LicenseClearCache() {
  ExecResult r;
  std::string err;
  if (!License::ClearCachedPolicy(err)) {
    r.exitCode = 2;
    r.error = err;
    return r;
  }
  r.exitCode = 0;
  r.output = "Machine license cache cleared.";
  return r;
}

ExecResult AddDestination(const std::wstring& name, const std::wstring& repoPath) {
  ExecResult r;
  Recovery::EnsureRecoveryRegistryKeys();
  if (name.empty() || repoPath.empty()) {
    r.exitCode = 2;
    r.error = "destination name and repo path are required.";
    return r;
  }
  if (!Recovery::AddDestination(name, repoPath)) {
    r.exitCode = 2;
    r.error = "failed to add destination.";
    return r;
  }
  r.exitCode = 0;
  r.output = "Destination added.";
  return r;
}

ExecResult ListDestinations() {
  ExecResult r;
  auto list = Recovery::ListDestinations();
  for (const auto& d : Recovery::ListRememberedRepoPaths())
    list.push_back(d);
  std::ostringstream o;
  for (const auto& d : list) {
    o << narrow(d.name) << "\t" << narrow(d.path) << "\n";
  }
  r.exitCode = 0;
  r.output = o.str();
  return r;
}

bool DeleteDestination(const std::wstring& name) {
  return Recovery::DeleteDestination(name);
}

bool SetDestinationCredentials(const std::wstring& name, const std::wstring& user, const std::wstring& password) {
  return Recovery::SetDestinationCredentials(name, user, password);
}

bool GetDestinationCredentialsUser(const std::wstring& name, std::string& outUser) {
  outUser.clear();
  std::wstring user, pass;
  if (!Recovery::GetCredentialsForDestination(name, user, pass)) return false;
  outUser = narrow_utf8(user);
  return true;
}

ExecResult PlanAdd(const std::wstring& repo, const std::wstring& name, const std::wstring& type, int keepDays, const std::wstring& volume,
                   const std::wstring& scheduleMode, const std::wstring& scheduleTimeUtc, bool encrypt, bool noVss, bool includeTransient) {
  ExecResult r;
  fs::path repoRoot(repo);
  if (repoRoot.empty()) {
    r.exitCode = 2;
    r.error = "repo is required.";
    return r;
  }
  std::error_code ec;
  fs::create_directories(repoRoot, ec);

  std::string planName = narrow_utf8(name);
  if (planName.empty()) {
    planName = Recovery::GenerateUniquePlanName(repoRoot, "default");
  } else if (Recovery::PlanExistsInRepo(repoRoot, planName)) {
    r.exitCode = 2;
    r.error = "A plan named \"" + planName + "\" already exists in this repo. Choose a different name.";
    return r;
  }

  Recovery::BackupPlan p;
  p.name = planName;
  p.type = narrow_utf8(type.empty() ? L"incremental" : type);
  p.repoPath = repoRoot.wstring();
  p.keepDays = keepDays > 0 ? (uint32_t)keepDays : 90;
  p.keepLatest = true;
  p.enabled = true;
  p.encrypt = encrypt;
  p.noVss = noVss;
  p.includeTransient = includeTransient;
  p.volume = volume;
  Recovery::ApplyVolumeFieldToPlan(p);
  const bool modeProvided = !scheduleMode.empty();
  std::string schedMode = modeProvided ? bsafe_schedule_spec::lower_ascii(narrow_utf8(scheduleMode)) : std::string("none");
  if (schedMode.empty()) schedMode = "none";
  std::string schedTime = narrow_utf8(scheduleTimeUtc);
  if (!schedTime.empty()) bsafe_schedule_spec::normalize_manager_schedule_spec(schedTime);
  if (!schedTime.empty() && !modeProvided) bsafe_schedule_spec::infer_mode_if_none(schedMode, schedTime);
  if (schedMode == "none") {
    schedTime.clear();
  } else {
    if (schedMode == "daily" && !bsafe_schedule_spec::is_hhmm_utc(schedTime)) {
      r.exitCode = 2;
      r.error = "Daily schedule requires a single HH:MM time (UTC).";
      return r;
    }
    if (schedMode == "weekly" && !bsafe_schedule_spec::is_weekly_spec_utc(schedTime)) {
      r.exitCode = 2;
      r.error = "Weekly schedule requires day@HH:MM (UTC), for example mon@02:30.";
      return r;
    }
    if (schedMode == "custom" && !bsafe_schedule_spec::is_custom_spec_utc(schedTime)) {
      r.exitCode = 2;
      r.error =
          "Custom schedule requires days@interval@HH:MM-HH:MM (for example mon,tue@2h@06:00-18:00). Use 24h for once per day on selected days.";
      return r;
    }
    if (schedMode != "daily" && schedMode != "weekly" && schedMode != "custom") {
      r.exitCode = 2;
      r.error = "Unknown schedule mode.";
      return r;
    }
  }
  p.scheduleMode = schedMode;
  p.scheduleTimeUtc = schedTime;
  if (!EnsureRepoConnected(repo)) {
    r.exitCode = 2;
    r.error = "Cannot reach the repo path. For a network share (UNC), set destination credentials first, then try again.";
    return r;
  }
  if (!Recovery::UpsertPlanInRepo(repoRoot, p)) {
    r.exitCode = 2;
    std::string xml;
    const bool canRead = Recovery::ReadRepoDatabaseXml(repoRoot, xml);
    if (!canRead) {
      if (IsRepoEncrypted(repoRoot)) {
        r.error = "A repo already exists at this path and is encrypted. Enter the encryption password in the plan form and save again so the password can be stored in Credential Manager, or use a different folder.";
      } else {
        r.error = "A repo already exists at this path but the database file (bsafe.bst) cannot be read. Check network share access and permissions.";
      }
    } else {
      r.error = "Cannot write the repo database (bsafe.bst). Check that the share allows write access and that the disk is not full.";
    }
    return r;
  }
  r.exitCode = 0;
  r.output = "Plan \"" + p.name + "\" added.";
  return r;
}

ExecResult PlanList(const std::wstring& repo) {
  ExecResult r;
  fs::path repoRoot(repo);
  if (repoRoot.empty()) {
    r.exitCode = 2;
    r.error = "repo path is required.";
    return r;
  }
  if (!EnsureRepoConnected(repo)) {
    r.exitCode = 2;
    r.error = "Cannot reach the repo path. For a network share (UNC), set destination credentials first, then try again.";
    return r;
  }
  // Do not create the repo directory here; only list. Folder is created on first backup run or test read/write.
  std::vector<Recovery::BackupPlan> plans;
  if (!Recovery::ListPlansFromRepo(repoRoot, plans)) {
    r.exitCode = 2;
    if (IsRepoEncrypted(repoRoot)) {
      r.error = "Cannot read plans from encrypted repo database. Ensure the repo encryption password is stored and UNC access is available.";
    } else {
      r.error = "Cannot read plans from repo database (bsafe.bst). Check path access and file integrity.";
    }
    return r;
  }
  std::ostringstream o;
  for (const auto& p : plans) {
    o << p.name << "\ttype=" << p.type << "\trepo=" << narrow(p.repoPath)
      << "\tschedule=" << (p.scheduleMode.empty() ? "none" : p.scheduleMode)
      << "\ttime=" << p.scheduleTimeUtc
      << "\tencrypt=" << (p.encrypt ? "yes" : "no")
      << "\tnoVss=" << (p.noVss ? "yes" : "no")
      << "\tincludeTransient=" << (p.includeTransient ? "yes" : "no")
      << "\tkeepDays=" << p.keepDays;
    if (!p.volume.empty()) o << "\tvolume=" << narrow(p.volume);
    else if (p.hasDisk) o << "\tvolume=disk:" << p.diskIndex;
    o << "\n";
  }
  r.exitCode = 0;
  r.output = o.str();
  return r;
}

ExecResult PlanDelete(const std::wstring& repo, const std::wstring& name) {
  ExecResult r;
  fs::path repoRoot(repo);
  if (repoRoot.empty()) {
    r.exitCode = 2;
    r.error = "repo path is required.";
    return r;
  }
  std::string planName = narrow_utf8(name);
  if (planName.empty()) {
    r.exitCode = 2;
    r.error = "plan name is required.";
    return r;
  }
  if (!EnsureRepoConnected(repo)) {
    r.exitCode = 2;
    r.error =
        "Cannot reach the repo path. For a network share (UNC), set destination credentials first, then try again.";
    return r;
  }
  if (!Recovery::PlanExistsInRepo(repoRoot, planName)) {
    r.exitCode = 2;
    r.error = "Plan \"" + planName + "\" was not found in this repo.";
    return r;
  }
  if (!Recovery::DeletePlanFromRepo(repoRoot, planName)) {
    r.exitCode = 2;
    std::string xml;
    const bool canRead = Recovery::ReadRepoDatabaseXml(repoRoot, xml);
    if (!canRead) {
      if (IsRepoEncrypted(repoRoot)) {
        r.error =
            "Cannot update encrypted repo database. Ensure the repo encryption password is stored on this agent.";
      } else {
        r.error =
            "Cannot update repo database (bsafe.bst). Check path access, permissions, and that no other backup is using this repo.";
      }
    } else {
      r.error =
          "Could not remove plan from repo database. Another process may be holding the repo lock; wait for any backup to finish and try again.";
    }
    return r;
  }
  r.exitCode = 0;
  r.output = "Deleted plan \"" + planName + "\".";
  return r;
}

bool ValidatePlanRunPrerequisites(const std::wstring& repo, const std::string& planNameUtf8, std::string& outError) {
  outError.clear();
  if (repo.empty()) {
    outError = "repo path is required.";
    return false;
  }
  if (planNameUtf8.empty()) {
    outError = "plan name is required.";
    return false;
  }
  if (!EnsureRepoConnected(repo)) {
    outError =
        "Cannot reach the repo path. For a network share (UNC), set destination credentials on this machine first "
        "(Destinations tab or agent credentials), then try again.";
    return false;
  }
  fs::path repoRoot(repo);
  std::vector<Recovery::BackupPlan> plans;
  if (!Recovery::ListPlansFromRepo(repoRoot, plans)) {
    if (IsRepoEncrypted(repoRoot)) {
      outError =
          "Cannot read plans from encrypted repo database. Store the repo encryption password on this agent and "
          "ensure the share is reachable.";
    } else {
      outError = "Cannot read plans from repo database (bsafe.bst). Check path access and file integrity.";
    }
    return false;
  }
  const Recovery::BackupPlan* match = nullptr;
  for (const auto& p : plans) {
    if (p.name == planNameUtf8) {
      match = &p;
      break;
    }
  }
  if (!match) {
    outError = "Plan \"" + planNameUtf8 + "\" is not saved in this repo yet. Use Save Plan first, then run.";
    return false;
  }
  const Recovery::BackupPlan& p = *match;
  if (p.type == "bare_metal") {
    if (Recovery::GetPlanDiskIndices(p).empty()) {
      outError = "Plan \"" + planNameUtf8 +
                 "\" is bare metal but no physical disk is set. Edit the plan on the agent or in Manager and choose one or more disks.";
      return false;
    }
  } else {
    if (p.volume.empty() && !p.hasDisk) {
      outError =
          "Plan \"" + planNameUtf8 +
          "\" has no source volumes to back up. The repository path is only the destination. "
          "Edit the plan and add at least one volume (or switch to bare metal with a disk).";
      return false;
    }
  }
  return true;
}

void ResolveUncCredentials(const std::wstring& repo, const std::wstring& explicitUser,
                           const std::wstring& explicitPass, const std::wstring& destinationName,
                           std::wstring& outUser, std::wstring& outPass) {
  outUser = explicitUser;
  outPass = explicitPass;
  if (!outUser.empty()) return;
  if (!destinationName.empty()) {
    if (Recovery::GetCredentialsForDestination(destinationName, outUser, outPass)) return;
  }
  if (repo.empty() || !IsUncPath(repo)) return;
  const std::wstring shareRoot = UncShareRoot(repo);
  if (!shareRoot.empty() && Recovery::GetCredentialsForShareRoot(shareRoot, outUser, outPass)) return;
  if (Recovery::GetCredentialsForRepoPath(repo, outUser, outPass)) return;
  Recovery::GetBackupCredentials(outUser, outPass);
}

RepoEncryptPasswordScope::RepoEncryptPasswordScope(const std::wstring& repo, const std::string& passwordUtf8) {
  if (!passwordUtf8.empty()) {
    Recovery::SetRepoPasswordSourceForBst(passwordUtf8);
    active_ = true;
    return;
  }
  std::wstring stored;
  if (Recovery::GetRepoEncryptPassword(repo, stored) && !stored.empty()) {
    Recovery::SetRepoPasswordSourceForBst(narrow_utf8(stored));
    active_ = true;
    SecureZeroMemory(stored.data(), stored.size() * sizeof(wchar_t));
  }
}

RepoEncryptPasswordScope::~RepoEncryptPasswordScope() {
  if (active_) Recovery::SetRepoPasswordSourceForBst("");
}

struct RepoCryptoUnlockScope::Impl {
  std::optional<bsafe::recovery_escrow::UnlockScope> escrow;
  std::unique_ptr<RepoEncryptPasswordScope> password;
};

RepoCryptoUnlockScope::RepoCryptoUnlockScope(const std::wstring& repo, const RepoCryptoUnlockParams& params) {
  impl_ = std::make_unique<Impl>();
  if (!params.escrowFilePath.empty()) {
    std::string rpw = params.recoveryPasswordUtf8;
    if (rpw.empty()) rpw = params.passwordUtf8;
    if (rpw.size() < 8) throw std::runtime_error("Recovery passphrase must be at least 8 characters.");
    impl_->escrow.emplace(fs::path(repo), fs::path(params.escrowFilePath), rpw, params.escrowBindingRepoPath);
    active_ = true;
    return;
  }
  impl_->password = std::make_unique<RepoEncryptPasswordScope>(repo, params.passwordUtf8);
  active_ = impl_->password->active();
}

RepoCryptoUnlockScope::~RepoCryptoUnlockScope() = default;

bool EnsureRepoConnected(const std::wstring& repo, const std::wstring& uncUser, const std::wstring& uncPassword) {
  if (!IsUncPath(repo)) return true;
  std::wstring shareRoot = UncShareRoot(repo);
  if (shareRoot.empty()) return true;
  // If already connected (e.g. from a prior plan_list or plan_add in this process), skip credential lookup.
  WIN32_FILE_ATTRIBUTE_DATA fa{};
  if (GetFileAttributesExW(repo.c_str(), GetFileExInfoStandard, &fa))
    return true;
  std::wstring user, pass;
  if (!uncUser.empty()) {
    user = uncUser;
    pass = uncPassword;
  } else if (!Recovery::GetCredentialsForShareRoot(shareRoot, user, pass)) {
    if (!Recovery::GetCredentialsForRepoPath(repo, user, pass)) {
      if (!Recovery::GetBackupCredentials(user, pass)) return false;
    }
  }
  std::wstring connectUser = UncUserNameForWNet(shareRoot, user);
  WNetCancelConnection2W(shareRoot.c_str(), 0, TRUE);
  NETRESOURCEW nr = {};
  nr.dwType = RESOURCETYPE_DISK;
  nr.lpRemoteName = const_cast<LPWSTR>(shareRoot.c_str());
  const wchar_t* pu = connectUser.empty() ? nullptr : connectUser.c_str();
  const wchar_t* pp = pass.empty() ? nullptr : pass.c_str();
  DWORD rc = WNetAddConnection2W(&nr, pp, pu, 0);
  if (rc == NO_ERROR || rc == ERROR_ALREADY_ASSIGNED || rc == ERROR_DEVICE_ALREADY_REMEMBERED) return true;
  if (rc == ERROR_SESSION_CREDENTIAL_CONFLICT) {
    WNetCancelConnection2W(shareRoot.c_str(), 0, TRUE);
    auto pos = shareRoot.find(L'\\', 2);
    if (pos != std::wstring::npos) {
      auto serverOnly = shareRoot.substr(0, pos);
      WNetCancelConnection2W(serverOnly.c_str(), 0, TRUE);
    }
    Sleep(50);
    rc = WNetAddConnection2W(&nr, pp, pu, 0);
    if (rc == NO_ERROR || rc == ERROR_ALREADY_ASSIGNED || rc == ERROR_DEVICE_ALREADY_REMEMBERED) return true;
  }
  return false;
}

RepoStatusResult GetRepoStatus(const std::wstring& repo, const std::wstring& uncUser,
                               const std::wstring& uncPassword) {
  RepoStatusResult out;
  if (repo.empty()) {
    out.errorMessage = "repo path is required";
    return out;
  }
  if (!EnsureRepoConnected(repo, uncUser, uncPassword)) {
    out.errorMessage =
        "cannot reach repo path (for UNC, use Recover SMB username/password or set a backup destination credential)";
    return out;
  }
  fs::path repoRoot(repo);
  std::error_code ec;
  if (!fs::exists(repoRoot, ec) || !fs::is_directory(repoRoot, ec)) {
    out.errorMessage = "repo path does not exist or is not a directory";
    return out;
  }
  fs::path manDir = RepoManifestsDir(repoRoot);
  if (fs::exists(manDir, ec)) {
    for (const auto& de : fs::directory_iterator(manDir, ec)) {
      if (ec) break;
      if (de.is_regular_file(ec) && de.path().extension() == ".bsm")
        ++out.manifestCount;
    }
  }
  fs::path disksDir = RepoDisksDir(repoRoot);
  if (fs::exists(disksDir, ec)) {
    for (const auto& de : fs::directory_iterator(disksDir, ec)) {
      if (ec) break;
      if (de.is_regular_file(ec) && de.path().extension() == ".bdm")
        ++out.diskManifestCount;
    }
  }
  RunReport lastRun;
  if (Report::ReadLastRunFromBst(repoRoot, lastRun)) {
    out.lastOp = lastRun.operation;
    out.lastResult = lastRun.result;
    out.lastStarted = lastRun.startedUtc;
    out.lastFinished = lastRun.finishedUtc;
    out.lastDuration = std::to_string(lastRun.durationSeconds);
    if (!lastRun.errorMessage.empty())
      out.lastError = lastRun.errorMessage;
  }
  out.ok = true;
  return out;
}

DestinationTestResult TestDestinationAccess(const std::wstring& repo, const std::wstring& uncUser,
                                            const std::wstring& uncPassword) {
  DestinationTestResult out;
  if (repo.empty()) {
    out.message = "No path supplied.";
    return out;
  }
  // 1) Reachability (UNC connect with resolved creds, same as a real backup).
  if (!EnsureRepoConnected(repo, uncUser, uncPassword)) {
    out.message =
        "Cannot reach the location from the backup service. For a network (UNC) path, save the "
        "share username/password on this destination, and check the server name and that the share "
        "is online.";
    return out;
  }
  fs::path repoRoot(repo);
  std::error_code ec;
  if (!fs::exists(repoRoot, ec)) {
    // The folder may not exist yet for a brand-new destination; creating it is
    // part of "can we use this location".
    fs::create_directories(repoRoot, ec);
  }
  if (!fs::exists(repoRoot, ec) || !fs::is_directory(repoRoot, ec)) {
    out.message = "The location is reachable but is not a usable folder (could not create it).";
    return out;
  }
  out.reachable = true;

  // 2) Write test: create + write + read back + delete a temp file as the
  //    service account. This is the part the old UI test got wrong - it wrote
  //    as the interactive desktop user, which has different network rights.
  {
    wchar_t name[64];
    swprintf(name, 64, L".bsafe_test_%08x.tmp", (unsigned)GetTickCount());
    fs::path probe = repoRoot / name;
    bool wroteOk = false, readOk = false;
    const std::string token = "bsafe-destination-test";
    {
      std::ofstream f(probe, std::ios::binary | std::ios::trunc);
      if (f) {
        f.write(token.data(), (std::streamsize)token.size());
        f.flush();
        wroteOk = f.good();
      }
    }
    if (wroteOk) {
      std::ifstream rf(probe, std::ios::binary);
      if (rf) {
        std::string back((std::istreambuf_iterator<char>(rf)), std::istreambuf_iterator<char>());
        readOk = (back == token);
      }
    }
    fs::remove(probe, ec);
    out.writable = wroteOk && readOk;
  }

  // 3) Repo state: does a repo already live here, and is it encrypted?
  out.isExistingRepo = fs::exists(repoRoot / "bsafe.bst", ec) || fs::exists(repoRoot / "bsafe.bse", ec);
  out.encrypted = IsRepoEncrypted(repoRoot);

  // 4) Encryption unlock: if encrypted and we have a stored password, prove it
  //    actually decrypts the repo database (AES-GCM auth-tag failure on a wrong
  //    key makes this a real verification, not just a "password present" check).
  if (out.encrypted) {
    std::wstring storedPw;
    out.hasStoredPassword =
        Recovery::GetRepoEncryptPassword(repo, storedPw) && !storedPw.empty();
    if (out.hasStoredPassword) {
      Recovery::SetRepoPasswordSourceForBst(narrow_utf8(storedPw));
      std::string xml;
      out.encryptionUnlockOk =
          Recovery::ReadRepoDatabaseXml(repoRoot, xml) && xml.find("<bsafe>") != std::string::npos;
      Recovery::SetRepoPasswordSourceForBst("");
      SecureZeroMemory(&storedPw[0], storedPw.size() * sizeof(wchar_t));
    }
  }

  // 5) Compose a single-line summary for the UI feedback strip.
  std::ostringstream m;
  if (out.writable)
    m << "Reachable and writable by the backup service.";
  else
    m << "Reachable but NOT writable by the backup service (check share permissions).";
  if (out.isExistingRepo) {
    m << " An existing repository was found here.";
    if (out.encrypted) {
      if (!out.hasStoredPassword)
        m << " It is encrypted but no password is stored on this machine - scheduled backups and "
             "restores will fail until you set the encryption password.";
      else if (out.encryptionUnlockOk)
        m << " It is encrypted and the stored password unlocks it.";
      else
        m << " It is encrypted but the stored password does NOT unlock it (wrong password).";
    } else {
      m << " It is not encrypted.";
    }
  } else {
    m << " No repository here yet (a new one will be created on first backup).";
  }
  out.message = m.str();
  return out;
}

bool RecordBackupOutcomeToBst(const std::wstring& repo, const std::string& operation,
                              const std::string& result, const std::string& planName,
                              const std::string& volume, const std::string& startedUtc,
                              const std::string& finishedUtc, uint64_t durationSeconds,
                              uint64_t bytesProcessed, const std::string& errorMessage) {
  if (repo.empty()) return false;
  if (!EnsureRepoConnected(repo)) return false;
  fs::path repoRoot(repo);
  std::error_code ec;
  if (!fs::exists(repoRoot, ec) || !fs::is_directory(repoRoot, ec)) return false;
  // Seed from the existing record so we preserve machine/volume/planType when
  // the caller does not supply them.
  RunReport r;
  Report::ReadLastRunFromBst(repoRoot, r);
  r.operation = operation.empty() ? "backup" : operation;
  r.result = result.empty() ? "failure" : result;
  if (!planName.empty()) r.planName = planName;
  if (!volume.empty()) r.volume = volume;
  if (!startedUtc.empty()) r.startedUtc = startedUtc;
  if (!finishedUtc.empty()) r.finishedUtc = finishedUtc;
  r.durationSeconds = durationSeconds;
  r.bytesProcessed = bytesProcessed;
  r.errorMessage = errorMessage;
  r.warnings.clear();
  if (!Report::WriteLastRunOnly(repoRoot, r)) return false;
  (void)Report::PushRunReportHttp(repoRoot, r);
  return true;
}

int PushLastRunReportHttp(const std::wstring& repo) {
  if (repo.empty()) return 0;
  if (!EnsureRepoConnected(repo)) return 0;
  fs::path repoRoot(repo);
  std::error_code ec;
  if (!fs::exists(repoRoot, ec) || !fs::is_directory(repoRoot, ec)) return 0;
  RunReport r;
  if (!Report::ReadLastRunFromBst(repoRoot, r)) return 0;
  if (r.operation.empty() || r.finishedUtc.empty()) return 0;
  return Report::PushRunReportHttp(repoRoot, r) ? 1 : 0;
}

int PushLastRunReportsForRepos(const std::vector<std::wstring>& repos) {
  int pushed = 0;
  for (const auto& repo : repos) pushed += PushLastRunReportHttp(repo);
  return pushed;
}

std::string GetRecoverRepoPreviewJson(const std::wstring& repo, const std::wstring& uncUser,
                                      const std::wstring& uncPassword, const RepoCryptoUnlockParams& crypto) {
  std::ostringstream j;
  auto add = [&j](const char* key, const std::string& val) {
    if (val.empty()) return;
    j << ",\"" << key << "\":\"" << json_escape_str(val) << '"';
  };
  auto addAlways = [&j](const char* key, const std::string& val) {
    j << ",\"" << key << "\":\"" << json_escape_str(val) << '"';
  };
  if (repo.empty()) {
    return std::string("{\"ok\":false,\"error\":\"") + json_escape_str("repo path is required") + "\"}";
  }
  if (!EnsureRepoConnected(repo, uncUser, uncPassword)) {
    return std::string("{\"ok\":false,\"error\":\"") +
           json_escape_str(
               "cannot reach repo path (for UNC, enter SMB user/password in Recover or set stored destination "
               "credentials)") +
           "\"}";
  }
  fs::path repoRoot(repo);
  std::unique_ptr<RepoCryptoUnlockScope> encScope;
  try {
    encScope = std::make_unique<RepoCryptoUnlockScope>(repo, crypto);
  } catch (const std::exception& ex) {
    return std::string("{\"ok\":false,\"error\":\"") + json_escape_str(ex.what()) + "\"}";
  }
  j << "{\"ok\":true";
  const bool encrypted = IsRepoEncrypted(repoRoot);
  if (encrypted) {
    addAlways("encrypted", "1");
    const bool hasPw = HasRepoEncryptPassword(repo) || !crypto.passwordUtf8.empty() ||
                       !crypto.recoveryPasswordUtf8.empty() || !crypto.escrowFilePath.empty();
    addAlways("hasPassword", hasPw ? "1" : "0");
    if (!crypto.escrowFilePath.empty()) addAlways("escrow", "1");
    std::string xmlProbe;
    const bool unlockOk = Recovery::ReadRepoDatabaseXml(repoRoot, xmlProbe) && xmlProbe.find("<bsafe>") != std::string::npos;
    addAlways("unlockOk", unlockOk ? "1" : "0");
  }
  Recovery::MachineDetails d;
  if (Recovery::LoadDetailsFromRepo(repoRoot, d)) {
    add("computerName", narrow_utf8(d.computerName));
    add("dnsHostName", narrow_utf8(d.dnsHostName));
    add("systemVolume", narrow_utf8(d.systemVolume));
    add("volumes", trunc_utf8(narrow_utf8(d.volumes), 500));
    add("captureTimeIso", narrow_utf8(d.captureTimeIso));
    add("latestManifestFile", narrow_utf8(d.latestManifest));
    if (!d.latestManifest.empty()) {
      fs::path manPath = RepoManifestsDir(repoRoot) / fs::path(d.latestManifest).filename();
      try {
        ManifestMeta m = ReadManifestMeta(manPath);
        add("latestVolume", m.volume);
        add("latestFs", m.fs);
        add("latestTs", m.ts);
        add("latestMachine", m.machine);
      } catch (...) {
      }
    }
  }
  RepoStatusResult st = GetRepoStatus(repo, uncUser, uncPassword);
  if (st.ok) {
    add("manifestCount", std::to_string(st.manifestCount));
    add("diskManifestCount", std::to_string(st.diskManifestCount));
    add("lastOp", st.lastOp);
    add("lastResult", st.lastResult);
    add("lastStarted", st.lastStarted);
    add("lastFinished", st.lastFinished);
    add("lastDuration", st.lastDuration);
    add("lastError", st.lastError);
  }
  j << '}';
  return j.str();
}

std::string ListSnapshots(const std::wstring& repo, bool includeDisks, const std::wstring& uncUser,
                          const std::wstring& uncPassword, const RepoCryptoUnlockParams& crypto) {
  std::ostringstream out;
  if (repo.empty()) return {};
  if (!EnsureRepoConnected(repo, uncUser, uncPassword)) {
    // Marker parsed by bsafe_service list_snapshots and Recover UI (avoid silent "no snapshots" on UNC auth failure).
    return std::string(
        "LIST_ERROR\t"
        "The BSAFE service cannot open this path. In Recover, enter SMB username and password for this share, or add "
        "a Backup destination on the same \\\\server\\share with stored credentials, or set default backup credentials "
        "for that share root. Then try again.\n");
  }
  fs::path repoRoot(repo);
  std::error_code ec;
  if (!fs::exists(repoRoot, ec) || !fs::is_directory(repoRoot, ec)) return {};
  std::unique_ptr<RepoCryptoUnlockScope> encScope;
  try {
    encScope = std::make_unique<RepoCryptoUnlockScope>(repo, crypto);
  } catch (const std::exception& ex) {
    return std::string("LIST_ERROR\t") + ex.what() + "\n";
  }
  fs::path manDir = RepoManifestsDir(repoRoot);
  std::vector<fs::path> manifests;
  if (fs::exists(manDir, ec)) {
    for (const auto& de : fs::directory_iterator(manDir, ec)) {
      if (ec) break;
      if (de.is_regular_file(ec) && de.path().extension() == ".bsm")
        manifests.push_back(de.path());
    }
    std::sort(manifests.begin(), manifests.end());
  }
  std::unique_ptr<IndexReader> idx;
  try {
    idx = std::make_unique<IndexReader>(repoRoot);
  } catch (...) {
  }
  for (const auto& p : manifests) {
    try {
      if (IsDiskInternalBsmFilename(p.filename().wstring())) continue;
      ManifestMeta m = ReadManifestMeta(p);
      std::string fn = narrow(p.filename().wstring());
      uint64_t stored = idx ? ManifestUniqueStoredBytes(repoRoot, p, idx.get()) : 0;
      out << "ENTRY\t" << fn << "\t"
          << (m.ts.empty() ? "" : m.ts) << "\t"
          << (m.machine.empty() ? "" : m.machine) << "\t"
          << (m.volume.empty() ? "" : m.volume) << "\t"
          << (m.mode.empty() ? "" : m.mode) << "\t"
          << (m.fs.empty() ? "" : m.fs) << "\t"
          << m.size << "\t"
          << stored << "\n";
    } catch (...) {
      /* skip corrupt manifest */
    }
  }
  if (includeDisks) {
    fs::path disksDir = RepoDisksDir(repoRoot);
    if (fs::exists(disksDir, ec)) {
      std::vector<fs::path> disks;
      for (const auto& de : fs::directory_iterator(disksDir, ec)) {
        if (ec) break;
        if (de.is_regular_file(ec) && de.path().extension() == ".bdm")
          disks.push_back(de.path());
      }
      std::sort(disks.begin(), disks.end());
      // Safety cap on .bdm reads. Disk manifests describe partition layouts,
      // not bulk data, so a legitimate file is well under 1 MiB. A malformed
      // or crafted file above this limit is treated as corrupt -- it cannot be
      // safely parsed with std::regex without exposing the manager / agent to
      // unbounded heap growth and catastrophic regex backtracking.
      constexpr std::uintmax_t kMaxBdmBytes = 16ull * 1024ull * 1024ull;  // 16 MiB
      for (const auto& p : disks) {
        std::string fn = narrow(p.filename().wstring());
        std::string ts, machine, volumesCsv;
        int volCount = 0;
        uint64_t totalBytes = 0;
        try {
          std::error_code szEc;
          std::uintmax_t sz = fs::file_size(p, szEc);
          if (szEc || sz > kMaxBdmBytes) continue;  // skip oversize / unreadable
          std::ifstream f(p, std::ios::binary);
          std::string txt((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
          auto extract = [&](const char* key) -> std::string {
            std::string pat = std::string("\"") + key + "\"\\s*:\\s*\"([^\"]*)\"";
            std::regex rg(pat);
            std::smatch m;
            if (std::regex_search(txt, m, rg)) return m[1].str();
            return "";
          };
          ts = extract("ts");
          machine = extract("machine");
          std::regex volRg("\"volume\"\\s*:\\s*\"([^\"]*)\"");
          std::regex lenRg("\"length\"\\s*:\\s*([0-9]+)");
          auto vi = std::sregex_iterator(txt.begin(), txt.end(), volRg);
          auto ve = std::sregex_iterator();
          for (; vi != ve; ++vi) {
            if (volCount > 0) volumesCsv += ",";
            volumesCsv += (*vi)[1].str();
            ++volCount;
          }
          auto li = std::sregex_iterator(txt.begin(), txt.end(), lenRg);
          for (; li != ve; ++li) totalBytes += std::stoull((*li)[1].str());
        } catch (...) {}
        uint64_t stored = DiskManifestUniqueStoredBytes(repoRoot, p);
        out << "DISK\t" << fn << "\t"
            << ts << "\t"
            << machine << "\t"
            << volCount << "\t"
            << totalBytes << "\t"
            << volumesCsv << "\t"
            << stored << "\n";
      }
    }
  }
  return out.str();
}

std::string ListLocalMountedVolumesJson() {
  std::ostringstream json;
  json << '[';
  bool first = true;
  DWORD mask = GetLogicalDrives();
  for (int i = 0; i < 26; ++i) {
    if ((mask & (1u << i)) == 0) continue;
    wchar_t root[4] = {(wchar_t)(L'A' + i), L':', L'\\', L'\0'};
    UINT dt = GetDriveTypeW(root);
    if (dt != DRIVE_FIXED && dt != DRIVE_REMOVABLE && dt != DRIVE_REMOTE) continue;

    wchar_t fsName[64] = {};
    (void)GetVolumeInformationW(root, nullptr, 0, nullptr, nullptr, nullptr, fsName, (DWORD)std::size(fsName));

    ULARGE_INTEGER total{};
    (void)GetDiskFreeSpaceExW(root, nullptr, &total, nullptr);

    std::wstring letter = std::wstring(1, (wchar_t)(L'A' + i)) + L":";
    std::wstring label = letter;
    if (fsName[0]) {
      label += L" (";
      label += fsName;
      label += L")";
    }
    if (total.QuadPart > 0) {
      const uint64_t gb = total.QuadPart / (1024ull * 1024ull * 1024ull);
      wchar_t sz[48] = {};
      swprintf_s(sz, L" ~%llu GB", static_cast<unsigned long long>(gb));
      label += sz;
    }

    if (!first) json << ',';
    first = false;
    const std::string val = narrow_utf8(letter);
    const std::string lab = narrow_utf8(label);
    json << "{\"value\":\"" << json_escape_str(val) << "\",\"label\":\"" << json_escape_str(lab) << "\"}";
  }

  for (uint32_t d = 0; d < 64; ++d) {
    std::wstring path = L"\\\\.\\PhysicalDrive" + std::to_wstring(d);
    UniqueHandle h(CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!h) continue;
    if (!first) json << ',';
    first = false;
    const std::string val = "disk:" + std::to_string(d);
    const std::string lab = "Physical disk " + std::to_string(d);
    json << "{\"value\":\"" << json_escape_str(val) << "\",\"label\":\"" << json_escape_str(lab) << "\"}";
  }

  json << ']';
  return json.str();
}

std::string ListDiskVolumes(const std::wstring& repo, const std::string& bdmFilename, const std::wstring& uncUser,
                            const std::wstring& uncPassword, const RepoCryptoUnlockParams& crypto) {
  if (repo.empty() || bdmFilename.empty()) return {};
  if (!EnsureRepoConnected(repo, uncUser, uncPassword)) return {};
  fs::path repoRoot(repo);
  std::unique_ptr<RepoCryptoUnlockScope> encScope;
  try {
    encScope = std::make_unique<RepoCryptoUnlockScope>(repo, crypto);
  } catch (...) {
    return {};
  }
  fs::path disksDir = RepoDisksDir(repoRoot);
  fs::path safeBdm = fs::path(bdmFilename).filename();
  if (safeBdm.empty() || safeBdm.native() == L"." || safeBdm.native() == L"..") return {};
  std::wstring extw = safeBdm.extension().wstring();
  if (extw.empty() || _wcsicmp(extw.c_str(), L".bdm") != 0) return {};
  fs::path bdmPath = disksDir / safeBdm;
  std::error_code ec;
  if (!fs::exists(bdmPath, ec)) return {};

  std::ostringstream out;
  try {
    // Safety cap (see ListSnapshots): malformed / oversized .bdm files cannot
    // be safely fed to std::regex without unbounded backtracking + heap use.
    constexpr std::uintmax_t kMaxBdmBytes = 16ull * 1024ull * 1024ull;
    std::error_code szEc;
    std::uintmax_t sz = fs::file_size(bdmPath, szEc);
    if (szEc || sz > kMaxBdmBytes) return {};
    std::ifstream f(bdmPath, std::ios::binary);
    std::string txt((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    std::regex volRg(
      "\\{\\s*\"volume\"\\s*:\\s*\"([^\"]*)\"\\s*,"
      "\\s*\"fs\"\\s*:\\s*\"([^\"]*)\"\\s*,"
      "\\s*\"start\"\\s*:\\s*([0-9]+)\\s*,"
      "\\s*\"length\"\\s*:\\s*([0-9]+)\\s*,"
      "\\s*(?:\"partition_role\"\\s*:\\s*\"([^\"]*)\"\\s*,)?"
      "\\s*(?:\"extent_fingerprint\"\\s*:\\s*\"([^\"]*)\"\\s*,)?"
      "\\s*\"manifest\"\\s*:\\s*\"([^\"]*)\"\\s*\\}");
    auto it = std::sregex_iterator(txt.begin(), txt.end(), volRg);
    auto end = std::sregex_iterator();
    std::unique_ptr<IndexReader> idx;
    try {
      idx = std::make_unique<IndexReader>(repoRoot);
    } catch (...) {
    }
    for (; it != end; ++it) {
      std::string manifest = (*it)[7].str();
      fs::path mp(manifest);
      fs::path bsmSafe = mp.filename();
      if (bsmSafe.empty() || bsmSafe.native() == L"." || bsmSafe.native() == L"..") continue;
      std::wstring bsmExt = bsmSafe.extension().wstring();
      if (bsmExt.empty() || _wcsicmp(bsmExt.c_str(), L".bsm") != 0) continue;
      std::string bsmName = bsmSafe.string();
      std::string volume = (*it)[1].str();
      std::string fsType = (*it)[2].str();
      std::string start = (*it)[3].str();
      std::string length = (*it)[4].str();
      std::string role = (*it)[5].str();
      uint64_t sizeBytes = 0;
      fs::path manPath = RepoManifestsDir(repoRoot) / bsmName;
      try {
        ManifestMeta m = ReadManifestMeta(manPath);
        sizeBytes = m.size;
      } catch (...) {
        try {
          sizeBytes = std::stoull(length);
        } catch (...) {
          sizeBytes = 0;
        }
      }
      uint64_t backupStored = 0;
      std::error_code ecMan;
      if (idx && fs::exists(manPath, ecMan)) {
        try {
          backupStored = ManifestUniqueStoredBytes(repoRoot, manPath, idx.get());
        } catch (...) {
        }
      }
      out << "VOL\t" << bsmName << "\t" << volume << "\t" << fsType << "\t" << role << "\t" << start << "\t" << sizeBytes << "\t"
          << backupStored << "\n";
    }
  } catch (...) {}
  return out.str();
}

std::string GetBackupPath() {
  std::wstring out;
  if (!Recovery::GetBackupPath(out)) return {};
  return narrow_utf8(out);
}

bool SetBackupPath(const std::wstring& path) {
  return Recovery::SetBackupPath(path);
}

bool SetBackupCredentials(const std::wstring& user, const std::wstring& password) {
  std::wstring backupPath;
  if (!Recovery::GetBackupPath(backupPath) || backupPath.empty()) return false;
  if (!IsUncPath(backupPath)) return false;
  std::wstring shareRoot = UncShareRoot(backupPath);
  if (shareRoot.empty()) return false;
  return Recovery::SetBackupCredentials(shareRoot, user, password);
}

bool GetBackupCredentialsUser(std::string& outUser) {
  outUser.clear();
  std::wstring user, pass;
  if (!Recovery::GetBackupCredentials(user, pass)) return false;
  outUser = narrow_utf8(user);
  return true;
}

bool RepoHasEncryptionMarker(const std::wstring& repoRoot) {
  return IsRepoEncrypted(fs::path(repoRoot));
}

bool GetRepoEncryptPassword(const std::wstring& repoPath, std::wstring& outPassword) {
  return Recovery::GetRepoEncryptPassword(repoPath, outPassword);
}

bool SetRepoEncryptPassword(const std::wstring& repoPath, const std::wstring& password) {
  return Recovery::SetRepoEncryptPassword(repoPath, password);
}

bool HasRepoEncryptPassword(const std::wstring& repoPath) {
  return Recovery::HasRepoEncryptPassword(repoPath);
}

bool DeleteRepoEncryptPassword(const std::wstring& repoPath) {
  return Recovery::DeleteRepoEncryptPassword(repoPath);
}

}  // namespace BsafeCore
