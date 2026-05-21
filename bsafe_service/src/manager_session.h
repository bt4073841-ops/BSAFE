// Copyright (C) BSAFE Software
//
// ManagerSession: free-function helpers for the per-call "what are the
// current Manager credentials and headers?" decisions.
//
// Why functions, not a class? The credentials live in HKLM and can be
// rotated by the operator from the Manager UI at any time (a new pairing
// secret rotates the agent token on next heartbeat). Caching them in an
// instance is wrong; every outbound call must re-read so a rotation takes
// effect immediately. Free functions make that policy unambiguous.

#pragma once

#include <string>

namespace bsafe::service::manager {

// Manager URL from HKLM\SOFTWARE\bsafe\Config\ManagerServerUrl. Empty
// string if the machine is not enrolled with a Manager.
std::string GetServerUrl();

// Manager API key from HKLM\SOFTWARE\bsafe\Config\ManagerApiKey. Empty
// string if not enrolled.
std::string GetApiKey();

// Operator-set "do not verify TLS cert" flag from
// HKLM\SOFTWARE\bsafe\Config\ManagerSkipCertVerify (non-zero = skip).
// Defaults to false (do verify) when the value is absent or zero.
bool ShouldSkipCertVerify();

// Normalize http:// to https:// (the Manager is HTTPS-only; the skip cert
// verify flag remains the operator's escape hatch for self-signed CAs).
// Idempotent for https:// inputs and for anything that isn't an http URL.
std::string EnsureHttps(std::string url);

// Build the standard outbound header bundle:
//   x-api-key:        <api_key>
//   x-machine:        <machine_id>            (omitted if empty)
//   x-pairing-secret: <secret>                (when registry holds one,
//                                              preferred so a fresh
//                                              re-enrollment takes effect
//                                              immediately)
//   x-agent-token:    <token>                 (otherwise, when present)
//   x-protocol-version: <protocol_version>
//
// Reads AgentToken and PairingSecret fresh from registry on every call so
// the operator's "rotate the agent" gesture from the Manager UI is
// observed on the very next outbound request without requiring a service
// restart.
std::string BuildHeaderBundle(const std::string& api_key,
                              const std::string& machine_id,
                              int protocol_version);

}  // namespace bsafe::service::manager
