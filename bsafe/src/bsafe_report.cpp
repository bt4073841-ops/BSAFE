#include "bsafe_report.h"
#include "bsafe_format.h"
#include "bsafe_log.h"
#include "bsafe_recovery.h"
#include "bsafe_smtp.h"
#include "../../bsafe_service_common/registry_secret.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iostream>
#include <sstream>
#include <thread>

#include <winhttp.h>
#pragma comment(lib, "winhttp.lib")

// ---------------------------------------------------------------------------
// JSON helpers
// ---------------------------------------------------------------------------

static std::string jesc(const std::string& s) {
  std::string o;
  o.reserve(s.size() + 8);
  for (char c : s) {
    switch (c) {
      case '"':  o += "\\\""; break;
      case '\\': o += "\\\\"; break;
      case '\n': o += "\\n";  break;
      case '\r': o += "\\r";  break;
      case '\t': o += "\\t";  break;
      default:   o += c;      break;
    }
  }
  return o;
}

std::string Report::ToJson(const RunReport& r) {
  std::ostringstream o;
  o << "{\n";
  o << "  \"operation\": \"" << jesc(r.operation) << "\",\n";
  o << "  \"result\": \"" << jesc(r.result) << "\",\n";
  o << "  \"machine\": \"" << jesc(r.machine) << "\",\n";
  o << "  \"volume\": \"" << jesc(r.volume) << "\",\n";
  o << "  \"plan_name\": \"" << jesc(r.planName) << "\",\n";
  o << "  \"plan_type\": \"" << jesc(r.planType) << "\",\n";
  o << "  \"manifest\": \"" << jesc(r.manifest) << "\",\n";
  o << "  \"mode\": \"" << jesc(r.mode) << "\",\n";
  o << "  \"started\": \"" << jesc(r.startedUtc) << "\",\n";
  o << "  \"finished\": \"" << jesc(r.finishedUtc) << "\",\n";
  o << "  \"duration_seconds\": " << r.durationSeconds << ",\n";
  o << "  \"bytes_processed\": " << r.bytesProcessed << ",\n";
  o << "  \"chunks_new\": " << r.chunksNew << ",\n";
  o << "  \"chunks_reused\": " << r.chunksReused << ",\n";
  o << "  \"chunks_ok\": " << r.chunksOk << ",\n";
  o << "  \"chunks_bad\": " << r.chunksBad << ",\n";
  o << "  \"items_deleted\": " << r.itemsDeleted << ",\n";
  o << "  \"items_kept\": " << r.itemsKept << ",\n";
  o << "  \"error\": \"" << jesc(r.errorMessage) << "\",\n";
  o << "  \"warnings\": [";
  for (size_t i = 0; i < r.warnings.size(); ++i) {
    if (i) o << ", ";
    o << "\"" << jesc(r.warnings[i]) << "\"";
  }
  o << "]\n}\n";
  return o.str();
}

// ---------------------------------------------------------------------------
// JSON read helpers
// ---------------------------------------------------------------------------

static std::string jget_str(const std::string& j, const char* key) {
  std::string n1 = std::string("\"") + key + "\": \"";
  std::string n2 = std::string("\"") + key + "\":\"";
  size_t pos = j.find(n1);
  if (pos == std::string::npos) pos = j.find(n2);
  if (pos == std::string::npos) return "";
  pos = j.find('"', pos + strlen(key) + 2);
  if (pos == std::string::npos) return "";
  ++pos;
  std::string out;
  for (; pos < j.size(); ++pos) {
    if (j[pos] == '\\' && pos + 1 < j.size()) {
      ++pos;
      switch (j[pos]) {
        case '"': out += '"'; break;
        case '\\': out += '\\'; break;
        case 'n': out += '\n'; break;
        case 'r': out += '\r'; break;
        case 't': out += '\t'; break;
        default: out += '\\'; out += j[pos]; break;
      }
    } else if (j[pos] == '"') break;
    else out += j[pos];
  }
  return out;
}

static uint64_t jget_u64(const std::string& j, const char* key) {
  std::string n1 = std::string("\"") + key + "\": ";
  std::string n2 = std::string("\"") + key + "\":";
  size_t pos = j.find(n1);
  if (pos == std::string::npos) pos = j.find(n2);
  if (pos == std::string::npos) return 0;
  pos = j.find(':', pos) + 1;
  while (pos < j.size() && j[pos] == ' ') ++pos;
  uint64_t v = 0;
  while (pos < j.size() && j[pos] >= '0' && j[pos] <= '9') {
    v = v * 10 + (uint64_t)(j[pos] - '0');
    ++pos;
  }
  return v;
}

static std::vector<std::string> jget_strarr(const std::string& j, const char* key) {
  std::vector<std::string> out;
  std::string n = std::string("\"") + key + "\"";
  size_t pos = j.find(n);
  if (pos == std::string::npos) return out;
  pos = j.find('[', pos);
  if (pos == std::string::npos) return out;
  ++pos;
  while (pos < j.size()) {
    while (pos < j.size() && (j[pos] == ' ' || j[pos] == ',')) ++pos;
    if (pos >= j.size() || j[pos] == ']') break;
    if (j[pos] != '"') break;
    ++pos;
    std::string s;
    for (; pos < j.size() && j[pos] != '"'; ++pos) {
      if (j[pos] == '\\' && pos + 1 < j.size()) { ++pos; s += j[pos]; }
      else s += j[pos];
    }
    if (pos < j.size()) ++pos;
    out.push_back(s);
  }
  return out;
}

RunReport Report::FromJson(const std::string& j) {
  RunReport r;
  r.operation      = jget_str(j, "operation");
  r.result         = jget_str(j, "result");
  r.machine        = jget_str(j, "machine");
  r.volume         = jget_str(j, "volume");
  r.planName       = jget_str(j, "plan_name");
  r.planType       = jget_str(j, "plan_type");
  r.manifest       = jget_str(j, "manifest");
  r.mode           = jget_str(j, "mode");
  r.startedUtc     = jget_str(j, "started");
  r.finishedUtc    = jget_str(j, "finished");
  r.durationSeconds = jget_u64(j, "duration_seconds");
  r.bytesProcessed = jget_u64(j, "bytes_processed");
  r.chunksNew      = jget_u64(j, "chunks_new");
  r.chunksReused   = jget_u64(j, "chunks_reused");
  r.chunksOk       = jget_u64(j, "chunks_ok");
  r.chunksBad      = jget_u64(j, "chunks_bad");
  r.itemsDeleted   = jget_u64(j, "items_deleted");
  r.itemsKept      = jget_u64(j, "items_kept");
  r.errorMessage   = jget_str(j, "error");
  r.warnings       = jget_strarr(j, "warnings");
  return r;
}

// ---------------------------------------------------------------------------
// Windows Event Log
// ---------------------------------------------------------------------------

static void WriteEventLog(const RunReport& r) {
  HANDLE hLog = RegisterEventSourceW(nullptr, L"BSAFE");
  if (!hLog) return;

  DWORD baseId = 0;
  if      (r.operation == "backup")  baseId = 1000;
  else if (r.operation == "restore") baseId = 2000;
  else if (r.operation == "verify")  baseId = 3000;
  else if (r.operation == "gc")      baseId = 4000;
  else if (r.operation == "repack")  baseId = 5000;
  else baseId = 9000;

  WORD evType = EVENTLOG_INFORMATION_TYPE;
  DWORD evId  = baseId;
  if      (r.result == "warning") { evType = EVENTLOG_WARNING_TYPE; evId = baseId + 1; }
  else if (r.result == "failure") { evType = EVENTLOG_ERROR_TYPE;   evId = baseId + 2; }

  std::wstring msg;
  msg += L"BSAFE " + widen(r.operation) + L" " + widen(r.result) + L"\r\n";
  if (!r.machine.empty())  msg += L"Machine: "  + widen(r.machine)  + L"\r\n";
  if (!r.volume.empty())   msg += L"Volume: "   + widen(r.volume)   + L"\r\n";
  if (!r.manifest.empty()) msg += L"Manifest: " + widen(r.manifest) + L"\r\n";
  msg += L"Started: "  + widen(r.startedUtc)  + L"\r\n";
  msg += L"Finished: " + widen(r.finishedUtc) + L"\r\n";
  msg += L"Duration: " + std::to_wstring(r.durationSeconds) + L"s\r\n";
  if (r.bytesProcessed) msg += L"Bytes: " + std::to_wstring(r.bytesProcessed) + L"\r\n";
  if (!r.errorMessage.empty()) msg += L"Error: " + widen(r.errorMessage) + L"\r\n";
  for (const auto& w : r.warnings) msg += L"Warning: " + widen(w) + L"\r\n";

  const wchar_t* strings[1] = { msg.c_str() };
  ReportEventW(hLog, evType, 0, evId, nullptr, 1, 0, strings, nullptr);
  DeregisterEventSource(hLog);
}

// ---------------------------------------------------------------------------
// bsafe.bst <last_run> and <server> XML helpers
// ---------------------------------------------------------------------------

static std::string xesc(const std::string& s) {
  std::string o;
  for (char c : s) {
    if      (c == '&') o += "&amp;";
    else if (c == '<') o += "&lt;";
    else if (c == '>') o += "&gt;";
    else if (c == '"') o += "&quot;";
    else o += c;
  }
  return o;
}

static std::string xuesc(const std::string& s) {
  std::string o;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '&') {
      if (s.compare(i, 5, "&amp;")  == 0) { o += '&'; i += 4; }
      else if (s.compare(i, 4, "&lt;")   == 0) { o += '<'; i += 3; }
      else if (s.compare(i, 4, "&gt;")   == 0) { o += '>'; i += 3; }
      else if (s.compare(i, 6, "&quot;") == 0) { o += '"'; i += 5; }
      else if (s.compare(i, 6, "&apos;") == 0) { o += '\''; i += 5; }
      else o += s[i];
    } else o += s[i];
  }
  return o;
}

static std::string xext(const std::string& xml, const char* tag) {
  std::string open = std::string("<") + tag + ">";
  std::string close = std::string("</") + tag + ">";
  size_t a = xml.find(open);
  if (a == std::string::npos) return "";
  a += open.size();
  size_t b = xml.find(close, a);
  if (b == std::string::npos) return "";
  return xml.substr(a, b - a);
}

static void xtrim(std::string& s) {
  while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
  size_t i = 0;
  while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
  if (i) s = s.substr(i);
}

static bool UpdateSectionInBst(const fs::path& repoRoot, const char* openTag, const char* closeTag, const std::string& newContent) {
  // Read existing content, or initialize a skeleton if the file doesn't exist yet.
  std::string xml;
  (void)Recovery::ReadRepoDatabaseXml(repoRoot, xml);
  if (xml.find("<bsafe>") == std::string::npos) {
    // Create the repo root directory if needed, then seed a minimal bsafe.bst.
    std::error_code ec;
    fs::create_directories(repoRoot, ec);
    xml = "<bsafe>\n</bsafe>\n";
  }

  std::string oTag(openTag);
  std::string cTag(closeTag);
  size_t before = xml.find(oTag);
  size_t after = xml.find(cTag, before == std::string::npos ? 0 : before);
  std::string newXml;
  if (before != std::string::npos && after != std::string::npos) {
    after += cTag.size();
    if (after < xml.size() && xml[after] == '\n') ++after;
    newXml = xml.substr(0, before) + newContent + xml.substr(after);
  } else {
    size_t end = xml.rfind("</bsafe>");
    if (end == std::string::npos) return false;
    newXml = xml.substr(0, end) + newContent + xml.substr(end);
  }

  return Recovery::WriteRepoDatabaseXml(repoRoot, newXml);
}

static bool UpdateLastRunInBst(const fs::path& repoRoot, const RunReport& r) {
  std::string sec = "<last_run>\n";
  sec += "<operation>" + xesc(r.operation) + "</operation>\n";
  sec += "<result>" + xesc(r.result) + "</result>\n";
  sec += "<machine>" + xesc(r.machine) + "</machine>\n";
  sec += "<volume>" + xesc(r.volume) + "</volume>\n";
  sec += "<manifest>" + xesc(r.manifest) + "</manifest>\n";
  sec += "<started>" + xesc(r.startedUtc) + "</started>\n";
  sec += "<finished>" + xesc(r.finishedUtc) + "</finished>\n";
  sec += "<duration>" + std::to_string(r.durationSeconds) + "</duration>\n";
  sec += "<bytes>" + std::to_string(r.bytesProcessed) + "</bytes>\n";
  if (!r.errorMessage.empty()) sec += "<error>" + xesc(r.errorMessage) + "</error>\n";
  for (const auto& w : r.warnings) sec += "<warning>" + xesc(w) + "</warning>\n";
  sec += "</last_run>\n";
  return UpdateSectionInBst(repoRoot, "<last_run>", "</last_run>", sec);
}

// ---------------------------------------------------------------------------
// WinHTTP push (fire-and-forget in background thread)
// ---------------------------------------------------------------------------

static void HttpPushAsync(const std::string& serverUrl, const std::string& apiKey,
                          const std::string& machineId, const std::string& agentToken,
                          const std::string& jsonBody, bool skipCertVerify) {
  if (machineId.empty()) {
    Log::Warn("report", "report push skipped: stable machine id unavailable (start BSAFE service or repair MachineIdProtected)");
    return;
  }
  std::thread([=]() {
    try {
    std::wstring wUrl = widen(serverUrl + "/api/report");

    URL_COMPONENTSW uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {};
    wchar_t path[1024] = {};
    uc.lpszHostName = host;
    uc.dwHostNameLength = _countof(host);
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = _countof(path);
    if (!WinHttpCrackUrl(wUrl.c_str(), 0, 0, &uc)) return;

    HINTERNET hSession = WinHttpOpen(L"BSAFE-Agent/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return;

    DWORD secureProtocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
#if defined(WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3)
    secureProtocols |= WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
#endif
    WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &secureProtocols, sizeof(secureProtocols));

    HINTERNET hConnect = WinHttpConnect(hSession, host, uc.nPort, 0);
    if (!hConnect) { WinHttpCloseHandle(hSession); return; }

    DWORD reqFlags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"POST", path, nullptr,
                                            WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, reqFlags);
    if (!hRequest) { WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession); return; }

    if (uc.nScheme == INTERNET_SCHEME_HTTPS) {
      DWORD reqProtocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
#if defined(WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3)
      reqProtocols |= WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
#endif
      WinHttpSetOption(hRequest, WINHTTP_OPTION_SECURE_PROTOCOLS, &reqProtocols, sizeof(reqProtocols));
    }

    // Skip TLS certificate validation only when explicitly configured
    if (skipCertVerify && uc.nScheme == INTERNET_SCHEME_HTTPS) {
      DWORD secFlags = SECURITY_FLAG_IGNORE_UNKNOWN_CA
                     | SECURITY_FLAG_IGNORE_CERT_DATE_INVALID
                     | SECURITY_FLAG_IGNORE_CERT_CN_INVALID
                     | SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE;
      WinHttpSetOption(hRequest, WINHTTP_OPTION_SECURITY_FLAGS, &secFlags, sizeof(secFlags));
    }

    // Manager's /api/report handler runs require_agent_auth with
    // allowBootstrap=false, so X-Machine + X-Agent-Token are mandatory.
    // Without these, the POST is silently rejected with 400/401 and the
    // report never reaches the dashboard (BENDOC: agent reports invisible
    // in Manager).
    std::wstring headers = L"Content-Type: application/json\r\n";
    if (!apiKey.empty()) headers += L"X-Api-Key: " + widen(apiKey) + L"\r\n";
    if (!machineId.empty()) headers += L"X-Machine: " + widen(machineId) + L"\r\n";
    if (!agentToken.empty()) headers += L"X-Agent-Token: " + widen(agentToken) + L"\r\n";
    headers += L"X-Protocol-Version: " + std::to_wstring((long long)Report::kAgentProtocolVersion) + L"\r\n";

    WinHttpSendRequest(hRequest, headers.c_str(), (DWORD)headers.size(),
                       (LPVOID)jsonBody.data(), (DWORD)jsonBody.size(), (DWORD)jsonBody.size(), 0);
    WinHttpReceiveResponse(hRequest, nullptr);

    DWORD statusCode = 0, statusLen = sizeof(statusCode);
    WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusLen, WINHTTP_NO_HEADER_INDEX);
    if (statusCode >= 400) {
      Log::Warn("report", "report push to /api/report rejected with HTTP " + std::to_string(statusCode) +
                          (machineId.empty() ? " (no machine id)" : "") +
                          (agentToken.empty() ? " (no agent token; run set-server to enroll)" : ""));
    }

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    } catch (const std::exception& ex) {
      Log::Warn("report", std::string("report push: ") + ex.what());
    } catch (...) {
      Log::Warn("report", "report push: unknown error");
    }
  }).detach();
}

// ---------------------------------------------------------------------------
// Synchronous test + register
// ---------------------------------------------------------------------------

static const char* winhttp_err_name(DWORD err) {
  switch (err) {
    case ERROR_WINHTTP_TIMEOUT: return "ERROR_WINHTTP_TIMEOUT";
    case ERROR_WINHTTP_CANNOT_CONNECT: return "ERROR_WINHTTP_CANNOT_CONNECT";
    case ERROR_WINHTTP_CONNECTION_ERROR: return "ERROR_WINHTTP_CONNECTION_ERROR";
    case ERROR_WINHTTP_NAME_NOT_RESOLVED: return "ERROR_WINHTTP_NAME_NOT_RESOLVED";
    case ERROR_WINHTTP_SECURE_FAILURE: return "ERROR_WINHTTP_SECURE_FAILURE";
    case ERROR_WINHTTP_CLIENT_AUTH_CERT_NEEDED: return "ERROR_WINHTTP_CLIENT_AUTH_CERT_NEEDED";
    default: return "UNKNOWN_WINHTTP_ERROR";
  }
}

static std::string winhttp_err_message(DWORD err, const std::string& url, bool skipCertVerify) {
  if (err == ERROR_WINHTTP_SECURE_FAILURE) {
    if (skipCertVerify) {
      return "TLS handshake failed (12175) even with certificate verification disabled. "
             "Check protocol/cipher support and server certificate/key configuration.";
    }
    return "TLS certificate validation failed (12175). "
           "For self-signed certificates, retry with --dont-verify-cert, or install a trusted certificate.";
  }
  if (err == ERROR_WINHTTP_NAME_NOT_RESOLVED) {
    return "DNS/name resolution failed for " + url + " (12007).";
  }
  if (err == ERROR_WINHTTP_CANNOT_CONNECT) {
    return "TCP connection failed to " + url + " (12029). Is the server listening on that host/port?";
  }
  if (err == ERROR_WINHTTP_TIMEOUT) {
    return "Connection/request timed out to " + url + " (12002).";
  }
  if (err == ERROR_WINHTTP_CONNECTION_ERROR) {
    return "Connection dropped during handshake/request to " + url + " (12030).";
  }
  char buf[256];
  sprintf_s(buf, "Connection failed (error %lu). Is the server running at %s?", err, url.c_str());
  return buf;
}

Report::RegisterResult Report::TestAndRegister(const ServerConfig& cfg, const std::string& repoPath,
                                               const std::string& planName,
                                               const std::string& planType) {
  RegisterResult res;
  Log::Info("set-server", std::string("Register test start: url=") + cfg.url
                          + ", cert_verify=" + (cfg.skipCertVerify ? "disabled" : "enabled"));

  // SECURITY (D6): the wire identifier is the stable DPAPI-protected GUID;
  // the NetBIOS name is sent only as a human-friendly label.
  std::string machine = get_stable_machine_id();
  if (machine.empty()) {
    res.errorMsg = "Stable machine id unavailable. Start the BSAFE service once so MachineIdProtected is created, then retry.";
    Log::Error("set-server", res.errorMsg);
    return res;
  }
  std::string label = narrow(get_machine_name());

  // Get OS version with friendly name for Windows 10/11 and Windows Server 2016+ (NT 10.0); otherwise numeric version.
  std::string osInfo = "Windows";
  {
    OSVERSIONINFOEXW ovi{};
    ovi.dwOSVersionInfoSize = sizeof(ovi);
    using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOEXW*);
    auto fn = (RtlGetVersionFn)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
    if (fn && fn(&ovi) == 0) {
      bool isServer = (ovi.wProductType != VER_NT_WORKSTATION);
      const char* friendly = nullptr;

      if (ovi.dwMajorVersion == 10 && ovi.dwMinorVersion == 0) {
        if (isServer) {
          if      (ovi.dwBuildNumber >= 26100) friendly = "Windows Server 2025";
          else if (ovi.dwBuildNumber >= 20348) friendly = "Windows Server 2022";
          else if (ovi.dwBuildNumber >= 17763) friendly = "Windows Server 2019";
          else                                 friendly = "Windows Server 2016";
        } else {
          if      (ovi.dwBuildNumber >= 22000) friendly = "Windows 11";
          else                                 friendly = "Windows 10";
        }
      }

      char buf[192];
      if (friendly)
        sprintf_s(buf, "%s (Build %lu)", friendly, ovi.dwBuildNumber);
      else
        sprintf_s(buf, "Windows %lu.%lu.%lu", ovi.dwMajorVersion, ovi.dwMinorVersion, ovi.dwBuildNumber);

      // Append service pack if present
      if (ovi.wServicePackMajor > 0) {
        char spBuf[48];
        sprintf_s(spBuf, " SP%u", ovi.wServicePackMajor);
        strcat_s(buf, spBuf);
      }

      osInfo = buf;
    }
  }

  // ISO timestamp
  std::string nowUtc = narrow(iso_utc_now());

  std::ostringstream json;
  json << "{"
       << "\"machine\":\"" << machine << "\""
       << ",\"label\":\"" << jesc(label) << "\""
       << ",\"repo\":\"";
  for (char c : repoPath) { if (c == '\\') json << "\\\\"; else if (c == '"') json << "\\\""; else json << c; }
  json << "\""
       << ",\"os\":\"" << osInfo << "\""
       << ",\"version\":\"" << BSAFE_VERSION_STR << "\""
       << ",\"plan_name\":\"" << jesc(planName.empty() ? "default" : planName) << "\""
       << ",\"plan_type\":\"" << jesc(planType.empty() ? "incremental" : planType) << "\""
       << ",\"registered\":\"" << nowUtc << "\""
       << ",\"protocol_version\":" << Report::kAgentProtocolVersion
       << "}";
  std::string body = json.str();

  // Make synchronous HTTPS request to /api/register
  std::wstring wUrl = widen(cfg.url + "/api/register");

  URL_COMPONENTSW uc{};
  uc.dwStructSize = sizeof(uc);
  wchar_t host[256] = {};
  wchar_t path[1024] = {};
  uc.lpszHostName = host;
  uc.dwHostNameLength = _countof(host);
  uc.lpszUrlPath = path;
  uc.dwUrlPathLength = _countof(path);
  if (!WinHttpCrackUrl(wUrl.c_str(), 0, 0, &uc)) {
    DWORD err = GetLastError();
    Log::Error("set-server", std::string("WinHttpCrackUrl failed: ")
                              + winhttp_err_name(err) + " (" + std::to_string(err) + ")");
    res.errorMsg = "Invalid server URL: " + cfg.url;
    return res;
  }
  Log::Info("set-server", std::string("Parsed server URL: scheme=")
                          + ((uc.nScheme == INTERNET_SCHEME_HTTPS) ? "https" : "http")
                          + ", host=" + narrow(host) + ", port=" + std::to_string((unsigned)uc.nPort)
                          + ", path=" + narrow(path));

  HINTERNET hSession = WinHttpOpen(L"BSAFE-Agent/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                   WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!hSession) {
    DWORD err = GetLastError();
    Log::Error("set-server", std::string("WinHttpOpen failed: ")
                              + winhttp_err_name(err) + " (" + std::to_string(err) + ")");
    res.errorMsg = "WinHttpOpen failed";
    return res;
  }

  // Set timeouts: resolve 5s, connect 10s, send 10s, receive 10s
  WinHttpSetTimeouts(hSession, 5000, 10000, 10000, 10000);

  // Prefer TLS 1.2+ so handshake matches bsafe_manager (avoids ERROR_WINHTTP_CONNECTION_ERROR 12152)
  DWORD secureProtocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
#if defined(WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3)
  secureProtocols |= WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
#endif
  WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &secureProtocols, sizeof(secureProtocols));

  HINTERNET hConnect = WinHttpConnect(hSession, host, uc.nPort, 0);
  if (!hConnect) {
    DWORD err = GetLastError();
    Log::Error("set-server", std::string("WinHttpConnect failed: ")
                              + winhttp_err_name(err) + " (" + std::to_string(err) + ")");
    res.errorMsg = winhttp_err_message(err, cfg.url, cfg.skipCertVerify);
    WinHttpCloseHandle(hSession);
    return res;
  }

  DWORD reqFlags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
  HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"POST", path, nullptr,
                                          WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, reqFlags);
  if (!hRequest) {
    DWORD err = GetLastError();
    Log::Error("set-server", std::string("WinHttpOpenRequest failed: ")
                              + winhttp_err_name(err) + " (" + std::to_string(err) + ")");
    res.errorMsg = "WinHttpOpenRequest failed";
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return res;
  }

  // Force TLS 1.2+ on this request (session option can be ignored on some configs)
  if (uc.nScheme == INTERNET_SCHEME_HTTPS) {
    DWORD reqProtocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
#if defined(WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3)
    reqProtocols |= WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
#endif
    WinHttpSetOption(hRequest, WINHTTP_OPTION_SECURE_PROTOCOLS, &reqProtocols, sizeof(reqProtocols));
  }

  // Skip TLS certificate validation only when explicitly configured
  if (cfg.skipCertVerify && uc.nScheme == INTERNET_SCHEME_HTTPS) {
    DWORD secFlags = SECURITY_FLAG_IGNORE_UNKNOWN_CA
                   | SECURITY_FLAG_IGNORE_CERT_DATE_INVALID
                   | SECURITY_FLAG_IGNORE_CERT_CN_INVALID
                   | SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE;
    WinHttpSetOption(hRequest, WINHTTP_OPTION_SECURITY_FLAGS, &secFlags, sizeof(secFlags));
  }

  std::wstring headers = L"Content-Type: application/json\r\n";
  if (!cfg.apiKey.empty()) headers += L"X-Api-Key: " + widen(cfg.apiKey) + L"\r\n";
  // SECURITY (D1): identify the agent on every REST call so the manager can
  // enforce X-Machine + X-Agent-Token. Register is a bootstrap call so the
  // token may be empty on the very first registration.
  if (!machine.empty()) headers += L"X-Machine: " + widen(machine) + L"\r\n";
  if (!cfg.agentToken.empty()) headers += L"X-Agent-Token: " + widen(cfg.agentToken) + L"\r\n";
  else if (!cfg.pairingSecret.empty()) headers += L"X-Pairing-Secret: " + widen(cfg.pairingSecret) + L"\r\n";
  headers += L"X-Protocol-Version: " + std::to_wstring((long long)Report::kAgentProtocolVersion) + L"\r\n";

  BOOL sent = WinHttpSendRequest(hRequest, headers.c_str(), (DWORD)headers.size(),
                                 (LPVOID)body.data(), (DWORD)body.size(), (DWORD)body.size(), 0);
  if (!sent) {
    DWORD err = GetLastError();
    Log::Error("set-server", std::string("WinHttpSendRequest failed: ")
                              + winhttp_err_name(err) + " (" + std::to_string(err) + ")");
    res.errorMsg = winhttp_err_message(err, cfg.url, cfg.skipCertVerify);
    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return res;
  }

  BOOL received = WinHttpReceiveResponse(hRequest, nullptr);
  if (!received) {
    DWORD err = GetLastError();
    Log::Error("set-server", std::string("WinHttpReceiveResponse failed: ")
                              + winhttp_err_name(err) + " (" + std::to_string(err) + ")");
    res.errorMsg = winhttp_err_message(err, cfg.url, cfg.skipCertVerify);
    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return res;
  }

  // Check HTTP status
  DWORD statusCode = 0;
  DWORD statusSize = sizeof(statusCode);
  WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                      WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX);

  // Read response body, bounded to defend against a runaway / malicious
  // server. Manager registration responses are small JSON objects in
  // practice (< 4 KiB); 1 MiB is plenty of headroom.
  std::string responseBody;
  constexpr size_t kMaxRespBytes = 1 * 1024 * 1024;
  DWORD bytesAvail = 0;
  while (WinHttpQueryDataAvailable(hRequest, &bytesAvail) && bytesAvail > 0) {
    if (responseBody.size() >= kMaxRespBytes) break;
    DWORD remaining = (DWORD)((std::min<size_t>)(bytesAvail, kMaxRespBytes - responseBody.size()));
    std::vector<char> buf(remaining);
    DWORD read = 0;
    if (!WinHttpReadData(hRequest, buf.data(), remaining, &read)) break;
    if (read == 0) break;
    responseBody.append(buf.data(), read);
  }

  WinHttpCloseHandle(hRequest);
  WinHttpCloseHandle(hConnect);
  WinHttpCloseHandle(hSession);
  Log::Info("set-server", std::string("Register response: HTTP ") + std::to_string(statusCode));

  if (statusCode == 403) {
    res.errorMsg = "Server rejected API key (403 Forbidden). Check --api-key.";
    return res;
  }
  if (statusCode != 200) {
    char buf[256];
    sprintf_s(buf, "Server returned HTTP %lu", statusCode);
    res.errorMsg = buf;
    if (!responseBody.empty()) res.errorMsg += ": " + responseBody;
    return res;
  }

  // Parse response: {"status":"ok","server":"bsafe_manager","version":"...","agent_token":"..."}
  res.ok = true;
  // Extract version from response body
  size_t vpos = responseBody.find("\"version\":\"");
  if (vpos != std::string::npos) {
    vpos += 11;
    size_t vend = responseBody.find('"', vpos);
    if (vend != std::string::npos) res.serverVersion = responseBody.substr(vpos, vend - vpos);
  }
  size_t tpos = responseBody.find("\"agent_token\":\"");
  if (tpos != std::string::npos) {
    tpos += 15;
    size_t tend = responseBody.find('"', tpos);
    if (tend != std::string::npos) res.agentToken = responseBody.substr(tpos, tend - tpos);
  }
  Log::Info("set-server", "Register test OK");

  return res;
}

// ---------------------------------------------------------------------------
// JSON report file
// ---------------------------------------------------------------------------

static void WriteJsonReport(const fs::path& repoRoot, const RunReport& r) {
  if (repoRoot.empty()) return;
  fs::path dir = RepoReportsDir(repoRoot);
  std::error_code ec;
  fs::create_directories(dir, ec);
  if (ec) return;

  std::string safe = r.finishedUtc;
  for (char& c : safe) { if (c == ':') c = '-'; }
  fs::path out = dir / (safe + "_" + r.operation + ".json");

  std::ofstream f(out, std::ios::binary | std::ios::trunc);
  if (!f) return;
  f << Report::ToJson(r);
}

// ---------------------------------------------------------------------------
// Email report (read config from HKLM, send via libcurl)
// ---------------------------------------------------------------------------

static std::string reg_read_string(HKEY h, const wchar_t* name) {
  wchar_t buf[1024] = {};
  DWORD type = 0, cb = sizeof(buf);
  if (RegQueryValueExW(h, name, nullptr, &type, (BYTE*)buf, &cb) == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ))
    return narrow(std::wstring(buf));
  return {};
}

static bool read_machine_server_config(Report::ServerConfig& out) {
  HKEY h = nullptr;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", 0, KEY_READ, &h) != ERROR_SUCCESS) return false;
  out.url = reg_read_string(h, L"ManagerServerUrl");
  out.apiKey = reg_read_string(h, L"ManagerApiKey");
  std::string scv = reg_read_string(h, L"ManagerSkipCertVerify");
  out.skipCertVerify = (scv == "1" || scv == "true");
  RegCloseKey(h);
  // Audit follow-up: AgentToken now lives behind the DPAPI-wrapped
  // helper. The helper reads from <name>Enc preferentially and
  // upgrades any legacy plaintext value transparently. We pull it
  // last so a failure to read the agent token does not mask the
  // ManagerServerUrl emptiness check that decides the return value.
  out.agentToken = bsafe::service::secret::ReadProtectedString(
      HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", L"AgentToken", "");
  return !out.url.empty();
}

static bool read_effective_server_config(const fs::path& repoRoot, Report::ServerConfig& out) {
  Report::ServerConfig repoCfg;
  const bool hasRepo = !repoRoot.empty() && Report::ReadServerConfig(repoRoot, repoCfg);
  const bool hasMachine = read_machine_server_config(out);
  if (!hasMachine && hasRepo) {
    out = repoCfg;
    return !out.url.empty();
  }
  if (hasMachine && hasRepo && !repoCfg.url.empty() && repoCfg.url != out.url) {
    out.url = repoCfg.url;
  }
  return !out.url.empty();
}

static bool read_report_email_registry(std::string& to, std::string& from, std::string& host, std::string& port, bool& useTls,
                                       std::string& smtpUser, std::string& smtpPassword,
                                       std::string& smtpAuth, std::string& oauthProvider,
                                       std::string& oauthClientId, std::string& oauthClientSecret, std::string& oauthTenantId,
                                       bool& notifyOnBackupSuccess, bool& notifyOnBackupFailure,
                                       bool& notifyOnConfigChanges, bool& notifyOnUpdatesAvailable) {
  HKEY h = nullptr;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\bsafe\\Config", 0, KEY_READ, &h) != ERROR_SUCCESS) return false;
  wchar_t buf[1024] = {};
  DWORD type = 0, cb = sizeof(buf);
  if (RegQueryValueExW(h, L"ReportEmailTo", nullptr, &type, (BYTE*)buf, &cb) != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) { RegCloseKey(h); return false; }
  to = narrow(std::wstring(buf));
  from = reg_read_string(h, L"ReportEmailFrom");
  if (from.empty()) from = "bsafe@localhost";
  cb = sizeof(buf); if (RegQueryValueExW(h, L"ReportSmtpHost", nullptr, &type, (BYTE*)buf, &cb) != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) { RegCloseKey(h); return false; }
  host = narrow(std::wstring(buf));
  port = reg_read_string(h, L"ReportSmtpPort");
  if (port.empty()) port = "587";
  std::string utStr = reg_read_string(h, L"ReportSmtpUseTls");
  useTls = (utStr != "0" && utStr != "false");
  smtpUser = reg_read_string(h, L"ReportSmtpUser");
  smtpPassword = reg_read_string(h, L"ReportSmtpPassword");
  smtpAuth = reg_read_string(h, L"ReportSmtpAuth");
  if (smtpAuth.empty()) smtpAuth = "password";
  oauthProvider = reg_read_string(h, L"ReportSmtpOAuthProvider");
  oauthClientId = reg_read_string(h, L"ReportSmtpOAuthClientId");
  oauthClientSecret = reg_read_string(h, L"ReportSmtpOAuthClientSecret");
  oauthTenantId = reg_read_string(h, L"ReportSmtpOAuthTenantId");
  notifyOnBackupSuccess = true;
  notifyOnBackupFailure = true;
  notifyOnConfigChanges = false;
  notifyOnUpdatesAvailable = false;
  std::string notifyStr;
  cb = sizeof(buf); if (RegQueryValueExW(h, L"ReportNotifyBackupSuccess", nullptr, &type, (BYTE*)buf, &cb) == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ)) {
    notifyStr = narrow(std::wstring(buf));
    notifyOnBackupSuccess = !(notifyStr == "0" || notifyStr == "false");
  }
  cb = sizeof(buf); if (RegQueryValueExW(h, L"ReportNotifyBackupFailure", nullptr, &type, (BYTE*)buf, &cb) == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ)) {
    notifyStr = narrow(std::wstring(buf));
    notifyOnBackupFailure = !(notifyStr == "0" || notifyStr == "false");
  }
  cb = sizeof(buf); if (RegQueryValueExW(h, L"ReportNotifyConfigChanges", nullptr, &type, (BYTE*)buf, &cb) == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ)) {
    notifyStr = narrow(std::wstring(buf));
    notifyOnConfigChanges = !(notifyStr == "0" || notifyStr == "false");
  }
  cb = sizeof(buf); if (RegQueryValueExW(h, L"ReportNotifyUpdatesAvailable", nullptr, &type, (BYTE*)buf, &cb) == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ)) {
    notifyStr = narrow(std::wstring(buf));
    notifyOnUpdatesAvailable = !(notifyStr == "0" || notifyStr == "false");
  }
  RegCloseKey(h);
  return !to.empty() && !host.empty();
}

static bool should_send_report_email(const RunReport& r,
                                     bool notifyOnBackupSuccess,
                                     bool notifyOnBackupFailure,
                                     bool notifyOnConfigChanges,
                                     bool notifyOnUpdatesAvailable) {
  auto lower = [](std::string v) {
    for (char& c : v) c = (char)std::tolower((unsigned char)c);
    return v;
  };
  const std::string op = lower(r.operation);
  const std::string result = lower(r.result);

  if (op == "backup") {
    if (result == "success") return notifyOnBackupSuccess;
    return notifyOnBackupFailure;
  }
  if (op == "config") return notifyOnConfigChanges;
  if (op == "update") return notifyOnUpdatesAvailable;

  // Default behavior for other operations is unchanged.
  return true;
}

static void EmailReportAsync(const RunReport& r) {
  std::string to, from, host, port, smtpUser, smtpPassword;
  std::string smtpAuth, oauthProvider, oauthClientId, oauthClientSecret, oauthTenantId;
  bool useTls = true;
  bool notifyOnBackupSuccess = true;
  bool notifyOnBackupFailure = true;
  bool notifyOnConfigChanges = false;
  bool notifyOnUpdatesAvailable = false;
  if (!read_report_email_registry(to, from, host, port, useTls, smtpUser, smtpPassword,
                                  smtpAuth, oauthProvider, oauthClientId, oauthClientSecret, oauthTenantId,
                                  notifyOnBackupSuccess, notifyOnBackupFailure,
                                  notifyOnConfigChanges, notifyOnUpdatesAvailable)) return;
  if (!should_send_report_email(r, notifyOnBackupSuccess, notifyOnBackupFailure,
                                notifyOnConfigChanges, notifyOnUpdatesAvailable)) return;
  std::string body = "BSAFE " + r.operation + " " + r.result + "\nMachine: " + r.machine + "\nPlan: " + r.planName + "\nFinished: " + r.finishedUtc;
  if (!r.errorMessage.empty()) body += "\nError: " + r.errorMessage;
  std::string subj = "BSAFE " + r.operation + " " + r.result + " - " + r.machine;
  std::thread([to, from, host, port, useTls, body, subj, smtpUser, smtpPassword,
               smtpAuth, oauthProvider, oauthClientId, oauthClientSecret, oauthTenantId]() {
    Smtp::Config cfg;
    cfg.host = host; cfg.port = port; cfg.from = from;
    cfg.user = smtpUser; cfg.password = smtpPassword; cfg.useTls = useTls;
    if (smtpAuth == "oauth2") {
      cfg.authMethod = Smtp::AuthMethod::OAuth2;
      cfg.oauthProvider = oauthProvider;
      cfg.oauthClientId = oauthClientId;
      cfg.oauthClientSecret = oauthClientSecret;
      cfg.oauthTenantId = oauthTenantId;
    }
    Smtp::send(cfg, to, subj, body);
  }).detach();
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

bool Report::WriteLastRunOnly(const fs::path& repoRoot, const RunReport& r) {
  if (repoRoot.empty()) return false;
  try {
    return UpdateLastRunInBst(repoRoot, r);
  } catch (...) {
    Log::Warn("report", "bsafe.bst last_run-only update failed");
    return false;
  }
}

void Report::Submit(const fs::path& repoRoot, const RunReport& r) {
  try { WriteJsonReport(repoRoot, r); }
  catch (...) { Log::Warn("report", "JSON report write failed"); }

  try { WriteEventLog(r); }
  catch (...) { Log::Warn("report", "Event Log write failed"); }

  try {
    if (!repoRoot.empty()) UpdateLastRunInBst(repoRoot, r);
  } catch (...) { Log::Warn("report", "bsafe.bst last_run update failed"); }

  try {
    if (!repoRoot.empty()) {
      ServerConfig cfg;
      if (read_effective_server_config(repoRoot, cfg) && !cfg.url.empty() && !cfg.apiKey.empty()) {
        // Resolve the canonical machine id once so /api/report can carry the
        // X-Machine header the Manager requires. cfg.agentToken is populated
        // by read_machine_server_config() via the DPAPI-protected variant.
        const std::string machineId = get_stable_machine_id();
        if (machineId.empty()) {
          Log::Warn("report", "manager report push skipped: stable machine id unavailable");
        } else {
          RunReport pushReport = r;
          // Body "machine" must match X-Machine (stable GUID).
          pushReport.machine = machineId;
          if (pushReport.planName.empty() && !repoRoot.empty())
            pushReport.planName = Recovery::ResolvePrimaryPlanName(repoRoot, "");
          HttpPushAsync(cfg.url, cfg.apiKey, machineId, cfg.agentToken,
                        Report::ToJson(pushReport), cfg.skipCertVerify);
        }
      }
    }
  } catch (...) { Log::Warn("report", "report HTTP push failed"); }

  try { EmailReportAsync(r); }
  catch (...) { Log::Warn("report", "report email failed"); }

  try {
    if (!repoRoot.empty()) PruneReports(repoRoot, 100);
  } catch (...) { Log::Warn("report", "report prune failed"); }
}

std::vector<RunReport> Report::LoadReports(const fs::path& repoRoot, size_t maxCount) {
  std::vector<RunReport> out;
  fs::path dir = RepoReportsDir(repoRoot);
  std::error_code ec;
  if (!fs::exists(dir, ec)) return out;

  std::vector<fs::path> files;
  for (const auto& e : fs::directory_iterator(dir, ec)) {
    if (!e.is_regular_file()) continue;
    if (e.path().extension() != ".json") continue;
    files.push_back(e.path());
  }
  std::sort(files.begin(), files.end(), [](const fs::path& a, const fs::path& b) {
    return a.filename().wstring() > b.filename().wstring();
  });

  for (const auto& fp : files) {
    if (maxCount > 0 && out.size() >= maxCount) break;
    std::ifstream f(fp, std::ios::binary);
    if (!f) continue;
    std::string json((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    f.close();
    out.push_back(Report::FromJson(json));
  }
  return out;
}

void Report::PruneReports(const fs::path& repoRoot, size_t maxKeep) {
  fs::path dir = RepoReportsDir(repoRoot);
  std::error_code ec;
  if (!fs::exists(dir, ec)) return;

  std::vector<fs::path> files;
  for (const auto& e : fs::directory_iterator(dir, ec)) {
    if (!e.is_regular_file()) continue;
    if (e.path().extension() != ".json") continue;
    files.push_back(e.path());
  }
  if (files.size() <= maxKeep) return;

  std::sort(files.begin(), files.end(), [](const fs::path& a, const fs::path& b) {
    return a.filename().wstring() < b.filename().wstring();
  });
  size_t toDelete = files.size() - maxKeep;
  for (size_t i = 0; i < toDelete; ++i) fs::remove(files[i], ec);
}

bool Report::ReadLastRunFromBst(const fs::path& repoRoot, RunReport& out) {
  std::string xml;
  if (!Recovery::ReadRepoDatabaseXml(repoRoot, xml)) return false;

  std::string block = xext(xml, "last_run");
  if (block.empty()) return false;

  auto ex = [&](const char* tag) {
    std::string v = xext(block, tag);
    xtrim(v);
    return xuesc(v);
  };

  out.operation    = ex("operation");
  out.result       = ex("result");
  out.machine      = ex("machine");
  out.volume       = ex("volume");
  out.manifest     = ex("manifest");
  out.startedUtc   = ex("started");
  out.finishedUtc  = ex("finished");
  out.errorMessage = ex("error");
  try { out.durationSeconds = std::stoull(ex("duration")); } catch (...) {}
  try { out.bytesProcessed = std::stoull(ex("bytes")); } catch (...) {}

  out.warnings.clear();
  size_t pos = 0;
  while (true) {
    size_t a = block.find("<warning>", pos);
    if (a == std::string::npos) break;
    a += 9;
    size_t b = block.find("</warning>", a);
    if (b == std::string::npos) break;
    std::string w = block.substr(a, b - a);
    xtrim(w);
    out.warnings.push_back(xuesc(w));
    pos = b + 10;
  }
  return true;
}

bool Report::ReadServerConfig(const fs::path& repoRoot, ServerConfig& out) {
  std::string xml;
  if (!Recovery::ReadRepoDatabaseXml(repoRoot, xml)) return false;

  std::string block = xext(xml, "server");
  if (block.empty()) return false;

  auto ex = [&](const char* tag) {
    std::string v = xext(block, tag);
    xtrim(v);
    return xuesc(v);
  };
  out.url    = ex("url");
  out.apiKey = ex("apikey");
  out.agentToken = ex("agent_token");
  std::string scv = ex("skip_cert_verify");
#ifdef BSAFE_DEV_TLS_BYPASS
  out.skipCertVerify = (scv == "1" || scv == "true");
#else
  // SECURITY (D3): release builds ignore the bsafe.bst escape hatch.
  // Anyone who can write the repo metadata could otherwise downgrade every
  // agent->manager call to "trust anything". Rebuild with BSAFE_DEV_TLS_BYPASS
  // for lab use against self-signed managers.
  if (scv == "1" || scv == "true") {
    std::cerr << "[security] <skip_cert_verify> in bsafe.bst ignored: this build enforces TLS verification" << std::endl;
  }
  out.skipCertVerify = false;
#endif
  return !out.url.empty();
}

bool Report::WriteServerConfig(const fs::path& repoRoot, const ServerConfig& cfg) {
  std::string sec = "<server>\n";
  sec += "<url>" + xesc(cfg.url) + "</url>\n";
  if (cfg.skipCertVerify) sec += "<skip_cert_verify>1</skip_cert_verify>\n";
  sec += "</server>\n";
  return UpdateSectionInBst(repoRoot, "<server>", "</server>", sec);
}

bool Report::SaveAgentToken(const fs::path& repoRoot, const std::string& token) {
  (void)repoRoot;
  (void)token;
  return true;
}

bool Report::ClearServerConfig(const fs::path& repoRoot) {
  return UpdateSectionInBst(repoRoot, "<server>", "</server>", "");
}

// ---------------------------------------------------------------------------
// Live activity push (fire-and-forget)
// ---------------------------------------------------------------------------

static std::string activity_to_json(const Report::ActivityEvent& ev) {
  std::ostringstream o;
  o << "{\"operation\":\"" << jesc(ev.operation)
    << "\",\"status\":\"" << jesc(ev.status)
    << "\",\"machine\":\"" << jesc(ev.machine)
    << "\",\"volume\":\"" << jesc(ev.volume)
    << "\",\"plan_name\":\"" << jesc(ev.planName)
    << "\",\"plan_type\":\"" << jesc(ev.planType)
    << "\",\"phase\":\"" << jesc(ev.phase)
    << "\",\"timestamp\":\"" << jesc(ev.timestampUtc)
    << "\",\"bytes_processed\":" << ev.bytesProcessed
    << ",\"progress_pct\":" << ev.progressPct;
  if (!ev.errorMessage.empty())
    o << ",\"error\":\"" << jesc(ev.errorMessage) << "\"";
  o << "}";
  return o.str();
}

static void HttpPushActivityAsync(const std::string& serverUrl, const std::string& apiKey,
                                  const std::string& machineId, const std::string& agentToken,
                                  const std::string& jsonBody, bool skipCertVerify) {
  if (machineId.empty()) {
    Log::Warn("report", "activity push skipped: stable machine id unavailable");
    return;
  }
  std::thread([=]() {
    try {
    std::wstring wUrl = widen(serverUrl + "/api/activity");

    URL_COMPONENTSW uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {};
    wchar_t path[1024] = {};
    uc.lpszHostName = host;
    uc.dwHostNameLength = _countof(host);
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = _countof(path);
    if (!WinHttpCrackUrl(wUrl.c_str(), 0, 0, &uc)) return;

    HINTERNET hSession = WinHttpOpen(L"BSAFE-Agent/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return;

    DWORD secureProtocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
#if defined(WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3)
    secureProtocols |= WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
#endif
    WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &secureProtocols, sizeof(secureProtocols));

    HINTERNET hConnect = WinHttpConnect(hSession, host, uc.nPort, 0);
    if (!hConnect) { WinHttpCloseHandle(hSession); return; }

    DWORD reqFlags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"POST", path, nullptr,
                                            WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, reqFlags);
    if (!hRequest) { WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession); return; }

    if (uc.nScheme == INTERNET_SCHEME_HTTPS) {
      DWORD reqProtocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
#if defined(WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3)
      reqProtocols |= WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
#endif
      WinHttpSetOption(hRequest, WINHTTP_OPTION_SECURE_PROTOCOLS, &reqProtocols, sizeof(reqProtocols));
    }

    if (skipCertVerify && uc.nScheme == INTERNET_SCHEME_HTTPS) {
      DWORD secFlags = SECURITY_FLAG_IGNORE_UNKNOWN_CA
                     | SECURITY_FLAG_IGNORE_CERT_DATE_INVALID
                     | SECURITY_FLAG_IGNORE_CERT_CN_INVALID
                     | SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE;
      WinHttpSetOption(hRequest, WINHTTP_OPTION_SECURITY_FLAGS, &secFlags, sizeof(secFlags));
    }

    // Manager's /api/activity handler also runs require_agent_auth with
    // allowBootstrap=false; same X-Machine + X-Agent-Token contract.
    std::wstring headers = L"Content-Type: application/json\r\n";
    if (!apiKey.empty()) headers += L"X-Api-Key: " + widen(apiKey) + L"\r\n";
    if (!machineId.empty()) headers += L"X-Machine: " + widen(machineId) + L"\r\n";
    if (!agentToken.empty()) headers += L"X-Agent-Token: " + widen(agentToken) + L"\r\n";
    headers += L"X-Protocol-Version: " + std::to_wstring((long long)Report::kAgentProtocolVersion) + L"\r\n";

    WinHttpSendRequest(hRequest, headers.c_str(), (DWORD)headers.size(),
                       (LPVOID)jsonBody.data(), (DWORD)jsonBody.size(), (DWORD)jsonBody.size(), 0);
    WinHttpReceiveResponse(hRequest, nullptr);

    DWORD statusCode = 0, statusLen = sizeof(statusCode);
    WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusLen, WINHTTP_NO_HEADER_INDEX);
    if (statusCode >= 400) {
      Log::Warn("report", "activity push to /api/activity rejected with HTTP " + std::to_string(statusCode));
    }

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    } catch (const std::exception& ex) {
      Log::Warn("report", std::string("activity push: ") + ex.what());
    } catch (...) {
      Log::Warn("report", "activity push: unknown error");
    }
  }).detach();
}

void Report::PushActivityDirect(const ServerConfig& cfg, const ActivityEvent& ev) {
  if (cfg.url.empty()) return;
  try {
    const std::string machineId = get_stable_machine_id();
    if (machineId.empty()) return;
    ActivityEvent pushEv = ev;
    pushEv.machine = machineId;
    HttpPushActivityAsync(cfg.url, cfg.apiKey, machineId, cfg.agentToken,
                          activity_to_json(pushEv), cfg.skipCertVerify);
  } catch (...) {}
}

void Report::PushActivity(const fs::path& repoRoot, const ActivityEvent& ev) {
  try {
    if (repoRoot.empty()) return;
    ServerConfig cfg;
    if (!read_effective_server_config(repoRoot, cfg) || cfg.url.empty() || cfg.apiKey.empty()) return;
    PushActivityDirect(cfg, ev);
  } catch (...) {}
}

// ---------------------------------------------------------------------------
// Synchronous HTTP helper for command polling
// ---------------------------------------------------------------------------

struct SyncHttpResult {
  bool ok = false;
  DWORD statusCode = 0;
  std::string body;
};

static SyncHttpResult sync_http(const std::string& serverUrl, const std::string& apiKey,
                                const std::string& method, const std::string& endpoint,
                                const std::string& body, bool skipCertVerify,
                                const std::string& machineName = "",
                                const std::string& planName = "",
                                const std::string& agentToken = "") {
  SyncHttpResult r;
  std::wstring wUrl = widen(serverUrl + endpoint);

  URL_COMPONENTSW uc{};
  uc.dwStructSize = sizeof(uc);
  wchar_t host[256] = {};
  wchar_t path[1024] = {};
  uc.lpszHostName = host; uc.dwHostNameLength = _countof(host);
  uc.lpszUrlPath = path;  uc.dwUrlPathLength = _countof(path);
  if (!WinHttpCrackUrl(wUrl.c_str(), 0, 0, &uc)) return r;

  HINTERNET hSession = WinHttpOpen(L"BSAFE-Agent/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                   WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!hSession) return r;

  WinHttpSetTimeouts(hSession, 5000, 10000, 10000, 10000);
  DWORD sp = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
#if defined(WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3)
  sp |= WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
#endif
  WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &sp, sizeof(sp));

  HINTERNET hConn = WinHttpConnect(hSession, host, uc.nPort, 0);
  if (!hConn) { WinHttpCloseHandle(hSession); return r; }

  DWORD rf = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
  std::wstring wMethod = widen(method);
  HINTERNET hReq = WinHttpOpenRequest(hConn, wMethod.c_str(), path, nullptr,
                                      WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, rf);
  if (!hReq) { WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSession); return r; }

  if (uc.nScheme == INTERNET_SCHEME_HTTPS) {
    DWORD rp = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
#if defined(WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3)
    rp |= WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
#endif
    WinHttpSetOption(hReq, WINHTTP_OPTION_SECURE_PROTOCOLS, &rp, sizeof(rp));
  }
  if (skipCertVerify && uc.nScheme == INTERNET_SCHEME_HTTPS) {
    DWORD sf = SECURITY_FLAG_IGNORE_UNKNOWN_CA | SECURITY_FLAG_IGNORE_CERT_DATE_INVALID
             | SECURITY_FLAG_IGNORE_CERT_CN_INVALID | SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE;
    WinHttpSetOption(hReq, WINHTTP_OPTION_SECURITY_FLAGS, &sf, sizeof(sf));
  }

  std::wstring headers = L"Content-Type: application/json\r\n";
  if (!apiKey.empty()) headers += L"X-Api-Key: " + widen(apiKey) + L"\r\n";
  if (!machineName.empty()) headers += L"X-Machine: " + widen(machineName) + L"\r\n";
  if (!planName.empty()) headers += L"X-Plan: " + widen(planName) + L"\r\n";
  if (!agentToken.empty()) headers += L"X-Agent-Token: " + widen(agentToken) + L"\r\n";
  // SECURITY (D5): always advertise the wire protocol version this build speaks.
  headers += L"X-Protocol-Version: " + std::to_wstring((long long)Report::kAgentProtocolVersion) + L"\r\n";

  BOOL sent = WinHttpSendRequest(hReq, headers.c_str(), (DWORD)headers.size(),
    body.empty() ? WINHTTP_NO_REQUEST_DATA : (LPVOID)body.data(),
    (DWORD)body.size(), (DWORD)body.size(), 0);
  if (!sent) { WinHttpCloseHandle(hReq); WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSession); return r; }

  if (!WinHttpReceiveResponse(hReq, nullptr)) {
    WinHttpCloseHandle(hReq); WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSession); return r;
  }

  DWORD sc = 0, ss = sizeof(sc);
  WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                      WINHTTP_HEADER_NAME_BY_INDEX, &sc, &ss, WINHTTP_NO_HEADER_INDEX);
  r.statusCode = sc;

  // SAFETY (BENDOC Task 7): cap response body to defend against a
  // runaway or malicious server. Command-poll responses and result
  // acks are small JSON objects (a typical command result is well
  // under 64 KiB even when output is included); 4 MiB matches the cap
  // used by the license helpers and the agent's WinHTTP wrappers, so
  // an attacker can't OOM the agent by streaming an endless body
  // through a single command poll.
  constexpr size_t kMaxSyncRespBytes = 4 * 1024 * 1024;
  DWORD ba = 0;
  while (WinHttpQueryDataAvailable(hReq, &ba) && ba > 0) {
    if (r.body.size() >= kMaxSyncRespBytes) break;
    DWORD remaining = (DWORD)((std::min<size_t>)(ba, kMaxSyncRespBytes - r.body.size()));
    std::vector<char> buf(remaining);
    DWORD rd = 0;
    if (!WinHttpReadData(hReq, buf.data(), remaining, &rd)) break;
    if (rd == 0) break;
    r.body.append(buf.data(), rd);
  }
  r.ok = (sc == 200);

  WinHttpCloseHandle(hReq);
  WinHttpCloseHandle(hConn);
  WinHttpCloseHandle(hSession);
  return r;
}

// Tiny JSON array parser for command list
static std::vector<Report::RemoteCmd> parse_commands(const std::string& json) {
  std::vector<Report::RemoteCmd> out;
  // Quick parse of [{"id":"...","command":"...","args":"..."}, ...]
  size_t pos = 0;
  while (true) {
    size_t objStart = json.find('{', pos);
    if (objStart == std::string::npos) break;
    size_t objEnd = json.find('}', objStart);
    if (objEnd == std::string::npos) break;
    std::string obj = json.substr(objStart, objEnd - objStart + 1);

    Report::RemoteCmd c;
    // Extract "id":"value"
    auto getVal = [&](const char* key) -> std::string {
      std::string k = std::string("\"") + key + "\":\"";
      size_t p = obj.find(k);
      if (p == std::string::npos) return "";
      p += k.size();
      size_t e = obj.find('"', p);
      return (e != std::string::npos) ? obj.substr(p, e - p) : "";
    };
    c.id = getVal("id");
    c.command = getVal("command");
    c.args = getVal("args");
    c.planName = getVal("plan_name");
    if (!c.id.empty()) out.push_back(c);
    pos = objEnd + 1;
  }
  return out;
}

std::vector<Report::RemoteCmd> Report::PollCommands(const ServerConfig& cfg, const std::string& machine,
                                                    const std::string& planName) {
  SyncHttpResult r = sync_http(cfg.url, cfg.apiKey, "GET", "/api/commands/pending",
                               "", cfg.skipCertVerify, machine, planName, cfg.agentToken);
  if (!r.ok) return {};
  return parse_commands(r.body);
}

void Report::AckCommand(const ServerConfig& cfg, const std::string& machine, const std::string& cmdId) {
  sync_http(cfg.url, cfg.apiKey, "POST", "/api/commands/" + cmdId + "/ack",
            "{}", cfg.skipCertVerify, machine, "", cfg.agentToken);
}

void Report::ReportCommandResult(const ServerConfig& cfg, const std::string& machine,
                                 const std::string& cmdId,
                                 const std::string& status, const std::string& message) {
  // Audit H4: `status` was previously concatenated into the JSON
  // envelope without escaping while `message` was. Today callers
  // pass a small set of fixed tokens (completed/failed/...) but the
  // emitter must not assume that: a `"` or `\` smuggled in from a
  // future caller would either produce invalid JSON or open an
  // injection vector into manager-side parsers. Always escape.
  std::string body = "{\"status\":\"" + jesc(status) + "\",\"message\":\"" + jesc(message) + "\"}";
  sync_http(cfg.url, cfg.apiKey, "POST", "/api/commands/" + cmdId + "/result",
            body, cfg.skipCertVerify, machine, "", cfg.agentToken);
}

bool Report::UnregisterAgent(const ServerConfig& cfg, const std::string& repoPath,
                             const std::string& machine, const std::string& planName,
                             std::string& errorMsg) {
  if (cfg.url.empty()) {
    errorMsg = "Server URL is empty.";
    return false;
  }
  if (machine.empty()) {
    errorMsg = "Machine name is empty.";
    return false;
  }

  std::string body = "{\"machine\":\"" + jesc(machine) + "\",\"repo\":\"" + jesc(repoPath) +
                     "\",\"plan_name\":\"" + jesc(planName.empty() ? "default" : planName) + "\"}";
  SyncHttpResult r = sync_http(cfg.url, cfg.apiKey, "POST", "/api/unregister",
                               body, cfg.skipCertVerify, machine, "", cfg.agentToken);
  if (!r.ok) {
    errorMsg = "Server unregister request failed";
    if (r.statusCode != 0) errorMsg += " (HTTP " + std::to_string(r.statusCode) + ")";
    if (!r.body.empty()) errorMsg += ": " + r.body;
    return false;
  }
  return true;
}
