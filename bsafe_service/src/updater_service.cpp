// Copyright (C) BSAFE Software
//
// See updater_service.h for design rationale + scope.

#include "updater_service.h"

#include "bsafe_corr.h"
#include "json_helpers.h"
#include "structured_log.h"

// Explicit include for Sleep(); the previous build relied on
// <windows.h> coming in transitively via manager_http_client.h.
// Keeping it explicit means changing that chain cannot silently break
// this translation unit.
#include <windows.h>

#include <sstream>
#include <utility>

namespace bsafe::service {

namespace {

// The wire-level protocol constants are owned by service_main today.
// We re-declare them here as locals (passed in via AttemptInputs)
// rather than #include service_main's anonymous-namespace constants;
// the caller fills them in once when building inputs.

constexpr int kStartupGraceSeconds = 180;  // 3 min, matches legacy.

void log_msg(const log::Logger& sink, log::LogLevel lvl, std::string msg) {
  if (sink) sink(std::move(msg), lvl);
}

}  // namespace

UpdaterService::UpdaterService(Deps deps) : deps_(std::move(deps)) {}

bool UpdaterService::PerformCheck(const std::string& source) {
  AttemptInputs in = deps_.attempt_inputs_provider
                         ? deps_.attempt_inputs_provider()
                         : AttemptInputs{};
  // Both server_url and credentials MUST be present. Managed mode needs
  // Manager URL + Connection Key; standalone needs licensing ServerUrl +
  // LicenseKey from the machine cache. Either way the legacy behaviour on
  // missing config is to silently no-op so unconfigured agents do not spam logs.
  if (in.server_url.empty()) return false;
  if (in.managed) {
    if (in.api_key.empty()) return false;
  } else {
    if (in.license_key.empty()) return false;
  }

  // BENDOC Task 8: stamp every audit line emitted by this attempt
  // (and any helper it calls) with the same opId so a follow-up
  // investigation can isolate one poll's lines from interleaved
  // unrelated activity. If the host has an outer Scope already
  // active (e.g. update_check came via an IPC verb), this Scope
  // nests under it and restores on return.
  bsafe::corr::Scope corr_scope;

  std::ostringstream body;
  using bsafe::jsonhelp::json_escape;
  body << "{\"licenseKey\":\"" << json_escape(in.license_key)
       << "\",\"machineId\":\"" << json_escape(in.machine_id)
       << "\",\"currentVersion\":\"" << json_escape(in.current_version)
       << "\",\"channel\":\"" << json_escape(in.channel)
       << "\",\"managed\":" << (in.managed ? "true" : "false")
       << ",\"apiVersion\":\"" << json_escape(in.api_version) << "\"}";

  HttpResponse r = deps_.http.PostJson(
      in.server_url + "/api/updates/check", body.str(), in.header_bundle);
  // ManagerHttpClient reports both transport problems and non-2xx
  // responses through HttpResponse::err. Treat any populated err as
  // a hard failure for this attempt; details are surfaced via the
  // audit log so an operator can see why polling stalled.
  if (!r.err.empty()) {
    log_msg(deps_.logger, log::LogLevel::Warn,
            "auto update check failed: " + r.err);
    return false;
  }
  const std::string& resp = r.body;

  using bsafe::jsonhelp::json_field;
  if (json_field(resp, "apiVersion") != in.api_version ||
      json_field(resp, "contract") != in.contract) {
    log_msg(deps_.logger, log::LogLevel::Warn,
            "auto update check protocol mismatch");
    return false;
  }

  UpdateState st;
  deps_.state.load(st);
  st.pendingVersion = json_field(resp, "version");
  st.pendingChannel = in.channel;
  st.pendingUrl = json_field(resp, "downloadUrl");
  st.pendingSha256 = json_field(resp, "sha256");
  st.pendingNotes = json_field(resp, "notes");
  st.lastPolicyMode = json_field(resp, "mode");
  st.lastScheduleUtc = json_field(resp, "scheduleUtc");
  // Persist the latest pending-update descriptor. A save failure is
  // not fatal to the poll (we still got a fresh answer from the
  // manager) but it MUST be visible in the audit log: if the file is
  // chronically unwritable the operator's "is an update pending?"
  // queries will silently return stale data until reboot.
  std::string save_err;
  if (!deps_.state.save(st, &save_err)) {
    log_msg(deps_.logger, log::LogLevel::Error,
            "auto update: failed to persist update state: " + save_err);
  }

  const bool updateAvailable =
      (json_field(resp, "updateAvailable") == "true" ||
       json_field(resp, "updateAvailable") == "1");
  const std::string previousStatus = deps_.status.Status();
  deps_.status.SetStatus(updateAvailable ? "update_available" : "up_to_date");
  if (updateAvailable && previousStatus != "update_available" &&
      deps_.on_available) {
    deps_.on_available(in.current_version, st, in.channel, source);
  }
  return true;
}

void UpdaterService::RunBackgroundLoop(const std::atomic<bool>& stopping) {
  // Startup grace: let service init, manager enrollment, and the first
  // heartbeat settle before adding update traffic. The historical loop
  // sleeps 180 * 1s rather than Sleep(180000) so the wait responds to
  // shutdown in roughly one second.
  for (int i = 0; i < kStartupGraceSeconds && !stopping.load(); ++i) {
    Sleep(1000);
  }
  while (!stopping.load()) {
    try {
      const bool enabled = deps_.auto_enabled_provider
                               ? deps_.auto_enabled_provider()
                               : true;
      if (enabled) {
        PerformCheck("auto");
      }
    } catch (...) {
      log_msg(deps_.logger, log::LogLevel::Warn,
              "auto update check threw unexpected exception");
    }
    const int hours = deps_.interval_provider ? deps_.interval_provider() : 24;
    const int sleepSeconds = hours * 60 * 60;
    for (int i = 0; i < sleepSeconds && !stopping.load(); ++i) {
      Sleep(1000);
    }
  }
}

}  // namespace bsafe::service
