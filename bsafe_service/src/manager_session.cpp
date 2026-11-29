// Copyright (C) BSAFE Software
//
// See manager_session.h for design notes.

#include "manager_session.h"

#include <windows.h>

#include "../../bsafe_service_common/registry_secret.h"
#include "registry_settings.h"

namespace bsafe::service::manager {

namespace {

constexpr const wchar_t* kConfigKey = L"SOFTWARE\\bsafe\\Config";

}  // namespace

std::string GetServerUrl() {
  return registry::GetString(HKEY_LOCAL_MACHINE, kConfigKey, L"ManagerServerUrl", "");
}

std::string GetApiKey() {
  return registry::GetString(HKEY_LOCAL_MACHINE, kConfigKey, L"ManagerApiKey", "");
}

bool ShouldSkipCertVerify() {
  return registry::GetDword(HKEY_LOCAL_MACHINE, kConfigKey, L"ManagerSkipCertVerify", 0) != 0;
}

std::string EnsureHttps(std::string url) {
  if (url.size() >= 7 &&
      (url[0] == 'h' || url[0] == 'H') &&
      (url[1] == 't' || url[1] == 'T') &&
      (url[2] == 't' || url[2] == 'T') &&
      (url[3] == 'p' || url[3] == 'P') &&
      url[4] == ':' && url[5] == '/' && url[6] == '/') {
    if (url.size() == 7 || (url[7] != 's' && url[7] != 'S')) {
      return "https://" + url.substr(7);
    }
  }
  return url;
}

std::string BuildHeaderBundle(const std::string& api_key,
                              const std::string& machine_id,
                              int protocol_version) {
  std::string h = "x-api-key: " + api_key + "\r\n";
  if (!machine_id.empty()) h += "x-machine: " + machine_id + "\r\n";

  // Audit follow-up: pull DPAPI-wrapped variants so this header
  // bundle does not depend on plaintext registry values. The first
  // call after an upgrade transparently rewrites the legacy
  // plaintext as encrypted; thereafter only the protected variant
  // is read.
  const std::string token =
      secret::ReadProtectedString(HKEY_LOCAL_MACHINE, kConfigKey, L"AgentToken", "");
  const std::string pairing =
      secret::ReadProtectedString(HKEY_LOCAL_MACHINE, kConfigKey, L"PairingSecret", "");
  // RECOVERY UX: a freshly-placed pairing secret in registry is the
  // operator's "re-enroll this machine" gesture from the Manager admin UI.
  // Prefer it over any stale AgentToken so the gesture takes effect on the
  // very next outbound request without requiring a separate manual deletion
  // of AgentToken first. The Manager treats X-Pairing-Secret as a one-shot
  // enrollment credential and replies with a fresh agent_token which the
  // heartbeat-response handler then persists.
  if (!pairing.empty()) {
    h += "x-pairing-secret: " + pairing + "\r\n";
  } else if (!token.empty()) {
    h += "x-agent-token: " + token + "\r\n";
  }
  h += "x-protocol-version: " + std::to_string(protocol_version) + "\r\n";
  return h;
}

}  // namespace bsafe::service::manager
