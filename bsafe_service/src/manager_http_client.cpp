// Copyright (C) BSAFE Software
//
// See manager_http_client.h for design notes.

#include "manager_http_client.h"

#include <fstream>
#include <system_error>
#include <vector>

#ifndef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
#define WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3 0x00002000
#endif

namespace bsafe::service {

namespace {

// Local UTF-8 -> UTF-16 helper. Same shape as registry_settings.cpp's
// version; a future shared string_utils module is the right home for both.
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

// Crack `url` into host/path/scheme. Returns true on success; on failure
// sets `*err` and returns false.
bool CrackUrl(const std::string& url,
              std::wstring& out_host,
              std::wstring& out_path,
              INTERNET_SCHEME& out_scheme,
              INTERNET_PORT& out_port,
              std::string* err) {
  URL_COMPONENTSW uc{};
  wchar_t hostBuf[256] = {};
  wchar_t pathBuf[1024] = {};
  uc.dwStructSize = sizeof(uc);
  uc.lpszHostName = hostBuf;
  uc.dwHostNameLength = static_cast<DWORD>(std::size(hostBuf));
  uc.lpszUrlPath = pathBuf;
  uc.dwUrlPathLength = static_cast<DWORD>(std::size(pathBuf));
  std::wstring wurl = widen_utf8_local(url);
  if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) {
    if (err) *err = "WinHttpCrackUrl failed";
    return false;
  }
  out_host.assign(hostBuf);
  out_path.assign(pathBuf);
  out_scheme = uc.nScheme;
  out_port = uc.nPort;
  return true;
}

// Open the WinHTTP session+connect+request triple. On any failure, frees
// what was opened and returns three nullptrs.
struct WinhttpHandles {
  HINTERNET session = nullptr;
  HINTERNET connection = nullptr;
  HINTERNET request = nullptr;
};

void CloseHandles(WinhttpHandles& h) {
  if (h.request) WinHttpCloseHandle(h.request);
  if (h.connection) WinHttpCloseHandle(h.connection);
  if (h.session) WinHttpCloseHandle(h.session);
  h = {};
}

WinhttpHandles OpenForUrl(const std::wstring& user_agent,
                          const std::wstring& host,
                          INTERNET_PORT port,
                          const std::wstring& path,
                          bool https,
                          const wchar_t* verb,
                          std::string* err) {
  WinhttpHandles h;
  h.session = WinHttpOpen(user_agent.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                          WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!h.session) {
    if (err) *err = "WinHttpOpen failed";
    return {};
  }
  if (https) {
    DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
    WinHttpSetOption(h.session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols));
  }
  h.connection = WinHttpConnect(h.session, host.c_str(), port, 0);
  if (!h.connection) {
    if (err) *err = "WinHttpConnect failed";
    CloseHandles(h);
    return {};
  }
  h.request = WinHttpOpenRequest(h.connection, verb, path.c_str(), nullptr,
                                 WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                 https ? WINHTTP_FLAG_SECURE : 0);
  if (!h.request) {
    if (err) *err = "WinHttpOpenRequest failed";
    CloseHandles(h);
    return {};
  }
  return h;
}

// Read up to `max_bytes` of response body. Returns the bytes read; on
// transport failure populates `*err`.
std::string ReadResponseBody(HINTERNET req, std::size_t max_bytes, std::string* err) {
  std::string body;
  for (;;) {
    DWORD avail = 0;
    if (!WinHttpQueryDataAvailable(req, &avail)) {
      if (err) *err = "WinHttpQueryDataAvailable failed (err=" +
                      std::to_string(GetLastError()) + ")";
      break;
    }
    if (avail == 0) break;  // clean EOF
    if (body.size() >= max_bytes) {
      // Drop the rest silently; the caller cares about either the status
      // code (already known) or the body up to the cap.
      DWORD discard = avail;
      std::vector<char> trash(discard);
      DWORD rd = 0;
      WinHttpReadData(req, trash.data(), discard, &rd);
      continue;
    }
    DWORD chunkSize = avail;
    if (body.size() + chunkSize > max_bytes) {
      chunkSize = static_cast<DWORD>(max_bytes - body.size());
    }
    std::string chunk(chunkSize, '\0');
    DWORD rd = 0;
    if (!WinHttpReadData(req, chunk.data(), chunkSize, &rd) || rd == 0) {
      if (err && rd == 0 && GetLastError() != ERROR_SUCCESS) {
        *err = "WinHttpReadData failed (err=" + std::to_string(GetLastError()) + ")";
      }
      break;
    }
    body.append(chunk.data(), chunk.data() + rd);
  }
  return body;
}

}  // namespace

void WinhttpApplyCertBypass(HINTERNET hReq) {
  DWORD flags = SECURITY_FLAG_IGNORE_UNKNOWN_CA |
                SECURITY_FLAG_IGNORE_CERT_DATE_INVALID |
                SECURITY_FLAG_IGNORE_CERT_CN_INVALID |
                SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE;
  WinHttpSetOption(hReq, WINHTTP_OPTION_SECURITY_FLAGS, &flags, sizeof(flags));
}

std::string ExtractJsonErrorReason(const std::string& body) {
  if (body.empty()) return {};
  auto find_quoted = [&](const std::string& key) -> std::string {
    const std::string needle = "\"" + key + "\"";
    size_t p = body.find(needle);
    if (p == std::string::npos) return {};
    p = body.find(':', p + needle.size());
    if (p == std::string::npos) return {};
    p++;
    while (p < body.size() && (body[p] == ' ' || body[p] == '\t')) p++;
    if (p >= body.size() || body[p] != '"') return {};
    p++;
    std::string out;
    while (p < body.size() && body[p] != '"') {
      if (body[p] == '\\' && p + 1 < body.size()) {
        char n = body[p + 1];
        switch (n) {
          case 'n': out += '\n'; break;
          case 'r': out += '\r'; break;
          case 't': out += '\t'; break;
          case '"': out += '"'; break;
          case '\\': out += '\\'; break;
          case '/': out += '/'; break;
          default: out += n; break;
        }
        p += 2;
      } else {
        out += body[p++];
      }
    }
    return out;
  };
  std::string detail = find_quoted("detail");
  if (!detail.empty()) return detail;
  std::string message = find_quoted("message");
  if (!message.empty()) return message;
  return find_quoted("error");
}

std::string FormatHttpError(unsigned int status, const std::string& body) {
  std::string reason = ExtractJsonErrorReason(body);
  std::string out = "HTTP " + std::to_string(status);
  if (!reason.empty()) {
    std::string r;
    r.reserve(reason.size());
    bool sawWs = false;
    for (char c : reason) {
      if (c == '\r' || c == '\n' || c == '\t') c = ' ';
      if (c == ' ') {
        if (!sawWs && !r.empty()) r += ' ';
        sawWs = true;
      } else {
        r += c;
        sawWs = false;
      }
    }
    while (!r.empty() && r.back() == ' ') r.pop_back();
    if (r.size() > 240) r = r.substr(0, 237) + "...";
    if (!r.empty()) out += ": " + r;
  }
  return out;
}

HttpResponse ManagerHttpClient::PostJson(const std::string& url,
                                         const std::string& body,
                                         const std::string& extra_headers) const {
  HttpResponse out;
  std::wstring host, path;
  INTERNET_SCHEME scheme = INTERNET_SCHEME_HTTPS;
  INTERNET_PORT port = 0;
  if (!CrackUrl(url, host, path, scheme, port, &out.err)) return out;

  const bool https = (scheme == INTERNET_SCHEME_HTTPS);
  WinhttpHandles h = OpenForUrl(cfg_.user_agent, host, port, path, https, L"POST", &out.err);
  if (!h.session) return out;

  if (https && cfg_.skip_cert_verify) WinhttpApplyCertBypass(h.request);

  std::wstring hdr = L"Content-Type: application/json\r\n";
  if (!extra_headers.empty()) {
    hdr += widen_utf8_local(extra_headers);
    if (hdr.size() < 2 || hdr.substr(hdr.size() - 2) != L"\r\n") hdr += L"\r\n";
  }
  BOOL ok = WinHttpSendRequest(h.request, hdr.c_str(), static_cast<DWORD>(-1L),
                               const_cast<LPVOID>(static_cast<LPCVOID>(body.data())),
                               static_cast<DWORD>(body.size()),
                               static_cast<DWORD>(body.size()), 0);
  ok = ok && WinHttpReceiveResponse(h.request, nullptr);
  if (!ok) {
    out.err = "HTTP request failed";
    CloseHandles(h);
    return out;
  }
  DWORD status = 0, slen = sizeof(status);
  WinHttpQueryHeaders(h.request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                      WINHTTP_HEADER_NAME_BY_INDEX, &status, &slen, WINHTTP_NO_HEADER_INDEX);
  out.status = status;
  out.body = ReadResponseBody(h.request, cfg_.max_response_bytes, nullptr);
  CloseHandles(h);

  if (status < 200 || status >= 300) {
    out.err = FormatHttpError(static_cast<unsigned>(status), out.body);
  }
  return out;
}

HttpResponse ManagerHttpClient::GetJson(const std::string& url,
                                        const std::string& extra_headers) const {
  HttpResponse out;
  std::wstring host, path;
  INTERNET_SCHEME scheme = INTERNET_SCHEME_HTTPS;
  INTERNET_PORT port = 0;
  if (!CrackUrl(url, host, path, scheme, port, &out.err)) return out;

  const bool https = (scheme == INTERNET_SCHEME_HTTPS);
  WinhttpHandles h = OpenForUrl(cfg_.user_agent, host, port, path, https, L"GET", &out.err);
  if (!h.session) return out;

  if (https && cfg_.skip_cert_verify) WinhttpApplyCertBypass(h.request);

  std::wstring hdr;
  if (!extra_headers.empty()) {
    hdr = widen_utf8_local(extra_headers);
    if (hdr.size() < 2 || hdr.substr(hdr.size() - 2) != L"\r\n") hdr += L"\r\n";
  }
  BOOL ok = WinHttpSendRequest(h.request,
                               hdr.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : hdr.c_str(),
                               hdr.empty() ? 0 : static_cast<DWORD>(-1L),
                               WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
  ok = ok && WinHttpReceiveResponse(h.request, nullptr);
  if (!ok) {
    out.err = "HTTP request failed";
    CloseHandles(h);
    return out;
  }
  DWORD status = 0, slen = sizeof(status);
  WinHttpQueryHeaders(h.request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                      WINHTTP_HEADER_NAME_BY_INDEX, &status, &slen, WINHTTP_NO_HEADER_INDEX);
  out.status = status;
  out.body = ReadResponseBody(h.request, cfg_.max_response_bytes, nullptr);
  CloseHandles(h);

  if (status < 200 || status >= 300) {
    out.err = FormatHttpError(static_cast<unsigned>(status), out.body);
  }
  return out;
}

bool ManagerHttpClient::DownloadToFile(const std::string& url,
                                       const std::filesystem::path& out_file,
                                       std::string& err,
                                       const std::string& extra_headers) const {
  namespace fs = std::filesystem;
  std::error_code ec;
  fs::create_directories(out_file.parent_path(), ec);

  std::wstring host, path;
  INTERNET_SCHEME scheme = INTERNET_SCHEME_HTTPS;
  INTERNET_PORT port = 0;
  if (!CrackUrl(url, host, path, scheme, port, &err)) return false;

  const bool https = (scheme == INTERNET_SCHEME_HTTPS);
  WinhttpHandles h = OpenForUrl(cfg_.user_agent, host, port, path, https, L"GET", &err);
  if (!h.session) return false;

  if (https && cfg_.skip_cert_verify) WinhttpApplyCertBypass(h.request);

  std::wstring hdr = extra_headers.empty() ? std::wstring() : widen_utf8_local(extra_headers);
  BOOL ok = WinHttpSendRequest(h.request,
                               hdr.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : hdr.c_str(),
                               hdr.empty() ? 0 : static_cast<DWORD>(-1L),
                               WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
  ok = ok && WinHttpReceiveResponse(h.request, nullptr);
  if (!ok) {
    err = "HTTP request failed (err=" + std::to_string(GetLastError()) + ")";
    CloseHandles(h);
    return false;
  }
  DWORD status = 0, slen = sizeof(status);
  WinHttpQueryHeaders(h.request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                      WINHTTP_HEADER_NAME_BY_INDEX, &status, &slen, WINHTTP_NO_HEADER_INDEX);
  if (status < 200 || status >= 300) {
    // Drain a small error body so the operator sees the mirror's reason
    // text in addition to the bare status. Capped at 64 KiB so a hostile
    // server can't blow up the agent's memory.
    std::string body = ReadResponseBody(h.request, 64 * 1024, nullptr);
    CloseHandles(h);
    err = FormatHttpError(static_cast<unsigned>(status), body);
    return false;
  }

  // Optional Content-Length. Servers using chunked encoding won't supply
  // one; in that case we trust the clean-EOF signal from the read loop
  // (which is the best WinHTTP exposes here).
  long long expectedBytes = -1;
  {
    DWORD clen = 0;
    DWORD clenSz = sizeof(clen);
    if (WinHttpQueryHeaders(h.request,
                            WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX,
                            &clen, &clenSz, WINHTTP_NO_HEADER_INDEX)) {
      expectedBytes = static_cast<long long>(clen);
    }
  }

  fs::path tmpFile = out_file;
  tmpFile += L".part";
  fs::remove(tmpFile, ec);
  std::ofstream ofs(tmpFile, std::ios::binary | std::ios::trunc);
  if (!ofs) {
    err = "Failed to open output file";
    CloseHandles(h);
    return false;
  }

  bool transportError = false;
  unsigned long long bytesWritten = 0;
  for (;;) {
    DWORD avail = 0;
    if (!WinHttpQueryDataAvailable(h.request, &avail)) {
      transportError = true;
      err = "WinHttpQueryDataAvailable failed (err=" + std::to_string(GetLastError()) + ")";
      break;
    }
    if (avail == 0) break;
    std::vector<char> chunk(avail);
    DWORD rd = 0;
    if (!WinHttpReadData(h.request, chunk.data(), avail, &rd)) {
      transportError = true;
      err = "WinHttpReadData failed (err=" + std::to_string(GetLastError()) + ")";
      break;
    }
    if (rd == 0) break;
    ofs.write(chunk.data(), rd);
    if (!ofs.good()) {
      transportError = true;
      err = "Disk write failed (out of space or I/O error)";
      break;
    }
    bytesWritten += rd;
  }
  CloseHandles(h);
  ofs.close();

  if (transportError || !ofs.good()) {
    if (err.empty()) err = "Failed to write output file";
    fs::remove(tmpFile, ec);
    return false;
  }
  if (expectedBytes >= 0 && static_cast<unsigned long long>(expectedBytes) != bytesWritten) {
    err = "Truncated download: got " + std::to_string(bytesWritten) +
          " bytes, expected " + std::to_string(expectedBytes);
    fs::remove(tmpFile, ec);
    return false;
  }

  // Atomic replace: concurrent readers see either the previous full file
  // or the new full file, never a partial mix.
  fs::remove(out_file, ec);
  fs::rename(tmpFile, out_file, ec);
  if (ec) {
    err = "Failed to publish download to " + out_file.string() + ": " + ec.message();
    fs::remove(tmpFile, ec);
    return false;
  }
  return true;
}

}  // namespace bsafe::service
