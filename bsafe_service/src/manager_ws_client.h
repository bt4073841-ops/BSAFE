// Copyright (C) BSAFE Software
//
// ManagerWsClient: WinHTTP plumbing for opening the Agent <-> Manager
// WebSocket. Owns the session/connection/request/handle lifecycle for the
// upgrade; the caller drives the receive loop and applies the policy
// reactions to upgrade failures (e.g. when to clear a stale AgentToken,
// when to surface a UI badge, when to back off).
//
// Design rationale.
// -----------------
// ws_agent_loop is a 300+ line state machine that
//   1) opens a WinHTTP session + connection + request,
//   2) builds the auth header bundle (X-Api-Key + X-Machine + either
//      X-Agent-Token or X-Pairing-Secret + X-Protocol-Version),
//   3) drives the upgrade and handles the non-101 response (including the
//      "Manager has no record of this machine" recovery path),
//   4) runs a heartbeat thread,
//   5) runs the receive loop dispatching command/query/hello/ping frames,
//   6) closes everything.
//
// Steps 1-3 are mechanical WinHTTP plumbing that can be reviewed and
// tested in isolation, but step 3's decision tree (clear AgentToken? push
// a UI badge? back off?) is tightly coupled to registry layout and to the
// auth FSM that Task 5 will overhaul. Splitting that policy out *now*
// would force an awkward callback surface that Task 5 will then have to
// redesign. So this module extracts only the mechanical steps and returns
// a struct that the existing policy code can react to without changes.
//
// Failure semantics. On any failure all three handles are closed before
// the function returns; the returned WsUpgradeResult holds the HTTP
// status code (when known) and the response body (drained up to 64 KiB
// from a non-101 response), plus a free-form error string with the
// originating Win32 error. `connection` and `session` are also set to
// null. On success, `ws_handle`, `connection`, and `session` are all
// non-null and the caller takes ownership of the close sequence.

#pragma once

#include <windows.h>
#include <winhttp.h>

#include <string>

namespace bsafe::service {

// Inputs for OpenManagerWebSocket. All values are caller-supplied so this
// module never reaches into the registry. The caller is expected to
// gather them once per attempt (registry reads are cheap but explicit
// arguments make the auth-state-at-attempt-time easier to reason about
// in audit logs).
struct WsUpgradeRequest {
  std::string server_url;       // e.g. "https://manager.example.com:9443"
  std::string api_key;          // X-Api-Key header
  std::string machine_id;       // X-Machine header
  std::string agent_token;      // X-Agent-Token header (skipped if empty
                                // OR if pairing_secret is non-empty)
  std::string pairing_secret;   // X-Pairing-Secret header; takes priority
                                // over agent_token (operator re-enrollment)
  int protocol_version = 0;     // X-Protocol-Version header
  bool skip_cert_verify = false;
  std::wstring user_agent = L"BSAFEAgent/1.0";
};

// Result of an upgrade attempt. On success: ws_handle, connection, and
// session are all non-null and `err` is empty. On failure: every handle
// is null, `err` describes the originating error, and `status_code` may
// hold the HTTP code (0 if the upgrade never reached an HTTP response).
struct WsUpgradeResult {
  HINTERNET ws_handle = nullptr;
  HINTERNET connection = nullptr;
  HINTERNET session = nullptr;
  unsigned int status_code = 0;
  std::string response_body;   // drained on non-101 responses (cap 64 KiB)
  std::string err;             // free-form, suitable for audit log
};

// Open the WebSocket. Connects to `<server_url>/ws/agent` and performs
// the HTTP/1.1 upgrade.
//
// Receive timeout is preset on the returned handle so the caller's
// WinHttpWebSocketReceive doesn't block forever on a silent network drop.
WsUpgradeResult OpenManagerWebSocket(const WsUpgradeRequest& req);

// Send a UTF-8 text frame. The legacy ws_agent_loop calls this from both
// the main thread and the heartbeat thread; the caller's mutex protects
// concurrent sends since WinHTTP allows concurrent send+recv but not
// concurrent send+send.
bool WsSendText(HINTERNET ws_handle, const std::string& msg);

// Issue a clean close frame and close the WS handle. Caller still has to
// close `connection` and `session` afterwards. Provided so the close
// sequence isn't open-coded in service_main any more.
void CloseManagerWebSocket(HINTERNET ws_handle);

}  // namespace bsafe::service
