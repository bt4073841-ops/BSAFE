#include "cmd_report.h"
#include "bsafe_report.h"
#include "bsafe_format.h"
#include "bsafe_log.h"
#include "bsafe_machine_output.h"
#include "bsafe_net.h"
#include "bsafe_common.h"
#include "bsafe_recovery.h"
#include "bsafe_smtp.h"
#include "../../bsafe_service_common/registry_secret.h"

#include <iomanip>
#include <iostream>
#include <vector>

// Detect whether stdout is a real console (vs pipe/file).
static bool stdout_is_console() {
  HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
  if (!h || h == INVALID_HANDLE_VALUE) return false;
  DWORD mode = 0;
  return GetConsoleMode(h, &mode) != 0;
}

static std::string format_ts(const std::string& iso) {
  if (iso.size() < 19) return iso;
  std::string out = iso.substr(0, 10) + " " + iso.substr(11, 8);
  return out;
}

static std::string format_size(uint64_t bytes) {
  if (bytes == 0) return "0 B";
  const char* units[] = { "B", "KB", "MB", "GB", "TB" };
  int idx = 0;
  double val = (double)bytes;
  while (val >= 1024.0 && idx < 4) { val /= 1024.0; ++idx; }
  char buf[32];
  if (idx == 0) sprintf_s(buf, "%llu B", (unsigned long long)bytes);
  else sprintf_s(buf, "%.1f %s", val, units[idx]);
  return buf;
}

static std::string format_duration(uint64_t sec) {
  if (sec < 60) return std::to_string(sec) + "s";
  if (sec < 3600) return std::to_string(sec / 60) + "m " + std::to_string(sec % 60) + "s";
  uint64_t h = sec / 3600;
  uint64_t m = (sec % 3600) / 60;
  return std::to_string(h) + "h " + std::to_string(m) + "m";
}

static std::string normalize_server_url(std::string url) {
  while (!url.empty() && (url.back() == '/' || url.back() == '\\')) {
    url.pop_back();
  }
  // Manager communication is HTTPS-only; store https URL (use --dont-verify-cert for self-signed).
  if (url.size() >= 7 && url.compare(0, 7, "http://") == 0) {
    url = "https://" + url.substr(7);
  }
  return url;
}

bool read_machine_server_config(Report::ServerConfig& out) {
  out = Report::ServerConfig{};
  HKEY hRoot = nullptr;
  LONG r = RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", 0, KEY_READ, &hRoot);
  if (r != ERROR_SUCCESS) return false;
  auto close = [&]() { RegCloseKey(hRoot); };

  wchar_t buf[2048] = {};
  DWORD size = sizeof(buf), type = 0;
  if (RegGetValueW(hRoot, nullptr, L"ManagerServerUrl", RRF_RT_REG_SZ, &type, buf, &size) != ERROR_SUCCESS) {
    close();
    return false;
  }
  out.url = narrow(buf);

  size = sizeof(buf);
  if (RegGetValueW(hRoot, nullptr, L"ManagerApiKey", RRF_RT_REG_SZ, &type, buf, &size) == ERROR_SUCCESS) {
    out.apiKey = narrow(buf);
  }
  DWORD dw = 0;
  DWORD dwsz = sizeof(dw);
  if (RegGetValueW(hRoot, nullptr, L"ManagerSkipCertVerify", RRF_RT_REG_DWORD, &type, &dw, &dwsz) == ERROR_SUCCESS) {
    out.skipCertVerify = (dw != 0);
  }
  close();
  // Audit follow-up: route AgentToken through the DPAPI-wrapped
  // helper so this CLI read site no longer depends on REG_SZ
  // plaintext. The helper transparently upgrades any legacy
  // plaintext value as a side effect of the first read.
  {
    std::string tok = bsafe::service::secret::ReadProtectedString(
        HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"AgentToken", "");
    if (!tok.empty()) out.agentToken = std::move(tok);
  }
  return !out.url.empty();
}

static bool write_machine_server_config(const Report::ServerConfig& cfg) {
  HKEY hRoot = nullptr;
  LONG r = RegCreateKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", 0, nullptr,
                           REG_OPTION_NON_VOLATILE, KEY_READ | KEY_WRITE, nullptr, &hRoot, nullptr);
  if (r != ERROR_SUCCESS || !hRoot) return false;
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

  close();
  // Audit follow-up: AgentToken and PairingSecret now go through the
  // DPAPI-wrapped helper. The write also wipes any matching legacy
  // plaintext REG_SZ value of the same name as part of the same call,
  // matching the "clear stale" semantics this code path expects.
  if (!cfg.agentToken.empty()) {
    ok = ok && bsafe::service::secret::WriteProtectedString(
                   HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config",
                   L"AgentToken", cfg.agentToken);
  } else {
    bsafe::service::secret::DeleteProtectedString(
        HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"AgentToken");
  }
  // Pairing secrets are one-shot enrollment credentials. Do not preserve a
  // stale secret when saving settings; cmd_set_server stores a supplied fresh
  // --pairing-secret after this call.
  bsafe::service::secret::DeleteProtectedString(
      HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"PairingSecret");

  return ok;
}

static bool clear_machine_server_config() {
  HKEY hRoot = nullptr;
  LONG r = RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", 0, KEY_SET_VALUE, &hRoot);
  if (r == ERROR_SUCCESS && hRoot) {
    RegDeleteValueW(hRoot, L"ManagerServerUrl");
    RegDeleteValueW(hRoot, L"ManagerApiKey");
    RegDeleteValueW(hRoot, L"ManagerSkipCertVerify");
    RegCloseKey(hRoot);
  }
  // Audit follow-up: delete BOTH the legacy plaintext and the
  // DPAPI-wrapped (...Enc) variant of each secret. DeleteProtectedString
  // is idempotent and tolerates a missing key, so "the registry has
  // already been cleaned" remains success.
  bsafe::service::secret::DeleteProtectedString(
      HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"AgentToken");
  bsafe::service::secret::DeleteProtectedString(
      HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"PairingSecret");
  return true;
}

static bool reg_read_sz(HKEY h, const wchar_t* name, std::string& out) {
  wchar_t buf[2048] = {};
  DWORD type = 0, cb = sizeof(buf);
  if (RegQueryValueExW(h, name, nullptr, &type, (BYTE*)buf, &cb) != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) return false;
  out = narrow(std::wstring(buf));
  return true;
}
static bool reg_write_sz(HKEY h, const wchar_t* name, const std::string& val) {
  std::wstring w = widen(val);
  return RegSetValueExW(h, name, 0, REG_SZ, (const BYTE*)w.c_str(), (DWORD)((w.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

static bool read_report_email_config(std::string& to, std::string& from, std::string& smtpHost, std::string& smtpPort, bool& useTls,
                                     std::string& smtpUser, std::string& smtpPassword,
                                     std::string& smtpAuth, std::string& oauthProvider, std::string& oauthClientId,
                                     std::string& oauthClientSecret, std::string& oauthTenantId,
                                     bool& notifyOnSuccess, bool& notifyOnFailure,
                                     bool& notifyOnConfigChange, bool& notifyOnUpdates,
                                     bool& notifyOnPlanAdded, bool& notifyOnPlanDeleted,
                                     bool& notifyOnScheduleChange, bool& notifyOnLicenseExpiry) {
  HKEY h = nullptr;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", 0, KEY_READ, &h) != ERROR_SUCCESS) return false;
  bool ok = reg_read_sz(h, L"ReportEmailTo", to);
  reg_read_sz(h, L"ReportEmailFrom", from);
  reg_read_sz(h, L"ReportSmtpHost", smtpHost);
  reg_read_sz(h, L"ReportSmtpPort", smtpPort);
  if (smtpPort.empty()) smtpPort = "587";
  std::string ut; reg_read_sz(h, L"ReportSmtpUseTls", ut); useTls = (ut != "0" && ut != "false");
  reg_read_sz(h, L"ReportSmtpUser", smtpUser);
  reg_read_sz(h, L"ReportSmtpPassword", smtpPassword);
  reg_read_sz(h, L"ReportSmtpAuth", smtpAuth);
  if (smtpAuth.empty()) smtpAuth = "password";
  reg_read_sz(h, L"ReportSmtpOAuthProvider", oauthProvider);
  reg_read_sz(h, L"ReportSmtpOAuthClientId", oauthClientId);
  reg_read_sz(h, L"ReportSmtpOAuthClientSecret", oauthClientSecret);
  reg_read_sz(h, L"ReportSmtpOAuthTenantId", oauthTenantId);
  std::string ns, nf, nc, nu, npa, npd, nsc, nle;
  notifyOnSuccess = true;
  notifyOnFailure = true;
  notifyOnConfigChange = false;
  notifyOnUpdates = false;
  notifyOnPlanAdded = false;
  notifyOnPlanDeleted = false;
  notifyOnScheduleChange = false;
  notifyOnLicenseExpiry = false;
  if (reg_read_sz(h, L"ReportNotifyBackupSuccess", ns)) notifyOnSuccess = (ns != "0" && ns != "false");
  if (reg_read_sz(h, L"ReportNotifyBackupFailure", nf)) notifyOnFailure = (nf != "0" && nf != "false");
  if (reg_read_sz(h, L"ReportNotifyConfigChanges", nc)) notifyOnConfigChange = (nc != "0" && nc != "false");
  if (reg_read_sz(h, L"ReportNotifyUpdatesAvailable", nu)) notifyOnUpdates = (nu != "0" && nu != "false");
  if (reg_read_sz(h, L"ReportNotifyPlanAdded", npa)) notifyOnPlanAdded = (npa != "0" && npa != "false");
  if (reg_read_sz(h, L"ReportNotifyPlanDeleted", npd)) notifyOnPlanDeleted = (npd != "0" && npd != "false");
  if (reg_read_sz(h, L"ReportNotifyScheduleChange", nsc)) notifyOnScheduleChange = (nsc != "0" && nsc != "false");
  if (reg_read_sz(h, L"ReportNotifyLicenseExpiry", nle)) notifyOnLicenseExpiry = (nle != "0" && nle != "false");
  RegCloseKey(h);
  return ok;
}
static bool write_report_email_config(const std::string& to, const std::string& from, const std::string& smtpHost, const std::string& smtpPort, bool useTls,
                                      const std::string& smtpUser, const std::string& smtpPassword,
                                      const std::string& smtpAuth, const std::string& oauthProvider,
                                      const std::string& oauthClientId, const std::string& oauthClientSecret, const std::string& oauthTenantId,
                                      bool notifyOnSuccess, bool notifyOnFailure, bool notifyOnConfigChange, bool notifyOnUpdates,
                                      bool notifyOnPlanAdded, bool notifyOnPlanDeleted,
                                      bool notifyOnScheduleChange, bool notifyOnLicenseExpiry) {
  HKEY h = nullptr;
  if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr, &h, nullptr) != ERROR_SUCCESS) return false;
  bool ok = reg_write_sz(h, L"ReportEmailTo", to) && reg_write_sz(h, L"ReportEmailFrom", from.empty() ? "bsafe@localhost" : from)
    && reg_write_sz(h, L"ReportSmtpHost", smtpHost) && reg_write_sz(h, L"ReportSmtpPort", smtpPort.empty() ? "587" : smtpPort)
    && reg_write_sz(h, L"ReportSmtpUseTls", useTls ? "1" : "0") && reg_write_sz(h, L"ReportSmtpUser", smtpUser) && reg_write_sz(h, L"ReportSmtpPassword", smtpPassword)
    && reg_write_sz(h, L"ReportSmtpAuth", smtpAuth.empty() ? "password" : smtpAuth)
    && reg_write_sz(h, L"ReportSmtpOAuthProvider", oauthProvider)
    && reg_write_sz(h, L"ReportSmtpOAuthClientId", oauthClientId)
    && reg_write_sz(h, L"ReportSmtpOAuthClientSecret", oauthClientSecret)
    && reg_write_sz(h, L"ReportSmtpOAuthTenantId", oauthTenantId)
    && reg_write_sz(h, L"ReportNotifyBackupSuccess", notifyOnSuccess ? "1" : "0")
    && reg_write_sz(h, L"ReportNotifyBackupFailure", notifyOnFailure ? "1" : "0")
    && reg_write_sz(h, L"ReportNotifyConfigChanges", notifyOnConfigChange ? "1" : "0")
    && reg_write_sz(h, L"ReportNotifyUpdatesAvailable", notifyOnUpdates ? "1" : "0")
    && reg_write_sz(h, L"ReportNotifyPlanAdded", notifyOnPlanAdded ? "1" : "0")
    && reg_write_sz(h, L"ReportNotifyPlanDeleted", notifyOnPlanDeleted ? "1" : "0")
    && reg_write_sz(h, L"ReportNotifyScheduleChange", notifyOnScheduleChange ? "1" : "0")
    && reg_write_sz(h, L"ReportNotifyLicenseExpiry", notifyOnLicenseExpiry ? "1" : "0");
  RegCloseKey(h);
  return ok;
}
static bool clear_report_email_config() {
  HKEY h = nullptr;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", 0, KEY_SET_VALUE, &h) != ERROR_SUCCESS) return true;
  RegDeleteValueW(h, L"ReportEmailTo"); RegDeleteValueW(h, L"ReportEmailFrom");
  RegDeleteValueW(h, L"ReportSmtpHost"); RegDeleteValueW(h, L"ReportSmtpPort"); RegDeleteValueW(h, L"ReportSmtpUseTls");
  RegDeleteValueW(h, L"ReportSmtpUser"); RegDeleteValueW(h, L"ReportSmtpPassword");
  RegDeleteValueW(h, L"ReportSmtpAuth"); RegDeleteValueW(h, L"ReportSmtpOAuthProvider");
  RegDeleteValueW(h, L"ReportSmtpOAuthClientId"); RegDeleteValueW(h, L"ReportSmtpOAuthClientSecret");
  RegDeleteValueW(h, L"ReportSmtpOAuthTenantId");
  RegDeleteValueW(h, L"ReportNotifyBackupSuccess"); RegDeleteValueW(h, L"ReportNotifyBackupFailure");
  RegDeleteValueW(h, L"ReportNotifyConfigChanges"); RegDeleteValueW(h, L"ReportNotifyUpdatesAvailable");
  RegDeleteValueW(h, L"ReportNotifyPlanAdded"); RegDeleteValueW(h, L"ReportNotifyPlanDeleted");
  RegDeleteValueW(h, L"ReportNotifyScheduleChange"); RegDeleteValueW(h, L"ReportNotifyLicenseExpiry");
  RegDeleteValueW(h, L"ReportLicenseExpiryWarnSentFor");
  RegCloseKey(h);
  return true;
}

static constexpr int kSchedulerCatchupDefault = 5;
static constexpr int kSchedulerCatchupMin = 0;
static constexpr int kSchedulerCatchupMax = 30;

static int clamp_scheduler_catchup_minutes(int v) {
  if (v < kSchedulerCatchupMin) return kSchedulerCatchupMin;
  if (v > kSchedulerCatchupMax) return kSchedulerCatchupMax;
  return v;
}

static int read_scheduler_catchup_minutes() {
  HKEY h = nullptr;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", 0, KEY_READ, &h) != ERROR_SUCCESS)
    return kSchedulerCatchupDefault;
  int out = kSchedulerCatchupDefault;
  std::string s;
  if (reg_read_sz(h, L"SchedulerCatchupMinutes", s)) {
    try {
      out = std::stoi(s);
    } catch (...) {
      out = kSchedulerCatchupDefault;
    }
  } else {
    DWORD dw = 0, type = 0, cb = sizeof(dw);
    if (RegQueryValueExW(h, L"SchedulerCatchupMinutes", nullptr, &type, (BYTE*)&dw, &cb) == ERROR_SUCCESS && type == REG_DWORD)
      out = (int)dw;
  }
  RegCloseKey(h);
  return clamp_scheduler_catchup_minutes(out);
}

static bool write_scheduler_catchup_minutes(int minutes) {
  HKEY h = nullptr;
  if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr, &h, nullptr) != ERROR_SUCCESS)
    return false;
  bool ok = reg_write_sz(h, L"SchedulerCatchupMinutes", std::to_string(minutes));
  RegCloseKey(h);
  return ok;
}

int cmd_scheduler_catchup_get(const Args& args) {
  try {
    const int minutes = read_scheduler_catchup_minutes();
    if (args.telemetryOutput) {
      Machine::key(true, "SCHEDULER_CATCHUP_MINUTES", (uint64_t)minutes);
      Machine::key(true, "SCHEDULER_CATCHUP_MIN", (uint64_t)kSchedulerCatchupMin);
      Machine::key(true, "SCHEDULER_CATCHUP_MAX", (uint64_t)kSchedulerCatchupMax);
      Machine::result_ok(true);
    } else {
      std::cout << "Scheduler catch-up minutes: " << minutes
                << " (range " << kSchedulerCatchupMin << "-" << kSchedulerCatchupMax << ")\n";
    }
    return 0;
  } catch (const std::exception& ex) {
    Log::Error("scheduler-catchup-get", ex.what());
    if (args.telemetryOutput) Machine::result_fail(true, ex.what()); else std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}

int cmd_scheduler_catchup_set(const Args& args) {
  try {
    if (!args.schedulerCatchupMinutesSet)
      throw std::runtime_error("--scheduler-catchup-minutes is required.");
    const int minutes = (int)args.schedulerCatchupMinutes;
    if (minutes < kSchedulerCatchupMin || minutes > kSchedulerCatchupMax) {
      throw std::runtime_error("--scheduler-catchup-minutes must be in range " +
                               std::to_string(kSchedulerCatchupMin) + "-" + std::to_string(kSchedulerCatchupMax));
    }
    if (!write_scheduler_catchup_minutes(minutes))
      throw std::runtime_error("Failed to write SchedulerCatchupMinutes to registry.");
    if (args.telemetryOutput) {
      Machine::key(true, "SCHEDULER_CATCHUP_MINUTES", (uint64_t)minutes);
      Machine::result_ok(true);
    } else {
      std::cout << "Scheduler catch-up minutes set to " << minutes << ".\n";
    }
    return 0;
  } catch (const std::exception& ex) {
    Log::Error("scheduler-catchup-set", ex.what());
    if (args.telemetryOutput) Machine::result_fail(true, ex.what()); else std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}

int cmd_report_email_get(const Args& args) {
  try {
    std::string to, from, smtpHost, smtpPort, smtpUser, smtpPassword;
    std::string smtpAuth, oauthProvider, oauthClientId, oauthClientSecret, oauthTenantId;
    bool useTls = true;
    bool notifyOnSuccess = true, notifyOnFailure = true, notifyOnConfigChange = false, notifyOnUpdates = false;
    bool notifyOnPlanAdded = false, notifyOnPlanDeleted = false, notifyOnScheduleChange = false, notifyOnLicenseExpiry = false;
    if (!read_report_email_config(to, from, smtpHost, smtpPort, useTls, smtpUser, smtpPassword,
                                  smtpAuth, oauthProvider, oauthClientId, oauthClientSecret, oauthTenantId,
                                  notifyOnSuccess, notifyOnFailure, notifyOnConfigChange, notifyOnUpdates,
                                  notifyOnPlanAdded, notifyOnPlanDeleted, notifyOnScheduleChange, notifyOnLicenseExpiry)) {
      if (args.telemetryOutput) { Machine::key(true, "TO", ""); Machine::key(true, "SMTP_HOST", ""); Machine::result_ok(true); }
      else std::cout << "No report email config.\n";
      return 0;
    }
    if (args.telemetryOutput) {
      Machine::key(true, "TO", to); Machine::key(true, "FROM", from); Machine::key(true, "SMTP_HOST", smtpHost);
      Machine::key(true, "SMTP_PORT", smtpPort); Machine::key(true, "USE_TLS", useTls ? "1" : "0");
      Machine::key(true, "SMTP_USER", smtpUser);
      Machine::key(true, "SMTP_AUTH", smtpAuth);
      Machine::key(true, "OAUTH_PROVIDER", oauthProvider);
      Machine::key(true, "OAUTH_CLIENT_ID", oauthClientId);
      Machine::key(true, "OAUTH_TENANT_ID", oauthTenantId);
      Machine::key(true, "NOTIFY_ON_SUCCESS", notifyOnSuccess ? "1" : "0");
      Machine::key(true, "NOTIFY_ON_FAILURE", notifyOnFailure ? "1" : "0");
      Machine::key(true, "NOTIFY_ON_CONFIG_CHANGE", notifyOnConfigChange ? "1" : "0");
      Machine::key(true, "NOTIFY_ON_UPDATES", notifyOnUpdates ? "1" : "0");
      Machine::key(true, "NOTIFY_ON_PLAN_ADDED", notifyOnPlanAdded ? "1" : "0");
      Machine::key(true, "NOTIFY_ON_PLAN_DELETED", notifyOnPlanDeleted ? "1" : "0");
      Machine::key(true, "NOTIFY_ON_SCHEDULE_CHANGE", notifyOnScheduleChange ? "1" : "0");
      Machine::key(true, "NOTIFY_ON_LICENSE_EXPIRY", notifyOnLicenseExpiry ? "1" : "0");
      Machine::result_ok(true);
    } else {
      std::cout << "Report email: To=" << to << " From=" << from << " SMTP=" << smtpHost << ":" << smtpPort << (useTls ? " TLS" : "")
                << " Auth=" << smtpAuth;
      if (smtpAuth == "oauth2") std::cout << " Provider=" << oauthProvider << " ClientId=" << oauthClientId << " TenantId=" << oauthTenantId;
      std::cout << " Notify(success=" << (notifyOnSuccess ? "1" : "0")
                << ",failure=" << (notifyOnFailure ? "1" : "0")
                << ",config=" << (notifyOnConfigChange ? "1" : "0")
                << ",updates=" << (notifyOnUpdates ? "1" : "0")
                << ",plan_added=" << (notifyOnPlanAdded ? "1" : "0")
                << ",plan_deleted=" << (notifyOnPlanDeleted ? "1" : "0")
                << ",plan_updated=" << (notifyOnScheduleChange ? "1" : "0")
                << ",license_expiry=" << (notifyOnLicenseExpiry ? "1" : "0") << ")\n";
    }
    return 0;
  } catch (const std::exception& ex) {
    Log::Error("report-email-get", ex.what());
    if (args.telemetryOutput) Machine::result_fail(true, ex.what()); else std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}
int cmd_report_email_set(const Args& args) {
  try {
    std::string to = args.reportEmailTo;
    std::string from = args.reportEmailFrom.empty() ? "bsafe@localhost" : args.reportEmailFrom;
    std::string host = args.reportSmtpHost;
    std::string port = args.reportSmtpPort.empty() ? "587" : args.reportSmtpPort;
    if (to.empty() || host.empty()) throw std::runtime_error("--report-email-to and --report-smtp-host are required.");
    const bool notifyOnSuccess = true;
    const bool notifyOnFailure = true;
    const bool notifyOnConfigChange = false;
    const bool notifyOnUpdates = false;
    if (!write_report_email_config(to, from, host, port, args.reportSmtpUseTls, args.reportSmtpUser, args.reportSmtpPassword,
                                   args.reportSmtpAuth, args.reportSmtpOAuthProvider,
                                   args.reportSmtpOAuthClientId, args.reportSmtpOAuthClientSecret, args.reportSmtpOAuthTenantId,
                                   notifyOnSuccess, notifyOnFailure, notifyOnConfigChange, notifyOnUpdates,
                                   false, false, false, false))
      throw std::runtime_error("Failed to write report email config to registry.");
    if (args.telemetryOutput) Machine::result_ok(true);
    else std::cout << "Report email config saved.\n";
    return 0;
  } catch (const std::exception& ex) {
    Log::Error("report-email-set", ex.what());
    if (args.telemetryOutput) Machine::result_fail(true, ex.what()); else std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}
int cmd_report_email_clear(const Args& args) {
  try {
    clear_report_email_config();
    if (args.telemetryOutput) Machine::result_ok(true);
    else std::cout << "Report email config cleared.\n";
    return 0;
  } catch (const std::exception& ex) {
    Log::Error("report-email-clear", ex.what());
    if (args.telemetryOutput) Machine::result_fail(true, ex.what()); else std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}

int cmd_report_email_test(const Args& args) {
  try {
    std::string to, from, smtpHost, smtpPort, smtpUser, smtpPassword;
    std::string smtpAuth, oauthProvider, oauthClientId, oauthClientSecret, oauthTenantId;
    bool useTls = true;
    bool notifyOnSuccess = true, notifyOnFailure = true, notifyOnConfigChange = false, notifyOnUpdates = false;
    bool notifyOnPlanAdded = false, notifyOnPlanDeleted = false, notifyOnScheduleChange = false, notifyOnLicenseExpiry = false;
    if (!read_report_email_config(to, from, smtpHost, smtpPort, useTls, smtpUser, smtpPassword,
                                  smtpAuth, oauthProvider, oauthClientId, oauthClientSecret, oauthTenantId,
                                  notifyOnSuccess, notifyOnFailure, notifyOnConfigChange, notifyOnUpdates,
                                  notifyOnPlanAdded, notifyOnPlanDeleted, notifyOnScheduleChange, notifyOnLicenseExpiry)) {
      const char* msg = "No report email config. Set To and SMTP host first.";
      if (args.telemetryOutput) { Machine::result_fail(true, msg); } else std::cerr << "ERROR: " << msg << "\n";
      return 2;
    }
    if (to.empty() || smtpHost.empty()) {
      const char* msg = "Configure email To and SMTP host first.";
      if (args.telemetryOutput) { Machine::result_fail(true, msg); } else std::cerr << "ERROR: " << msg << "\n";
      return 2;
    }
    Smtp::Config cfg;
    cfg.host     = smtpHost;
    cfg.port     = smtpPort;
    cfg.from     = from;
    cfg.user     = smtpUser;
    cfg.password = smtpPassword;
    cfg.useTls   = useTls;
    if (smtpAuth == "oauth2") {
      cfg.authMethod        = Smtp::AuthMethod::OAuth2;
      cfg.oauthProvider     = oauthProvider;
      cfg.oauthClientId     = oauthClientId;
      cfg.oauthClientSecret = oauthClientSecret;
      cfg.oauthTenantId     = oauthTenantId;
    }
    auto r = Smtp::send(cfg, to, "BSAFE Report Test",
                        "This is a test email from BSAFE report notification.");
    if (r.ok) {
      if (args.telemetryOutput) Machine::result_ok(true); else std::cout << "test email sent.\n";
      return 0;
    }
    std::string detail = "test email failed: " + r.error;
    if (args.telemetryOutput) Machine::result_fail(true, detail.c_str()); else std::cerr << "ERROR: " << detail << ".\n";
    return 2;
  } catch (const std::exception& ex) {
    Log::Error("report-email-test", ex.what());
    if (args.telemetryOutput) Machine::result_fail(true, ex.what()); else std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}

static bool is_license_remote_command(const std::string& c) {
  return c == "license-activate" || c == "license-refresh" ||
         c == "license-status" || c == "license-clear-cache";
}

static bool is_allowed_remote_command(const std::string& c) {
  static const char* kAllowed[] = {
    "backup","restore","verify","gc","repack","status","diag",
    "plan-add","plan-update","plan-delete","plan-list","plan-run",
    "license-activate","license-refresh","license-status","license-clear-cache",
    nullptr
  };
  for (int i = 0; kAllowed[i]; ++i) {
    if (c == kAllowed[i]) return true;
  }
  return false;
}

static bool has_unsafe_remote_args(const std::string& s) {
  if (s.size() > 2048) return true;
  for (unsigned char c : s) {
    if ((c < 0x20 && c != '\t' && c != '\r' && c != '\n') || c == 0x7f) return true;
  }
  return false;
}

int cmd_report(const Args& args) {
  try {
    ConnectIfRequested(args);
    fs::path repoRoot(args.repo);
    if (repoRoot.empty()) throw std::runtime_error(kRepoRequiredMsg);

    size_t count = args.reportCount > 0 ? args.reportCount : 20;
    auto reports = Report::LoadReports(repoRoot, count);

    if (reports.empty()) {
      if (args.telemetryOutput) {
        Machine::result_ok(true);
        Machine::key(true, "REPORTS", (uint64_t)0);
      } else {
        std::cout << "No reports found.\n";
      }
      return 0;
    }

    if (args.telemetryOutput) {
      Machine::result_ok(true);
      Machine::key(true, "REPORTS", (uint64_t)reports.size());
      for (const auto& r : reports) {
        std::cout << "REPORT\t" << r.finishedUtc << "\t" << r.operation << "\t" << r.result
                  << "\t" << r.machine << "\t" << r.volume << "\t" << r.durationSeconds
                  << "\t" << r.bytesProcessed << "\t" << r.manifest << "\n";
        std::cout.flush();
      }
      return 0;
    }

    bool pretty = stdout_is_console();

    if (pretty) {
      std::cout << std::left
                << std::setw(20) << "Finished"
                << std::setw(10) << "Operation"
                << std::setw(10) << "Result"
                << std::setw(14) << "Machine"
                << std::setw(6)  << "Vol"
                << std::setw(10) << "Duration"
                << std::setw(12) << "Bytes"
                << "Manifest" << "\n";
      std::cout << std::string(100, '-') << "\n";
    }

    for (const auto& r : reports) {
      if (pretty) {
        std::cout << std::left
                  << std::setw(20) << format_ts(r.finishedUtc)
                  << std::setw(10) << r.operation
                  << std::setw(10) << r.result
                  << std::setw(14) << r.machine
                  << std::setw(6)  << r.volume
                  << std::setw(10) << format_duration(r.durationSeconds)
                  << std::setw(12) << format_size(r.bytesProcessed)
                  << r.manifest << "\n";
        if (!r.errorMessage.empty())
          std::cout << "  ERROR: " << r.errorMessage << "\n";
        for (const auto& w : r.warnings)
          std::cout << "  WARN: " << w << "\n";
      } else {
        std::cout << r.finishedUtc << "\t" << r.operation << "\t" << r.result
                  << "\t" << r.machine << "\t" << r.volume << "\t" << r.durationSeconds
                  << "\t" << r.bytesProcessed << "\t" << r.manifest << "\n";
      }
    }

    return 0;
  } catch (const std::exception& ex) {
    Log::Error("report", ex.what());
    if (args.telemetryOutput) Machine::result_fail(true, ex.what());
    else std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}

int cmd_set_server(const Args& args) {
  try {
    fs::path repoRoot(args.repo);
    if (args.serverUrl.empty()) throw std::runtime_error("--server-url is required");
    if (args.serverApiKey.empty()) throw std::runtime_error("--api-key is required");

    Report::ServerConfig cfg;
    cfg.url = normalize_server_url(args.serverUrl);
    if (cfg.url.empty()) throw std::runtime_error("--server-url is invalid");
    cfg.apiKey = args.serverApiKey;
    cfg.skipCertVerify = args.dontVerifyCert;
    cfg.pairingSecret = args.serverPairingSecret;

    // Include the existing agent token only when saving the same Manager.
    // Sending a stale token to a different Manager makes that Manager reject
    // bootstrap registration because it has no record of the presented token.
    {
      Report::ServerConfig existing;
      if (read_machine_server_config(existing) &&
          normalize_server_url(existing.url) == cfg.url &&
          !existing.agentToken.empty()) {
        cfg.agentToken = existing.agentToken;
      }
      if (cfg.agentToken.empty() && !repoRoot.empty()) {
        Report::ServerConfig repoExisting;
        if (Report::ReadServerConfig(repoRoot, repoExisting) &&
            normalize_server_url(repoExisting.url) == cfg.url &&
            !repoExisting.agentToken.empty()) {
          cfg.agentToken = repoExisting.agentToken;
        }
      }
    }

    if (!args.telemetryOutput) {
      std::cout << "Testing connection to " << cfg.url << " ...";
      if (cfg.skipCertVerify) std::cout << " (certificate verification disabled)";
      std::cout << "\n";
    }

    // Test connection and register this agent with the server
    const std::string planName = args.planName.empty() ? "default" : args.planName;
    std::string planType = args.planType.empty() ? "incremental" : args.planType;
    if (!args.planName.empty() && args.planType.empty()) {
      Recovery::BackupPlan p;
      if (Recovery::GetPlanFromRepo(repoRoot, args.planName, p) && !p.type.empty()) planType = p.type;
    }
    auto reg = Report::TestAndRegister(cfg, repoRoot.empty() ? std::string{} : narrow(repoRoot.wstring()), planName, planType);
    if (!reg.ok) {
      throw std::runtime_error("Server connection failed: " + reg.errorMsg);
    }

    if (!args.telemetryOutput) {
      std::cout << "  Server responded OK";
      if (!reg.serverVersion.empty()) std::cout << " (v" << reg.serverVersion << ")";
      std::cout << "\n  Agent registered successfully.\n";
    }

    // Persist the agent_token returned by the manager from this bootstrap call.
    // Without this step, `write_machine_server_config(cfg)` below would see an
    // empty `cfg.agentToken` (because the URL-match preservation block on lines
    // 605-620 only carries an EXISTING token forward) and would actively DELETE
    // the AgentTokenEnc registry value. The service heartbeat would then have
    // to re-enroll from scratch on its next pump. That is merely wasteful under
    // the default TOFU manager policy but is an outright failure under
    // BSAFE_ENROLLMENT_POLICY=pairing-required, where TOFU re-enrollment is
    // not permitted -- only the explicit pairing flow mints tokens. Capturing
    // the token here makes set-server an atomic "registered, ready, no extra
    // enrollment round trip required" operation for both policies.
    if (!reg.agentToken.empty()) {
      cfg.agentToken = reg.agentToken;
    }

    // Write config only after successful connection.
    // Always write to HKLM so the service has Manager URL, API key, and skip-cert for all communication.
    if (!write_machine_server_config(cfg))
      throw std::runtime_error("Failed to write machine server config to HKLM");
    if (!repoRoot.empty()) {
      if (!Report::WriteServerConfig(repoRoot, cfg))
        throw std::runtime_error("Failed to write server config to repo database file.");
    }
    // SECURITY (W2.2): a one-shot enrollment ticket issued by the manager
    // (POST /api/agents/enroll) is stored in HKLM\SOFTWARE\bsafe\Config
    // \PairingSecret and presented on the first /ws/agent connect. The
    // service wipes the value as soon as the manager hello returns an
    // agent_token, so this only needs to survive long enough to phone home.
    if (!args.serverPairingSecret.empty()) {
      // Audit follow-up: write the pairing secret through the DPAPI
      // wrapper so the one-shot enrollment ticket is never persisted
      // as REG_SZ plaintext, even briefly. The helper also scrubs
      // any matching legacy plaintext value left over from previous
      // set-server invocations.
      if (!bsafe::service::secret::WriteProtectedString(
              HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config",
              L"PairingSecret", args.serverPairingSecret)) {
        std::cerr << "[security] Failed to persist DPAPI-protected pairing secret to HKLM\\SOFTWARE\\bsafe\\Config\\PairingSecretEnc\n";
      }
    }

    if (args.telemetryOutput) {
      Machine::result_ok(true);
    } else {
      std::cout << "\nDashboard server configured.\n"
                << "  URL:     " << cfg.url << "\n"
                << "  API key: [stored]\n"
                << "  Config saved to HKLM\\SOFTWARE\\bsafe\\Config"
                << (repoRoot.empty() ? "" : (" and " + narrow(Recovery::RepoDatabasePath(repoRoot).filename().wstring()))) << "\n";
    }
    return 0;
  } catch (const std::exception& ex) {
    Log::Error("set-server", ex.what());
    if (args.telemetryOutput) Machine::result_fail(true, ex.what());
    else std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}

int cmd_unset_server(const Args& args) {
  try {
    fs::path repoRoot(args.repo);
    Report::ServerConfig cfg;
    bool hadConfig = false;
    if (!repoRoot.empty()) hadConfig = Report::ReadServerConfig(repoRoot, cfg) && !cfg.url.empty();
    else hadConfig = read_machine_server_config(cfg) && !cfg.url.empty();
    if (!hadConfig) {
      if (!args.telemetryOutput) {
        std::cout << "No dashboard server configuration found.\n";
      } else {
        Machine::result_ok(true);
      }
      return 0;
    }

    // SECURITY (D6): use the stable DPAPI-protected GUID, not the renameable
    // NetBIOS hostname, so unregister always targets the correct enrollment.
    std::string machine = get_stable_machine_id();
    std::string planName = args.planName.empty() ? "default" : args.planName;
    std::string unregErr;
    bool unregistered = Report::UnregisterAgent(cfg, repoRoot.empty() ? std::string{} : narrow(repoRoot.wstring()), machine, planName, unregErr);
    if (!unregistered) {
      Log::Warn("unset-server", "Server unregister failed: " + unregErr);
      if (!args.telemetryOutput) {
        std::cout << "Warning: could not unregister from server: " << unregErr << "\n";
        std::cout << "Continuing to remove local server config.\n";
      }
    }

    if (!repoRoot.empty()) {
      if (!Report::ClearServerConfig(repoRoot))
        throw std::runtime_error("Failed to remove server config from repo database file.");
    } else {
      if (!clear_machine_server_config())
        throw std::runtime_error("Failed to clear machine server config from HKLM");
    }

    if (args.telemetryOutput) {
      Machine::result_ok(true);
    } else {
      std::cout << "Dashboard server configuration removed from this client.\n";
      if (unregistered) std::cout << "Agent was disconnected from server.\n";
      else std::cout << "Agent disconnect on server may still need manual removal.\n";
    }
    return 0;
  } catch (const std::exception& ex) {
    Log::Error("unset-server", ex.what());
    if (args.telemetryOutput) Machine::result_fail(true, ex.what());
    else std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}

int cmd_poll_server(const Args& args) {
  try {
    fs::path repoRoot(args.repo);
    Report::ServerConfig cfg;
    bool hasCfg = false;
    if (!repoRoot.empty()) hasCfg = Report::ReadServerConfig(repoRoot, cfg) && !cfg.url.empty();
    if (!hasCfg) hasCfg = read_machine_server_config(cfg) && !cfg.url.empty();
    if (!hasCfg)
      throw std::runtime_error("No server configured. Run: bsafe set-server --server-url <url> --api-key <key>");

    // SECURITY (D6): canonical wire identity is the stable GUID; the
    // hostname can change/clone underneath us but the manager keys commands
    // off the GUID we sent at registration.
    std::string machine = get_stable_machine_id();
    std::string planName = args.planName.empty() ? "default" : args.planName;

    if (!args.telemetryOutput) {
      std::cout << "Polling " << cfg.url << " for commands...\n";
    }

    auto cmds = Report::PollCommands(cfg, machine, planName);
    if (cmds.empty()) {
      if (!args.telemetryOutput) std::cout << "No pending commands.\n";
      if (args.telemetryOutput) Machine::result_ok(true);
      return 0;
    }

    if (!args.telemetryOutput) {
      std::cout << cmds.size() << " pending command(s).\n";
    }

    for (const auto& cmd : cmds) {
      if (!is_allowed_remote_command(cmd.command)) {
        const std::string msg = "Rejected unsupported remote command: " + cmd.command;
        if (!args.telemetryOutput) std::cerr << "  ERROR: " << msg << "\n";
        Report::AckCommand(cfg, machine, cmd.id);
        Report::ReportCommandResult(cfg, machine, cmd.id, "failed", msg);
        continue;
      }
      if (has_unsafe_remote_args(cmd.args)) {
        const std::string msg = "Rejected remote command args: invalid control chars or oversized args.";
        if (!args.telemetryOutput) std::cerr << "  ERROR: " << msg << "\n";
        Report::AckCommand(cfg, machine, cmd.id);
        Report::ReportCommandResult(cfg, machine, cmd.id, "failed", msg);
        continue;
      }
      if (!args.telemetryOutput) {
        std::cout << "\nExecuting: " << cmd.command;
        if (!cmd.args.empty()) std::cout << " " << cmd.args;
        std::cout << " (id=" << cmd.id << ")\n";
      }

      Report::AckCommand(cfg, machine, cmd.id);

      // Build command line: bsafe <command> --repo <repoRoot> [extra args]
      wchar_t exePath[MAX_PATH] = {};
      GetModuleFileNameW(nullptr, exePath, MAX_PATH);

      std::wstring cmdLine = std::wstring(L"\"") + exePath + L"\" " + widen(cmd.command);
      if (!repoRoot.empty()) {
        cmdLine += L" --repo \"" + repoRoot.wstring() + L"\"";
      } else if (!is_license_remote_command(cmd.command)) {
        std::string msg = "Command requires --repo, but poll-server is running without a repo. "
                          "Use license commands only, or run poll-server with --repo.";
        if (!args.telemetryOutput) std::cerr << "  ERROR: " << msg << "\n";
        Report::ReportCommandResult(cfg, machine, cmd.id, "failed", msg);
        continue;
      }
      if (!cmd.planName.empty()) cmdLine += L" --plan \"" + widen(cmd.planName) + L"\"";
      if (!cmd.args.empty()) cmdLine += L" " + widen(cmd.args);

      if (!args.telemetryOutput) {
        std::wcout << L"  CMD: " << cmdLine << L"\n";
      }

      STARTUPINFOW si{};
      si.cb = sizeof(si);
      PROCESS_INFORMATION pi{};
      std::wstring cmdLineMut(cmdLine);

      BOOL created = CreateProcessW(nullptr, &cmdLineMut[0], nullptr, nullptr, FALSE,
                                    0, nullptr, nullptr, &si, &pi);
      if (!created) {
        std::string msg = "Failed to launch process (error " + std::to_string(GetLastError()) + ")";
        if (!args.telemetryOutput) std::cerr << "  ERROR: " << msg << "\n";
        Report::ReportCommandResult(cfg, machine, cmd.id, "failed", msg);
        continue;
      }

      // Wait for process to complete (up to 4 hours)
      DWORD waitResult = WaitForSingleObject(pi.hProcess, 4 * 3600 * 1000);
      DWORD exitCode = 1;
      GetExitCodeProcess(pi.hProcess, &exitCode);
      CloseHandle(pi.hProcess);
      CloseHandle(pi.hThread);

      if (waitResult == WAIT_TIMEOUT) {
        std::string msg = "Command timed out after 4 hours";
        if (!args.telemetryOutput) std::cerr << "  TIMEOUT: " << msg << "\n";
        Report::ReportCommandResult(cfg, machine, cmd.id, "failed", msg);
      } else if (exitCode == 0) {
        if (!args.telemetryOutput) std::cout << "  Completed successfully.\n";
        Report::ReportCommandResult(cfg, machine, cmd.id, "completed", "exit code 0");
      } else {
        std::string msg = "exit code " + std::to_string(exitCode);
        if (!args.telemetryOutput) std::cerr << "  Failed: " << msg << "\n";
        Report::ReportCommandResult(cfg, machine, cmd.id, "failed", msg);
      }
    }

    if (args.telemetryOutput) Machine::result_ok(true);
    return 0;
  } catch (const std::exception& ex) {
    Log::Error("poll-server", ex.what());
    if (args.telemetryOutput) Machine::result_fail(true, ex.what());
    else std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}
