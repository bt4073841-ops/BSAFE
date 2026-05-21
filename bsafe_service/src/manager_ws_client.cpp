// Copyright (C) BSAFE Software
//
// See manager_ws_client.h for design notes.

#include "manager_ws_client.h"

#include "manager_http_client.h"

#include <iterator>

#ifndef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
#define WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3 0x00002000
#endif

namespace bsafe::service {

namespace {

std::wstring widen_utf8_local(const std::string& s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                              nullptr, 0);
  if (n <= 0) return {};
  std::wstring w(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                      w.data(), n);
  return w;
}

std::string narrow_utf16_local(const std::wstring& w) {
  if (w.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                              nullptr, 0, nullptr, nullptr);
  if (n <= 0) return {};
  std::string s(static_cast<size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                      s.data(), n, nullptr, nullptr);
  return s;
}

}  // namespace

WsUpgradeResult OpenManagerWebSocket(const WsUpgradeRequest& req) {
  WsUpgradeResult out;

  URL_COMPONENTSW uc{};
  wchar_t host[256] = {};
  wchar_t path[1024] = {};
  uc.dwStructSize = sizeof(uc);
  uc.lpszHostName = host;
  uc.dwHostNameLength = static_cast<DWORD>(std::size(host));
  uc.lpszUrlPath = path;
  uc.dwUrlPathLength = static_cast<DWORD>(std::size(path));

  const std::string fullUrl = req.server_url + "/ws/agent";
  std::wstring wurl = widen_utf8_local(fullUrl);
  if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) {
    out.err = "WinHttpCrackUrl failed for " + fullUrl +
              " err=" + std::to_string(GetLastError());
    return out;
  }
  const bool https = (uc.nScheme == INTERNET_SCHEME_HTTPS);

  out.session = WinHttpOpen(req.user_agent.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                            WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!out.session) {
    out.err = "WinHttpOpen failed err=" + std::to_string(GetLastError());
    return out;
  }
  if (https) {
    DWORD secProtos = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
    WinHttpSetOption(out.session, WINHTTP_OPTION_SECURE_PROTOCOLS,
                     &secProtos, sizeof(secProtos));
  }

  out.connection = WinHttpConnect(out.session, host, uc.nPort, 0);
  if (!out.connection) {
    out.err = "WinHttpConnect failed host=" + narrow_utf16_local(std::wstring(host)) +
              " port=" + std::to_string(uc.nPort) +
              " err=" + std::to_string(GetLastError());
    WinHttpCloseHandle(out.session);
    out.session = nullptr;
    return out;
  }

  HINTERNET hRequest = WinHttpOpenRequest(out.connection, L"GET", path, nullptr,
                                          WINHTTP_NO_REFERER,
                                          WINHTTP_DEFAULT_ACCEPT_TYPES,
                                          https ? WINHTTP_FLAG_SECURE : 0);
  if (!hRequest) {
    out.err = "WinHttpOpenRequest failed err=" + std::to_string(GetLastError());
    WinHttpCloseHandle(out.connection);
    WinHttpCloseHandle(out.session);
    out.connection = nullptr;
    out.session = nullptr;
    return out;
  }
  if (https && req.skip_cert_verify) WinhttpApplyCertBypass(hRequest);

  if (!WinHttpSetOption(hRequest, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0)) {
    out.err = "WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET failed err=" +
              std::to_string(GetLastError());
    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(out.connection);
    WinHttpCloseHandle(out.session);
    out.connection = nullptr;
    out.session = nullptr;
    return out;
  }

  // Build the auth header bundle. Order matters here only for human
  // readability in network captures; the manager parses by name.
  std::wstring hdr = L"X-Api-Key: " + widen_utf8_local(req.api_key) +
                     L"\r\nX-Machine: " + widen_utf8_local(req.machine_id);
  // RECOVERY UX: a present pairing secret signals operator intent to
  // re-enroll; prefer it over any stale AgentToken. (The Manager mints a
  // new token and we save it from the WS hello response.)
  if (!req.pairing_secret.empty()) {
    hdr += L"\r\nX-Pairing-Secret: " + widen_utf8_local(req.pairing_secret);
  } else if (!req.agent_token.empty()) {
    hdr += L"\r\nX-Agent-Token: " + widen_utf8_local(req.agent_token);
  }
  // SECURITY (D5): include protocol_version on the WS upgrade so the
  // manager can refuse stale agents before any frames are exchanged.
  if (req.protocol_version > 0) {
    hdr += L"\r\nX-Protocol-Version: " + widen_utf8_local(std::to_string(req.protocol_version));
  }
  hdr += L"\r\n";

  BOOL ok = WinHttpSendRequest(hRequest, hdr.c_str(), static_cast<DWORD>(-1L),
                               WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
  if (!ok) {
    out.err = "WinHttpSendRequest failed err=" + std::to_string(GetLastError());
    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(out.connection);
    WinHttpCloseHandle(out.session);
    out.connection = nullptr;
    out.session = nullptr;
    return out;
  }
  ok = WinHttpReceiveResponse(hRequest, nullptr);
  if (!ok) {
    out.err = "WinHttpReceiveResponse failed err=" + std::to_string(GetLastError());
    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(out.connection);
    WinHttpCloseHandle(out.session);
    out.connection = nullptr;
    out.session = nullptr;
    return out;
  }

  DWORD statusCode = 0;
  DWORD sz = sizeof(statusCode);
  WinHttpQueryHeaders(hRequest,
                      WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                      WINHTTP_HEADER_NAME_BY_INDEX,
                      &statusCode, &sz, WINHTTP_NO_HEADER_INDEX);
  out.status_code = statusCode;

  if (statusCode != 101) {
    // Drain the manager's actual reason text (capped at 64 KiB) so the
    // operator-visible badge can show "agent token rejected" instead of
    // a bare "HTTP 401".
    std::string& respBody = out.response_body;
    for (;;) {
      DWORD avail = 0;
      if (!WinHttpQueryDataAvailable(hRequest, &avail) || avail == 0) break;
      if (respBody.size() + avail > 64 * 1024) break;
      std::string chunk(avail, '\0');
      DWORD rd = 0;
      if (!WinHttpReadData(hRequest, chunk.data(), avail, &rd) || rd == 0) break;
      respBody.append(chunk.data(), chunk.data() + rd);
    }
    out.err = FormatHttpError(static_cast<unsigned>(statusCode), respBody);
    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(out.connection);
    WinHttpCloseHandle(out.session);
    out.connection = nullptr;
    out.session = nullptr;
    return out;
  }

  out.ws_handle = WinHttpWebSocketCompleteUpgrade(hRequest, 0);
  WinHttpCloseHandle(hRequest);
  if (!out.ws_handle) {
    out.err = "WinHttpWebSocketCompleteUpgrade failed err=" +
              std::to_string(GetLastError());
    WinHttpCloseHandle(out.connection);
    WinHttpCloseHandle(out.session);
    out.connection = nullptr;
    out.session = nullptr;
    return out;
  }

  // WINHTTP_OPTION_RECEIVE_TIMEOUT is unreliable for WebSocket operations
  // in practice (some Windows builds ignore it on the recv path), so
  // callers must implement an out-of-band heartbeat thread to detect
  // silent network drops. We still set it to be defensive.
  DWORD recvTimeout = 10000;
  WinHttpSetOption(out.ws_handle, WINHTTP_OPTION_RECEIVE_TIMEOUT,
                   &recvTimeout, sizeof(recvTimeout));
  return out;
}

bool WsSendText(HINTERNET ws_handle, const std::string& msg) {
  DWORD err = WinHttpWebSocketSend(ws_handle,
                                   WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
                                   const_cast<PVOID>(static_cast<LPCVOID>(msg.data())),
                                   static_cast<DWORD>(msg.size()));
  return err == ERROR_SUCCESS;
}

void CloseManagerWebSocket(HINTERNET ws_handle) {
  if (!ws_handle) return;
  WinHttpWebSocketClose(ws_handle, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS,
                        nullptr, 0);
  WinHttpCloseHandle(ws_handle);
}

}  // namespace bsafe::service
