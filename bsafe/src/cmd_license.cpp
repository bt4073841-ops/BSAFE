#include "cmd_license.h"
#include "bsafe_common.h"
#include "bsafe_crypto.h"
#include "bsafe_license.h"
#include "bsafe_log.h"
#include "cmd_report.h"

#include <winhttp.h>
#pragma comment(lib, "winhttp.lib")

#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>

static void warn_if_tls_verify_disabled(const char* component, bool disabled) {
  if (!disabled) return;
  Log::Warn(component, "TLS certificate verification disabled via --dont-verify-cert (dev/test only).");
  std::cerr << "WARNING: TLS certificate verification is disabled (--dont-verify-cert). Dev/test only.\n";
}

int cmd_license_activate(const Args& args) {
  try {
    fs::path repoRoot(args.repo);
    if (args.licenseServerUrl.empty()) throw std::runtime_error("--license-server is required");
    if (args.licenseKey.empty()) throw std::runtime_error("--license-key is required");
    warn_if_tls_verify_disabled("license-activate", args.dontVerifyCert);

    std::string machineName = narrow(get_machine_name());
    std::string machineId = args.licenseMachineId.empty() ? machineName : args.licenseMachineId;

    License::Policy p;
    std::string err;
    if (!License::ActivateAndCache(repoRoot, args.licenseServerUrl, args.licenseKey, machineId, machineName,
                                   args.dontVerifyCert, err, &p)) {
      throw std::runtime_error(err);
    }

    std::cout << "License activated.\n"
              << "  Plan: " << p.planName << " (" << p.planId << ")\n"
              << "  Machine ID: " << p.machineId << "\n"
              << "  Max repo bytes: " << p.maxRepoBytes << "\n"
              << "  Features: remote=" << (p.canRemoteCommand ? "yes" : "no")
              << " bare_metal=" << (p.canBareMetal ? "yes" : "no")
              << " delta=" << (p.canDelta ? "yes" : "no")
              << " encryption=" << (p.canEncryption ? "yes" : "no") << "\n";
    return 0;
  } catch (const std::exception& ex) {
    Log::Error("license-activate", ex.what());
    std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}

int cmd_license_refresh(const Args& args) {
  try {
    fs::path repoRoot(args.repo);
    warn_if_tls_verify_disabled("license-refresh", args.dontVerifyCert);
    License::Policy p;
    std::string err;
    if (!License::RefreshAndCache(repoRoot, args.licenseServerUrl, args.dontVerifyCert, err, &p)) {
      throw std::runtime_error(err);
    }
    std::cout << "License refreshed.\n"
              << "  Plan: " << p.planName << " (" << p.planId << ")\n"
              << "  Token expiry: " << p.tokenExpiryUtc << "\n";
    return 0;
  } catch (const std::exception& ex) {
    Log::Error("license-refresh", ex.what());
    std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}

int cmd_license_status(const Args& args) {
  try {
    fs::path repoRoot(args.repo);
    License::Policy p;
    if (!License::ReadCachedPolicy(repoRoot, p)) {
      std::cout << "No activated machine license cache found. Using default Free Home policy.\n";
      p = License::Policy{};
    }
    std::cout << "License status\n"
              << "  Activated: " << (p.activated ? "yes" : "no") << "\n"
              << "  Plan: " << p.planName << " (" << p.planId << ")\n"
              << "  Server: " << p.serverUrl << "\n"
              << "  Machine ID: " << p.machineId << "\n"
              << "  Max repo bytes: " << p.maxRepoBytes << "\n"
              << "  Features: remote=" << (p.canRemoteCommand ? "yes" : "no")
              << " bare_metal=" << (p.canBareMetal ? "yes" : "no")
              << " delta=" << (p.canDelta ? "yes" : "no")
              << " encryption=" << (p.canEncryption ? "yes" : "no") << "\n";
    if (!p.tokenExpiryUtc.empty()) std::cout << "  Token expiry: " << p.tokenExpiryUtc << "\n";
    return 0;
  } catch (const std::exception& ex) {
    Log::Error("license-status", ex.what());
    std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}

int cmd_license_clear_cache(const Args&) {
  try {
    std::string err;
    if (!License::ClearCachedPolicy(err)) throw std::runtime_error(err);
    std::cout << "Machine license cache cleared from registry.\n";
    return 0;
  } catch (const std::exception& ex) {
    Log::Error("license-clear-cache", ex.what());
    std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}

int cmd_license_load_emergency(const Args& args) {
  try {
    if (args.repo.empty()) throw std::runtime_error("--repo is required.");
    fs::path repoRoot(args.repo);
    std::string err;
    if (!License::LoadEmergencyTokenAndCache(repoRoot, args.emergencyTokenSource, err)) {
      throw std::runtime_error(err);
    }
    std::cout << "Emergency token loaded into license cache. Ready for offline use.\n";
    return 0;
  } catch (const std::exception& ex) {
    Log::Error("license-load-emergency", ex.what());
    std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}

static std::string narrow(const std::wstring& w) {
  if (w.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  std::string s(n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
  return s;
}

static std::wstring widen(const std::string& s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
  std::wstring w(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
  return w;
}

int cmd_license_upload_emergency(const Args& args) {
  try {
    if (args.repo.empty()) throw std::runtime_error("--repo is required.");
    fs::path repoRoot(args.repo);
    fs::path tokenPath = repoRoot / "bsafe-emergency.token";
    std::ifstream in(tokenPath, std::ios::binary);
    if (!in) throw std::runtime_error("No emergency token file at " + narrow(tokenPath.wstring()) + ". Generate one from your Account page and place it in the repo.");
    std::string fileContent((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    if (fileContent.empty()) throw std::runtime_error("Emergency token file is empty.");
    if (fileContent.find("BSAFE_EMERGENCY_TOKEN") != 0) throw std::runtime_error("Invalid emergency token format.");

    Report::ServerConfig cfg;
    if (!read_machine_server_config(cfg) || cfg.url.empty() || cfg.apiKey.empty()) {
      throw std::runtime_error("No Manager configured. Run: bsafe set-server --server-url <url> --api-key <key>");
    }

    std::string machine = narrow(get_machine_name());
    if (machine.empty()) throw std::runtime_error("Could not determine machine name.");

    std::string machineEncoded;
    for (unsigned char c : machine) {
      if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.') {
        machineEncoded += (char)c;
      } else {
        char buf[4];
        sprintf_s(buf, "%%%02X", c);
        machineEncoded += buf;
      }
    }

    std::string tokenB64 = base64_encode(reinterpret_cast<const uint8_t*>(fileContent.data()), fileContent.size());

    std::string repoNarrow = narrow(args.repo);
    std::ostringstream json;
    json << "{\"repoPath\":\"";
    for (unsigned char c : repoNarrow) {
      if (c == '\\') json << "\\\\";
      else if (c == '"') json << "\\\"";
      else json << (char)c;
    }
    json << "\",\"tokenFile\":\"" << tokenB64 << "\"}";
    std::string body = json.str();

    std::wstring wUrl = widen(cfg.url + "/api/machines/" + machineEncoded + "/emergency-token");
    URL_COMPONENTSW uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {};
    wchar_t path[1024] = {};
    uc.lpszHostName = host;
    uc.dwHostNameLength = _countof(host);
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = _countof(path);
    if (!WinHttpCrackUrl(wUrl.c_str(), 0, 0, &uc)) {
      throw std::runtime_error("Invalid Manager URL.");
    }

    HINTERNET hSession = WinHttpOpen(L"BSAFE-Agent/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) throw std::runtime_error("WinHttpOpen failed.");
    WinHttpSetTimeouts(hSession, 5000, 10000, 10000, 10000);
    DWORD sp = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
    WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &sp, sizeof(sp));

    HINTERNET hConn = WinHttpConnect(hSession, host, uc.nPort, 0);
    if (!hConn) { WinHttpCloseHandle(hSession); throw std::runtime_error("WinHttpConnect failed."); }

    DWORD reqFlags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hReq = WinHttpOpenRequest(hConn, L"POST", path, nullptr,
                                        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, reqFlags);
    if (!hReq) { WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSession); throw std::runtime_error("WinHttpOpenRequest failed."); }

    std::wstring wKey = widen(cfg.apiKey);
    std::string hdr = "Content-Type: application/json\r\nx-api-key: " + cfg.apiKey + "\r\n";
    std::wstring wHdr = widen(hdr);
    std::string bodyUtf8 = body;
    std::vector<char> bodyVec(bodyUtf8.begin(), bodyUtf8.end());

    if (uc.nScheme == INTERNET_SCHEME_HTTPS && cfg.skipCertVerify) {
      DWORD secFlags = SECURITY_FLAG_IGNORE_UNKNOWN_CA | SECURITY_FLAG_IGNORE_CERT_CN_INVALID | SECURITY_FLAG_IGNORE_CERT_DATE_INVALID;
      WinHttpSetOption(hReq, WINHTTP_OPTION_SECURITY_FLAGS, &secFlags, sizeof(secFlags));
    }

    BOOL sent = WinHttpSendRequest(hReq, wHdr.c_str(), (DWORD)wHdr.size(),
                                  bodyVec.data(), (DWORD)bodyVec.size(), (DWORD)bodyVec.size(), 0);
    if (!sent) {
      WinHttpCloseHandle(hReq); WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSession);
      throw std::runtime_error("WinHttpSendRequest failed.");
    }
    if (!WinHttpReceiveResponse(hReq, nullptr)) {
      WinHttpCloseHandle(hReq); WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSession);
      throw std::runtime_error("WinHttpReceiveResponse failed.");
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX);

    std::vector<char> respBuf;
    DWORD ba = 0;
    while (WinHttpQueryDataAvailable(hReq, &ba) && ba > 0) {
      respBuf.resize(respBuf.size() + ba);
      DWORD rd = 0;
      WinHttpReadData(hReq, respBuf.data() + respBuf.size() - ba, ba, &rd);
    }
    WinHttpCloseHandle(hReq);
    WinHttpCloseHandle(hConn);
    WinHttpCloseHandle(hSession);

    if (statusCode != 200 && statusCode != 201) {
      std::string errMsg(respBuf.begin(), respBuf.end());
      throw std::runtime_error("Manager returned HTTP " + std::to_string(statusCode) + (errMsg.empty() ? "" : ": " + errMsg.substr(0, 200)));
    }

    std::cout << "Emergency token uploaded to Manager for " << machine << ".\n";

    License::Policy cached;
    if (License::ReadCachedPolicy(repoRoot, cached) && !cached.serverUrl.empty() && !cached.licenseKey.empty()) {
      std::ostringstream licJson;
      licJson << "{\"licenseKey\":\"";
      for (unsigned char c : cached.licenseKey) {
        if (c == '\\') licJson << "\\\\";
        else if (c == '"') licJson << "\\\"";
        else licJson << (char)c;
      }
      licJson << "\",\"machineId\":\"";
      for (unsigned char c : machine) {
        if (c == '\\') licJson << "\\\\";
        else if (c == '"') licJson << "\\\"";
        else licJson << (char)c;
      }
      std::string repoNarrow2 = narrow(args.repo);
      licJson << "\",\"repoPath\":\"";
      for (unsigned char c : repoNarrow2) {
        if (c == '\\') licJson << "\\\\";
        else if (c == '"') licJson << "\\\"";
        else licJson << (char)c;
      }
      licJson << "\",\"tokenFile\":\"" << tokenB64 << "\"}";
      std::string licBody = licJson.str();
      std::wstring licUrl = widen(cached.serverUrl + "/api/licenses/emergency-token/upload");
      URL_COMPONENTSW licUc{};
      licUc.dwStructSize = sizeof(licUc);
      wchar_t licHost[256] = {};
      wchar_t licPath[1024] = {};
      licUc.lpszHostName = licHost;
      licUc.dwHostNameLength = _countof(licHost);
      licUc.lpszUrlPath = licPath;
      licUc.dwUrlPathLength = _countof(licPath);
      if (WinHttpCrackUrl(licUrl.c_str(), 0, 0, &licUc)) {
        HINTERNET hS2 = WinHttpOpen(L"BSAFE-Agent/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (hS2) {
          WinHttpSetTimeouts(hS2, 5000, 10000, 10000, 10000);
          DWORD sp2 = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
          WinHttpSetOption(hS2, WINHTTP_OPTION_SECURE_PROTOCOLS, &sp2, sizeof(sp2));
          HINTERNET hC2 = WinHttpConnect(hS2, licHost, licUc.nPort, 0);
          if (hC2) {
            DWORD reqF2 = (licUc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
            HINTERNET hR2 = WinHttpOpenRequest(hC2, L"POST", licPath, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, reqF2);
            if (hR2) {
              std::string hdr2 = "Content-Type: application/json\r\n";
              std::wstring wHdr2 = widen(hdr2);
              std::vector<char> bodyVec2(licBody.begin(), licBody.end());
              if (WinHttpSendRequest(hR2, wHdr2.c_str(), (DWORD)wHdr2.size(), bodyVec2.data(), (DWORD)bodyVec2.size(), (DWORD)bodyVec2.size(), 0)) {
                if (WinHttpReceiveResponse(hR2, nullptr)) {
                  DWORD st2 = 0, stSz2 = sizeof(st2);
                  WinHttpQueryHeaders(hR2, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &st2, &stSz2, WINHTTP_NO_HEADER_INDEX);
                  if (st2 == 200 || st2 == 201) std::cout << "Emergency token also uploaded to licensing server.\n";
                }
              }
              WinHttpCloseHandle(hR2);
            }
            WinHttpCloseHandle(hC2);
          }
          WinHttpCloseHandle(hS2);
        }
      }
    }

    return 0;
  } catch (const std::exception& ex) {
    Log::Error("license-upload-emergency", ex.what());
    std::cerr << "ERROR: " << ex.what() << "\n";
    return 2;
  }
}
