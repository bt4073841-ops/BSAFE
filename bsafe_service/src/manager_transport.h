// Copyright (C) BSAFE Software
//
// ManagerTransport: convenience facade that ties ManagerHttpClient,
// ManagerSession (header bundle) and the AgentToken recovery policy
// together so service_main.cpp's agent_comm_loop reads like an
// orchestration script rather than a state machine.
//
// Why a facade and not a full transport class that owns the loop?
//
// The agent_comm_loop is the natural composition site: it choreographs
// WebSocket-first connection (ManagerWsClient), HTTP polling fallback
// (ManagerHttpClient), backoff, license refresh, and remote command
// dispatch. Pulling that orchestration into a class would mostly move
// shared globals (g_stopping, the registry-backed settings) behind an
// arbitrarily-shaped public API without making the code testable, since
// the remote command dispatch leans on a wide call surface from
// service_main itself.
//
// Instead, ManagerTransport packages the smallest behaviours that *can*
// be unit-tested in isolation (HTTP heartbeat with token recovery, GET
// of /api/commands/pending into a vector of command items) and leaves
// the orchestration in service_main. The factory build_for_current_run
// reads the latest Manager URL / API key / cert policy from the registry
// so callers don't have to re-derive that every iteration.

#pragma once

#include "manager_http_client.h"

#include <string>

namespace bsafe::service {

struct HeartbeatResult {
  bool ok = false;
  std::string response_body;        // raw JSON returned by manager
  std::string err;                  // populated on failure
  unsigned int http_status = 0;     // 0 on transport failure
};

struct PollResult {
  bool ok = false;
  std::string response_body;        // raw JSON array of pending commands
  std::string err;
  unsigned int http_status = 0;
};

class ManagerTransport {
 public:
  struct Config {
    std::string server_url;     // already normalized via EnsureHttps
    std::string api_key;
    std::string machine_id;     // used in BuildHeaderBundle and poll URL
    int protocol_version = 0;   // used in BuildHeaderBundle
    bool skip_cert_verify = false;
  };

  // Build a transport configured from the current registry values. The
  // returned transport may not be `Enrolled()` if the agent has not been
  // joined to a manager yet, in which case the caller should sleep and
  // retry. Callers must supply `machine_id` and `protocol_version`
  // because those come from service_main-specific helpers
  // (get_machine_id() reads the cached IPC machine identity, and the
  // protocol version is a compile-time constant in service_main).
  static ManagerTransport BuildForCurrentRun(std::string machine_id,
                                             int protocol_version);

  explicit ManagerTransport(Config cfg);

  const Config& config() const { return cfg_; }
  bool Enrolled() const { return !cfg_.server_url.empty() && !cfg_.api_key.empty(); }

  // POST /api/heartbeat with the supplied JSON body and the standard
  // agent header bundle (X-Api-Key + X-Machine + AgentToken if present).
  //
  // Returns the raw response body and HTTP status so the caller can
  // apply policy (e.g. extract new agent_token, decide whether to clear
  // a stale AgentToken on "server has no record"). The transport
  // deliberately does NOT auto-clear state: token wipes are
  // security-sensitive and must stay visible at the call site.
  HeartbeatResult Heartbeat(const std::string& heartbeat_json) const;

  // GET /api/commands/pending?machine=<id>. Returns the raw JSON array
  // text; the caller is responsible for parsing it with the existing
  // service_main JSON helpers.
  PollResult PollPending() const;

 private:
  Config cfg_;
  ManagerHttpClient http_;
};

// Helper that returns true if the failure string looks like the Manager
// reported "server has no record of this machine". Exposed so both the
// WS and HTTP paths in agent_comm_loop can reach the same decision in
// one place.
bool IsServerNoRecordReply(unsigned int status, const std::string& body_or_err);

}  // namespace bsafe::service
