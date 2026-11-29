// Copyright (C) BSAFE Software
//
// See manager_transport.h for design notes.

#include "manager_transport.h"

#include "manager_session.h"

namespace bsafe::service {

namespace {

ManagerHttpClient::Config make_http_cfg(bool skip_cert_verify) {
  ManagerHttpClient::Config cfg;
  cfg.skip_cert_verify = skip_cert_verify;
  return cfg;
}

}  // namespace

ManagerTransport ManagerTransport::BuildForCurrentRun(std::string machine_id,
                                                      int protocol_version) {
  Config cfg;
  cfg.server_url = manager::EnsureHttps(manager::GetServerUrl());
  cfg.api_key = manager::GetApiKey();
  cfg.machine_id = std::move(machine_id);
  cfg.protocol_version = protocol_version;
  cfg.skip_cert_verify = manager::ShouldSkipCertVerify();
  return ManagerTransport(std::move(cfg));
}

ManagerTransport::ManagerTransport(Config cfg)
    : cfg_(std::move(cfg)), http_(make_http_cfg(cfg_.skip_cert_verify)) {}

HeartbeatResult ManagerTransport::Heartbeat(const std::string& heartbeat_json) const {
  HeartbeatResult out;
  if (!Enrolled()) {
    out.err = "agent not enrolled";
    return out;
  }
  const std::string hdr = manager::BuildHeaderBundle(cfg_.api_key, cfg_.machine_id, cfg_.protocol_version);
  auto r = http_.PostJson(cfg_.server_url + "/api/heartbeat", heartbeat_json, hdr);
  out.http_status = r.status;
  out.response_body = std::move(r.body);
  out.err = std::move(r.err);
  out.ok = out.err.empty();
  return out;
}

PollResult ManagerTransport::PollPending() const {
  PollResult out;
  if (!Enrolled()) {
    out.err = "agent not enrolled";
    return out;
  }
  const std::string hdr = manager::BuildHeaderBundle(cfg_.api_key, cfg_.machine_id, cfg_.protocol_version);
  auto r = http_.GetJson(cfg_.server_url + "/api/commands/pending?machine=" + cfg_.machine_id, hdr);
  out.http_status = r.status;
  out.response_body = std::move(r.body);
  out.err = std::move(r.err);
  out.ok = out.err.empty();
  return out;
}

}  // namespace bsafe::service
