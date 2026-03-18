#include "bsafe_license.h"
#include "bsafe_common.h"
#include "bsafe_crypto.h"
#include "bsafe_format.h"
#include "bsafe_recovery.h"

#include <windows.h>
#include <winhttp.h>
#include <wincrypt.h>
#include <bcrypt.h>
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "crypt32.lib")

#include <fstream>
#include <sstream>
#include <vector>
#include <ctime>
#include <cstring>
#include <cstdlib>
#include <stdexcept>
#include <cctype>

namespace License {

namespace {

static constexpr const char* kEntIssuer = "BSAFE_Licensing_Server";
static constexpr const char* kEntAudience = "BSAFE_Agent";
static constexpr uint64_t kRefreshLeadSeconds = 12 * 3600;   // Refresh when within 12h of expiry (token valid 24h)
static constexpr uint64_t kGracePeriodSeconds = 7 * 24 * 3600;  // 7 days grace when server unreachable
static constexpr const char* kPeBackupPurpose = "pe_backup";
static constexpr const char* kOfflineEmergencyPurpose = "offline_emergency";
static constexpr const wchar_t* kLicenseRootKey = L"SOFTWARE\\BSAFE\\LicenseCache";
static constexpr const wchar_t* kLicenseMachineNode = L"Machine";

// Replace with your production licensing public key.
static const char* kLicensingPublicKeyPem = R"PEM(
-----BEGIN PUBLIC KEY-----
MIIBIjANBgkqhkiG9w0BAQEFAAOCAQ8AMIIBCgKCAQEAv0X4oQeQw2v7Q4H8nQmG
4GQeR8F0yQw7QkQq2HkNq6m2YH4kK4D7kK0X0C9+0gI7L1S4I2R8H6tM8zS3i+Xv
Y7X6G6n9J7h3hA6dQ7I6a9bP9n2Y7cYQ8R+0m3R8y2q5n8QfW5k8lN7l9C2gD4fQ
P4gC6xk5P3Q8r9m7T2q4U8k7H3l9v4m2L7y8Q6c9z2V7w3n5l8k1r4f7m2n9q3w6
g8l0m2q5r8t1v4x7z0c3f6h9j2k5n8q1w4e7r0t3y6u9i2o5p8a1s4d7f0g3h6j9
wQIDAQAB
-----END PUBLIC KEY-----
)PEM";

struct JwtParts {
  std::string headerB64;
  std::string payloadB64;
  std::vector<uint8_t> signature;
  std::string headerJson;
  std::string payloadJson;
};

static bool parse_entitlement_token(const std::string& token, Policy& out, std::string& errorOut,
                                    const std::string* publicKeyDerBase64Override, bool allowExpired);

static std::string json_escape(const std::string& s) {
  std::string o;
  o.reserve(s.size() + 8);
  for (unsigned char c : s) {
    switch (c) {
      case '\\': o += "\\\\"; break;
      case '"':  o += "\\\""; break;
      case '\b': o += "\\b"; break;
      case '\f': o += "\\f"; break;
      case '\n': o += "\\n"; break;
      case '\r': o += "\\r"; break;
      case '\t': o += "\\t"; break;
      default:
        if (c < 0x20) {
          char buf[7];
          sprintf_s(buf, "\\u%04x", (unsigned int)c);
          o += buf;
        } else {
          o.push_back((char)c);
        }
    }
  }
  return o;
}

static bool iequals_ascii(const std::string& a, const std::string& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    unsigned char ca = (unsigned char)a[i];
    unsigned char cb = (unsigned char)b[i];
    if (std::tolower(ca) != std::tolower(cb)) return false;
  }
  return true;
}

static std::string xuesc(const std::string& s) {
  std::string o;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '&') {
      if (s.compare(i, 5, "&amp;") == 0) { o += '&'; i += 4; }
      else if (s.compare(i, 4, "&lt;") == 0) { o += '<'; i += 3; }
      else if (s.compare(i, 4, "&gt;") == 0) { o += '>'; i += 3; }
      else if (s.compare(i, 6, "&quot;") == 0) { o += '"'; i += 5; }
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

static void trim(std::string& s) {
  while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
  size_t i = 0;
  while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
  if (i) s = s.substr(i);
}

static std::wstring machine_cache_subkey() {
  return std::wstring(kLicenseRootKey) + L"\\" + kLicenseMachineNode;
}

static bool reg_write_sz(HKEY h, const wchar_t* name, const std::string& valUtf8) {
  std::wstring v = widen(valUtf8);
  DWORD bytes = (DWORD)((v.size() + 1) * sizeof(wchar_t));
  LONG r = RegSetValueExW(h, name, 0, REG_SZ, (const BYTE*)v.c_str(), bytes);
  return r == ERROR_SUCCESS;
}

static bool reg_read_sz(HKEY h, const wchar_t* name, std::string& outUtf8) {
  outUtf8.clear();
  DWORD type = 0;
  DWORD bytes = 0;
  LONG r = RegGetValueW(h, nullptr, name, RRF_RT_REG_SZ, &type, nullptr, &bytes);
  if (r != ERROR_SUCCESS || bytes < sizeof(wchar_t)) return false;
  std::vector<wchar_t> buf((size_t)bytes / sizeof(wchar_t) + 1, 0);
  r = RegGetValueW(h, nullptr, name, RRF_RT_REG_SZ, &type, buf.data(), &bytes);
  if (r != ERROR_SUCCESS) return false;
  outUtf8 = narrow(buf.data());
  return true;
}

static bool open_machine_license_key(bool create, HKEY& outKey) {
  outKey = nullptr;
  const std::wstring sub = machine_cache_subkey();
  HKEY h = nullptr;

  LONG r = create
    ? RegCreateKeyExW(HKEY_LOCAL_MACHINE, sub.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE,
                      KEY_READ | KEY_WRITE, nullptr, &h, nullptr)
    : RegOpenKeyExW(HKEY_LOCAL_MACHINE, sub.c_str(), 0, KEY_READ, &h);
  if (r != ERROR_SUCCESS) return false;
  outKey = h;
  return true;
}

static bool clear_machine_cache_raw() {
  const std::wstring sub = machine_cache_subkey();
  LONG r = RegDeleteTreeW(HKEY_LOCAL_MACHINE, sub.c_str());
  return (r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND || r == ERROR_PATH_NOT_FOUND);
}

static bool read_cached_local_machine_name(std::string& out) {
  out.clear();
  HKEY h = nullptr;
  if (!open_machine_license_key(false, h) || !h) return false;
  bool ok = reg_read_sz(h, L"LocalMachineName", out);
  RegCloseKey(h);
  return ok;
}

static uint64_t read_last_successful_refresh_epoch() {
  HKEY h = nullptr;
  if (!open_machine_license_key(false, h) || !h) return 0;
  std::string s;
  bool ok = reg_read_sz(h, L"LastSuccessfulRefreshEpoch", s);
  RegCloseKey(h);
  if (!ok || s.empty()) return 0;
  uint64_t v = 0;
  for (char c : s) {
    if (c >= '0' && c <= '9') v = v * 10 + (uint64_t)(c - '0');
    else return 0;
  }
  return v;
}

static bool has_cached_license() {
  HKEY h = nullptr;
  if (!open_machine_license_key(false, h) || !h) return false;
  std::string token;
  bool ok = reg_read_sz(h, L"EntitlementToken", token);
  RegCloseKey(h);
  return ok && !token.empty();
}

static bool remove_license_section_from_bst(const fs::path& repoRoot) {
  std::string xml;
  if (!Recovery::ReadRepoDatabaseXml(repoRoot, xml)) return true;
  const std::string openTag = "<license>";
  const std::string closeTag = "</license>";
  size_t before = xml.find(openTag);
  size_t after = xml.find(closeTag, before == std::string::npos ? 0 : before);
  if (before == std::string::npos || after == std::string::npos) return true;
  after += closeTag.size();
  if (after < xml.size() && xml[after] == '\n') ++after;
  std::string newXml = xml.substr(0, before) + xml.substr(after);
  if (newXml.find("<bsafe>") == std::string::npos) return true;
  return Recovery::WriteRepoDatabaseXml(repoRoot, newXml);
}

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
      out += j[pos];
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

static bool jget_bool(const std::string& j, const char* key, bool dflt = false) {
  std::string n = std::string("\"") + key + "\":";
  size_t pos = j.find(n);
  if (pos == std::string::npos) return dflt;
  pos += n.size();
  while (pos < j.size() && j[pos] == ' ') ++pos;
  if (j.compare(pos, 4, "true") == 0) return true;
  if (j.compare(pos, 5, "false") == 0) return false;
  return dflt;
}

static int b64val(unsigned char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

static bool base64url_decode(const std::string& in, std::vector<uint8_t>& out) {
  std::string s = in;
  for (char& c : s) { if (c == '-') c = '+'; else if (c == '_') c = '/'; }
  while ((s.size() % 4) != 0) s.push_back('=');
  out.clear();
  int val = 0, valb = -8;
  for (unsigned char c : s) {
    if (c == '=') break;
    int d = b64val(c);
    if (d < 0) return false;
    val = (val << 6) + d;
    valb += 6;
    if (valb >= 0) {
      out.push_back((uint8_t)((val >> valb) & 0xFF));
      valb -= 8;
    }
  }
  return true;
}

static bool base64_standard_decode(const std::string& in, std::vector<uint8_t>& out) {
  std::string s = in;
  while ((s.size() % 4) != 0) s.push_back('=');
  out.clear();
  int val = 0, valb = -8;
  for (unsigned char c : s) {
    if (c == '=') break;
    int d = b64val(c);
    if (d < 0) return false;
    val = (val << 6) + d;
    valb += 6;
    if (valb >= 0) {
      out.push_back((uint8_t)((val >> valb) & 0xFF));
      valb -= 8;
    }
  }
  return true;
}

static bool sha256_hex_prefix(const uint8_t* data, size_t len, std::string& hexOut, size_t prefixLen = 32) {
  auto hash = sha256_bytes(data, len);
  std::string fullHex = hex_encode(hash.data(), hash.size());
  hexOut = fullHex.size() >= prefixLen ? fullHex.substr(0, prefixLen) : fullHex;
  return true;
}

static std::string epoch_to_iso_utc(uint64_t epoch) {
  if (epoch == 0) return "";
  time_t t = (time_t)epoch;
  std::tm tmv{};
  if (gmtime_s(&tmv, &t) != 0) return "";
  char buf[64];
  sprintf_s(buf, "%04d-%02d-%02dT%02d:%02d:%02dZ",
            tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
            tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
  return buf;
}

static uint64_t now_epoch() {
  return (uint64_t)time(nullptr);
}

static bool import_rsa_public_key_from_der(const std::vector<BYTE>& der, BCRYPT_KEY_HANDLE& keyOut, std::string& errorOut) {
  keyOut = nullptr;
  CERT_PUBLIC_KEY_INFO* pubInfo = nullptr;
  DWORD pubInfoLen = 0;
  if (!CryptDecodeObjectEx(X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, X509_PUBLIC_KEY_INFO,
                           der.data(), (DWORD)der.size(),
                           CRYPT_DECODE_ALLOC_FLAG, nullptr, &pubInfo, &pubInfoLen) || !pubInfo) {
    errorOut = "Failed parsing public key DER.";
    return false;
  }
  if (!CryptImportPublicKeyInfoEx2(X509_ASN_ENCODING, pubInfo, 0, nullptr, &keyOut) || !keyOut) {
    LocalFree(pubInfo);
    errorOut = "Failed importing public key for RSA verify.";
    return false;
  }
  LocalFree(pubInfo);
  return true;
}

static bool import_rsa_public_key(BCRYPT_KEY_HANDLE& keyOut, std::string& errorOut, const std::string* publicKeyDerBase64Override = nullptr) {
  keyOut = nullptr;
  if (publicKeyDerBase64Override && !publicKeyDerBase64Override->empty()) {
    DWORD derLen = 0;
    if (!CryptStringToBinaryA(publicKeyDerBase64Override->c_str(), 0, CRYPT_STRING_BASE64, nullptr, &derLen, nullptr, nullptr)) {
      errorOut = "Failed decoding server public key.";
      return false;
    }
    std::vector<BYTE> der(derLen);
    if (!CryptStringToBinaryA(publicKeyDerBase64Override->c_str(), 0, CRYPT_STRING_BASE64, der.data(), &derLen, nullptr, nullptr)) {
      errorOut = "Failed decoding server public key.";
      return false;
    }
    der.resize(derLen);
    return import_rsa_public_key_from_der(der, keyOut, errorOut);
  }

  DWORD derLen = 0;
  if (!CryptStringToBinaryA(kLicensingPublicKeyPem, 0, CRYPT_STRING_BASE64HEADER, nullptr, &derLen, nullptr, nullptr)) {
    errorOut = "Failed decoding embedded public key PEM.";
    return false;
  }
  std::vector<BYTE> der(derLen);
  if (!CryptStringToBinaryA(kLicensingPublicKeyPem, 0, CRYPT_STRING_BASE64HEADER, der.data(), &derLen, nullptr, nullptr)) {
    errorOut = "Failed decoding embedded public key PEM.";
    return false;
  }
  der.resize(derLen);
  return import_rsa_public_key_from_der(der, keyOut, errorOut);
}

static bool parse_jwt_parts(const std::string& token, JwtParts& out, std::string& errorOut) {
  size_t p1 = token.find('.');
  size_t p2 = (p1 == std::string::npos) ? std::string::npos : token.find('.', p1 + 1);
  if (p1 == std::string::npos || p2 == std::string::npos) {
    errorOut = "Bad entitlement token format.";
    return false;
  }
  out.headerB64 = token.substr(0, p1);
  out.payloadB64 = token.substr(p1 + 1, p2 - (p1 + 1));
  std::string sigB64 = token.substr(p2 + 1);
  std::vector<uint8_t> h, p;
  if (!base64url_decode(out.headerB64, h) || !base64url_decode(out.payloadB64, p)) {
    errorOut = "Failed decoding JWT header/payload.";
    return false;
  }
  if (!base64url_decode(sigB64, out.signature)) {
    errorOut = "Failed decoding JWT signature.";
    return false;
  }
  out.headerJson.assign((const char*)h.data(), h.size());
  out.payloadJson.assign((const char*)p.data(), p.size());
  return true;
}

static bool verify_rs256_signature(const std::string& token, const JwtParts& parts, std::string& errorOut,
                                   const std::string* publicKeyDerBase64Override = nullptr) {
  BCRYPT_KEY_HANDLE hKey = nullptr;
  if (!import_rsa_public_key(hKey, errorOut, publicKeyDerBase64Override)) return false;
  std::string signedInput = parts.headerB64 + "." + parts.payloadB64;
  auto hash = sha256_bytes((const uint8_t*)signedInput.data(), signedInput.size());
  BCRYPT_PKCS1_PADDING_INFO padInfo{};
  padInfo.pszAlgId = BCRYPT_SHA256_ALGORITHM;
  NTSTATUS st = BCryptVerifySignature(hKey, &padInfo, hash.data(), (ULONG)hash.size(),
                                      (PUCHAR)parts.signature.data(), (ULONG)parts.signature.size(),
                                      BCRYPT_PAD_PKCS1);
  BCryptDestroyKey(hKey);
  if (st != 0) {
    errorOut = "Entitlement token signature verification failed.";
    return false;
  }
  (void)token;
  return true;
}

static bool parse_policy_block(const std::string& payloadJson, Policy& out) {
  std::string policyBlock = jget_str(payloadJson, "policy");
  if (policyBlock.empty()) {
    size_t pp = payloadJson.find("\"policy\"");
    if (pp != std::string::npos) {
      size_t b = payloadJson.find('{', pp);
      size_t e = payloadJson.find('}', b == std::string::npos ? pp : b);
      if (b != std::string::npos && e != std::string::npos) policyBlock = payloadJson.substr(b, e - b + 1);
    }
  }
  if (policyBlock.empty()) return false;
  out.maxRepoBytes = jget_u64(policyBlock, "maxRepoBytes");
  out.canRemoteCommand = jget_bool(policyBlock, "canRemoteCommand", false);
  out.canBareMetal = jget_bool(policyBlock, "canBareMetal", false);
  out.canDelta = jget_bool(policyBlock, "canDelta", false);
  out.canEncryption = jget_bool(policyBlock, "canEncryption", false);
  return true;
}

static bool parse_entitlement_token(const std::string& token, Policy& out, std::string& errorOut,
                                    const std::string* publicKeyDerBase64Override = nullptr,
                                    bool allowExpired = false) {
  JwtParts parts{};
  if (!parse_jwt_parts(token, parts, errorOut)) return false;
  std::string alg = jget_str(parts.headerJson, "alg");
  if (alg != "RS256") {
    errorOut = "Unsupported entitlement algorithm: expected RS256.";
    return false;
  }
  if (!verify_rs256_signature(token, parts, errorOut, publicKeyDerBase64Override)) return false;

  std::string iss = jget_str(parts.payloadJson, "iss");
  std::string aud = jget_str(parts.payloadJson, "aud");
  std::string purpose = jget_str(parts.payloadJson, "purpose");
  uint64_t exp = jget_u64(parts.payloadJson, "exp");
  if (iss != kEntIssuer) { errorOut = "Entitlement token issuer mismatch."; return false; }
  if (aud != kEntAudience) { errorOut = "Entitlement token audience mismatch."; return false; }
  if (!allowExpired && purpose != kOfflineEmergencyPurpose && (exp == 0 || exp <= now_epoch())) {
    errorOut = "Entitlement token expired.";
    return false;
  }

  out.planId = jget_str(parts.payloadJson, "planId");
  out.planName = jget_str(parts.payloadJson, "planName");
  out.machineId = jget_str(parts.payloadJson, "machineId");
  out.licenseKey = jget_str(parts.payloadJson, "licenseKey");
  out.tokenExpiryEpoch = (purpose == kOfflineEmergencyPurpose) ? 0 : exp;
  out.tokenExpiryUtc = (purpose == kOfflineEmergencyPurpose) ? "" : epoch_to_iso_utc(exp);
  if (out.planId.empty()) out.planId = "free_home";
  if (out.planName.empty()) out.planName = "Free Home";
  if (!parse_policy_block(parts.payloadJson, out)) {
    errorOut = "Entitlement policy block missing.";
    return false;
  }
  return true;
}

static bool parse_emergency_token_jwt(const std::string& token, Policy& out, std::string& errorOut,
                                      const std::string* publicKeyDerBase64Override) {
  JwtParts parts{};
  if (!parse_jwt_parts(token, parts, errorOut)) return false;
  std::string alg = jget_str(parts.headerJson, "alg");
  if (alg != "RS256") {
    errorOut = "Unsupported emergency token algorithm: expected RS256.";
    return false;
  }
  if (!verify_rs256_signature(token, parts, errorOut, publicKeyDerBase64Override)) return false;

  std::string purpose = jget_str(parts.payloadJson, "purpose");
  if (purpose != kOfflineEmergencyPurpose) {
    errorOut = "Emergency token purpose mismatch.";
    return false;
  }
  std::string iss = jget_str(parts.payloadJson, "iss");
  std::string aud = jget_str(parts.payloadJson, "aud");
  if (iss != kEntIssuer) { errorOut = "Emergency token issuer mismatch."; return false; }
  if (aud != kEntAudience) { errorOut = "Emergency token audience mismatch."; return false; }
  (void)jget_u64(parts.payloadJson, "exp");  // emergency tokens have no exp; ignore

  out.planId = jget_str(parts.payloadJson, "planId");
  out.planName = jget_str(parts.payloadJson, "planName");
  out.machineId = jget_str(parts.payloadJson, "machineId");
  out.licenseKey = jget_str(parts.payloadJson, "licenseKey");
  out.tokenExpiryEpoch = 0;
  out.tokenExpiryUtc = "";
  if (out.planId.empty()) out.planId = "free_home";
  if (out.planName.empty()) out.planName = "Free Home";
  if (!parse_policy_block(parts.payloadJson, out)) {
    errorOut = "Emergency token policy block missing.";
    return false;
  }
  return true;
}

static bool read_token_source(const std::string& source, std::string& tokenOut, std::string& errorOut) {
  tokenOut.clear();
  if (source.empty()) {
    errorOut = "Missing PE backup capability token. Use --pe-backup-token <jwt|file:path|env:VAR>.";
    return false;
  }
  if (source.rfind("file:", 0) == 0) {
    std::string filePath = source.substr(5);
    std::ifstream in(filePath, std::ios::binary);
    if (!in) {
      errorOut = "Failed reading PE backup token file: " + filePath;
      return false;
    }
    tokenOut.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  } else if (source.rfind("env:", 0) == 0) {
    std::string envName = source.substr(4);
    if (envName.empty()) {
      errorOut = "Invalid PE backup token source. env: requires a variable name.";
      return false;
    }
    char* v = nullptr;
    size_t len = 0;
    if (_dupenv_s(&v, &len, envName.c_str()) != 0 || !v || !*v) {
      if (v) free(v);
      errorOut = "PE backup token environment variable not set: " + envName;
      return false;
    }
    tokenOut = v;
    free(v);
  } else {
    tokenOut = source;
  }
  trim(tokenOut);
  if (tokenOut.empty()) {
    errorOut = "PE backup capability token is empty.";
    return false;
  }
  return true;
}

static bool http_post_json(const std::string& url, const std::string& body, bool skipCertVerify,
                           DWORD& statusOut, std::string& respBodyOut, std::string& errorOut) {
  statusOut = 0;
  respBodyOut.clear();
  if (url.size() > 4096) {
    errorOut = "License server URL is too long.";
    return false;
  }
  std::wstring wUrl = widen(url);
  URL_COMPONENTSW uc{};
  uc.dwStructSize = sizeof(uc);
  wchar_t host[256] = {};
  wchar_t path[1024] = {};
  uc.lpszHostName = host;
  uc.dwHostNameLength = _countof(host);
  uc.lpszUrlPath = path;
  uc.dwUrlPathLength = _countof(path);
  if (!WinHttpCrackUrl(wUrl.c_str(), 0, 0, &uc)) {
    errorOut = "Invalid license server URL.";
    return false;
  }
  if (uc.nScheme != INTERNET_SCHEME_HTTP && uc.nScheme != INTERNET_SCHEME_HTTPS) {
    errorOut = "Invalid license server URL scheme (must be http or https).";
    return false;
  }
  HINTERNET hSession = WinHttpOpen(L"BSAFE-Agent/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                   WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!hSession) { errorOut = "WinHttpOpen failed."; return false; }
  WinHttpSetTimeouts(hSession, 5000, 10000, 10000, 10000);
  DWORD sp = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
#if defined(WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3)
  sp |= WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
#endif
  WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &sp, sizeof(sp));
  HINTERNET hConn = WinHttpConnect(hSession, host, uc.nPort, 0);
  if (!hConn) { WinHttpCloseHandle(hSession); errorOut = "WinHttpConnect failed."; return false; }
  DWORD rf = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
  HINTERNET hReq = WinHttpOpenRequest(hConn, L"POST", path, nullptr,
                                      WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, rf);
  if (!hReq) { WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSession); errorOut = "WinHttpOpenRequest failed."; return false; }
  if (skipCertVerify && uc.nScheme == INTERNET_SCHEME_HTTPS) {
    DWORD secFlags = SECURITY_FLAG_IGNORE_UNKNOWN_CA
                   | SECURITY_FLAG_IGNORE_CERT_DATE_INVALID
                   | SECURITY_FLAG_IGNORE_CERT_CN_INVALID
                   | SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE;
    WinHttpSetOption(hReq, WINHTTP_OPTION_SECURITY_FLAGS, &secFlags, sizeof(secFlags));
  }
  std::wstring headers = L"Content-Type: application/json\r\n";
  BOOL sent = WinHttpSendRequest(hReq, headers.c_str(), (DWORD)headers.size(),
                                 (LPVOID)body.data(), (DWORD)body.size(), (DWORD)body.size(), 0);
  if (!sent) {
    DWORD err = GetLastError();
    WinHttpCloseHandle(hReq); WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSession);
    errorOut = "WinHttpSendRequest failed: " + std::to_string(err);
    return false;
  }
  if (!WinHttpReceiveResponse(hReq, nullptr)) {
    DWORD err = GetLastError();
    WinHttpCloseHandle(hReq); WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSession);
    errorOut = "WinHttpReceiveResponse failed: " + std::to_string(err);
    return false;
  }
  DWORD sc = 0, ss = sizeof(sc);
  WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                      WINHTTP_HEADER_NAME_BY_INDEX, &sc, &ss, WINHTTP_NO_HEADER_INDEX);
  statusOut = sc;
  DWORD ba = 0;
  while (WinHttpQueryDataAvailable(hReq, &ba) && ba > 0) {
    std::vector<char> buf(ba);
    DWORD rd = 0;
    WinHttpReadData(hReq, buf.data(), ba, &rd);
    respBodyOut.append(buf.data(), rd);
  }
  WinHttpCloseHandle(hReq);
  WinHttpCloseHandle(hConn);
  WinHttpCloseHandle(hSession);
  return true;
}

static bool http_get_text(const std::string& url, bool skipCertVerify,
                          DWORD& statusOut, std::string& respBodyOut, std::string& errorOut) {
  statusOut = 0;
  respBodyOut.clear();
  if (url.size() > 4096) {
    errorOut = "License server URL is too long.";
    return false;
  }
  std::wstring wUrl = widen(url);
  URL_COMPONENTSW uc{};
  uc.dwStructSize = sizeof(uc);
  wchar_t host[256] = {};
  wchar_t path[1024] = {};
  uc.lpszHostName = host;
  uc.dwHostNameLength = _countof(host);
  uc.lpszUrlPath = path;
  uc.dwUrlPathLength = _countof(path);
  if (!WinHttpCrackUrl(wUrl.c_str(), 0, 0, &uc)) {
    errorOut = "Invalid license server URL.";
    return false;
  }
  if (uc.nScheme != INTERNET_SCHEME_HTTP && uc.nScheme != INTERNET_SCHEME_HTTPS) {
    errorOut = "Invalid license server URL scheme (must be http or https).";
    return false;
  }
  HINTERNET hSession = WinHttpOpen(L"BSAFE-Agent/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                   WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!hSession) { errorOut = "WinHttpOpen failed."; return false; }
  WinHttpSetTimeouts(hSession, 5000, 10000, 10000, 10000);
  HINTERNET hConn = WinHttpConnect(hSession, host, uc.nPort, 0);
  if (!hConn) { WinHttpCloseHandle(hSession); errorOut = "WinHttpConnect failed."; return false; }
  DWORD rf = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
  HINTERNET hReq = WinHttpOpenRequest(hConn, L"GET", path, nullptr,
                                      WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, rf);
  if (!hReq) { WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSession); errorOut = "WinHttpOpenRequest failed."; return false; }
  if (skipCertVerify && uc.nScheme == INTERNET_SCHEME_HTTPS) {
    DWORD secFlags = SECURITY_FLAG_IGNORE_UNKNOWN_CA
                   | SECURITY_FLAG_IGNORE_CERT_DATE_INVALID
                   | SECURITY_FLAG_IGNORE_CERT_CN_INVALID
                   | SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE;
    WinHttpSetOption(hReq, WINHTTP_OPTION_SECURITY_FLAGS, &secFlags, sizeof(secFlags));
  }
  if (!WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                          WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
    DWORD err = GetLastError();
    WinHttpCloseHandle(hReq); WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSession);
    errorOut = "WinHttpSendRequest failed: " + std::to_string(err);
    return false;
  }
  if (!WinHttpReceiveResponse(hReq, nullptr)) {
    DWORD err = GetLastError();
    WinHttpCloseHandle(hReq); WinHttpCloseHandle(hConn); WinHttpCloseHandle(hSession);
    errorOut = "WinHttpReceiveResponse failed: " + std::to_string(err);
    return false;
  }
  DWORD sc = 0, ss = sizeof(sc);
  WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                      WINHTTP_HEADER_NAME_BY_INDEX, &sc, &ss, WINHTTP_NO_HEADER_INDEX);
  statusOut = sc;
  DWORD ba = 0;
  while (WinHttpQueryDataAvailable(hReq, &ba) && ba > 0) {
    std::vector<char> buf(ba);
    DWORD rd = 0;
    WinHttpReadData(hReq, buf.data(), ba, &rd);
    respBodyOut.append(buf.data(), rd);
  }
  WinHttpCloseHandle(hReq);
  WinHttpCloseHandle(hConn);
  WinHttpCloseHandle(hSession);
  return true;
}

static std::string join_url(const std::string& base, const char* path) {
  if (base.empty()) return "";
  if (!path || !*path) return base;
  if (base.back() == '/' && path[0] == '/') return base.substr(0, base.size() - 1) + path;
  if (base.back() != '/' && path[0] != '/') return base + "/" + path;
  return base + path;
}

static bool fetch_server_public_key_der_b64(const std::string& serverUrl, bool skipCertVerify,
                                            std::string& keyOut, std::string& errorOut) {
  keyOut.clear();
  DWORD status = 0;
  std::string resp;
  if (!http_get_text(join_url(serverUrl, "/api/licenses/public-key"), skipCertVerify, status, resp, errorOut)) return false;
  if (status != 200) {
    errorOut = "Could not get server public key (HTTP " + std::to_string(status) + ").";
    return false;
  }
  keyOut = jget_str(resp, "publicKeyDerBase64");
  trim(keyOut);
  if (keyOut.empty()) {
    errorOut = "Server public key response missing publicKeyDerBase64.";
    return false;
  }
  return true;
}

static bool write_cache(const fs::path& repoRoot, const Policy& p, const std::string& token,
                        const std::string& localMachineName, const std::string& serverPublicKeyDerB64) {
  HKEY h = nullptr;
  if (!open_machine_license_key(true, h) || !h) return false;
  bool ok = true;
  ok = ok && reg_write_sz(h, L"ServerUrl", p.serverUrl);
  ok = ok && reg_write_sz(h, L"LicenseKey", p.licenseKey);
  ok = ok && reg_write_sz(h, L"MachineId", p.machineId);
  ok = ok && reg_write_sz(h, L"EntitlementToken", token);
  ok = ok && reg_write_sz(h, L"LocalMachineName", localMachineName);
  ok = ok && reg_write_sz(h, L"LastSuccessfulRefreshEpoch", std::to_string(static_cast<unsigned long long>(now_epoch())));
  if (p.nextCheckAtEpoch > 0) ok = ok && reg_write_sz(h, L"NextCheckAtEpoch", std::to_string(static_cast<unsigned long long>(p.nextCheckAtEpoch)));
  if (!serverPublicKeyDerB64.empty()) ok = ok && reg_write_sz(h, L"ServerPublicKeyDerB64", serverPublicKeyDerB64);
  RegCloseKey(h);
  if (!ok) {
    // Do not leave partially-written cache values behind.
    (void)clear_machine_cache_raw();
    return false;
  }
  if (ok && !repoRoot.empty()) {
    // Best effort cleanup so tokens are no longer persisted in bsafe.bst.
    (void)remove_license_section_from_bst(repoRoot);
  }
  return ok;
}

static void set_default_policy(Policy& out) {
  out = Policy{};
}

static uint64_t iso_utc_to_epoch(const std::string& s) {
  std::tm tm{};
  if (!ParseIsoTimestamp(s, tm)) return 0;
  return (uint64_t)TimeUtcFromTm(tm);
}

static bool parse_activation_response(const std::string& resp, Policy& out, std::string& tokenOut, std::string& errorOut,
                                      const std::string* publicKeyDerBase64Override = nullptr) {
  tokenOut = jget_str(resp, "entitlementToken");
  if (tokenOut.empty()) {
    errorOut = "Activation response missing entitlementToken.";
    return false;
  }
  if (!parse_entitlement_token(tokenOut, out, errorOut, publicKeyDerBase64Override, false)) return false;
  std::string nextCheckAt = jget_str(resp, "nextCheckAt");
  if (!nextCheckAt.empty()) out.nextCheckAtEpoch = iso_utc_to_epoch(nextCheckAt);
  return true;
}

} // namespace

bool ReadCachedPolicy(const fs::path& repoRoot, Policy& out, bool allowExpired) {
  set_default_policy(out);
  {
    HKEY h = nullptr;
    if (open_machine_license_key(false, h) && h) {
      std::string serverUrl;
      std::string licenseKey;
      std::string machineId;
      std::string token;
      std::string keyDerB64;
      std::string nextCheckAtEpochStr;
      bool ok = reg_read_sz(h, L"ServerUrl", serverUrl) &&
                reg_read_sz(h, L"LicenseKey", licenseKey) &&
                reg_read_sz(h, L"MachineId", machineId) &&
                reg_read_sz(h, L"EntitlementToken", token);
      (void)reg_read_sz(h, L"ServerPublicKeyDerB64", keyDerB64);
      (void)reg_read_sz(h, L"NextCheckAtEpoch", nextCheckAtEpochStr);
      RegCloseKey(h);
      if (ok && !token.empty()) {
        Policy parsed{};
        std::string err;
        if (!parse_entitlement_token(token, parsed, err, keyDerB64.empty() ? nullptr : &keyDerB64, allowExpired)) return false;
        parsed.serverUrl = serverUrl;
        if (!licenseKey.empty()) parsed.licenseKey = licenseKey;
        if (!machineId.empty() && !parsed.machineId.empty() && machineId != parsed.machineId) return false;
        if (!nextCheckAtEpochStr.empty()) {
          uint64_t v = 0;
          for (char c : nextCheckAtEpochStr) {
            if (c >= '0' && c <= '9') v = v * 10 + (uint64_t)(c - '0');
            else break;
          }
          parsed.nextCheckAtEpoch = v;
        }
        out = parsed;
        out.activated = true;
        return true;
      }
    }
  }
  return false;
}

bool ActivateAndCache(const fs::path& repoRoot, const std::string& serverUrl,
                      const std::string& licenseKey, const std::string& machineId,
                      const std::string& machineName, bool skipCertVerify,
                      std::string& errorOut, Policy* outPolicy) {
  if (serverUrl.empty()) { errorOut = "--license-server is required."; return false; }
  if (licenseKey.empty()) { errorOut = "--license-key is required."; return false; }
  std::string mid = machineId.empty() ? machineName : machineId;
  if (mid.empty()) mid = "unknown-machine";
  std::string localMachineName = machineName.empty() ? "unknown-machine" : machineName;

  std::string body = "{\"licenseKey\":\"" + json_escape(licenseKey) + "\",\"machineId\":\"" + json_escape(mid) +
                     "\",\"machineName\":\"" + json_escape(localMachineName) + "\"}";
  DWORD status = 0;
  std::string resp;
  if (!http_post_json(serverUrl + "/api/licenses/activate", body, skipCertVerify, status, resp, errorOut)) return false;
  if (status != 200) {
    errorOut = "Activation failed (HTTP " + std::to_string(status) + ")";
    if (!resp.empty()) errorOut += ": " + resp;
    return false;
  }
  Policy p;
  set_default_policy(p);
  p.serverUrl = serverUrl;
  p.licenseKey = licenseKey;
  p.machineId = mid;
  std::string token;
  std::string serverKeyDerB64;
  std::string keyErr;
  (void)fetch_server_public_key_der_b64(serverUrl, skipCertVerify, serverKeyDerB64, keyErr);
  if (!parse_activation_response(resp, p, token, errorOut, serverKeyDerB64.empty() ? nullptr : &serverKeyDerB64)) return false;
  if (!write_cache(repoRoot, p, token, localMachineName, serverKeyDerB64)) {
    errorOut = "Failed to write license cache into registry.";
    return false;
  }
  if (outPolicy) *outPolicy = p;
  return true;
}

bool RefreshAndCache(const fs::path& repoRoot, const std::string& serverUrlOverride,
                     bool skipCertVerify, std::string& errorOut, Policy* outPolicy) {
  Policy cached;
  if (!ReadCachedPolicy(repoRoot, cached)) {
    errorOut = "No valid cached license found. Run license-activate first.";
    return false;
  }
  if (cached.serverUrl.empty() || cached.licenseKey.empty()) {
    errorOut = "Cached license is incomplete. Run license-activate again.";
    return false;
  }
  std::string currentMachineName = narrow(get_machine_name());
  if (currentMachineName.empty()) currentMachineName = "unknown-machine";
  // Refresh must use the same machineId used at activation time.
  // Activation records are keyed by machineId on the licensing server.
  std::string refreshMachineId = cached.machineId;
  if (refreshMachineId.empty()) refreshMachineId = currentMachineName;
  const std::string refreshServer = serverUrlOverride.empty() ? cached.serverUrl : serverUrlOverride;
  if (refreshServer.empty()) {
    errorOut = "No license server URL available. Use license-refresh --license-server <url>.";
    return false;
  }
  std::string body = "{\"licenseKey\":\"" + json_escape(cached.licenseKey) +
                     "\",\"machineId\":\"" + json_escape(refreshMachineId) + "\"}";
  DWORD status = 0;
  std::string resp;
  if (!http_post_json(refreshServer + "/api/licenses/refresh", body, skipCertVerify, status, resp, errorOut)) return false;
  if (status != 200) {
    errorOut = "Refresh failed (HTTP " + std::to_string(status) + ")";
    if (!resp.empty()) errorOut += ": " + resp;
    return false;
  }
  Policy p;
  set_default_policy(p);
  p.serverUrl = refreshServer;
  p.licenseKey = cached.licenseKey;
  p.machineId = refreshMachineId;
  std::string token;
  std::string serverKeyDerB64;
  std::string keyErr;
  (void)fetch_server_public_key_der_b64(refreshServer, skipCertVerify, serverKeyDerB64, keyErr);
  if (!parse_activation_response(resp, p, token, errorOut, serverKeyDerB64.empty() ? nullptr : &serverKeyDerB64)) return false;
  if (!write_cache(repoRoot, p, token, currentMachineName, serverKeyDerB64)) {
    errorOut = "Failed to update license cache in registry.";
    return false;
  }
  if (outPolicy) *outPolicy = p;
  return true;
}

bool ClearCachedPolicy(std::string& errorOut) {
  errorOut.clear();
  const bool ok = clear_machine_cache_raw();
  if (ok) return true;
  errorOut = "Failed to clear machine license cache from registry.";
  return false;
}

bool VerifyPeBackupCapability(const Args& args, std::string& errorOut) {
  std::string token;
  if (!read_token_source(args.peBackupTokenSource, token, errorOut)) return false;

  JwtParts parts{};
  if (!parse_jwt_parts(token, parts, errorOut)) return false;
  std::string alg = jget_str(parts.headerJson, "alg");
  if (alg != "RS256") {
    errorOut = "Unsupported PE capability algorithm: expected RS256.";
    return false;
  }
  if (!verify_rs256_signature(token, parts, errorOut)) return false;

  std::string iss = jget_str(parts.payloadJson, "iss");
  std::string aud = jget_str(parts.payloadJson, "aud");
  uint64_t exp = jget_u64(parts.payloadJson, "exp");
  std::string purpose = jget_str(parts.payloadJson, "purpose");

  if (iss != kEntIssuer) {
    errorOut = "PE backup capability issuer mismatch.";
    return false;
  }
  if (aud != kEntAudience) {
    errorOut = "PE backup capability audience mismatch.";
    return false;
  }
  if (exp == 0 || exp <= now_epoch()) {
    errorOut = "PE backup capability token expired.";
    return false;
  }
  if (purpose != kPeBackupPurpose) {
    errorOut = "PE backup capability purpose mismatch.";
    return false;
  }

  // Optional machine binding: if present in token, it must match this machine.
  std::string tokenMachineId = jget_str(parts.payloadJson, "machineId");
  if (!tokenMachineId.empty()) {
    std::string currentMachineId = narrow(get_machine_name());
    if (!currentMachineId.empty() && tokenMachineId != currentMachineId) {
      errorOut = "PE backup capability token is bound to a different machine.";
      return false;
    }
  }

  return true;
}

static bool paths_match_repo(const std::wstring& repoRoot, const std::string& tokenRepoPath) {
  if (tokenRepoPath.empty()) return false;
  std::wstring want = widen(tokenRepoPath);
  std::wstring have = fs::path(repoRoot).lexically_normal().wstring();
  want = fs::path(want).lexically_normal().wstring();
  while (!have.empty() && (have.back() == L'\\' || have.back() == L'/')) have.pop_back();
  while (!want.empty() && (want.back() == L'\\' || want.back() == L'/')) want.pop_back();
  if (have.empty() || want.empty()) return false;
  return _wcsicmp(have.c_str(), want.c_str()) == 0;
}

bool LoadEmergencyToken(const fs::path& repoRoot, const std::string& tokenSource,
                       Policy& out, std::string& errorOut) {
  set_default_policy(out);
  std::string fileContent;
  fs::path tokenPath;

  if (tokenSource.empty()) {
    tokenPath = repoRoot / "bsafe-emergency.token";
    std::ifstream in(tokenPath, std::ios::binary);
    if (!in) {
      errorOut = "No emergency token file found at " + narrow(tokenPath.wstring()) + ".";
      return false;
    }
    fileContent.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  } else if (tokenSource.rfind("file:", 0) == 0) {
    std::string p = tokenSource.substr(5);
    tokenPath = fs::path(widen(p));
    std::ifstream in(tokenPath, std::ios::binary);
    if (!in) {
      errorOut = "Failed reading emergency token file: " + p;
      return false;
    }
    fileContent.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  } else if (tokenSource.rfind("env:", 0) == 0) {
    std::string envName = tokenSource.substr(4);
    if (envName.empty()) {
      errorOut = "Invalid emergency token source. env: requires a variable name.";
      return false;
    }
    char* v = nullptr;
    size_t len = 0;
    if (_dupenv_s(&v, &len, envName.c_str()) != 0 || !v || !*v) {
      if (v) free(v);
      errorOut = "Emergency token environment variable not set: " + envName;
      return false;
    }
    fileContent = v;
    free(v);
  } else {
    errorOut = "Invalid emergency token source. Use file:path or env:VAR.";
    return false;
  }

  trim(fileContent);
  if (fileContent.empty()) {
    errorOut = "Emergency token file is empty.";
    return false;
  }

  if (fileContent.find("BSAFE_EMERGENCY_TOKEN") != 0) {
    errorOut = "Invalid emergency token format: missing header.";
    return false;
  }
  size_t sep1 = fileContent.find("---");
  if (sep1 == std::string::npos) {
    errorOut = "Invalid emergency token format: missing separator.";
    return false;
  }
  size_t payloadStart = sep1 + 3;
  while (payloadStart < fileContent.size() && (fileContent[payloadStart] == '\r' || fileContent[payloadStart] == '\n'))
    ++payloadStart;
  size_t sep2 = fileContent.find("---", payloadStart);
  if (sep2 == std::string::npos) {
    errorOut = "Invalid emergency token format: missing end separator.";
    return false;
  }
  std::string payloadB64 = fileContent.substr(payloadStart, sep2 - payloadStart);
  trim(payloadB64);

  std::vector<uint8_t> payloadBytes;
  if (!base64_standard_decode(payloadB64, payloadBytes)) {
    errorOut = "Failed decoding emergency token payload.";
    return false;
  }
  std::string payloadJson(payloadBytes.begin(), payloadBytes.end());

  std::string token = jget_str(payloadJson, "token");
  std::string accountSecret = jget_str(payloadJson, "accountSecret");
  std::string repoPath = jget_str(payloadJson, "repoPath");
  if (token.empty() || accountSecret.empty() || repoPath.empty()) {
    errorOut = "Emergency token payload missing token, accountSecret, or repoPath.";
    return false;
  }

  JwtParts jwtParts{};
  std::string jerr;
  if (!parse_jwt_parts(token, jwtParts, jerr)) {
    errorOut = "Invalid emergency token JWT: " + jerr;
    return false;
  }
  std::string accountBindingId = jget_str(jwtParts.payloadJson, "accountBindingId");
  if (accountBindingId.empty()) {
    errorOut = "Emergency token JWT missing accountBindingId.";
    return false;
  }

  std::string computedBinding;
  if (!sha256_hex_prefix((const uint8_t*)accountSecret.data(), accountSecret.size(), computedBinding, 32)) {
    errorOut = "Failed verifying account binding.";
    return false;
  }
  std::string wantId = accountBindingId.size() >= 32u ? accountBindingId.substr(0, 32) : accountBindingId;
  std::string gotId = computedBinding.size() >= 32u ? computedBinding.substr(0, 32) : computedBinding;
  if (!iequals_ascii(gotId, wantId)) {
    errorOut = "Emergency token account binding mismatch.";
    return false;
  }

  if (!paths_match_repo(repoRoot.wstring(), repoPath)) {
    errorOut = "Emergency token repo path does not match --repo.";
    return false;
  }

  Policy p;
  set_default_policy(p);
  if (!parse_emergency_token_jwt(token, p, errorOut, nullptr)) return false;
  p.activated = true;
  p.serverUrl = "";
  out = p;
  return true;
}

bool LoadEmergencyTokenAndCache(const fs::path& repoRoot, const std::string& tokenSource,
                                std::string& errorOut) {
  Policy p;
  if (!LoadEmergencyToken(repoRoot, tokenSource, p, errorOut)) return false;
  std::string fileContent;
  fs::path tokenPath;
  if (tokenSource.empty()) {
    tokenPath = repoRoot / "bsafe-emergency.token";
    std::ifstream in(tokenPath, std::ios::binary);
    if (!in) { errorOut = "Failed to re-read emergency token file."; return false; }
    fileContent.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  } else if (tokenSource.rfind("file:", 0) == 0) {
    std::string path = tokenSource.substr(5);
    std::ifstream in(fs::path(widen(path)), std::ios::binary);
    if (!in) { errorOut = "Failed to re-read emergency token file."; return false; }
    fileContent.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  } else if (tokenSource.rfind("env:", 0) == 0) {
    char* v = nullptr;
    size_t len = 0;
    if (_dupenv_s(&v, &len, tokenSource.substr(4).c_str()) != 0 || !v || !*v) {
      if (v) free(v);
      errorOut = "Emergency token environment variable not set.";
      return false;
    }
    fileContent = v;
    free(v);
  } else {
    errorOut = "Invalid emergency token source.";
    return false;
  }
  trim(fileContent);
  size_t sep1 = fileContent.find("---");
  if (sep1 == std::string::npos) { errorOut = "Invalid emergency token format."; return false; }
  size_t payloadStart = sep1 + 3;
  while (payloadStart < fileContent.size() && (fileContent[payloadStart] == '\r' || fileContent[payloadStart] == '\n'))
    ++payloadStart;
  size_t sep2 = fileContent.find("---", payloadStart);
  if (sep2 == std::string::npos) { errorOut = "Invalid emergency token format."; return false; }
  std::string payloadB64 = fileContent.substr(payloadStart, sep2 - payloadStart);
  trim(payloadB64);
  std::vector<uint8_t> payloadBytes;
  if (!base64_standard_decode(payloadB64, payloadBytes)) { errorOut = "Failed decoding payload."; return false; }
  std::string payloadJson(payloadBytes.begin(), payloadBytes.end());
  std::string token = jget_str(payloadJson, "token");
  if (token.empty()) { errorOut = "Emergency token payload missing token."; return false; }
  std::string machineName = narrow(get_machine_name());
  if (machineName.empty()) machineName = "unknown-machine";
  if (!write_cache(repoRoot, p, token, machineName, "")) {
    errorOut = "Failed to write license cache into registry.";
    return false;
  }
  return true;
}

bool EnforceCommandPolicy(const Args& args, std::string& errorOut, Policy* outPolicy) {
  Policy p;
  const fs::path repoRoot(args.repo);
  if (!ReadCachedPolicy(repoRoot, p, false)) {
    if (!args.repo.empty()) {
      std::string emgErr;
      std::string tokenSource = args.emergencyTokenSource;
      if (LoadEmergencyToken(repoRoot, tokenSource, p, emgErr)) {
        if (outPolicy) *outPolicy = p;
        return true;
      }
    }
    if (has_cached_license()) {
      std::string refErr;
      if (RefreshAndCache(repoRoot, "", args.dontVerifyCert, refErr, &p)) {
        if (outPolicy) *outPolicy = p;
        return true;
      }
      uint64_t lastRefresh = read_last_successful_refresh_epoch();
      Policy gracePolicy;
      if (lastRefresh == 0 && ReadCachedPolicy(repoRoot, gracePolicy, true)) {
        lastRefresh = (gracePolicy.tokenExpiryEpoch > 24 * 3600) ? (gracePolicy.tokenExpiryEpoch - 24 * 3600) : 0;
      }
      const uint64_t now = static_cast<uint64_t>(now_epoch());
      if (lastRefresh > 0 && (now - lastRefresh) < kGracePeriodSeconds && ReadCachedPolicy(repoRoot, p, true)) {
        std::string currentMachineName = narrow(get_machine_name());
        std::string cachedLocalMachineName;
        (void)read_cached_local_machine_name(cachedLocalMachineName);
        if (!cachedLocalMachineName.empty() && !currentMachineName.empty() &&
            !iequals_ascii(cachedLocalMachineName, currentMachineName)) {
          errorOut = "License cache belongs to another machine (" + cachedLocalMachineName + "). "
                     "Activate on this machine with license-activate, or clear the cache.";
          return false;
        }
        if (cachedLocalMachineName.empty() && p.activated && !p.machineId.empty() && !currentMachineName.empty() &&
            !iequals_ascii(currentMachineName, p.machineId)) {
          errorOut = "License is bound to another machine (ID in use: " + p.machineId + "). "
                     "Activate on this machine with license-activate, or revoke the other machine from the server.";
          return false;
        }
        if (outPolicy) *outPolicy = p;
        return true;
      }
      errorOut = "License expired and cannot reach server. Grace period (7 days) exceeded. "
                 "Reconnect to refresh, or run license-activate.";
      return false;
    }
    errorOut = "No machine license activated. Run: BSAFE.exe license-activate --license-server <url> --license-key <key>. "
               "For offline recovery, generate an emergency token from your Account page and place bsafe-emergency.token in the repo.";
    return false;
  }
  std::string currentMachineName = narrow(get_machine_name());
  std::string cachedLocalMachineName;
  (void)read_cached_local_machine_name(cachedLocalMachineName);
  if (!cachedLocalMachineName.empty() && !currentMachineName.empty() &&
      !iequals_ascii(cachedLocalMachineName, currentMachineName)) {
    errorOut = "License cache belongs to another machine (" + cachedLocalMachineName + "). "
               "Activate on this machine with license-activate, or clear the cache.";
    return false;
  }
  if (cachedLocalMachineName.empty() && p.activated && !p.machineId.empty() && !currentMachineName.empty() &&
      !iequals_ascii(currentMachineName, p.machineId)) {
    errorOut = "License is bound to another machine (ID in use: " + p.machineId + "). "
               "Activate on this machine with license-activate, or revoke the other machine from the server.";
    return false;
  }
  const uint64_t now = static_cast<uint64_t>(now_epoch());
  const bool shouldRefresh = (p.nextCheckAtEpoch > 0 && now >= p.nextCheckAtEpoch) ||
                             (p.nextCheckAtEpoch == 0 && p.tokenExpiryEpoch > 0 && p.tokenExpiryEpoch <= now + kRefreshLeadSeconds);
  if (shouldRefresh) {
    Policy refreshed;
    std::string refErr;
    if (RefreshAndCache(repoRoot, "", args.dontVerifyCert, refErr, &refreshed)) {
      p = refreshed;
    }
  }

  if (args.cmd == "poll-server" && !p.canRemoteCommand) {
    errorOut = "Current license does not allow remote command polling (poll-server).";
    return false;
  }

  if (args.cmd == "backup") {
    if (args.hasDisk && !p.canBareMetal) {
      errorOut = "Current license does not allow bare metal backup (--disk).";
      return false;
    }
    if (args.deltaBackup && !p.canDelta) {
      errorOut = "Current license does not allow delta backup (--delta).";
      return false;
    }
    if (args.encrypt && !p.canEncryption) {
      errorOut = "Current license does not allow encryption (--encrypt).";
      return false;
    }
    if (!args.repo.empty() && p.maxRepoBytes > 0) {
      uint64_t repoBytes = Recovery::GetRepoDirectorySizeBytes(fs::path(args.repo));
      if (repoBytes >= p.maxRepoBytes) {
        errorOut = "Repository size exceeds license limit (" + std::to_string(p.maxRepoBytes) + " bytes).";
        return false;
      }
    }
  }

  if (outPolicy) *outPolicy = p;
  return true;
}

} // namespace License
