// Copyright (C) BSAFE Software
//
// UpdaterService: closes the BENDOC Task 1 gap by extracting the
// agent's autonomous update orchestration (auto-poll loop + the
// per-attempt "talk to /api/updates/check and persist what we learnt"
// flow) out of service_main.cpp.
//
// Scope. This module owns:
//   1) the background thread loop that polls /api/updates/check on a
//      configurable interval,
//   2) the per-poll work that hits the manager, parses the response,
//      writes the latest pending-update descriptor to UpdaterStateStore,
//      and updates the UpdateStatusTracker so the IPC update_status
//      verb returns fresh data.
//
// Out of scope (still in service_main for now). The actual MSI download
// + Authenticode/sha256 verification + msiexec install path lives in
// the update_apply IPC verb handler. That code reaches into
// verify_authenticode, run_process, post_manager_agent_log, SMTP and
// the registry signing-policy keys; pulling it out requires either
// a wide callback surface or migrating ALL those helpers first.
// Splitting them is a follow-up; the autonomous poll loop is the piece
// BENDOC's UpdaterService bullet most clearly described as missing.
//
// Dependencies are passed in explicitly so this class is unit-testable
// without a manager or a registry:
//   * UpdaterStateStore       - where the pending-update descriptor lives.
//   * UpdateStatusTracker     - current status string + correlation id.
//   * ManagerHttpClient (ref) - the WinHTTP client to use; the caller
//                               configures cert verification policy.
//   * Logger callback         - so audit warnings flow through whichever
//                               sink the host chose (today: the
//                               BsafeStructuredLog wrapper).
//   * Notifier callback       - invoked once per "update became
//                               available" transition; the host wires
//                               this to SMTP + post_manager_agent_log
//                               so this module stays independent of
//                               those transports.

#pragma once

#include "audit_logger.h"
#include "manager_http_client.h"
#include "update_status_tracker.h"
#include "updater_state.h"

#include <atomic>
#include <functional>
#include <string>

namespace bsafe::service {

class UpdaterService {
 public:
  // Inputs the poll URL + headers are built from. Read fresh from the
  // registry on every poll (matches the existing behaviour so an
  // operator rotation takes effect immediately).
  struct AttemptInputs {
    std::string server_url;       // already normalized via EnsureHttps
    std::string api_key;          // Manager Connection Key (managed mode)
    std::string license_key;      // licensing server (standalone mode)
    bool managed = false;
    std::string machine_id;
    std::string current_version;  // "InstalledVersion" or
                                  // BSAFE_VERSION_DEFAULT
    std::string channel;          // "stable" / "beta" / ...
    std::string api_version;      // kUpdateApiVersion
    std::string contract;         // kUpdateCheckContract
    std::string header_bundle;    // build_agent_header_bundle(api_key)
  };

  // Fires after the state store records a transition into
  // "update_available". The host populates SMTP + manager log from
  // its existing helpers; the service stays transport-free.
  using AvailableNotifier =
      std::function<void(const std::string& current_version,
                         const UpdateState& pending,
                         const std::string& channel,
                         const std::string& source)>;

  // Reads the configured AutoUpdateCheckIntervalHours value (clamped
  // to [1, 168]) so the loop's sleep mirrors the historical helper.
  // Pure function; supplied by the host because reading the registry
  // is an injected concern.
  using IntervalProvider = std::function<int()>;

  // Indicates whether the operator has disabled auto-checks via
  // AutoUpdateChecksEnabled=0. The loop still sleeps the configured
  // interval, just skipping the network call. Letting the host read
  // the flag keeps this module free of registry knowledge.
  using AutoEnabledProvider = std::function<bool()>;

  // Builds the per-attempt inputs from current registry state.
  // Returning by value (not exposing a registry handle) keeps the
  // service unit-testable: a test passes a lambda that yields canned
  // inputs without touching HKLM.
  using AttemptInputsProvider = std::function<AttemptInputs()>;

  struct Deps {
    UpdaterStateStore& state;
    UpdateStatusTracker& status;
    ManagerHttpClient& http;        // borrowed; lifetime owned by host
    log::Logger logger;             // may be null
    AttemptInputsProvider attempt_inputs_provider;
    AutoEnabledProvider auto_enabled_provider;
    IntervalProvider interval_provider;
    AvailableNotifier on_available;
  };

  explicit UpdaterService(Deps deps);

  // One iteration of the poll. Used by both the background loop and
  // by the existing manual-trigger paths (today wired through the
  // update_check IPC verb). `source` is recorded on the manager-log
  // line so an operator can tell "auto" from "manual" in the audit.
  //
  // Returns true on a fully successful round-trip (HTTP 2xx, expected
  // apiVersion + contract, state persisted). Returns false on any
  // transport or protocol failure; failures are also recorded via the
  // injected logger so the caller does not need to log a second time.
  bool PerformCheck(const std::string& source);

  // Background loop body. Runs until `stopping` flips to true.
  // Sleeps the auto-update interval between polls and skips the
  // network when auto-checks are disabled. The 3-minute startup
  // grace period matches the historical update_check_loop so the
  // service settles (manager enrollment + first heartbeat) before
  // hammering /api/updates/check.
  void RunBackgroundLoop(const std::atomic<bool>& stopping);

 private:
  Deps deps_;
};

}  // namespace bsafe::service
