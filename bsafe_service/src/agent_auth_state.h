// Copyright (C) BSAFE Software
//
// AgentAuthState: explicit finite state machine for the agent's
// authentication relationship with the manager.
//
// Why this exists. BENDOC Task 5: "Today's 'lost connection' issue
// was: AgentToken mismatch + no PairingSecret + 401 with no
// actionable error body. Fixes I had to bolt on: prioritize
// X-Pairing-Secret, conditionally clear AgentToken, parse JSON error
// reason, distinguish 'TOFU OK' vs 'must rotate.' The Manager log
// shows the same agent rejecting every 60 seconds for hours."
//
// Before this module, the auth state was implicit in the contents of
// two registry values (AgentToken, PairingSecret) and the
// transitions were duplicated across two code paths (the WebSocket
// hello handler and the HTTP heartbeat fallback). One path could
// drift from the other (and historically did: pairing-secret clear
// behaviour was added to WS hello before HTTP heartbeat was caught
// up, see service_main.cpp comments). This module collapses both
// into a single decision table.
//
// Design notes.
//   * The FSM is a pure function of (registry contents, last server
//     response). No internal cache: every Compute() re-reads the
//     registry via the injected Backend so the operator's "issue a
//     fresh pairing secret" gesture from the manager UI takes effect
//     on the very next request without a service restart.
//   * The Backend interface deliberately exposes only the four
//     registry operations this FSM cares about (get/set/delete
//     AgentToken; get/set PairingSecret). Tests pass an in-memory
//     fake; production code passes a thin shim that calls
//     registry_settings. The shim is intentionally NOT defined here;
//     each binary wires its own (service_main uses the bsafe::service
//     ::registry helpers; tests construct a FakeBackend).
//   * Response classification is the other input axis. The manager
//     uses four distinct 401 messages with different operator-facing
//     meanings; this module recognises each one as a substring match
//     against the body, mirroring the strings emitted by the manager
//     so a manager-side rename is caught by the unit tests.
//
// State definitions (and what the agent does in each).
//
//   Unenrolled
//     No AgentToken, no PairingSecret in registry. The agent cannot
//     authenticate; outbound requests will get 401 "not enrolled."
//     The operator must place a PairingSecret (via installer, or via
//     `bsafe set-server --pairing-secret`, or via the manager UI's
//     "issue pairing secret" action) to recover.
//
//   PairingPresented
//     PairingSecret is present (AgentToken may or may not be). The
//     next outbound request sends x-pairing-secret; on success the
//     manager replies with a fresh agent_token which this FSM stores
//     before transitioning to TokenActive.
//
//   TokenActive
//     AgentToken is present, no PairingSecret. The steady state.
//
//   TokenRejectedNeedsOperator
//     AgentToken is present but the manager has rejected it with
//     "invalid" or "missing." The agent KEEPS the token (clearing it
//     would lose state that lets the operator recover by rotating
//     on the manager + reissuing a pairing secret; see manager
//     side's runtime_log "admin must rotate to recover"). Until the
//     operator acts, every outbound request will keep getting 401.
//     A health check publishes this state so an operator dashboard
//     can flag the affected machine.
//
//   Blocked
//     The manager has declared this agent administratively blocked
//     (reserved; not yet emitted by manager). Treated as terminal
//     until a fresh PairingSecret arrives.

#pragma once

#include "../../bsafe_service_common/bsafe_ct.h"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace bsafe::service::auth {

enum class AuthState {
  kUnenrolled,
  kPairingPresented,
  kTokenActive,
  kTokenRejectedNeedsOperator,
  kBlocked,
};

inline const char* StateText(AuthState s) {
  switch (s) {
    case AuthState::kUnenrolled: return "unenrolled";
    case AuthState::kPairingPresented: return "pairing_presented";
    case AuthState::kTokenActive: return "token_active";
    case AuthState::kTokenRejectedNeedsOperator: return "token_rejected_needs_operator";
    case AuthState::kBlocked: return "blocked";
  }
  return "unknown";
}

// Classification of a single manager response, derived from
// (http_status, body). The agent uses this to decide what to do
// next; the manager emits distinct strings so each case is
// distinguishable.
enum class ResponseClass {
  // 2xx, no agent_token field present in body. Leave registry
  // untouched; stay in current state.
  kOkNoTokenChange,
  // 2xx with agent_token in body. Persist the token, clear any
  // pairing secret. Transitions to TokenActive.
  kOkAgentTokenIssued,
  // 401 indicating the manager has no record of this machine. Safe
  // to clear our local AgentToken and bootstrap as if Unenrolled.
  kUnauthorizedServerHasNoRecord,
  // 401 indicating our token does not match the manager's record.
  // KEEP the token; require operator action.
  kUnauthorizedTokenInvalid,
  // 401 indicating the manager expected a token but none was sent
  // (or it expired). KEEP whatever we have; require operator action.
  kUnauthorizedTokenMissing,
  // 401 indicating this agent has never enrolled with the manager.
  // Treat as Unenrolled; do not touch token (there should not be
  // one to touch in this case anyway).
  kUnauthorizedNotEnrolled,
  // 401/403 after an administrator disconnected this machine on the
  // manager. Clear local credentials; do not auto-retry bootstrap.
  kAdministrativelyDisconnected,
  // 4xx/5xx for any other reason (transport, parsing, etc). Do not
  // mutate registry; treat as a transient failure for the caller's
  // retry policy to handle.
  kTransientFailure,
};

inline const char* ResponseClassText(ResponseClass c) {
  switch (c) {
    case ResponseClass::kOkNoTokenChange: return "ok_no_token_change";
    case ResponseClass::kOkAgentTokenIssued: return "ok_agent_token_issued";
    case ResponseClass::kUnauthorizedServerHasNoRecord:
      return "unauthorized_server_has_no_record";
    case ResponseClass::kUnauthorizedTokenInvalid:
      return "unauthorized_token_invalid";
    case ResponseClass::kUnauthorizedTokenMissing:
      return "unauthorized_token_missing";
    case ResponseClass::kUnauthorizedNotEnrolled:
      return "unauthorized_not_enrolled";
    case ResponseClass::kAdministrativelyDisconnected:
      return "administratively_disconnected";
    case ResponseClass::kTransientFailure: return "transient_failure";
  }
  return "unknown";
}

// Abstract registry access so the FSM is testable. Production wires
// to bsafe::service::registry via a thin shim; tests pass an
// in-memory FakeBackend.
struct Backend {
  virtual ~Backend() = default;
  virtual std::string GetAgentToken() = 0;
  virtual void SetAgentToken(const std::string& v) = 0;
  virtual void DeleteAgentToken() = 0;
  virtual std::string GetPairingSecret() = 0;
  virtual void SetPairingSecret(const std::string& v) = 0;
};

// Optional logger sink. The FSM emits a one-line message for every
// transition so operators can grep "auth_state:" for the timeline.
// nullptr means "log nothing"; useful in tests.
using LogFn = std::function<void(const std::string& msg)>;

// Optional metric increment sink. Called once per response apply
// with a name like "bsafe_agent_auth_state_<state>_total" so the
// metrics endpoint shows the cumulative state distribution. nullptr
// means "do not record."
using MetricFn = std::function<void(const std::string& name)>;

// Returns the canonical agent_token field name in manager response
// bodies. Exposed so tests + manual JSON producers can stay in sync.
inline constexpr std::string_view kAgentTokenField = "agent_token";

// Substring fragments used to classify 401 bodies. These come from
// the strings the manager emits in bsafe_manager/src/main.cpp around
// the "Agent token missing/invalid/no record/not enrolled" branches.
// A rename on the manager side will fail the corresponding unit test
// in bsafe_service_tests so the agent never silently drifts.
inline constexpr std::string_view kFragServerHasNoRecord = "server has no record";
inline constexpr std::string_view kFragTokenInvalid = "Agent token invalid";
inline constexpr std::string_view kFragTokenMissing = "Agent token missing";
inline constexpr std::string_view kFragNotEnrolled = "has not enrolled";
inline constexpr std::string_view kFragAdminDisconnected = "disconnected by administrator";

// Pure-function classifier. Production callers use this through
// AgentAuthState::Apply(); tests can call it directly.
inline ResponseClass ClassifyResponse(int http_status,
                                      const std::string& body,
                                      bool body_has_agent_token) {
  if (http_status >= 200 && http_status < 300) {
    return body_has_agent_token ? ResponseClass::kOkAgentTokenIssued
                                : ResponseClass::kOkNoTokenChange;
  }
  if (http_status == 401 || http_status == 403) {
    if (body.find(kFragAdminDisconnected) != std::string::npos)
      return ResponseClass::kAdministrativelyDisconnected;
    if (body.find(kFragServerHasNoRecord) != std::string::npos)
      return ResponseClass::kUnauthorizedServerHasNoRecord;
    if (body.find(kFragTokenInvalid) != std::string::npos)
      return ResponseClass::kUnauthorizedTokenInvalid;
    if (body.find(kFragTokenMissing) != std::string::npos)
      return ResponseClass::kUnauthorizedTokenMissing;
    if (body.find(kFragNotEnrolled) != std::string::npos)
      return ResponseClass::kUnauthorizedNotEnrolled;
    return ResponseClass::kTransientFailure;
  }
  return ResponseClass::kTransientFailure;
}

class AgentAuthState {
 public:
  AgentAuthState(Backend& backend, LogFn log = nullptr,
                 MetricFn metric = nullptr)
      : backend_(backend), log_(std::move(log)), metric_(std::move(metric)) {}

  // Computes the current state from registry contents. Cheap; safe
  // to call from a health-check producer.
  AuthState Current() const {
    const std::string pairing = backend_.GetPairingSecret();
    if (!pairing.empty()) return AuthState::kPairingPresented;
    const std::string token = backend_.GetAgentToken();
    if (!token.empty()) {
      // Sticky overlay: if the most recent Apply() classified the
      // token as rejected, expose that until a successful response
      // clears it. The flag is process-local; a restart returns the
      // FSM to TokenActive and the next response re-asserts the
      // rejected state if the situation persists.
      if (token_rejected_) return AuthState::kTokenRejectedNeedsOperator;
      return AuthState::kTokenActive;
    }
    return AuthState::kUnenrolled;
  }

  // Mutates registry based on the manager's response. Returns the
  // (possibly new) state. body_token is the value of the agent_token
  // field if the body contained one (empty string otherwise); the
  // caller has already parsed JSON so this module does not need to.
  AuthState Apply(int http_status, const std::string& body,
                  const std::string& body_token) {
    const bool has_token = !body_token.empty();
    const ResponseClass cls = ClassifyResponse(http_status, body, has_token);
    AuthState previous = Current();
    AuthState next = previous;
    switch (cls) {
      case ResponseClass::kOkNoTokenChange:
        // Successful response without token re-issue. If we were
        // previously rejected, a 200 implies the operator rotated
        // and the new key/pairing flow has succeeded elsewhere;
        // drop the sticky rejection so the health check recovers.
        token_rejected_ = false;
        next = Current();
        break;
      case ResponseClass::kOkAgentTokenIssued: {
        const std::string cur = backend_.GetAgentToken();
        // Audit H8: agent_token is a long-lived bearer secret. The
        // previous comparator used operator!= which std::string
        // implements as a non-constant-time memcmp; a co-located
        // attacker with timing access to the agent process could
        // probe `cur` byte-by-byte through repeated "force the
        // agent to re-evaluate this branch" pokes. bsafe::ct::eq
        // walks every byte regardless of where they first differ.
        if (!bsafe::ct::eq(cur, body_token)) {
          backend_.SetAgentToken(body_token);
          Log("auth_state: stored agent token from manager response");
        }
        // Pairing secret is single-use; the manager has now
        // accepted it (proof: it returned a token). Clear it so a
        // stolen disk image cannot replay the same enrollment.
        if (!backend_.GetPairingSecret().empty()) {
          backend_.SetPairingSecret("");
          Log("auth_state: cleared one-shot pairing secret after successful enrollment");
        }
        token_rejected_ = false;
        next = AuthState::kTokenActive;
        break;
      }
      case ResponseClass::kUnauthorizedServerHasNoRecord:
        // Manager lost record (state file rebuild). Safe to clear
        // our token; the next request will go out as Unenrolled
        // and the operator's recovery path is "place a pairing
        // secret on this machine."
        if (!backend_.GetAgentToken().empty()) {
          backend_.DeleteAgentToken();
          Log("auth_state: cleared AgentToken (manager reports no record for this machine)");
        }
        token_rejected_ = false;
        next = Current();
        break;
      case ResponseClass::kUnauthorizedTokenInvalid:
      case ResponseClass::kUnauthorizedTokenMissing:
        // KEEP the token; operator must act. Sticky rejection so
        // the health check exposes the situation until either a
        // 2xx clears it or the operator rotates.
        token_rejected_ = true;
        Log("auth_state: manager rejected our credentials (operator action required)");
        next = Current();
        break;
      case ResponseClass::kUnauthorizedNotEnrolled:
        // The manager has no record AT ALL; we should not be
        // sending a token here. Defensive: if one exists, clear it.
        if (!backend_.GetAgentToken().empty()) {
          backend_.DeleteAgentToken();
          Log("auth_state: cleared AgentToken (manager reports we have never enrolled)");
        }
        token_rejected_ = false;
        next = Current();
        break;
      case ResponseClass::kAdministrativelyDisconnected:
        if (!backend_.GetAgentToken().empty()) {
          backend_.DeleteAgentToken();
          Log("auth_state: cleared AgentToken (manager disconnected this agent)");
        }
        if (!backend_.GetPairingSecret().empty()) {
          backend_.SetPairingSecret("");
          Log("auth_state: cleared pairing secret after manager disconnect");
        }
        token_rejected_ = false;
        next = Current();
        break;
      case ResponseClass::kTransientFailure:
        // Do not mutate; caller's retry policy handles this.
        next = previous;
        break;
    }
    if (metric_) {
      const std::string name = std::string("bsafe_agent_auth_") +
                               ResponseClassText(cls) + "_total";
      metric_(name);
    }
    if (next != previous) {
      Log(std::string("auth_state: transition ") + StateText(previous) +
          " -> " + StateText(next));
    }
    return next;
  }

 private:
  void Log(const std::string& msg) {
    if (log_) log_(msg);
  }

  Backend& backend_;
  LogFn log_;
  MetricFn metric_;
  bool token_rejected_ = false;
};

}  // namespace bsafe::service::auth
