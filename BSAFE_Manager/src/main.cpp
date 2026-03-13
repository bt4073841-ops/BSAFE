// BSAFE_Manager - Standalone management dashboard server (HTTPS)
// Receives reports from BSAFE agents and serves a web-based monitoring dashboard.
//
// Usage:
//   BSAFE_Manager.exe [--port N] [--bind ADDR] [--api-key KEY] [--data-dir PATH]
//                         [--cert FILE] [--cert-key FILE] [--cert-password PASS]
//                         [--no-tls]

#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "Ws2_32.lib")

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef SECURITY_WIN32
#define SECURITY_WIN32
#endif

#include <windows.h>
#include <wincrypt.h>
#include <security.h>
#include <schannel.h>
#include <objbase.h>
#pragma comment(lib, "Ole32.lib")
#pragma comment(lib, "Secur32.lib")
#pragma comment(lib, "Crypt32.lib")
#pragma comment(lib, "Ncrypt.lib")

#include <bcrypt.h>
#pragma comment(lib, "Bcrypt.lib")

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <queue>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "structured_log.h"

namespace fs = std::filesystem;

#ifndef BSAFE_VERSION_STR
#define BSAFE_VERSION_STR "0.0.0.1"
#endif
static constexpr const char* kVersion = BSAFE_VERSION_STR;

// ---------------------------------------------------------------------------
// Utility helpers
// ---------------------------------------------------------------------------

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

static std::string url_decode_component(const std::string& s) {
  auto hex = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
  };
  std::string out;
  out.reserve(std::min(s.size(), size_t(8192)));
  for (size_t i = 0; i < s.size() && out.size() < 8192; ++i) {
    if (s[i] == '%' && i + 2 < s.size()) {
      int hi = hex(s[i + 1]);
      int lo = hex(s[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out.push_back((char)((hi << 4) | lo));
        i += 2;
        continue;
      }
    }
    if (s[i] == '+') out.push_back(' ');
    else out.push_back(s[i]);
  }
  return out;
}

static std::string iso_utc_now() {
  SYSTEMTIME st;
  GetSystemTime(&st);
  char buf[64];
  sprintf_s(buf, "%04d-%02d-%02dT%02d:%02d:%02dZ",
            st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
  return buf;
}

static std::string iso_utc_now_safe() {
  // Filename-safe variant (dashes instead of colons)
  SYSTEMTIME st;
  GetSystemTime(&st);
  char buf[64];
  sprintf_s(buf, "%04d-%02d-%02dT%02d-%02d-%02dZ",
            st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
  return buf;
}

static bool normalize_iso_utc_seconds(const std::string& in, std::string& out) {
  std::string s = in;
  size_t b = 0;
  while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
  size_t e = s.size();
  while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
  s = s.substr(b, e - b);
  if (s.size() < 20) return false;
  if (s[4] != '-' || s[7] != '-' || s[10] != 'T' || s[13] != ':' || s[16] != ':') return false;
  size_t z = s.find('Z');
  if (z == std::string::npos || z < 19) return false;
  const int idx[] = {0,1,2,3,5,6,8,9,11,12,14,15,17,18};
  for (int i : idx) if (s[i] < '0' || s[i] > '9') return false;
  out = s.substr(0, 19) + "Z";
  return true;
}

static bool add_hours_to_iso_utc(const std::string& isoUtc, int hours, std::string& outIsoUtc) {
  std::string n;
  if (!normalize_iso_utc_seconds(isoUtc, n)) return false;
  SYSTEMTIME st{};
  st.wYear   = (WORD)atoi(n.substr(0, 4).c_str());
  st.wMonth  = (WORD)atoi(n.substr(5, 2).c_str());
  st.wDay    = (WORD)atoi(n.substr(8, 2).c_str());
  st.wHour   = (WORD)atoi(n.substr(11, 2).c_str());
  st.wMinute = (WORD)atoi(n.substr(14, 2).c_str());
  st.wSecond = (WORD)atoi(n.substr(17, 2).c_str());
  FILETIME ft{};
  if (!SystemTimeToFileTime(&st, &ft)) return false;
  ULARGE_INTEGER ui{};
  ui.LowPart = ft.dwLowDateTime;
  ui.HighPart = ft.dwHighDateTime;
  const LONGLONG ticksPerHour = 60LL * 60LL * 10000000LL;
  ui.QuadPart += (LONGLONG)hours * ticksPerHour;
  ft.dwLowDateTime = ui.LowPart;
  ft.dwHighDateTime = ui.HighPart;
  SYSTEMTIME o{};
  if (!FileTimeToSystemTime(&ft, &o)) return false;
  char buf[64];
  sprintf_s(buf, "%04d-%02d-%02dT%02d:%02d:%02dZ", o.wYear, o.wMonth, o.wDay, o.wHour, o.wMinute, o.wSecond);
  outIsoUtc = buf;
  return true;
}

static std::string trim_copy(const std::string& s) {
  size_t b = 0;
  while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
  size_t e = s.size();
  while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
  return s.substr(b, e - b);
}

static bool has_control_chars(const std::string& s) {
  for (unsigned char c : s) {
    if ((c < 0x20 && c != '\t' && c != '\n' && c != '\r') || c == 0x7f) return true;
  }
  return false;
}

static bool valid_text_field(const std::string& v, size_t maxLen, bool allowEmpty = false) {
  if (!allowEmpty && v.empty()) return false;
  if (v.size() > maxLen) return false;
  if (has_control_chars(v)) return false;
  return true;
}

static bool has_markup_chars(const std::string& s) {
  for (unsigned char c : s) {
    if (c == '<' || c == '>' || c == '"' || c == '\'' || c == '`') return true;
  }
  return false;
}

static bool valid_name_field(const std::string& v, size_t maxLen, bool allowEmpty = false) {
  if (!valid_text_field(v, maxLen, allowEmpty)) return false;
  if (has_markup_chars(v)) return false;
  return true;
}

static std::string ascii_lower_copy(const std::string& s) {
  std::string o = s;
  for (char& c : o) c = (char)tolower((unsigned char)c);
  return o;
}

static bool iequals_ascii(const std::string& a, const std::string& b) {
  return ascii_lower_copy(a) == ascii_lower_copy(b);
}

static std::vector<std::string> split_csv_tokens(const std::string& s) {
  std::vector<std::string> out;
  std::string cur;
  for (char ch : s) {
    if (ch == ',') {
      std::string t = trim_copy(cur);
      if (!t.empty()) out.push_back(t);
      cur.clear();
    } else {
      cur.push_back(ch);
    }
  }
  std::string t = trim_copy(cur);
  if (!t.empty()) out.push_back(t);
  return out;
}

static std::string normalize_role(const std::string& role) {
  std::string r = ascii_lower_copy(trim_copy(role));
  if (r == "superadmin" || r == "admin" || r == "operator" || r == "auditor" || r == "readonly" || r == "user") return r;
  return "user";
}

static bool role_can_manage_users(const std::string& role) {
  std::string r = normalize_role(role);
  return (r == "superadmin" || r == "admin");
}

static bool role_can_manage_groups(const std::string& role) {
  std::string r = normalize_role(role);
  return (r == "superadmin" || r == "admin");
}

static bool role_can_operate_agents(const std::string& role) {
  std::string r = normalize_role(role);
  return (r == "superadmin" || r == "admin" || r == "operator");
}

static std::string json_escape(const std::string& s) {
  std::string o;
  o.reserve(s.size() + 8);
  for (unsigned char c : s) {
    switch (c) {
      case '"':  o += "\\\""; break;
      case '\\': o += "\\\\"; break;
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

static void runtime_log(const fs::path& dataDir, const std::string& msg) {
  const std::string line = "[" + iso_utc_now() + "] " + msg;
  std::cout << line << "\n" << std::flush;
  BsafeStructuredLog::write_line(
      dataDir / "manager.log",
      BsafeStructuredLog::Level::Info,
      "manager",
      "runtime",
      msg);
}

static std::string gen_request_id() {
  BYTE rnd[8]{};
  BCryptGenRandom(nullptr, rnd, sizeof(rnd), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
  char hex[32];
  sprintf_s(hex, "%02x%02x%02x%02x%02x%02x%02x%02x", rnd[0], rnd[1], rnd[2], rnd[3], rnd[4], rnd[5], rnd[6], rnd[7]);
  return std::string("req-") + iso_utc_now_safe() + "-" + hex;
}

static void audit_event(const fs::path& dataDir,
                        const std::string& action,
                        const std::string& actor,
                        const std::string& target,
                        const std::string& outcome,
                        const std::string& requestId,
                        const std::string& detail) {
  const std::vector<std::pair<std::string, std::string>> fields = {
      {"action", action},
      {"actor", actor},
      {"target", target},
      {"outcome", outcome},
      {"request_id", requestId},
      {"detail", detail},
  };
  BsafeStructuredLog::write_line(
      dataDir / "audit.log",
      BsafeStructuredLog::Level::Info,
      "manager",
      "audit",
      "audit_event",
      fields);
}

static std::vector<BYTE> read_file_binary(const fs::path& p) {
  std::ifstream f(p, std::ios::binary | std::ios::ate);
  if (!f) return {};
  auto sz = f.tellg();
  f.seekg(0);
  std::vector<BYTE> buf((size_t)sz);
  f.read(reinterpret_cast<char*>(buf.data()), sz);
  return buf;
}

// ---------------------------------------------------------------------------
// Ctrl+C handler
// ---------------------------------------------------------------------------

static std::atomic<bool> g_cancel{false};
static std::atomic<int> g_activeClientHandlers{0};
static std::mutex g_userDbMtx;

static BOOL WINAPI console_handler(DWORD evt) {
  if (evt == CTRL_C_EVENT || evt == CTRL_BREAK_EVENT || evt == CTRL_CLOSE_EVENT) {
    g_cancel.store(true);
    return TRUE;
  }
  return FALSE;
}

// ---------------------------------------------------------------------------
// RunReport struct + JSON helpers
// ---------------------------------------------------------------------------

struct RunReport {
  std::string operation;
  std::string result;
  std::string machine;
  std::string volume;
  std::string planName;
  std::string planType;
  std::string manifest;
  std::string mode;
  std::string startedUtc;
  std::string finishedUtc;
  uint64_t durationSeconds = 0;
  uint64_t bytesProcessed = 0;
  uint64_t chunksNew = 0;
  uint64_t chunksReused = 0;
  uint64_t chunksOk = 0;
  uint64_t chunksBad = 0;
  uint64_t itemsDeleted = 0;
  uint64_t itemsKept = 0;
  std::string errorMessage;
  std::vector<std::string> warnings;
};

static std::string jget_str(const std::string& j, const char* key) {
  std::string needle = std::string("\"") + key + "\"";
  size_t pos = 0;
  while (pos < j.size()) {
    if (j[pos] == '"') {
      if (j.compare(pos, needle.size(), needle) == 0) {
        size_t colPos = pos + needle.size();
        while (colPos < j.size() && (j[colPos] == ' ' || j[colPos] == '\t')) ++colPos;
        if (colPos < j.size() && j[colPos] == ':') {
          ++colPos;
          while (colPos < j.size() && (j[colPos] == ' ' || j[colPos] == '\t')) ++colPos;
          if (colPos < j.size() && j[colPos] == '"') {
            ++colPos;
            std::string out;
            for (; colPos < j.size(); ++colPos) {
              if (j[colPos] == '\\' && colPos + 1 < j.size()) {
                ++colPos;
                switch (j[colPos]) {
                  case '"': out += '"'; break;
                  case '\\': out += '\\'; break;
                  case 'n': out += '\n'; break;
                  case 'r': out += '\r'; break;
                  case 't': out += '\t'; break;
                  default: out += '\\'; out += j[colPos]; break;
                }
              } else if (j[colPos] == '"') break;
              else out += j[colPos];
            }
            return out;
          }
          return "";
        }
      }
      ++pos;
      while (pos < j.size()) {
        if (j[pos] == '\\') { pos += 2; continue; }
        if (j[pos] == '"') { ++pos; break; }
        ++pos;
      }
    } else {
      ++pos;
    }
  }
  return "";
}

static uint64_t jget_u64(const std::string& j, const char* key) {
  std::string needle = std::string("\"") + key + "\"";
  size_t pos = 0;
  while (pos < j.size()) {
    if (j[pos] == '"') {
      if (j.compare(pos, needle.size(), needle) == 0) {
        size_t colPos = pos + needle.size();
        while (colPos < j.size() && (j[colPos] == ' ' || j[colPos] == '\t')) ++colPos;
        if (colPos < j.size() && j[colPos] == ':') {
          ++colPos;
          while (colPos < j.size() && j[colPos] == ' ') ++colPos;
          uint64_t v = 0;
          while (colPos < j.size() && j[colPos] >= '0' && j[colPos] <= '9') {
            v = v * 10 + (uint64_t)(j[colPos] - '0');
            ++colPos;
          }
          return v;
        }
      }
      ++pos;
      while (pos < j.size()) {
        if (j[pos] == '\\') { pos += 2; continue; }
        if (j[pos] == '"') { ++pos; break; }
        ++pos;
      }
    } else {
      ++pos;
    }
  }
  return 0;
}

static bool jget_bool(const std::string& j, const char* key, bool defaultValue = false) {
  std::string needle = std::string("\"") + key + "\"";
  size_t pos = 0;
  while (pos < j.size()) {
    if (j[pos] == '"') {
      if (j.compare(pos, needle.size(), needle) == 0) {
        size_t colPos = pos + needle.size();
        while (colPos < j.size() && (j[colPos] == ' ' || j[colPos] == '\t')) ++colPos;
        if (colPos < j.size() && j[colPos] == ':') {
          ++colPos;
          while (colPos < j.size() && (j[colPos] == ' ' || j[colPos] == '\t')) ++colPos;
          if (j.compare(colPos, 4, "true") == 0) return true;
          if (j.compare(colPos, 5, "false") == 0) return false;
          if (colPos < j.size() && j[colPos] == '"') {
            ++colPos;
            std::string out;
            while (colPos < j.size() && j[colPos] != '"') out.push_back(j[colPos++]);
            out = ascii_lower_copy(trim_copy(out));
            if (out == "true" || out == "1" || out == "yes") return true;
            if (out == "false" || out == "0" || out == "no") return false;
          }
          if (colPos < j.size() && j[colPos] >= '0' && j[colPos] <= '9') return j[colPos] != '0';
          return defaultValue;
        }
      }
      ++pos;
      while (pos < j.size()) {
        if (j[pos] == '\\') { pos += 2; continue; }
        if (j[pos] == '"') { ++pos; break; }
        ++pos;
      }
    } else {
      ++pos;
    }
  }
  return defaultValue;
}

static RunReport report_from_json(const std::string& j) {
  RunReport r;
  r.operation       = jget_str(j, "operation");
  r.result          = jget_str(j, "result");
  r.machine         = jget_str(j, "machine");
  r.volume          = jget_str(j, "volume");
  r.planName        = jget_str(j, "plan_name");
  r.planType        = jget_str(j, "plan_type");
  r.manifest        = jget_str(j, "manifest");
  r.mode            = jget_str(j, "mode");
  r.startedUtc      = jget_str(j, "started");
  r.finishedUtc     = jget_str(j, "finished");
  r.durationSeconds = jget_u64(j, "duration_seconds");
  r.bytesProcessed  = jget_u64(j, "bytes_processed");
  r.chunksNew       = jget_u64(j, "chunks_new");
  r.chunksReused    = jget_u64(j, "chunks_reused");
  r.chunksOk        = jget_u64(j, "chunks_ok");
  r.chunksBad       = jget_u64(j, "chunks_bad");
  r.itemsDeleted    = jget_u64(j, "items_deleted");
  r.itemsKept       = jget_u64(j, "items_kept");
  r.errorMessage    = jget_str(j, "error");
  return r;
}

// ---------------------------------------------------------------------------
// TLS certificate management
// ---------------------------------------------------------------------------

// Generate a self-signed cert, optionally save as PFX for reuse.
static PCCERT_CONTEXT generate_self_signed_cert(const fs::path& pfxSavePath, const std::wstring& pfxPassword = L"bsafe_internal") {
  // Encode subject name "CN=BSAFE Dashboard"
  std::wstring subject = L"CN=BSAFE Dashboard";
  DWORD encodedSize = 0;
  CertStrToNameW(X509_ASN_ENCODING, subject.c_str(), CERT_X500_NAME_STR, nullptr, nullptr, &encodedSize, nullptr);
  std::vector<BYTE> encodedName(encodedSize);
  CertStrToNameW(X509_ASN_ENCODING, subject.c_str(), CERT_X500_NAME_STR, nullptr, encodedName.data(), &encodedSize, nullptr);

  CERT_NAME_BLOB nameBlob{};
  nameBlob.cbData = encodedSize;
  nameBlob.pbData = encodedName.data();

  // Create an RSA 2048-bit key explicitly via NCrypt.
  // Using NCRYPT_OVERWRITE_KEY_FLAG so re-runs don't fail on existing container.
  NCRYPT_PROV_HANDLE hProv = 0;
  SECURITY_STATUS ss = NCryptOpenStorageProvider(&hProv, MS_KEY_STORAGE_PROVIDER, 0);
  if (ss != 0) {
    std::cerr << "ERROR: NCryptOpenStorageProvider failed: 0x" << std::hex << ss << std::dec << "\n";
    return nullptr;
  }

  NCRYPT_KEY_HANDLE hKey = 0;
  ss = NCryptCreatePersistedKey(hProv, &hKey, BCRYPT_RSA_ALGORITHM,
                                 L"BSAFE_Dashboard_SelfSigned", 0, NCRYPT_OVERWRITE_KEY_FLAG);
  if (ss != 0) {
    std::cerr << "ERROR: NCryptCreatePersistedKey failed: 0x" << std::hex << ss << std::dec << "\n";
    NCryptFreeObject(hProv);
    return nullptr;
  }

  DWORD keyLen = 2048;
  NCryptSetProperty(hKey, NCRYPT_LENGTH_PROPERTY, (PBYTE)&keyLen, sizeof(keyLen), 0);

  // Mark the key as exportable so we can save it to PFX
  DWORD exportPolicy = NCRYPT_ALLOW_EXPORT_FLAG | NCRYPT_ALLOW_PLAINTEXT_EXPORT_FLAG;
  NCryptSetProperty(hKey, NCRYPT_EXPORT_POLICY_PROPERTY, (PBYTE)&exportPolicy, sizeof(exportPolicy), 0);

  ss = NCryptFinalizeKey(hKey, 0);
  if (ss != 0) {
    std::cerr << "ERROR: NCryptFinalizeKey failed: 0x" << std::hex << ss << std::dec << "\n";
    NCryptFreeObject(hKey);
    NCryptFreeObject(hProv);
    return nullptr;
  }

  // Expiry: 10 years from now
  SYSTEMTIME stNow, stExpiry;
  GetSystemTime(&stNow);
  stExpiry = stNow;
  stExpiry.wYear += 10;

  // Algorithm: RSA SHA-256
  CRYPT_ALGORITHM_IDENTIFIER sigAlg{};
  sigAlg.pszObjId = const_cast<LPSTR>(szOID_RSA_SHA256RSA);

  // Generate the self-signed cert using the NCrypt key handle directly
  PCCERT_CONTEXT cert = CertCreateSelfSignCertificate(
      hKey, &nameBlob, 0, nullptr, &sigAlg, &stNow, &stExpiry, nullptr);

  if (!cert) {
    std::cerr << "ERROR: CertCreateSelfSignCertificate failed: " << GetLastError() << "\n";
    NCryptFreeObject(hKey);
    NCryptFreeObject(hProv);
    return nullptr;
  }

  // Associate the NCrypt key with the cert context so SChannel can find the private key
  CRYPT_KEY_PROV_INFO keyProvInfo{};
  keyProvInfo.pwszContainerName = const_cast<LPWSTR>(L"BSAFE_Dashboard_SelfSigned");
  keyProvInfo.pwszProvName = const_cast<LPWSTR>(MS_KEY_STORAGE_PROVIDER);
  keyProvInfo.dwProvType = 0;
  keyProvInfo.dwFlags = 0;
  keyProvInfo.dwKeySpec = 0;
  CertSetCertificateContextProperty(cert, CERT_KEY_PROV_INFO_PROP_ID, 0, &keyProvInfo);

  // Free NCrypt handles (the key is persisted in the provider, cert references it by name)
  NCryptFreeObject(hKey);
  NCryptFreeObject(hProv);

  // Save as PFX for reuse
  if (!pfxSavePath.empty()) {
    HCERTSTORE hStore = CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, 0, nullptr);
    if (hStore) {
      CertAddCertificateContextToStore(hStore, cert, CERT_STORE_ADD_ALWAYS, nullptr);
      CRYPT_DATA_BLOB pfxBlob{};
      if (PFXExportCertStoreEx(hStore, &pfxBlob, pfxPassword.c_str(), nullptr, EXPORT_PRIVATE_KEYS)) {
        pfxBlob.pbData = (BYTE*)LocalAlloc(LPTR, pfxBlob.cbData);
        if (pfxBlob.pbData && PFXExportCertStoreEx(hStore, &pfxBlob, pfxPassword.c_str(), nullptr, EXPORT_PRIVATE_KEYS)) {
          std::error_code ec;
          fs::create_directories(pfxSavePath.parent_path(), ec);
          std::ofstream f(pfxSavePath, std::ios::binary | std::ios::trunc);
          if (f) f.write(reinterpret_cast<char*>(pfxBlob.pbData), pfxBlob.cbData);
        }
        if (pfxBlob.pbData) LocalFree(pfxBlob.pbData);
      }
      CertCloseStore(hStore, 0);
    }
  }

  return cert;
}

static std::wstring load_or_generate_pfx_password(const fs::path& dataDir) {
  fs::path passPath = dataDir / "server.pfxkey";
  {
    std::ifstream f(passPath);
    if (f) {
      std::string s((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
      s.erase(s.find_last_not_of(" \t\r\n") + 1);
      if (s.size() >= 16) return std::wstring(s.begin(), s.end());
    }
  }
  BYTE rnd[24]{};
  BCryptGenRandom(nullptr, rnd, sizeof(rnd), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
  char hex[64]{};
  for (int i = 0; i < 24; ++i) sprintf_s(hex + i * 2, 3, "%02x", rnd[i]);
  std::string pw(hex, 48);
  std::error_code ec;
  fs::create_directories(dataDir, ec);
  std::ofstream f(passPath, std::ios::binary | std::ios::trunc);
  if (f) f << pw;
  return std::wstring(pw.begin(), pw.end());
}

// Load a cached self-signed PFX, or generate a new one.
static PCCERT_CONTEXT load_or_generate_self_signed(const fs::path& dataDir) {
  fs::path pfxPath = dataDir / "server.pfx";
  std::wstring pass = load_or_generate_pfx_password(dataDir);

  // Try loading existing PFX
  auto pfxData = read_file_binary(pfxPath);
  if (!pfxData.empty()) {
    CRYPT_DATA_BLOB blob{};
    blob.cbData = (DWORD)pfxData.size();
    blob.pbData = pfxData.data();
    HCERTSTORE hStore = PFXImportCertStore(&blob, pass.c_str(), CRYPT_EXPORTABLE | PKCS12_ALLOW_OVERWRITE_KEY);
    if (!hStore) hStore = PFXImportCertStore(&blob, L"bsafe_internal", CRYPT_EXPORTABLE | PKCS12_ALLOW_OVERWRITE_KEY);
    if (hStore) {
      PCCERT_CONTEXT cert = CertFindCertificateInStore(hStore, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING,
                                                        0, CERT_FIND_ANY, nullptr, nullptr);
      CertCloseStore(hStore, 0);
      if (cert) {
        std::cout << "  Loaded cached self-signed certificate from server.pfx\n";
        return cert;
      }
    }
  }

  // Generate new with random password
  std::cout << "  Generating self-signed certificate...\n";
  PCCERT_CONTEXT cert = generate_self_signed_cert(pfxPath, pass);
  if (cert) std::cout << "  Self-signed certificate saved to server.pfx\n";
  return cert;
}

// Load a PFX/P12 file.
static PCCERT_CONTEXT load_pfx_cert(const fs::path& pfxPath, const std::wstring& password) {
  auto pfxData = read_file_binary(pfxPath);
  if (pfxData.empty()) {
    std::cerr << "ERROR: Cannot read certificate file: " << narrow(pfxPath.wstring()) << "\n";
    return nullptr;
  }
  CRYPT_DATA_BLOB blob{};
  blob.cbData = (DWORD)pfxData.size();
  blob.pbData = pfxData.data();
  HCERTSTORE hStore = PFXImportCertStore(&blob, password.c_str(), CRYPT_EXPORTABLE);
  if (!hStore) {
    std::cerr << "ERROR: PFXImportCertStore failed (wrong password?): " << GetLastError() << "\n";
    return nullptr;
  }
  PCCERT_CONTEXT cert = CertFindCertificateInStore(hStore, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING,
                                                    0, CERT_FIND_ANY, nullptr, nullptr);
  CertCloseStore(hStore, 0); // safe: cert context is ref-counted independently
  if (!cert) {
    std::cerr << "ERROR: No certificate found in PFX file.\n";
    return nullptr;
  }
  return cert;
}

// Decode a PEM block (strip headers, base64 decode).
static std::vector<BYTE> decode_pem(const std::vector<BYTE>& pem) {
  DWORD derLen = 0;
  if (!CryptStringToBinaryA(reinterpret_cast<const char*>(pem.data()), (DWORD)pem.size(),
                            CRYPT_STRING_BASE64HEADER, nullptr, &derLen, nullptr, nullptr)) {
    return {};
  }
  std::vector<BYTE> der(derLen);
  CryptStringToBinaryA(reinterpret_cast<const char*>(pem.data()), (DWORD)pem.size(),
                        CRYPT_STRING_BASE64HEADER, der.data(), &derLen, nullptr, nullptr);
  der.resize(derLen);
  return der;
}

// Load PEM cert + PEM key, associate and return a cert context.
static PCCERT_CONTEXT load_pem_cert(const fs::path& certPath, const fs::path& keyPath) {
  auto certPem = read_file_binary(certPath);
  auto keyPem = read_file_binary(keyPath);
  if (certPem.empty()) { std::cerr << "ERROR: Cannot read PEM cert: " << narrow(certPath.wstring()) << "\n"; return nullptr; }
  if (keyPem.empty())  { std::cerr << "ERROR: Cannot read PEM key: " << narrow(keyPath.wstring()) << "\n"; return nullptr; }

  // Decode cert PEM to DER
  auto certDer = decode_pem(certPem);
  if (certDer.empty()) { std::cerr << "ERROR: Failed to decode PEM certificate.\n"; return nullptr; }

  // Decode key PEM to DER
  auto keyDer = decode_pem(keyPem);
  if (keyDer.empty()) { std::cerr << "ERROR: Failed to decode PEM key.\n"; return nullptr; }

  // Add cert to a memory store
  HCERTSTORE hStore = CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, 0, nullptr);
  if (!hStore) return nullptr;

  PCCERT_CONTEXT cert = nullptr;
  if (!CertAddEncodedCertificateToStore(hStore, X509_ASN_ENCODING, certDer.data(), (DWORD)certDer.size(),
                                         CERT_STORE_ADD_ALWAYS, &cert)) {
    std::cerr << "ERROR: CertAddEncodedCertificateToStore failed: " << GetLastError() << "\n";
    CertCloseStore(hStore, 0);
    return nullptr;
  }

  // Try decoding the key as PKCS#8 first, then PKCS#1 RSA
  BYTE* keyBlob = nullptr;
  DWORD keyBlobLen = 0;
  bool keyDecoded = false;

  // Try PKCS#8 (-----BEGIN PRIVATE KEY-----)
  CRYPT_PRIVATE_KEY_INFO* pkcs8 = nullptr;
  DWORD pkcs8Len = 0;
  if (CryptDecodeObjectEx(X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, PKCS_PRIVATE_KEY_INFO,
                           keyDer.data(), (DWORD)keyDer.size(),
                           CRYPT_DECODE_ALLOC_FLAG, nullptr, &pkcs8, &pkcs8Len) && pkcs8) {
    // Decode the inner RSA key blob
    if (CryptDecodeObjectEx(X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, CNG_RSA_PRIVATE_KEY_BLOB,
                             pkcs8->PrivateKey.pbData, pkcs8->PrivateKey.cbData,
                             CRYPT_DECODE_ALLOC_FLAG, nullptr, &keyBlob, &keyBlobLen)) {
      keyDecoded = true;
    }
    LocalFree(pkcs8);
  }

  // Try PKCS#1 RSA (-----BEGIN RSA PRIVATE KEY-----)
  if (!keyDecoded) {
    if (CryptDecodeObjectEx(X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, CNG_RSA_PRIVATE_KEY_BLOB,
                             keyDer.data(), (DWORD)keyDer.size(),
                             CRYPT_DECODE_ALLOC_FLAG, nullptr, &keyBlob, &keyBlobLen)) {
      keyDecoded = true;
    }
  }

  if (!keyDecoded) {
    std::cerr << "ERROR: Could not decode PEM private key (expected PKCS#8 or PKCS#1 RSA).\n";
    CertFreeCertificateContext(cert);
    CertCloseStore(hStore, 0);
    return nullptr;
  }

  // Import into CNG
  NCRYPT_PROV_HANDLE hProv = 0;
  NCRYPT_KEY_HANDLE hKey = 0;
  SECURITY_STATUS ss = NCryptOpenStorageProvider(&hProv, MS_KEY_STORAGE_PROVIDER, 0);
  if (ss != 0) {
    std::cerr << "ERROR: NCryptOpenStorageProvider failed: 0x" << std::hex << ss << std::dec << "\n";
    LocalFree(keyBlob);
    CertFreeCertificateContext(cert);
    CertCloseStore(hStore, 0);
    return nullptr;
  }

  ss = NCryptImportKey(hProv, 0, BCRYPT_RSAPRIVATE_BLOB, nullptr, &hKey, keyBlob, keyBlobLen, NCRYPT_OVERWRITE_KEY_FLAG);
  LocalFree(keyBlob);
  if (ss != 0) {
    std::cerr << "ERROR: NCryptImportKey failed: 0x" << std::hex << ss << std::dec << "\n";
    NCryptFreeObject(hProv);
    CertFreeCertificateContext(cert);
    CertCloseStore(hStore, 0);
    return nullptr;
  }

  // Associate the CNG key with the cert context (cert takes ownership of hKey)
  if (!CertSetCertificateContextProperty(cert, CERT_NCRYPT_KEY_HANDLE_PROP_ID, 0, &hKey)) {
    std::cerr << "ERROR: CertSetCertificateContextProperty failed: " << GetLastError() << "\n";
    NCryptFreeObject(hKey);
    NCryptFreeObject(hProv);
    CertFreeCertificateContext(cert);
    CertCloseStore(hStore, 0);
    return nullptr;
  }

  // hKey ownership transferred to cert context via CERT_NCRYPT_KEY_HANDLE_PROP_ID
  NCryptFreeObject(hProv);
  CertCloseStore(hStore, 0);
  return cert;
}

// ---------------------------------------------------------------------------
// SChannel TLS server
// ---------------------------------------------------------------------------
// Implementation follows Microsoft documentation:
//   - Creating an Schannel Security Context
//   - Extra Buffers Returned by Schannel
//   - DecryptMessage (Schannel)
//   - EncryptMessage (Schannel)
// ---------------------------------------------------------------------------

static bool send_all(SOCKET s, const char* buf, int len) {
  int sent = 0;
  while (sent < len) {
    int r = send(s, buf + sent, len - sent, 0);
    if (r <= 0) return false;
    sent += r;
  }
  return true;
}

static void free_out_buffers(SecBufferDesc& desc) {
  for (DWORD i = 0; i < desc.cBuffers; ++i) {
    if (desc.pBuffers[i].pvBuffer) {
      FreeContextBuffer(desc.pBuffers[i].pvBuffer);
      desc.pBuffers[i].pvBuffer = nullptr;
    }
  }
}

struct TlsServer {
  CredHandle cred{};
  bool valid = false;

  bool Init(PCCERT_CONTEXT cert) {
    SCHANNEL_CRED sc{};
    sc.dwVersion = SCHANNEL_CRED_VERSION;
    sc.cCreds = 1;
    sc.paCred = &cert;
    sc.grbitEnabledProtocols = SP_PROT_TLS1_2_SERVER | SP_PROT_TLS1_3_SERVER;
    sc.dwFlags = 0;

    TimeStamp ts;
    SECURITY_STATUS ss = AcquireCredentialsHandleW(
        nullptr, const_cast<SEC_WCHAR*>(UNISP_NAME_W),
        SECPKG_CRED_INBOUND, nullptr, &sc, nullptr, nullptr, &cred, &ts);
    if (ss != SEC_E_OK) {
      std::cerr << "ERROR: AcquireCredentialsHandle failed: 0x"
                << std::hex << ss << std::dec << "\n";
      return false;
    }
    valid = true;
    return true;
  }

  void Cleanup() {
    if (valid) FreeCredentialsHandle(&cred);
    valid = false;
  }
};

struct TlsConn {
  SOCKET sock = INVALID_SOCKET;
  CtxtHandle ctx{};
  SecPkgContext_StreamSizes sizes{};
  bool ctxValid = false;

  // Encrypted data buffer: data lives in [0, encLen). Capacity is enc.size().
  std::vector<BYTE> enc;
  int encLen = 0;

  // Decrypted plaintext buffer waiting to be served to callers.
  std::vector<BYTE> plain;
  int plainOff = 0;

  // Read encrypted data from the socket, appending to enc at encLen.
  // Returns bytes received, or <= 0 on error/close.
  int recvMore() {
    if (enc.size() - encLen < 4096)
      enc.resize(enc.size() + 16384);
    int n = recv(sock, reinterpret_cast<char*>(enc.data()) + encLen,
                 (int)(enc.size() - encLen), 0);
    if (n > 0) encLen += n;
    return n;
  }

  bool Handshake(TlsServer& server) {
    const DWORD ctxReq = ASC_REQ_STREAM | ASC_REQ_ALLOCATE_MEMORY | ASC_REQ_CONFIDENTIALITY;
    DWORD ctxAttr = 0;
    bool firstCall = true;

    enc.resize(16384);
    encLen = 0;

    for (;;) {
      if (g_cancel.load()) return false;

      if (encLen == 0 || firstCall) {
        if (recvMore() <= 0) return false;
      }

      if (firstCall && encLen >= 1 && enc[0] != 0x16) {
        return false;
      }

      SecBuffer inBuf[2];
      inBuf[0].BufferType = SECBUFFER_TOKEN;
      inBuf[0].cbBuffer = (DWORD)encLen;
      inBuf[0].pvBuffer = enc.data();
      inBuf[1].BufferType = SECBUFFER_EMPTY;
      inBuf[1].cbBuffer = 0;
      inBuf[1].pvBuffer = nullptr;
      SecBufferDesc inDesc = {SECBUFFER_VERSION, 2, inBuf};

      SecBuffer outBuf[3];
      outBuf[0].BufferType = SECBUFFER_TOKEN;
      outBuf[0].cbBuffer = 0;
      outBuf[0].pvBuffer = nullptr;
      outBuf[1].BufferType = SECBUFFER_ALERT;
      outBuf[1].cbBuffer = 0;
      outBuf[1].pvBuffer = nullptr;
      outBuf[2].BufferType = SECBUFFER_EMPTY;
      outBuf[2].cbBuffer = 0;
      outBuf[2].pvBuffer = nullptr;
      SecBufferDesc outDesc = {SECBUFFER_VERSION, 3, outBuf};

      SECURITY_STATUS ss = AcceptSecurityContext(
          &server.cred,
          firstCall ? nullptr : &ctx,
          &inDesc, ctxReq, 0,
          firstCall ? &ctx : nullptr,
          &outDesc, &ctxAttr, nullptr);

      if (outBuf[0].cbBuffer > 0 && outBuf[0].pvBuffer) {
        if (!send_all(sock, (const char*)outBuf[0].pvBuffer, (int)outBuf[0].cbBuffer)) {
          free_out_buffers(outDesc);
          return false;
        }
      }
      free_out_buffers(outDesc);

      if (ss == SEC_E_INCOMPLETE_MESSAGE) {
        if (recvMore() <= 0) return false;
        continue;
      }

      if (ss == SEC_E_OK || ss == SEC_I_CONTINUE_NEEDED) {
        firstCall = false;

        if (inBuf[1].BufferType == SECBUFFER_EXTRA && inBuf[1].cbBuffer > 0) {
          int extra = (int)inBuf[1].cbBuffer;
          memmove(enc.data(), enc.data() + encLen - extra, extra);
          encLen = extra;
        } else {
          encLen = 0;
        }

        if (ss == SEC_E_OK) {
          QueryContextAttributes(&ctx, SECPKG_ATTR_STREAM_SIZES, &sizes);
          ctxValid = true;
          return true;
        }
        if (encLen == 0) {
          if (recvMore() <= 0) return false;
        }
        continue;
      }

      if (ss == SEC_I_COMPLETE_AND_CONTINUE || ss == SEC_I_COMPLETE_NEEDED) {
        firstCall = false;
        CompleteAuthToken(&ctx, &outDesc);
        if (ss == SEC_I_COMPLETE_NEEDED) {
          QueryContextAttributes(&ctx, SECPKG_ATTR_STREAM_SIZES, &sizes);
          encLen = 0;
          ctxValid = true;
          return true;
        }
        encLen = 0;
        if (recvMore() <= 0) return false;
        continue;
      }

      {
        static std::atomic<int> suppressed{0};
        static std::atomic<time_t> lastLog{0};
        if (ss == (SECURITY_STATUS)0x80090327) {
          suppressed.fetch_add(1);
          time_t now = time(nullptr);
          if (now - lastLog.load() >= 300) {
            lastLog.store(now);
            int total = suppressed.exchange(0);
            if (total > 0)
              std::cerr << "[TLS] " << total << " benign handshake error(s) suppressed (browser connection noise)\n";
          }
        } else {
          std::cerr << "[TLS] Handshake failed: 0x" << std::hex << (unsigned long)ss << std::dec << "\n";
        }
      }
      return false;
    }
  }

  int Recv(char* buf, int len) {
    if (plainOff < (int)plain.size()) {
      int avail = (int)plain.size() - plainOff;
      int n = (std::min)(avail, len);
      memcpy(buf, plain.data() + plainOff, n);
      plainOff += n;
      if (plainOff == (int)plain.size()) {
        plain.clear();
        plainOff = 0;
      }
      return n;
    }

    for (;;) {
      if (encLen > 0) {
        SecBuffer decBuf[4];
        decBuf[0].BufferType = SECBUFFER_DATA;
        decBuf[0].cbBuffer = (DWORD)encLen;
        decBuf[0].pvBuffer = enc.data();
        decBuf[1].BufferType = SECBUFFER_EMPTY;
        decBuf[1].cbBuffer = 0;
        decBuf[1].pvBuffer = nullptr;
        decBuf[2].BufferType = SECBUFFER_EMPTY;
        decBuf[2].cbBuffer = 0;
        decBuf[2].pvBuffer = nullptr;
        decBuf[3].BufferType = SECBUFFER_EMPTY;
        decBuf[3].cbBuffer = 0;
        decBuf[3].pvBuffer = nullptr;
        SecBufferDesc desc = {SECBUFFER_VERSION, 4, decBuf};

        SECURITY_STATUS ss = DecryptMessage(&ctx, &desc, 0, nullptr);

        if (ss == SEC_E_OK) {
          BYTE* data = nullptr;
          DWORD dataLen = 0;
          BYTE* extra = nullptr;
          DWORD extraLen = 0;
          for (int i = 0; i < 4; ++i) {
            if (decBuf[i].BufferType == SECBUFFER_DATA && decBuf[i].cbBuffer > 0) {
              data = (BYTE*)decBuf[i].pvBuffer;
              dataLen = decBuf[i].cbBuffer;
            }
            if (decBuf[i].BufferType == SECBUFFER_EXTRA && decBuf[i].cbBuffer > 0) {
              extra = (BYTE*)decBuf[i].pvBuffer;
              extraLen = decBuf[i].cbBuffer;
            }
          }

          int copyNow = (std::min)((int)dataLen, len);
          if (data && copyNow > 0) memcpy(buf, data, copyNow);
          if (data && (int)dataLen > copyNow) {
            plain.assign(data + copyNow, data + dataLen);
            plainOff = 0;
          }

          if (extra && extraLen > 0) {
            memmove(enc.data(), extra, extraLen);
            encLen = (int)extraLen;
          } else {
            encLen = 0;
          }

          return (copyNow > 0) ? copyNow : 0;
        }

        if (ss == SEC_E_INCOMPLETE_MESSAGE) {
          // Need more encrypted bytes from socket.
        } else if (ss == SEC_I_CONTEXT_EXPIRED) {
          return 0;
        } else {
          return -1;
        }
      }

      if (recvMore() <= 0)
        return (encLen > 0) ? -1 : 0;
    }
  }

  int Send(const char* buf, int len) {
    int totalSent = 0;
    while (totalSent < len) {
      DWORD chunk = (DWORD)(len - totalSent);
      if (sizes.cbMaximumMessage > 0 && chunk > sizes.cbMaximumMessage)
        chunk = sizes.cbMaximumMessage;

      DWORD totalLen = sizes.cbHeader + chunk + sizes.cbTrailer;
      std::vector<BYTE> ioBuf(totalLen);
      memcpy(ioBuf.data() + sizes.cbHeader, buf + totalSent, chunk);

      SecBuffer sBuf[4];
      sBuf[0].BufferType = SECBUFFER_STREAM_HEADER;
      sBuf[0].cbBuffer = sizes.cbHeader;
      sBuf[0].pvBuffer = ioBuf.data();
      sBuf[1].BufferType = SECBUFFER_DATA;
      sBuf[1].cbBuffer = chunk;
      sBuf[1].pvBuffer = ioBuf.data() + sizes.cbHeader;
      sBuf[2].BufferType = SECBUFFER_STREAM_TRAILER;
      sBuf[2].cbBuffer = sizes.cbTrailer;
      sBuf[2].pvBuffer = ioBuf.data() + sizes.cbHeader + chunk;
      sBuf[3].BufferType = SECBUFFER_EMPTY;
      sBuf[3].cbBuffer = 0;
      sBuf[3].pvBuffer = nullptr;
      SecBufferDesc desc = {SECBUFFER_VERSION, 4, sBuf};

      SECURITY_STATUS ss = EncryptMessage(&ctx, 0, &desc, 0);
      if (ss != SEC_E_OK) return -1;

      DWORD wireLen = sBuf[0].cbBuffer + sBuf[1].cbBuffer + sBuf[2].cbBuffer;
      if (!send_all(sock, (const char*)ioBuf.data(), (int)wireLen)) return -1;
      totalSent += (int)chunk;
    }
    return len;
  }

  void Close() {
    if (ctxValid) {
      DeleteSecurityContext(&ctx);
      ctxValid = false;
    }
  }
};

struct Connection {
  SOCKET sock = INVALID_SOCKET;
  TlsConn* tls = nullptr;

  int Recv(char* buf, int len) {
    if (tls) return tls->Recv(buf, len);
    return recv(sock, buf, len, 0);
  }
  int Send(const char* buf, int len) {
    if (tls) return tls->Send(buf, len);
    return send(sock, buf, len, 0);
  }
};

// Replace embedded dashboard/login HTML large raw literals with runtime-loaded static files
static std::string load_static_file_prefer_datadir(const fs::path& dataDir, const std::string& name, const std::string& fallback) {
  std::error_code ec;
  fs::path p = dataDir / name;
  std::ifstream f;
  if (fs::exists(p, ec)) {
    f.open(p, std::ios::binary);
    if (f) return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  }
  // try packaged static path relative to current working directory
  fs::path p2 = fs::current_path() / "BSAFE_Manager" / "static" / name;
  f.clear();
  f.open(p2, std::ios::binary);
  if (f) return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  return fallback;
}

static const std::string kDashboardHtmlFallback =
  "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>BSAFE Dashboard</title></head><body>Dashboard HTML file missing.</body></html>\n";
static const std::string kLoginHtmlFallback =
  "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>BSAFE - Login</title></head><body>Login HTML file missing.</body></html>\n";

// ---------------------------------------------------------------------------
// Login page
// ---------------------------------------------------------------------------

static const char* kLoginHtml = R"BSAFE_LOGIN(
<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>BSAFE - Login</title>
<style>
:root{--bg:#101224;--surface:#1a1e37;--surface2:#161930;--border:rgba(80,90,165,.18);--text:#c8d2e6;--muted:#828caa;--accent:#3b82f6;--green:#34d399;--red:#f87171;--font:system-ui,-apple-system,sans-serif}
*{margin:0;padding:0;box-sizing:border-box}
body{background:var(--bg);color:var(--text);font-family:var(--font);min-height:100vh;display:flex;align-items:center;justify-content:center}
.login-box{background:var(--surface);border:1px solid var(--border);border-radius:12px;padding:2.5rem;width:100%;max-width:380px}
.login-box h1{font-size:1.5rem;margin-bottom:.25rem;color:#fff}
.login-box .sub{color:var(--muted);font-size:.875rem;margin-bottom:1.5rem}
label{display:block;font-size:.8rem;color:var(--muted);text-transform:uppercase;letter-spacing:.04em;margin-bottom:.35rem}
input[type="text"],input[type="password"]{width:100%;padding:.6rem .75rem;background:#121428;border:1px solid var(--border);border-radius:6px;color:var(--text);font-size:.9rem;margin-bottom:1rem;outline:none}
input:focus{border-color:var(--accent)}
.pw-wrap{position:relative;display:block}.pw-wrap input{padding-right:2.75rem}
.pw-toggle-btn{position:absolute;right:.5rem;top:50%;transform:translateY(-50%);background:transparent;border:0;cursor:pointer;padding:.35rem;color:var(--muted);border-radius:.25rem}
.pw-toggle-btn:hover{color:var(--text)}
.pw-toggle-btn svg{width:20px;height:20px;display:block}
.pw-toggle-btn .pw-icon-off{display:none}
.pw-wrap.pw-visible .pw-toggle-btn .pw-icon-on{display:none}
.pw-wrap.pw-visible .pw-toggle-btn .pw-icon-off{display:block}
button{width:100%;padding:.65rem;background:#223e78;color:#fff;border:1px solid rgba(59,130,246,.28);border-radius:6px;font-size:.9rem;font-weight:600;cursor:pointer}
button:hover{opacity:.9}
.error{color:var(--red);font-size:.85rem;margin-bottom:1rem;display:none}
.change-pw{display:none}
.btn-secondary{margin-top:.6rem;background:#121428;color:var(--text);border:1px solid var(--border)}
</style>
</head>
<body>
<div class="login-box">
  <h1>BSAFE</h1>
  <div class="sub">Management Server Login</div>
  <div class="error" id="err"></div>
  <div id="loginForm">
    <label>Username</label>
    <input type="text" id="user" autofocus>
    <label>Password</label>
    <div class="pw-wrap"><input type="password" id="pass"></div>
    <button onclick="doLogin()">Sign In</button>
  </div>
  <div class="change-pw" id="changePwForm">
    <div class="sub" style="color:var(--accent)">You must change your password before continuing.</div>
    <label>New Password</label>
    <div class="pw-wrap"><input type="password" id="newPw1"></div>
    <label>Confirm New Password</label>
    <div class="pw-wrap"><input type="password" id="newPw2"></div>
    <button onclick="doChangePw()">Change Password</button>
    <button class="btn-secondary" onclick="backToLogin()">Back to Login</button>
  </div>
</div>
<script>
const $=id=>document.getElementById(id);
function showErr(msg){const e=$('err');e.textContent=msg;e.style.display='block'}
function hideErr(){$('err').style.display='none'}
function backToLogin(){
  hideErr();
  $('newPw1').value='';
  $('newPw2').value='';
  $('changePwForm').style.display='none';
  $('loginForm').style.display='block';
  $('user').focus();
}

function initPwToggles(){
  var eyeOn='<svg class="pw-icon-on" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M1 12s4-8 11-8 11 8 11 8-4 8-11 8-11-8-11-8z"/><circle cx="12" cy="12" r="3"/></svg>';
  var eyeOff='<svg class="pw-icon-off" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M17.94 17.94A10.07 10.07 0 0112 20c-7 0-11-8-11-8a18.45 18.45 0 015.06-5.94M9.9 4.24A9.12 9.12 0 0112 4c7 0 11 8 11 8a18.5 18.5 0 01-2.16 3.19m-6.72-1.07a3 3 0 11-4.24-4.24"/><line x1="1" y1="1" x2="23" y2="23"/></svg>';
  document.querySelectorAll('.pw-wrap').forEach(function(w){if(w.querySelector('.pw-toggle-btn'))return;var i=w.querySelector('input[type="password"]');if(!i)return;var b=document.createElement('button');b.type='button';b.className='pw-toggle-btn';b.setAttribute('aria-label','Show password');b.setAttribute('title','Show password');b.innerHTML=eyeOn+eyeOff;b.onclick=function(){var v=i.type==='text';i.type=v?'password':'text';w.classList.toggle('pw-visible',!v);b.setAttribute('aria-label',v?'Show password':'Hide password');b.setAttribute('title',v?'Show password':'Hide password');};w.appendChild(b);});
}
initPwToggles();
$('pass').addEventListener('keydown',e=>{if(e.key==='Enter')doLogin()});
$('newPw2').addEventListener('keydown',e=>{if(e.key==='Enter')doChangePw()});

async function doLogin(){
  hideErr();
  const user=$('user').value.trim(), pass=$('pass').value;
  if(!user||!pass){showErr('Enter username and password.');return}
  try{
    const r=await fetch('/auth/login',{method:'POST',headers:{'Content-Type':'application/json'},
      body:JSON.stringify({username:user,password:pass})});
    const j=await r.json();
    if(!r.ok){showErr(j.error||'Login failed.');return}
    if(j.mustChangePassword){
      $('loginForm').style.display='none';
      $('changePwForm').style.display='block';
      return;
    }
    window.location.href='/';
  }catch(e){showErr('Connection error.')}
}

async function doChangePw(){
  hideErr();
  const p1=$('newPw1').value, p2=$('newPw2').value;
  if(!p1||p1.length<8){showErr('Password must be at least 8 characters.');return}
  if(p1!==p2){showErr('Passwords do not match.');return}
  try{
    const r=await fetch('/auth/change-password',{method:'POST',headers:{'Content-Type':'application/json'},
      body:JSON.stringify({newPassword:p1})});
    const j=await r.json();
    if(!r.ok){showErr(j.error||'Failed to change password.');return}
    window.location.href='/';
  }catch(e){showErr('Connection error.')}
}
</script>
</body>
</html>
)BSAFE_LOGIN";

// ---------------------------------------------------------------------------
// Embedded dashboard HTML
// ---------------------------------------------------------------------------

// Split into two literals to stay under MSVC string literal limit (~16380 chars).
static const std::string kDashboardHtml = std::string(R"BSAFE_DASHBOARD(
<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>BSAFE Dashboard</title>
<style>
:root{--bg:#101224;--surface:#161a2e;--surface2:#161930;--border:rgba(45,90,105,.45);--border-solid:#2d5a69;--text:#d4dce8;--muted:#8a94a8;--accent:#3b82f6;--accent-soft:rgba(59,130,246,.15);--green:#34d399;--yellow:#fbbf24;--red:#f87171;--font:system-ui,-apple-system,sans-serif}
*{margin:0;padding:0;box-sizing:border-box}
body{background:var(--bg);color:var(--text);font-family:var(--font);line-height:1.5;min-height:100vh}
.header{background:var(--surface2);border-bottom:1px solid var(--border);padding:1rem 2rem;display:flex;align-items:center;gap:1rem}
.header h1{font-size:1.25rem;font-weight:600;color:#fff}
.header .version{color:var(--muted);font-size:.875rem}
.header .refresh{margin-left:auto;color:var(--muted);font-size:.75rem;min-width:200px;text-align:right;display:inline-block}
.header .quickjoin{color:var(--muted);font-size:.75rem;display:flex;gap:.35rem;align-items:center;max-width:48vw;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.header .quickjoin code{background:var(--surface);border:1px solid var(--border);border-radius:4px;padding:.15rem .35rem;color:var(--text)}
.content{padding:1.5rem 2rem;max-width:1400px;margin:0 auto}
.cards{display:grid;grid-template-columns:repeat(auto-fill,minmax(200px,1fr));gap:1rem;margin-bottom:1.5rem}
.card{background:var(--surface);border:1px solid var(--border);border-radius:10px;padding:1.25rem 1.35rem;transition:border-color .2s,box-shadow .2s}
.card:hover{border-color:var(--border-solid)}
.card h3{font-size:.75rem;color:var(--muted);text-transform:uppercase;letter-spacing:.06em;margin-bottom:.5rem}
.card .value{font-size:1.75rem;font-weight:700}
.card .sub{font-size:.78rem;color:var(--muted);margin-top:.25rem}
.status-ok{color:var(--green)}.status-warn{color:var(--yellow)}.status-fail{color:var(--red)}
.machines{margin-bottom:1.5rem}
.machines h2{font-size:1.05rem;margin-bottom:.75rem;color:#fff}
.machine-grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(300px,1fr));gap:.75rem}
.machine-card{background:var(--surface);border:1px solid var(--border);border-radius:10px;padding:1rem 1.15rem;display:flex;gap:.85rem;align-items:flex-start;cursor:pointer;transition:border-color .2s,box-shadow .2s}
.machine-card:hover{box-shadow:0 0 0 1px var(--accent);border-color:var(--accent);background:rgba(22,26,46,.95)}
.machine-card.mc-running{border-color:var(--green);box-shadow:0 0 10px rgba(52,211,153,.12)}
.machine-card.mc-failure{border-color:var(--red);box-shadow:0 0 10px rgba(248,113,113,.12)}
.machine-card.mc-cancelled{border-color:var(--yellow);box-shadow:0 0 10px rgba(251,191,36,.12)}
.machine-card.mc-idle{border-color:var(--border)}
.machine-card .dot{width:10px;height:10px;border-radius:50%;margin-top:5px;flex-shrink:0}
.dot-green{background:var(--green)}.dot-yellow{background:var(--yellow)}.dot-red{background:var(--red)}.dot-gray{background:var(--muted)}
.machine-card .info{flex:1;min-width:0}
.machine-card .name{font-weight:600;font-size:.95rem;color:#fff}
.machine-card .detail{font-size:.78rem;color:var(--muted);white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.machine-card .status-line{font-size:.78rem;font-weight:600;margin-top:3px}
table{width:100%;border-collapse:collapse;background:var(--surface);border:1px solid var(--border);border-radius:10px;overflow:hidden}
th{background:var(--surface2);text-align:left;padding:.7rem 1rem;font-size:.75rem;color:var(--muted);text-transform:uppercase;letter-spacing:.04em}
td{padding:.6rem 1rem;border-top:1px solid var(--border);font-size:.82rem}
tr:hover td{background:var(--accent-soft)}
.badge{display:inline-block;padding:.2rem .55rem;border-radius:5px;font-size:.72rem;font-weight:600}
.badge-success{background:rgba(52,211,153,.12);color:var(--green)}
.badge-warning{background:rgba(251,191,36,.12);color:var(--yellow)}
.badge-failure{background:rgba(248,113,113,.12);color:var(--red)}
.badge-cancelled{background:rgba(130,140,170,.1);color:var(--muted)}
.empty{text-align:center;color:var(--muted);padding:2.5rem}
.tab-btn{background:none;border:1px solid var(--border);color:var(--muted);padding:.3rem .75rem;border-radius:5px;cursor:pointer;font-size:.8rem;margin-left:.5rem;transition:all .15s}
.tab-btn.active{background:var(--accent);color:#fff;border-color:var(--accent)}
.tab-btn:hover:not(.active){border-color:var(--accent);color:var(--text)}
.panel{display:none}.panel.active{display:block}
.form-row{margin-bottom:.6rem}
.form-row label{display:block;font-size:.78rem;color:var(--muted);font-weight:500;letter-spacing:.02em;margin-bottom:.3rem}
.form-row input,.form-row select{padding:.5rem .7rem;background:#121428;border:1px solid var(--border);border-radius:6px;color:var(--text);font-size:.82rem;width:240px;transition:border-color .15s}
.form-row input:focus,.form-row select:focus{border-color:var(--accent);outline:none}
.form-row input::placeholder{color:var(--muted);opacity:.7}
.pw-wrap{position:relative;display:block}.pw-wrap input{padding-right:2.75rem}
.pw-toggle-btn{position:absolute;right:.5rem;top:50%;transform:translateY(-50%);background:transparent;border:0;cursor:pointer;padding:.35rem;color:var(--muted);border-radius:.25rem}
.pw-toggle-btn:hover{color:var(--text)}
.pw-toggle-btn svg{width:20px;height:20px;display:block}
.pw-toggle-btn .pw-icon-off{display:none}
.pw-wrap.pw-visible .pw-toggle-btn .pw-icon-on{display:none}
.pw-wrap.pw-visible .pw-toggle-btn .pw-icon-off{display:block}
.content input[type="text"]{padding:.5rem .7rem;background:#121428;border:1px solid var(--border);border-radius:6px;color:var(--text);font-size:.82rem;outline:none}
.content input[type="text"]:focus{border-color:var(--accent)}
.content input[type="text"]::placeholder{color:var(--muted);opacity:.7}
.btn{padding:.5rem 1rem;border:none;border-radius:6px;cursor:pointer;font-size:.8rem;font-weight:600;transition:opacity .15s}
.btn:hover{opacity:.9}
.btn-primary{background:#1e3a6f;color:#fff;border:1px solid rgba(59,130,246,.35)}
.btn-primary:hover{background:#2563eb}
.btn-danger{background:rgba(248,113,113,.15);color:var(--red);border:1px solid rgba(248,113,113,.2)}
.btn-danger:hover{background:rgba(248,113,113,.25)}
.btn-sm{padding:.25rem .55rem;font-size:.72rem}
.btn-ghost{background:var(--surface);color:var(--text);border:1px solid var(--border)}
.btn-ghost:hover{border-color:var(--accent);color:#fff}
.user-table{width:100%;border-collapse:collapse;background:var(--surface);border:1px solid var(--border);border-radius:10px;overflow:hidden;margin-top:1rem}
.user-table th{background:var(--surface2);text-align:left;padding:.55rem .8rem;font-size:.72rem;color:var(--muted);text-transform:uppercase}
.user-table td{padding:.5rem .8rem;border-top:1px solid var(--border);font-size:.82rem}
.msg-ok{color:var(--green);font-size:.8rem;margin:.5rem 0}.msg-err{color:var(--red);font-size:.8rem;margin:.5rem 0}
@keyframes pulse{0%,100%{opacity:1}50%{opacity:.3}}
.dot-pulse{background:var(--accent);animation:pulse 1.5s ease-in-out infinite}
.progress-bar{height:5px;background:rgba(59,130,246,.1);border-radius:3px;margin-top:6px;overflow:hidden}
.progress-fill{height:100%;background:var(--accent);border-radius:3px;transition:width .3s ease}
.activity-card{background:var(--surface);border:1px solid var(--border);border-radius:10px;padding:1rem;display:flex;gap:.85rem;align-items:flex-start}
.activity-card .info{flex:1;min-width:0}
.activity-card .name{font-weight:600;font-size:.95rem;color:#fff}
.activity-card .detail{font-size:.78rem;color:var(--muted)}
.activity-card .op-badge{display:inline-block;padding:.12rem .45rem;border-radius:4px;font-size:.68rem;font-weight:600;text-transform:uppercase;margin-left:.5rem}
.op-running{background:rgba(59,130,246,.12);color:var(--accent)}
.op-success{background:rgba(52,211,153,.12);color:var(--green)}
.op-failure{background:rgba(248,113,113,.12);color:var(--red)}
.op-cancelled{background:rgba(130,140,170,.1);color:var(--muted)}
.setup-box{background:var(--surface);border:1px solid var(--border);border-radius:10px;padding:1.25rem;margin-bottom:1.25rem}
.setup-box h3{font-size:1rem;margin-bottom:.5rem;color:#fff}
.setup-row{display:flex;gap:.5rem;align-items:center;flex-wrap:wrap;margin:.35rem 0}
.setup-row input{padding:.45rem .55rem;background:#121428;border:1px solid var(--border);border-radius:6px;color:var(--text);font-size:.82rem;width:min(900px,100%)}
.setup-row input:focus{border-color:var(--accent);outline:none}
.modal-overlay{position:fixed;inset:0;background:rgba(16,18,36,.78);display:none;align-items:center;justify-content:center;z-index:50}
.modal-overlay.show{display:flex}
.modal-card{width:min(520px,94vw);background:var(--surface);border:1px solid var(--border);border-radius:12px;padding:1.25rem}
.modal-title{font-size:1rem;font-weight:600;margin-bottom:.65rem;color:#fff}
.modal-actions{display:flex;gap:.5rem;justify-content:flex-end;margin-top:.9rem}
.section-header{display:flex;align-items:center;justify-content:space-between;margin-bottom:.75rem}
.section-header h3{font-size:.95rem;color:#fff;margin:0}
.panel-card{background:var(--surface);border:1px solid var(--border);border-radius:12px;padding:1.35rem;margin-bottom:1.5rem}
.panel-card h3{font-size:1rem;font-weight:600;color:#fff;margin:0 0 1rem 0;letter-spacing:.02em}
.panel-card .detail{font-size:.82rem;color:var(--muted);line-height:1.5;margin-bottom:.75rem}
.panel-card .form-row{margin-bottom:.75rem}
.btn-outline-danger{background:transparent;color:var(--red);border:1px solid rgba(248,113,113,.4)}
.btn-outline-danger:hover{background:rgba(248,113,113,.12);border-color:var(--red)}
.actions-row{display:flex;flex-wrap:wrap;align-items:center;gap:.75rem;margin-top:1rem}
.actions-row .detail{margin:0;font-size:.8rem}
@media(max-width:768px){.content{padding:1rem}.cards{grid-template-columns:1fr}}
</style>
</head>
)BSAFE_DASHBOARD") + R"DASH0(
<body>
<div class="header">
  <h1>BSAFE Dashboard</h1>
  <span class="version">v0.0.0.1</span>
  <span class="refresh" id="refreshInfo">Loading...</span>
  <button onclick="refresh();document.getElementById('refreshInfo').textContent='Refreshing...'" class="btn btn-sm" style="background:var(--surface2);color:var(--text);border:1px solid var(--border);margin-left:.5rem" title="Refresh now">Refresh</button>
  <button onclick="showTab('dashboard')" class="tab-btn active" id="tabDash">Dashboard</button>
  <button onclick="showTab('scheduled')" class="tab-btn" id="tabScheduled">Scheduled Jobs</button>
  <button onclick="showTab('users')" class="tab-btn" id="tabUsers" style="display:none">Users</button>
  <button class="tab-btn" id="tabMachine" style="display:none" onclick="showTab('machine')">Machine</button>
  <span id="userInfo" style="margin-left:auto;color:var(--muted);font-size:.8rem"></span>
  <button onclick="doLogout()" style="background:none;border:1px solid var(--border);color:var(--muted);padding:.3rem .75rem;border-radius:4px;cursor:pointer;font-size:.8rem">Logout</button>
</div>
<div class="panel active" id="panelDash">
<div class="content">
  <div id="managerSetupBox" class="setup-box" style="display:none"></div>
  <div class="cards" id="summaryCards"></div>
  <div id="activitySection" style="margin-bottom:2rem;display:none">
    <h2 style="margin-bottom:1rem">Live Activity</h2>
    <div id="activityGrid" class="machine-grid"></div>
  </div>
  <div class="machines">
    <h2>Registered Agents</h2>
    <div style="display:flex;gap:.5rem;align-items:center;flex-wrap:wrap;margin:.25rem 0 .75rem 0">
      <input id="agentSearch" type="text" placeholder="Filter agents (machine, plan, repo, os, version)" style="min-width:320px">
      <button class="btn btn-sm" style="background:var(--surface2);color:var(--text);border:1px solid var(--border)" onclick="clearAgentSearch()">Clear</button>
    </div>
    <div class="machine-grid" id="agentGrid"></div>
  </div>
  <div class="machines" style="margin-top:1rem">
    <h2>Machines (from reports)</h2>
    <div style="display:flex;gap:.5rem;align-items:center;flex-wrap:wrap;margin:.25rem 0 .75rem 0">
      <input id="machineSearch" type="text" placeholder="Filter machines (machine, operation, volume, result)" style="min-width:320px">
      <button class="btn btn-sm" style="background:var(--surface2);color:var(--text);border:1px solid var(--border)" onclick="clearMachineSearch()">Clear</button>
    </div>
    <div class="machine-grid" id="machineGrid"></div>
  </div>
  <h2 style="margin-bottom:1rem">Recent Operations</h2>
  <div id="reportTable"></div>
</div>
</div>
<div class="panel" id="panelScheduled">
<div class="content">
  <h2>Scheduled Jobs</h2>
  <div style="display:flex;gap:.75rem;align-items:flex-end;flex-wrap:wrap;margin-bottom:1rem">
    <div class="form-row"><label>Machine filter</label><input id="schedFilterMachine" type="text" placeholder="All machines"></div>
    <div class="form-row"><label>Status</label>
      <select id="schedFilterStatus">
        <option value="">All</option>
        <option value="pending">Pending</option>
        <option value="running">Running</option>
        <option value="completed">Completed</option>
        <option value="failed">Failed</option>
      </select>
    </div>
    <div class="form-row"><label>&nbsp;</label><button class="btn btn-primary" onclick="renderScheduledJobs()">Apply Filters</button></div>
    <div class="form-row"><label>&nbsp;</label><button class="btn" style="background:var(--surface2);color:var(--text);border:1px solid var(--border)" onclick="loadScheduledJobs()">Refresh</button></div>
  </div>
  <div id="scheduledJobsTable"></div>
</div>
</div>
<div class="modal-overlay" id="schedEditModal" onclick="schedModalBackdrop(event)">
  <div class="modal-card">
    <div class="modal-title">Edit Scheduled Time</div>
    <div class="form-row">
      <label>New local date and time</label>
      <input id="schedEditWhen" type="datetime-local" step="60" style="width:100%">
    </div>
    <div id="schedEditMsg"></div>
    <div class="modal-actions">
      <button class="btn" style="background:var(--surface2);color:var(--text);border:1px solid var(--border)" onclick="closeSchedEditModal()">Cancel</button>
      <button class="btn btn-primary" onclick="saveSchedEditModal()">Save Schedule</button>
    </div>
  </div>
</div>
)DASH0" + R"DASH2_SPLIT(
<div class="panel" id="panelUsers">
<div class="content">
  <h2>User Management</h2>
  <div id="userMsg"></div>
  <div id="userTableWrap"></div>
  <h3 style="margin-top:2rem;font-size:1rem">Add User</h3>
  <div style="display:flex;gap:.75rem;align-items:flex-end;flex-wrap:wrap;margin-top:.75rem">
    <div class="form-row"><label>Username</label><input id="newUser" type="text"></div>
    <div class="form-row"><label>Password</label><div class="pw-wrap"><input id="newUserPw" type="password"></div></div>
    <div class="form-row"><label>Role</label><select id="newUserRole"><option value="readonly">ReadOnly</option><option value="auditor">Auditor</option><option value="operator">Operator</option><option value="user">User</option><option value="admin">Admin</option><option value="superadmin">SuperAdmin</option></select></div>
    <div class="form-row"><label>Machine scope CSV (optional)</label><input id="newUserScopeMachines" type="text" placeholder="MACHINE1,MACHINE2"></div>
    <div class="form-row"><label>Group scope CSV (optional)</label><input id="newUserScopeGroups" type="text" placeholder="prod,branch-office"></div>
    <div class="form-row"><label>&nbsp;</label><button class="btn btn-primary" onclick="addUser()">Add User</button></div>
  </div>
  <h3 style="margin-top:2rem;font-size:1rem">Machine Groups</h3>
  <div style="display:flex;gap:.75rem;align-items:flex-end;flex-wrap:wrap;margin-top:.75rem">
    <div class="form-row"><label>Group name</label><input id="newGroupName" type="text" placeholder="prod"></div>
    <div class="form-row"><label>Description</label><input id="newGroupDesc" type="text" placeholder="Production servers"></div>
    <div class="form-row"><label>&nbsp;</label><button class="btn btn-primary" onclick="addGroup()">Add/Update Group</button></div>
  </div>
  <div style="display:flex;gap:.75rem;align-items:flex-end;flex-wrap:wrap;margin-top:.5rem">
    <div class="form-row"><label>Group</label><input id="newGroupMemberGroup" type="text" placeholder="prod"></div>
    <div class="form-row"><label>Machine</label><input id="newGroupMemberMachine" type="text" placeholder="MACHINE01"></div>
    <div class="form-row"><label>&nbsp;</label><button class="btn btn-primary" onclick="addGroupMember()">Add Machine to Group</button></div>
  </div>
  <div id="groupTableWrap" style="margin-top:.75rem"></div>
  <h3 style="margin-top:2rem;font-size:1rem">Change My Password</h3>
  <div style="display:flex;gap:.75rem;align-items:flex-end;flex-wrap:wrap;margin-top:.75rem">
    <div class="form-row"><label>Current Password</label><div class="pw-wrap"><input id="cpCur" type="password"></div></div>
    <div class="form-row"><label>New Password</label><div class="pw-wrap"><input id="cpNew" type="password"></div></div>
    <div class="form-row"><label>Confirm</label><div class="pw-wrap"><input id="cpConf" type="password"></div></div>
    <div class="form-row"><label>&nbsp;</label><button class="btn btn-primary" onclick="changeMyPw()">Change</button></div>
  </div>
  <div id="cpMsg"></div>
</div>
</div>
<div class="panel" id="panelMachine">
<div class="content">
  <div style="display:flex;align-items:center;gap:1rem;margin-bottom:1.5rem">
    <button onclick="showTab('dashboard')" class="btn btn-ghost">&larr; Back</button>
    <h2 id="machTitle" style="margin:0;color:#fff">Machine</h2>
    <span id="machStatusBadge"></span>
  </div>
  <div class="cards" id="machInfoCards" style="margin-bottom:1.5rem"></div>
  <div id="machLiveActivity" style="margin-bottom:1.5rem"></div>
  <div id="machAgentActions" style="margin-bottom:1.5rem"></div>
  <div class="panel-card" id="machEmergencyTokenSection" style="margin-bottom:1.5rem">
    <h3>Emergency Token</h3>
    <div id="machEmergencyTokenContent" class="detail">Loading...</div>
  </div>
  <div id="machAgentMsg" style="margin-bottom:1.5rem"></div>
  <div class="panel-card" id="machCmdSection">
    <h3>Send Remote Command</h3>
    <div style="display:flex;gap:.75rem;align-items:flex-end;flex-wrap:wrap">
      <div class="form-row"><label>Command</label><select id="cmdOp" onchange="updateCmdArgsHint()"><option value="backup">Backup</option><option value="restore">Restore</option><option value="verify">Verify</option><option value="gc">GC (Garbage Collect)</option><option value="repack">Repack</option><option value="status">Status</option><option value="diag">Diagnostics</option><option value="put-details">Put Details</option><option value="get-details">Get Details</option><option value="store-bitlocker">Store BitLocker Keys</option><option value="plan-add">Plan Add</option><option value="plan-update">Plan Update</option><option value="plan-delete">Plan Delete</option><option value="plan-list">Plan List</option><option value="plan-run">Plan Run</option><option value="license-status">License Status</option><option value="license-refresh">License Refresh</option><option value="license-clear-cache">License Clear Cache</option><option value="license-activate">License Activate</option><option value="report-email-get">Report Email: Get</option><option value="report-email-set">Report Email: Set</option><option value="report-email-clear">Report Email: Clear</option><option value="report-email-test">Report Email: Test</option></select></div>
      <div class="form-row"><label>Extra args (optional)</label><input id="cmdArgs" type="text" placeholder="e.g. --volume C:"><div id="cmdArgsHint" class="detail" style="margin-top:.35rem"></div></div>
      <div class="form-row"><label>Schedule (optional)</label><input id="cmdScheduleLocal" type="datetime-local" step="60"><div class="detail" style="margin-top:.35rem">Leave empty to run now</div></div>
      <div class="form-row"><label>&nbsp;</label><button class="btn btn-primary" onclick="sendCmd()">Send Command</button></div>
    </div>
    <div id="cmdMsg"></div>
  </div>
  <div class="panel-card" id="machLicSection">
    <h3>Licensing</h3>
    <div class="detail">License server: <strong style="color:var(--text)">https://www.bsafesoft.com</strong></div>
    <div style="display:flex;gap:.75rem;align-items:flex-end;flex-wrap:wrap">
      <div class="form-row"><label>License Key</label><input id="licKey" type="text" placeholder="BSAFE-XXXX-XXXX-XXXX-XXXX"></div>
      <div class="form-row"><label>&nbsp;</label><label style="display:flex;align-items:center;gap:.4rem;text-transform:none;letter-spacing:0;color:var(--text)"><input id="licDontVerify" type="checkbox"> Dont verify cert</label></div>
    </div>
    <div style="display:flex;gap:.5rem;flex-wrap:wrap;margin-top:.75rem">
      <button class="btn btn-primary btn-sm" onclick="queueLicenseActivate()">Activate</button>
      <button class="btn btn-ghost btn-sm" onclick="queueLicenseRefresh()">Refresh</button>
      <button class="btn btn-ghost btn-sm" onclick="queueLicenseStatus()">Status</button>
      <button class="btn btn-outline-danger btn-sm" onclick="queueLicenseClearCache()">Clear Cache</button>
    </div>
    <div id="licMsg"></div>
  </div>
  <div class="panel-card" id="machReportEmailSection">
    <h3>Report email (notifications)</h3>
    <div class="detail">Configure backup/restore report email for this machine. Save first, then Test to validate. Results appear in Command Queue.</div>
    <div style="display:grid;grid-template-columns:repeat(auto-fill,minmax(200px,1fr));gap:.5rem .75rem;margin-bottom:.75rem">
      <div class="form-row"><label>Email To</label><input id="reportEmailTo" type="text" placeholder="admin@example.com"></div>
      <div class="form-row"><label>From (optional)</label><input id="reportEmailFrom" type="text" placeholder="bsafe@localhost"></div>
      <div class="form-row"><label>SMTP host</label><input id="reportSmtpHost" type="text" placeholder="smtp.example.com"></div>
      <div class="form-row"><label>SMTP port</label><input id="reportSmtpPort" type="number" placeholder="587" value="587"></div>
      <div class="form-row"><label style="display:flex;align-items:center;gap:.4rem;text-transform:none"><input id="reportSmtpUseTls" type="checkbox" checked> Use TLS</label></div>
      <div class="form-row"><label>SMTP user (optional)</label><input id="reportSmtpUser" type="text"></div>
      <div class="form-row"><label>SMTP password (optional)</label><div class="pw-wrap"><input id="reportSmtpPass" type="password"></div></div>
    </div>
    <div style="display:flex;gap:.5rem;flex-wrap:wrap">
      <button class="btn btn-ghost btn-sm" onclick="queueReportEmailGet()">Get config</button>
      <button class="btn btn-primary btn-sm" onclick="queueReportEmailSave()">Save</button>
      <button class="btn btn-ghost btn-sm" onclick="queueReportEmailTest()">Test</button>
      <button class="btn btn-outline-danger btn-sm" onclick="queueReportEmailClear()">Clear</button>
    </div>
    <div id="reportEmailMsg" style="margin-top:.5rem"></div>
  </div>
  <div class="section-header"><h3>Command Queue</h3><button class="btn btn-outline-danger btn-sm" onclick="clearAllCommands()" id="clearCmdsBtn" style="display:none">Clear All</button></div>
  <div id="machCmdTable"></div>
  <div class="section-header" style="margin-top:1.5rem"><h3>Machine Logs</h3></div>
  <div id="machLogsTable"></div>
  <div class="section-header" style="margin-top:1.5rem"><h3>Recent Reports</h3></div>
  <div id="machReportTable"></div>
</div>
</div>
)DASH2_SPLIT" + R"BSAFE_JS(
<script>
const API='/api';
let reports=[],agents=[],activities=[],machineCommands=[],scheduledCommands=[],groups=[],managerCfg=null,currentUser='',currentRole='',selMachine='',selPlan='';
let agentSearchTerm='',machineSearchTerm='';
function mkReqId(){return 'req-'+Date.now().toString(36)+'-'+Math.random().toString(36).slice(2,10)}
function canManageUsers(){return currentRole==='admin'||currentRole==='superadmin'}
function canOperateAgents(){return currentRole==='admin'||currentRole==='superadmin'||currentRole==='operator'}
function fmtTs(s){if(!s)return'-';const iso=s.replace(/(\d{4}-\d{2}-\d{2})T(\d{2})-(\d{2})-(\d{2})Z/,'$1T$2:$3:$4Z');const d=new Date(iso);if(isNaN(d))return s;return d.toLocaleString()}
function fmtSize(b){if(!b)return'-';const u=['B','KB','MB','GB','TB'];let i=0,v=b;while(v>=1024&&i<4){v/=1024;i++}return i===0?v+' B':v.toFixed(1)+' '+u[i]}
function fmtDur(s){if(!s)return'-';if(s<60)return s+'s';if(s<3600)return Math.floor(s/60)+'m '+s%60+'s';return Math.floor(s/3600)+'h '+Math.floor((s%3600)/60)+'m'}
function escHtml(s){return String(s==null?'':s).replace(/[&<>"']/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]))}
function jsAttrString(s){return String(s==null?'':s).replace(/\\/g,'\\\\').replace(/'/g,"\\'").replace(/\r/g,'\\r').replace(/\n/g,'\\n')}
function reportUiError(prefix,e){
  const msg=(e&&e.message)?e.message:String(e||'unknown error');
  const r=document.getElementById('refreshInfo');
  if(r)r.textContent=prefix+': '+msg;
  try{console.error(prefix,msg);}catch(_){}
}
function normalizePlanName(p){const v=String(p==null?'':p).trim();return v?v:'default'}
function domSafeId(s){return String(s==null?'':s).replace(/[^a-zA-Z0-9_-]/g,'_')}
function toggleBlock(id){const el=document.getElementById(id);if(!el)return;el.style.display=(el.style.display==='none'||!el.style.display)?'block':'none'}
function detailCell(idPrefix,text){
  const v=String(text==null?'':text);
  if(!v)return '<span style="color:var(--muted)">-</span>';
  const short=v.length>80?escHtml(v.slice(0,77))+'...':escHtml(v);
  if(v.length<=80)return '<span>'+short+'</span>';
  const id='x-'+idPrefix+'-'+Math.random().toString(36).slice(2,7);
  return '<div><span>'+short+'</span> <button class="btn btn-sm" style="padding:.1rem .35rem;margin-left:.35rem" onclick="toggleBlock(\''+id+'\')">View</button><div id="'+id+'" style="display:none;margin-top:.4rem;white-space:pre-wrap;word-break:break-word;font-size:.76rem;color:var(--muted);max-width:540px">'+escHtml(v)+'</div></div>';
}
function deliveryCell(c){
  const a=Number(c&&c.ack_count||0);
  const r=Number(c&&c.result_count||0);
  const da=Number(c&&c.dup_ack_count||0);
  const dr=Number(c&&c.dup_result_count||0);
  return '<div style="white-space:nowrap">ack '+a+' / result '+r+'</div><div style="font-size:.74rem;color:var(--muted);white-space:nowrap">dup ack '+da+' / dup result '+dr+'</div>';
}
let queueCommandInFlight=false;
let disconnectInFlight=false;
function badge(r){const c=r==='success'?'success':r==='warning'?'warning':r==='cancelled'||r==='expired'?'cancelled':'failure';return '<span class="badge badge-'+c+'">'+r+'</span>'}
function dot(r){return r==='success'?'dot-green':r==='warning'?'dot-yellow':r==='failure'?'dot-red':r==='cancelled'?'dot-yellow':'dot-gray'}
function actForM(m,p=''){const pn=normalizePlanName(p);return activities.filter(a=>a.machine===m&&(!p||normalizePlanName(a.plan_name)===pn))}
function runForM(m,p=''){const pn=normalizePlanName(p);return activities.find(a=>a.machine===m&&(!p||normalizePlanName(a.plan_name)===pn)&&a.status==='running')}
function cardBorder(m,p=''){const run=runForM(m,p);if(run)return'mc-running';const acts=actForM(m,p).filter(x=>x.status!=='running');if(acts.length){const s=acts[0].status;if(s==='failure')return'mc-failure';if(s==='cancelled')return'mc-cancelled'}return'mc-idle'}
function statusLine(m,p=''){const run=runForM(m,p);if(run){let t='<div class="status-line" style="color:var(--green)">'+run.operation.toUpperCase()+' running';if(run.phase)t+=' ('+run.phase+')';if(run.bytes_processed)t+=' - '+fmtSize(run.bytes_processed);t+='</div>';if(run.progress_pct>=0)t+='<div class="progress-bar" style="margin-top:4px"><div class="progress-fill" style="width:'+run.progress_pct+'%"></div></div>';return t}const acts=actForM(m,p).filter(x=>x.status!=='running');if(acts.length){const a=acts[0];const col=a.status==='success'?'var(--green)':a.status==='failure'?'var(--red)':'var(--muted)';return '<div class="status-line" style="color:'+col+'">'+a.operation+' '+a.status+' - '+fmtTs(a.timestamp)+'</div>'}return '<div class="status-line" style="color:var(--muted)">Idle</div>'}

function renderSummary(){
  const el=document.getElementById('summaryCards');const t=reports.length;const ok=reports.filter(r=>r.result==='success').length;
  const warn=reports.filter(r=>r.result==='warning').length;const fail=reports.filter(r=>r.result==='failure').length;
  const mc=new Set(reports.map(r=>r.machine)).size;const run=activities.filter(a=>a.status==='running').length;
  const onlineN=agents.filter(agentOnline).length;
  let rc='';if(run>0)rc='<div class="card" style="border-color:var(--green)"><h3>Active Operations</h3><div class="value" style="color:var(--green)">'+run+'</div><div class="sub">Currently running</div></div>';
  const onSub=onlineN>0?'<span style="color:var(--green)">'+onlineN+' online</span>':'<span style="color:var(--muted)">0 online</span>';
  el.innerHTML='<div class="card"><h3>Registered Agents</h3><div class="value">'+agents.length+'</div><div class="sub">'+onSub+'</div></div>'+rc
    +'<div class="card"><h3>Total Reports</h3><div class="value">'+t+'</div></div>'
    +'<div class="card"><h3>Successful</h3><div class="value status-ok">'+ok+'</div></div>'
    +'<div class="card"><h3>Warnings</h3><div class="value status-warn">'+warn+'</div></div>'
    +'<div class="card"><h3>Failures</h3><div class="value status-fail">'+fail+'</div></div>'
    +'<div class="card"><h3>Reporting Machines</h3><div class="value">'+mc+'</div></div>';
}
function agentHeartbeatState(a){
  if(!a.last_seen)return 'never';
  const d=new Date(a.last_seen);if(isNaN(d))return 'never';
  const age=Date.now()-d.getTime();
  if(age<90000)return 'online';
  if(age<300000)return 'stale';
  return 'offline';
}
function agentOnline(a){
  return agentHeartbeatState(a)==='online';
}
function agentOnlineBadge(a){
  const st=agentHeartbeatState(a);
  if(st==='online')return '<span class="badge badge-success" style="font-size:.65rem">online</span>';
  if(st==='stale')return '<span class="badge badge-warning" style="font-size:.65rem">stale</span>';
  if(st==='never')return '<span class="badge" style="background:var(--surface2);color:var(--muted);font-size:.65rem">never seen</span>';
  return '<span class="badge" style="background:var(--surface2);color:var(--muted);font-size:.65rem">offline - '+fmtTs(a.last_seen)+'</span>';
}
function agentLicenseState(a){
  const raw=String(a.license_state||'').toLowerCase();
  if(raw==='active'||raw==='inactive'||raw==='expired'||raw==='revoked')return raw;
  if(a.licensed===true)return 'active';
  if(a.licensed===false)return 'inactive';
  return 'unknown';
}
function agentLicenseBadge(a){
  const st=agentLicenseState(a);
  if(st==='active')return '<span class="badge badge-success" style="font-size:.65rem">licensed</span>';
  if(st==='expired')return '<span class="badge badge-warning" style="font-size:.65rem">expired</span>';
  if(st==='revoked')return '<span class="badge badge-failure" style="font-size:.65rem">revoked</span>';
  if(st==='inactive')return '<span class="badge" style="background:var(--surface2);color:var(--muted);font-size:.65rem">not licensed</span>';
  return '<span class="badge" style="background:var(--surface2);color:var(--muted);font-size:.65rem">license unknown</span>';
}
)BSAFE_JS" + R"BSAFE_JSA(
function renderAgents(){
  const el=document.getElementById('agentGrid');
  const q=agentSearchTerm.trim().toLowerCase();
  const list=agents.filter(a=>{
    if(!q)return true;
    const blob=[a.machine,normalizePlanName(a.plan_name),a.repo,a.os,a.version,a.plan_type,a.license_state,(a.licensed===true?'licensed':'not licensed')].map(x=>String(x||'').toLowerCase()).join(' ');
    return blob.indexOf(q)>=0;
  });
  if(!list.length){el.innerHTML='<div class="empty">'+(agents.length?'No agents match current filter.':'No agents registered yet.')+'</div>';return}
  const onlineCount=agents.filter(agentOnline).length;
  el.innerHTML=list.map(a=>{
    const plan=(a.plan_name||'default');
    const run=runForM(a.machine,plan);const lr=reports.find(r=>r.machine===a.machine&&(r.plan_name||'default')===plan);
    const hb=agentHeartbeatState(a);
    const on=hb==='online';
    const licenseState=agentLicenseState(a);
    const licenseDetailText=licenseState==='active'
      ? ('License: ACTIVE'+(a.license_plan_id?(' ('+a.license_plan_id+')'):''))
      : ('License: '+licenseState.toUpperCase());
    const machineSafe=jsAttrString(a.machine);
    const planSafe=jsAttrString(plan);
    const dc=run?'dot-pulse':hb==='online'?'dot-green':hb==='stale'?'dot-yellow':lr?dot(lr.result):'dot-gray';const bc=run?'mc-running':on&&!lr?'mc-idle':cardBorder(a.machine,plan);
    const lo=lr?('Last: '+lr.operation+' '+lr.result+' - '+fmtTs(lr.finished)):'No reports yet';
    return '<div class="machine-card '+bc+'" onclick="openMachine(\''+machineSafe+'\',\''+planSafe+'\')">'
      +'<div class="dot '+dc+'"></div><div class="info">'
      +'<div class="name">'+escHtml(a.machine)+' <span class="badge" style="font-size:.7rem">'+escHtml(plan)+'</span> '+agentOnlineBadge(a)+' '+agentLicenseBadge(a)+'</div>'
      +'<div class="detail">'+(a.repo?('Repo: '+escHtml(a.repo)):'')+'</div>'
      +'<div class="detail">'+escHtml(licenseDetailText)+'</div>'
      +'<div class="detail">'+(a.plan_type||'incremental')+' '+(a.os||'')+' '+(a.version?'v'+a.version:'')+'</div>'
      +'<div class="detail">Registered: '+fmtTs(a.registered)+'</div>'
      +'<div class="detail" style="margin-top:2px">'+lo+'</div>'
      +statusLine(a.machine,plan)+'</div></div>';
  }).join('');
}
function renderMachines(){
  const el=document.getElementById('machineGrid');const map={};
  for(const r of reports){if(!map[r.machine]||r.finished>map[r.machine].finished)map[r.machine]=r}
  const q=machineSearchTerm.trim().toLowerCase();
  const entries=Object.values(map).filter(r=>{
    if(!q)return true;
    const blob=[r.machine,r.operation,r.volume,r.result].map(x=>String(x||'').toLowerCase()).join(' ');
    return blob.indexOf(q)>=0;
  }).sort((a,b)=>a.machine.localeCompare(b.machine));
  if(!entries.length){el.innerHTML='<div class="empty">'+(Object.keys(map).length?'No machines match current filter.':'No machines reporting yet.')+'</div>';return}
  el.innerHTML=entries.map(r=>{
    const run=runForM(r.machine);const dc=run?'dot-pulse':dot(r.result);const bc=cardBorder(r.machine);
    const machineSafe=jsAttrString(r.machine);
    return '<div class="machine-card '+bc+'" onclick="openMachine(\''+machineSafe+'\')">'
      +'<div class="dot '+dc+'"></div><div class="info">'
      +'<div class="name">'+escHtml(r.machine)+'</div>'
      +'<div class="detail">Last: '+escHtml(r.operation)+' '+escHtml(r.result)+' - '+fmtTs(r.finished)+'</div>'
      +'<div class="detail">'+(r.volume?'Volume: '+escHtml(r.volume):'')+' '+(r.duration_seconds?fmtDur(r.duration_seconds):'')+'</div>'
      +statusLine(r.machine)+'</div></div>';
  }).join('');
}
)BSAFE_JSA" + R"BSAFE_JS_MID(
function renderTable(){
  const el=document.getElementById('reportTable');
  if(!reports.length){el.innerHTML='<div class="empty">No reports received yet.</div>';return}
  let h='<table><thead><tr><th>Time</th><th>Op</th><th>Result</th><th>Machine</th><th>Vol</th><th>Duration</th><th>Bytes</th><th>Manifest</th></tr></thead><tbody>';
  for(const r of reports.slice(0,100)){
    h+='<tr><td>'+fmtTs(r.finished)+'</td><td>'+escHtml(r.operation)+'</td><td>'+badge(r.result)+'</td><td>'+escHtml(r.machine)+'</td><td>'+escHtml(r.volume||'')+'</td><td>'+fmtDur(r.duration_seconds)+'</td><td>'+fmtSize(r.bytes_processed)+'</td><td style="font-size:.75rem;color:var(--muted)">'+escHtml(r.manifest||'')+'</td></tr>';
    if(r.error)h+='<tr><td colspan="8" style="color:var(--red);font-size:.8rem;padding-left:2rem">ERROR: '+escHtml(r.error)+'</td></tr>';
  }
  h+='</tbody></table>';el.innerHTML=h;
}
function renderActivity(){
  const sec=document.getElementById('activitySection'),el=document.getElementById('activityGrid');
  if(!activities.length){sec.style.display='none';return}sec.style.display='';
  el.innerHTML=activities.map(a=>{
    const isR=a.status==='running';const dc=isR?'dot-pulse':a.status==='success'?'dot-green':a.status==='failure'?'dot-red':'dot-gray';
    const oc='op-'+a.status;let prog='';
    if(isR&&a.progress_pct>=0)prog='<div class="progress-bar"><div class="progress-fill" style="width:'+a.progress_pct+'%"></div></div>';
    let err=a.error?'<div class="detail" style="color:var(--red)">'+escHtml(a.error)+'</div>':'';
    const machineSafe=jsAttrString(a.machine);
    const planSafe=jsAttrString(a.plan_name||'default');
    return '<div class="activity-card" style="cursor:pointer" onclick="openMachine(\''+machineSafe+'\',\''+planSafe+'\')"><div class="dot '+dc+'"></div><div class="info"><div class="name">'
      +escHtml(a.machine)+' / '+escHtml(a.plan_name||'default')+'<span class="op-badge '+oc+'">'+escHtml(a.operation)+' '+escHtml(a.status)+'</span></div>'
      +(a.volume?'<div class="detail">Volume: '+escHtml(a.volume)+'</div>':'')
      +(a.phase?'<div class="detail">Phase: '+escHtml(a.phase)+'</div>':'')
      +(a.bytes_processed?'<div class="detail">Processed: '+fmtSize(a.bytes_processed)+'</div>':'')
      +'<div class="detail">'+fmtTs(a.timestamp)+'</div>'+prog+err+'</div></div>';
  }).join('');
}
function buildMachineLogItems(){
  const m=selMachine,pRaw=selPlan||'',p=normalizePlanName(selPlan||'');
  const items=[];
  for(const a of activities){
    if(a.machine!==m)continue;
    if(pRaw&&(normalizePlanName(a.plan_name)!==p))continue;
    let msg=(a.operation||'operation')+' '+(a.status||'');
    if(a.phase)msg+=' phase='+a.phase;
    if(a.error)msg+=' error='+a.error;
    if(a.bytes_processed)msg+=' processed='+fmtSize(a.bytes_processed);
    items.push({ts:a.timestamp||'',source:'activity',level:(a.status||'info'),msg});
  }
  for(const r of reports){
    if(r.machine!==m)continue;
    if(pRaw&&(normalizePlanName(r.plan_name)!==p))continue;
    let msg=(r.operation||'operation')+' '+(r.result||'');
    if(r.volume)msg+=' volume='+r.volume;
    if(r.error)msg+=' error='+r.error;
    if(r.manifest)msg+=' manifest='+r.manifest;
    items.push({ts:r.finished||r.started||'',source:'report',level:(r.result||'info'),msg});
  }
  for(const c of machineCommands){
    let msg=(c.command||'command')+' '+(c.status||'');
    if(c.args)msg+=' args='+c.args;
    if(c.result)msg+=' result='+c.result;
    items.push({ts:c.finished||c.created||'',source:'command',level:(c.status||'info'),msg});
  }
  items.sort((a,b)=>String(b.ts||'').localeCompare(String(a.ts||'')));
  return items;
}
function renderMachineLogs(){
  const el=document.getElementById('machLogsTable');
  if(!el)return;
  const logs=buildMachineLogItems();
  if(!logs.length){el.innerHTML='<div class="empty">No machine log events yet.</div>';return}
  let h='<table><thead><tr><th>Time</th><th>Source</th><th>Level</th><th>Message</th></tr></thead><tbody>';
  for(const x of logs.slice(0,150)){
    h+='<tr><td>'+escHtml(fmtTs(x.ts))+'</td><td>'+escHtml(x.source)+'</td><td>'+badge(x.level)+'</td><td style="font-size:.8rem">'+escHtml(x.msg)+'</td></tr>';
  }
  h+='</tbody></table>';
  el.innerHTML=h;
}
function renderManagerSetup(){
  const el=document.getElementById('managerSetupBox');
  if(!el)return;
  if(!canOperateAgents() || !managerCfg || !managerCfg.apiKey){el.style.display='none';return}
  el.style.display='';
  el.innerHTML=
    '<h3>Agent Setup</h3>'
    +'<div class="detail">Use this API key when enrolling agents.</div>'
    +'<div class="setup-row"><label style="min-width:80px;color:var(--muted);font-size:.8rem">API Key</label><input readonly value="'+escHtml(managerCfg.apiKey)+'"></div>';
}
async function loadManagerConfig(){
  if(!canOperateAgents())return;
  try{
    const r=await fetch(API+'/manager/config');
    if(!r.ok)return;
    managerCfg=await r.json();
    renderManagerSetup();
  }catch(e){reportUiError('Manager config failed',e)}
}
async function refresh(){
  try{
    const info=document.getElementById('refreshInfo');
    if(info)info.textContent='Refreshing...';
    if(canOperateAgents() && !managerCfg)loadManagerConfig();
    const [rR,aR,actR]=await Promise.all([fetch(API+'/reports'),fetch(API+'/agents'),fetch(API+'/activity')]);
    reports=await rR.json();agents=await aR.json();activities=await actR.json();
    renderSummary();renderActivity();renderAgents();renderMachines();renderTable();
    if(selMachine){renderMachinePanel();loadMachineCommands();}
    if(document.getElementById('panelScheduled').className.indexOf('active')>=0){loadScheduledJobs();}
    document.getElementById('refreshInfo').textContent='Updated '+new Date().toLocaleTimeString()+' (auto 10s)';
  }catch(e){document.getElementById('refreshInfo').textContent='Error: '+e.message}
}
)BSAFE_JS_MID" + R"BSAFE_JS1(
function showTab(t){
  document.getElementById('panelDash').className='panel'+(t==='dashboard'?' active':'');
  document.getElementById('panelScheduled').className='panel'+(t==='scheduled'?' active':'');
  document.getElementById('panelUsers').className='panel'+(t==='users'?' active':'');
  document.getElementById('panelMachine').className='panel'+(t==='machine'?' active':'');
  document.getElementById('tabDash').className='tab-btn'+(t==='dashboard'?' active':'');
  document.getElementById('tabScheduled').className='tab-btn'+(t==='scheduled'?' active':'');
  document.getElementById('tabUsers').className='tab-btn'+(t==='users'?' active':'');
  document.getElementById('tabMachine').className='tab-btn'+(t==='machine'?' active':'');
  if(t==='users'){loadUsers();loadGroups();}
  if(t==='scheduled'){loadScheduledJobs();}
  if(t==='dashboard'){selMachine='';selPlan='';}
}
function openMachine(name,plan=''){
  selMachine=name;
  selPlan=plan||'';
  document.getElementById('tabMachine').style.display='';
  document.getElementById('tabMachine').textContent=selPlan?(name+' / '+selPlan):name;
  showTab('machine');renderMachinePanel();loadMachineCommands();
}
)BSAFE_JS1" + R"BSAFE_JS2(
function renderMachinePanel(){
  const m=selMachine;if(!m)return;
  const pRaw=selPlan||'';const p=normalizePlanName(pRaw);
  document.getElementById('machTitle').textContent=pRaw?(m+' / '+p):m;
  const run=runForM(m,pRaw);const ag=agents.find(a=>a.machine===m&&(!pRaw||normalizePlanName(a.plan_name)===p));
  document.getElementById('machStatusBadge').innerHTML=run?'<span class="badge badge-warning" style="font-size:.85rem">RUNNING: '+run.operation+'</span>':(actForM(m,pRaw).length?badge(actForM(m,pRaw)[0].status):'<span class="badge" style="background:var(--surface2);color:var(--muted)">Idle</span>');
  let info='';
  if(ag){
    const machineLicenseState=agentLicenseState(ag);
    const machineLicenseLabel=machineLicenseState==='active'
      ? ('ACTIVE'+(ag.license_plan_id?(' ('+ag.license_plan_id+')'):''))
      : machineLicenseState.toUpperCase();
    info+='<div class="card"><h3>OS</h3><div class="value" style="font-size:1rem">'+(ag.os||'-')+'</div></div>'
    +'<div class="card"><h3>Plan</h3><div class="value" style="font-size:1rem">'+normalizePlanName(ag.plan_name)+' ('+(ag.plan_type||'incremental')+')</div></div>'
    +'<div class="card"><h3>License</h3><div class="value" style="font-size:1rem">'+machineLicenseLabel+'</div></div>'
    +'<div class="card"><h3>BSAFE Version</h3><div class="value" style="font-size:1rem">'+(ag.version||'-')+'</div></div>'
    +'<div class="card"><h3>Repo</h3><div class="value" style="font-size:1rem;word-break:break-all">'+(ag.repo||'-')+'</div></div>'
    +'<div class="card"><h3>Registered</h3><div class="value" style="font-size:1rem">'+fmtTs(ag.registered)+'</div></div>'
    +'<div class="card"><h3>Last Heartbeat</h3><div class="value" style="font-size:1rem">'+(ag.last_seen?fmtTs(ag.last_seen):'never')+'</div></div>'}
  const mr=reports.filter(r=>r.machine===m&&(!pRaw||(normalizePlanName(r.plan_name)===p)));
  info+='<div class="card"><h3>Reports</h3><div class="value">'+mr.length+'</div></div>';
  document.getElementById('machInfoCards').innerHTML=info;
  let live='';
  const acts=actForM(m,pRaw).slice().sort((a,b)=>new Date(b.timestamp||0)-new Date(a.timestamp||0));
  if(run){
    live='<div style="padding:12px;background:rgba(34,197,94,.06);border:1px solid var(--green);border-radius:8px">'
      +'<div style="font-weight:600;color:var(--green);font-size:.9rem">'+run.operation.toUpperCase()+' in progress</div>'
      +(run.volume?'<div class="detail">Volume: '+run.volume+'</div>':'')
      +(run.phase?'<div class="detail">Phase: '+run.phase+'</div>':'')
      +(run.bytes_processed?'<div class="detail">Processed: '+fmtSize(run.bytes_processed)+'</div>':'')
      +(run.avg_bps?'<div class="detail">Avg speed: '+fmtSize(run.avg_bps)+'/s</div>':'')
      +(run.win_bps?'<div class="detail">Current speed: '+fmtSize(run.win_bps)+'/s</div>':'')
      +(run.eta_sec?'<div class="detail">ETA: '+run.eta_sec+'s</div>':'')
      +(run.elapsed_sec?'<div class="detail">Elapsed: '+run.elapsed_sec+'s</div>':'')
      +'<div class="detail">Started: '+fmtTs(run.timestamp)+'</div>';
    if(run.progress_pct>=0)live+='<div class="progress-bar" style="margin-top:6px"><div class="progress-fill" style="width:'+run.progress_pct+'%;background:var(--green)"></div></div><div class="detail" style="margin-top:2px">'+run.progress_pct+'%</div>';
    live+='</div>';
  }
  if(acts.length){
    live+='<div style="margin-top:.75rem;border:1px solid var(--border);border-radius:8px;padding:.6rem .75rem;background:var(--surface)">'
      +'<div style="font-weight:600;font-size:.8rem;color:var(--muted);text-transform:uppercase;letter-spacing:.04em;margin-bottom:.4rem">Live operation timeline</div>';
    for(const a of acts.slice(0,8)){
      const col=a.status==='running'?'var(--green)':a.status==='success'?'var(--green)':a.status==='failure'?'var(--red)':'var(--muted)';
      const phase=a.phase?(' - '+a.phase):'';
      const vol=a.volume?(' ['+a.volume+']'):'';
      const stats=((a.win_bps||0)>0|| (a.avg_bps||0)>0)?(' speed '+fmtSize(a.win_bps||a.avg_bps)+'/s'):'';
      const eta=(a.eta_sec||0)>0?(' eta '+a.eta_sec+'s'):'';
      live+='<div class="detail" style="margin:.2rem 0"><span style="color:'+col+';font-weight:600">'+(a.operation||'op')+' '+(a.status||'')+'</span>'+phase+vol+stats+eta+' <span style="color:var(--muted)">('+fmtTs(a.timestamp)+')</span></div>';
    }
    live+='</div>';
  }else if(!run){
    live='<div class="panel-card" style="margin-bottom:0"><div class="detail" style="margin:0;color:var(--muted)">No live activity for this machine yet.</div></div>';
  }
  document.getElementById('machLiveActivity').innerHTML=live;
  const actionsEl=document.getElementById('machAgentActions');
  if(canOperateAgents()&&ag){
    actionsEl.className='panel-card';
    let b='<div class="actions-row"><button class="btn btn-outline-danger btn-sm" onclick="disconnectMachine(\'machine\',false)">Disconnect Machine</button>';
    if(pRaw)b+='<button class="btn btn-outline-danger btn-sm" onclick="disconnectMachine(\'plan\',false)">Disconnect Plan</button>';
    b+='<button class="btn btn-outline-danger btn-sm" onclick="disconnectMachine(\''+(pRaw?'plan':'machine')+'\',true)">Disconnect + Purge Reports</button>';
    b+='<span class="detail">Supports plan-only, machine-wide, and optional report purge modes.</span></div>';
    actionsEl.innerHTML=b;
  }else{actionsEl.className='';actionsEl.innerHTML='';}
  document.getElementById('machAgentMsg').innerHTML='';
  if(!canOperateAgents()){
    document.getElementById('machCmdSection').style.display='none';
    document.getElementById('machLicSection').style.display='none';
    document.getElementById('machReportEmailSection').style.display='none';
    document.getElementById('machEmergencyTokenSection').style.display='none';
  }else{
    document.getElementById('machCmdSection').style.display='';
    document.getElementById('machLicSection').style.display='';
    document.getElementById('machReportEmailSection').style.display='';
    document.getElementById('machEmergencyTokenSection').style.display='';
    loadMachineEmergencyTokens();
  }
  let rh='';
  if(!mr.length)rh='<div class="empty">No reports for this machine.</div>';
  else{rh='<table><thead><tr><th>Time</th><th>Op</th><th>Result</th><th>Volume</th><th>Duration</th><th>Bytes</th></tr></thead><tbody>';
    for(const r of mr.slice(0,30)){rh+='<tr><td>'+fmtTs(r.finished)+'</td><td>'+escHtml(r.operation)+'</td><td>'+badge(r.result)+'</td><td>'+escHtml(r.volume||'')+'</td><td>'+fmtDur(r.duration_seconds)+'</td><td>'+fmtSize(r.bytes_processed)+'</td></tr>';
      if(r.error)rh+='<tr><td colspan="6" style="color:var(--red);font-size:.8rem;padding-left:2rem">'+escHtml(r.error)+'</td></tr>'}
    rh+='</tbody></table>'}
  document.getElementById('machReportTable').innerHTML=rh;
  renderMachineLogs();
}
async function loadMachineEmergencyTokens(){
  const el=document.getElementById('machEmergencyTokenContent');
  if(!el||!selMachine)return;
  try{
    const r=await fetch(API+'/machines/'+encodeURIComponent(selMachine)+'/emergency-tokens');
    if(!r.ok){el.innerHTML='<span style="color:var(--muted)">Unable to load emergency tokens.</span>';return;}
    const tokens=await r.json();
    if(!tokens.length){el.innerHTML='<span style="color:var(--muted)">No emergency tokens uploaded. Run <code>bsafe license-upload-emergency --repo &lt;path&gt;</code> on the agent.</span>';return;}
    let h='<div style="display:flex;flex-direction:column;gap:.5rem">';
    for(const t of tokens){
      const rp=String(t.repoPath||'');
      h+='<div style="display:flex;align-items:center;gap:.75rem;flex-wrap:wrap">';
      h+='<span style="word-break:break-all;font-size:.9rem">'+escHtml(rp)+'</span>';
      h+='<span style="color:var(--muted);font-size:.8rem">'+fmtTs(t.updatedAt)+'</span>';
      h+='<button class="btn btn-sm btn-outline" data-repo="'+escHtml(rp)+'" onclick="downloadEmergencyToken(this.getAttribute(\'data-repo\'))">Download</button>';
      h+='</div>';
    }
    h+='</div>';
    el.innerHTML=h;
  }catch(e){el.innerHTML='<span style="color:var(--red)">Error: '+escHtml(e.message)+'</span>';}
}
function downloadEmergencyToken(repoPath){
  if(!selMachine)return;
  const url=API+'/machines/'+encodeURIComponent(selMachine)+'/emergency-token?repo='+encodeURIComponent(repoPath);
  window.location.href=url;
}
async function loadMachineCommands(){
  let url=API+'/commands?machine='+encodeURIComponent(selMachine);
  if(selPlan)url+='&plan='+encodeURIComponent(selPlan);
  try{const r=await fetch(url);
    if(!r.ok)return;const cmds=await r.json();machineCommands=cmds||[];
    const clrBtn=document.getElementById('clearCmdsBtn');
    if(clrBtn)clrBtn.style.display=cmds.length?'':'none';
    let h='';if(!cmds.length)h='<div class="empty" style="padding:1rem">No commands queued.</div>';
    else{h='<table><thead><tr><th>Command</th><th>Args</th><th>Status</th><th>Schedule</th><th>Created</th><th>By</th><th>Delivery</th><th>Correlation</th><th>Result</th><th></th></tr></thead><tbody>';
      for(const c of cmds){
        h+='<tr><td style="font-weight:600;white-space:nowrap">'+escHtml(c.command)+'</td><td style="max-width:320px">'+detailCell(domSafeId(c.id)+'-args',c.args||'')+'</td><td>'+badge(c.status==='completed'?'success':c.status==='pending'?'warning':c.status==='running'?'warning':c.status==='expired'?'cancelled':c.status)+'</td><td style="white-space:nowrap">'+(c.schedule_utc?fmtTs(c.schedule_utc):'Now')+'</td><td style="white-space:nowrap">'+fmtTs(c.created)+'</td><td>'+escHtml(c.createdBy||'')+'</td><td style="font-size:.78rem">'+deliveryCell(c)+'</td><td style="font-size:.78rem;max-width:180px">'+detailCell(domSafeId(c.id)+'-corr',c.correlation_id||'-')+'</td><td style="font-size:.78rem;max-width:320px">'+detailCell(domSafeId(c.id)+'-result',c.result||'-')+'</td><td>';
        if(c.status==='pending'||c.status==='completed'||c.status==='failed'||c.status==='expired')h+='<button class="btn btn-danger btn-sm" onclick="delCmd(\''+c.id+'\')">Del</button>';
        h+='</td></tr>'}h+='</tbody></table>'}
    document.getElementById('machCmdTable').innerHTML=h;
    renderMachineLogs();
  }catch(e){reportUiError('Load machine commands failed',e)}
}
async function loadScheduledJobs(){
  try{
    const r=await fetch(API+'/commands');
    if(!r.ok)return;
    scheduledCommands=await r.json();
    renderScheduledJobs();
  }catch(e){reportUiError('Load scheduled jobs failed',e)}
}
function renderScheduledJobs(){
  const machineFilter=(document.getElementById('schedFilterMachine').value||'').trim().toLowerCase();
  const statusFilter=(document.getElementById('schedFilterStatus').value||'').trim().toLowerCase();
  let rows=(scheduledCommands||[]).slice();
  rows=rows.filter(c=>!!c.schedule_utc);
  if(machineFilter)rows=rows.filter(c=>String(c.machine||'').toLowerCase().indexOf(machineFilter)>=0);
  if(statusFilter)rows=rows.filter(c=>String(c.status||'').toLowerCase()===statusFilter);
  rows.sort((a,b)=>String(a.schedule_utc||'').localeCompare(String(b.schedule_utc||'')));
  const el=document.getElementById('scheduledJobsTable');
  if(!rows.length){el.innerHTML='<div class="empty">No scheduled jobs found.</div>';return;}
  let h='<table><thead><tr><th>Schedule</th><th>Machine</th><th>Plan</th><th>Command</th><th>Args</th><th>Status</th><th>Created</th><th>By</th><th>Delivery</th><th>Correlation</th><th>Actions</th></tr></thead><tbody>';
  for(const c of rows){
    let act='-';
    if((c.status||'')==='pending'){
      const id=encodeURIComponent(c.id||'');
      const sch=encodeURIComponent(c.schedule_utc||'');
      act='<button class="btn btn-sm" style="background:var(--surface2);color:var(--text);border:1px solid var(--border);margin-right:.35rem" onclick="schedRunNowByEnc(\''+id+'\')">Run now</button>'
        +'<button class="btn btn-sm" style="background:var(--surface2);color:var(--text);border:1px solid var(--border);margin-right:.35rem" onclick="schedSkipOnceByEnc(\''+id+'\')">Skip once</button>'
        +'<button class="btn btn-primary btn-sm" onclick="schedOpenEditModalByEnc(\''+id+'\',\''+sch+'\')">Edit schedule</button>';
    }
    h+='<tr><td>'+fmtTs(c.schedule_utc)+'</td><td>'+escHtml(c.machine||'')+'</td><td>'+escHtml(c.plan_name||'default')+'</td><td style="font-weight:600">'+escHtml(c.command||'')+'</td><td style="max-width:320px">'+detailCell(domSafeId(c.id)+'-sched-args',c.args||'')+'</td><td>'+badge(c.status==='completed'?'success':c.status==='pending'?'warning':c.status==='running'?'warning':c.status||'pending')+'</td><td>'+fmtTs(c.created)+'</td><td>'+escHtml(c.createdBy||'-')+'</td><td style="font-size:.78rem">'+deliveryCell(c)+'</td><td style="font-size:.78rem;max-width:180px">'+detailCell(domSafeId(c.id)+'-sched-corr',c.correlation_id||'-')+'</td><td>'+act+'</td></tr>';
  }
  h+='</tbody></table>';
  el.innerHTML=h;
}
async function schedRunNow(id){
  if(!id)return;
  const r=await fetch(API+'/commands/'+encodeURIComponent(id)+'/run-now',{method:'POST'});
  const j=await r.json().catch(()=>({}));
  if(!r.ok){alert(j.error||'Run now failed');return}
  await loadScheduledJobs();
  if(selMachine)loadMachineCommands();
}
async function schedSkipOnce(id){
  if(!id)return;
  const r=await fetch(API+'/commands/'+encodeURIComponent(id)+'/skip-once',{method:'POST'});
  const j=await r.json().catch(()=>({}));
  if(!r.ok){alert(j.error||'Skip once failed');return}
  await loadScheduledJobs();
  if(selMachine)loadMachineCommands();
}
function schedRunNowByEnc(idEnc){return schedRunNow(decodeURIComponent(idEnc||''));}
function schedSkipOnceByEnc(idEnc){return schedSkipOnce(decodeURIComponent(idEnc||''));}
)BSAFE_JS2" + R"BSAFE_JS2A(
function utcIsoToLocalInputValue(iso){
  if(!iso)return '';
  const d=new Date(iso);
  if(isNaN(d))return '';
  const p=(n)=>String(n).padStart(2,'0');
  return d.getFullYear()+'-'+p(d.getMonth()+1)+'-'+p(d.getDate())+'T'+p(d.getHours())+':'+p(d.getMinutes());
}
let schedEditCommandId='';
function schedModalBackdrop(ev){if(ev.target&&ev.target.id==='schedEditModal')closeSchedEditModal();}
function schedOpenEditModal(id,currentUtc){
  if(!id)return;
  schedEditCommandId=id;
  document.getElementById('schedEditMsg').innerHTML='';
  document.getElementById('schedEditWhen').value=utcIsoToLocalInputValue(currentUtc||'');
  document.getElementById('schedEditModal').classList.add('show');
}
function closeSchedEditModal(){
  document.getElementById('schedEditModal').classList.remove('show');
  schedEditCommandId='';
}
async function saveSchedEditModal(){
  if(!schedEditCommandId)return;
  const localVal=(document.getElementById('schedEditWhen').value||'').trim();
  const utcVal=toUtcIsoFromLocalInput(localVal);
  if(!utcVal){
    document.getElementById('schedEditMsg').innerHTML='<div class="msg-err">Pick a valid date and time.</div>';
    return;
  }
  if(Date.parse(utcVal)<=Date.now()){
    document.getElementById('schedEditMsg').innerHTML='<div class="msg-err">Schedule must be in the future.</div>';
    return;
  }
  const r=await fetch(API+'/commands/'+encodeURIComponent(schedEditCommandId)+'/reschedule',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({schedule_utc:utcVal})});
  const j=await r.json().catch(()=>({}));
  if(!r.ok){
    document.getElementById('schedEditMsg').innerHTML='<div class="msg-err">'+(j.error||'Edit schedule failed')+'</div>';
    return;
  }
  closeSchedEditModal();
  await loadScheduledJobs();
  if(selMachine)loadMachineCommands();
}
function schedOpenEditModalByEnc(idEnc,utcEnc){return schedOpenEditModal(decodeURIComponent(idEnc||''),decodeURIComponent(utcEnc||''));}
function toUtcIsoFromLocalInput(v){
  if(!v)return '';
  const d=new Date(v);
  if(isNaN(d))return '';
  return d.toISOString().replace(/\.\d{3}Z$/,'Z');
}
let commandPollHandle=null;
async function pollForCommandResult(cmdId,msgElId,op){
  const msgEl=document.getElementById(msgElId||'cmdMsg');
  if(!msgEl)return;
  const done=(c)=>{
    if(!commandPollHandle)return;
    clearInterval(commandPollHandle);
    commandPollHandle=null;
    const st=c.status||'';
    const res=(c.result||'').trim();
    if(st==='completed'){
      msgEl.innerHTML='<div class="msg-ok">Command completed. '+(res?'Result: '+escHtml(res.substring(0,200)):'')+'</div>';
    }else if(st==='failed'){
      msgEl.innerHTML='<div class="msg-err">Command failed. '+(res?' '+escHtml(res.substring(0,200)):'')+'</div>';
    }else{
      msgEl.innerHTML='<div class="msg-ok">Command '+st+'. '+(res?' '+escHtml(res.substring(0,200)):'')+'</div>';
    }
  };
  let elapsed=0;
  commandPollHandle=setInterval(async ()=>{
    elapsed+=2;
    if(elapsed>60){clearInterval(commandPollHandle);commandPollHandle=null;return}
    await loadMachineCommands();
    const c=machineCommands.find(x=>x.id===cmdId);
    if(c&&['completed','failed','expired'].indexOf(c.status||'')>=0){done(c)}
  },2000);
}
async function queueRemoteCommand(op,args,msgElId,scheduleUtc){
  const msgEl=document.getElementById(msgElId||'cmdMsg');
  if(!selMachine){if(msgEl)msgEl.innerHTML='<div class="msg-err">No machine selected.</div>';return false}
  if(queueCommandInFlight){if(msgEl)msgEl.innerHTML='<div class="msg-err">Another command request is already in flight.</div>';return false}
  queueCommandInFlight=true;
  const reqId=mkReqId();
  try{
    const r=await fetch(API+'/commands',{method:'POST',headers:{'Content-Type':'application/json','X-Request-Id':reqId},
      body:JSON.stringify({machine:selMachine,plan_name:(selPlan||'default'),command:op,args:(args||''),schedule_utc:(scheduleUtc||'')})});
    const j=await r.json().catch(()=>({}));
    if(!r.ok){if(msgEl)msgEl.innerHTML='<div class="msg-err">'+(j.error||'Failed')+' (req '+reqId+')</div>';return false}
    if(msgEl)msgEl.innerHTML='<div class="msg-ok">Command queued ('+op+'). Polling for result...</div>';
    await loadMachineCommands();
    if(j.id)pollForCommandResult(j.id,msgElId,op);
    return true;
  }catch(e){
    if(msgEl)msgEl.innerHTML='<div class="msg-err">Error</div>';
    return false;
  }finally{
    queueCommandInFlight=false;
  }
}
async function sendCmd(){
  const op=document.getElementById('cmdOp').value;let args=document.getElementById('cmdArgs').value.trim();
  const scheduleUtc=toUtcIsoFromLocalInput((document.getElementById('cmdScheduleLocal').value||'').trim());
  if(!selMachine){document.getElementById('cmdMsg').innerHTML='<div class="msg-err">No machine selected.</div>';return}
  if(op==='license-activate'){
    if(args.indexOf('--license-key')<0){document.getElementById('cmdMsg').innerHTML='<div class="msg-err">license-activate requires --license-key in Extra args.</div>';return}
  }
  const ok=await queueRemoteCommand(op,args.trim(),'cmdMsg',scheduleUtc);
  if(ok){document.getElementById('cmdArgs').value='';document.getElementById('cmdScheduleLocal').value='';}
}
const LIC_SERVER_URL='https://www.bsafesoft.com';
function buildLicCommonArgs(){
  const a=['--license-server "'+LIC_SERVER_URL+'"'];
  const skip=!!document.getElementById('licDontVerify').checked;
  if(skip)a.push('--dont-verify-cert');
  return a;
}
async function queueLicenseActivate(){
  const key=(document.getElementById('licKey').value||'').trim();
  if(!key){
    document.getElementById('licMsg').innerHTML='<div class="msg-err">License key is required for activate.</div>';
    return;
  }
  const args=buildLicCommonArgs();
  args.push('--license-key "'+String(key).replace(/\\/g,'\\\\').replace(/"/g,'\\"')+'"');
  await queueRemoteCommand('license-activate',args.join(' '),'licMsg');
}
async function queueLicenseRefresh(){
  const args=buildLicCommonArgs();
  await queueRemoteCommand('license-refresh',args.join(' '),'licMsg');
}
async function queueLicenseStatus(){
  await queueRemoteCommand('license-status','','licMsg');
}
async function queueLicenseClearCache(){
  await queueRemoteCommand('license-clear-cache','','licMsg');
}
function reportEmailMsg(elId,html){const el=document.getElementById(elId||'reportEmailMsg');if(el)el.innerHTML=html;}
function queueReportEmailGet(){
  queueRemoteCommand('report-email-get','--telemetry','reportEmailMsg').then(ok=>{if(ok)reportEmailMsg('reportEmailMsg','<div class="msg-ok">Get config queued. Check Command Queue for result; refresh to see output.</div>');});}
function queueReportEmailSave(){
  const to=(document.getElementById('reportEmailTo')&&document.getElementById('reportEmailTo').value||'').trim();
  const host=(document.getElementById('reportSmtpHost')&&document.getElementById('reportSmtpHost').value||'').trim();
  if(!to||!host){reportEmailMsg('reportEmailMsg','<div class="msg-err">Email To and SMTP host are required.</div>');return;}
  const from=(document.getElementById('reportEmailFrom')&&document.getElementById('reportEmailFrom').value||'').trim();
  const port=(document.getElementById('reportSmtpPort')&&document.getElementById('reportSmtpPort').value||'587').trim()||'587';
  const useTls=document.getElementById('reportSmtpUseTls')&&document.getElementById('reportSmtpUseTls').checked;
  const user=(document.getElementById('reportSmtpUser')&&document.getElementById('reportSmtpUser').value||'').trim();
  const pass=(document.getElementById('reportSmtpPass')&&document.getElementById('reportSmtpPass').value||'').trim();
  const args=['--report-email-to "'+String(to).replace(/\\/g,'\\\\').replace(/"/g,'\\"')+'"','--report-smtp-host "'+String(host).replace(/\\/g,'\\\\').replace(/"/g,'\\"')+'"'];
  if(from)args.push('--report-email-from "'+String(from).replace(/\\/g,'\\\\').replace(/"/g,'\\"')+'"');
  args.push('--report-smtp-port '+port);
  args.push(useTls?'--report-smtp-use-tls':'--report-smtp-no-tls');
  if(user)args.push('--report-smtp-user "'+String(user).replace(/\\/g,'\\\\').replace(/"/g,'\\"')+'"');
  if(pass)args.push('--report-smtp-password "'+String(pass).replace(/\\/g,'\\\\').replace(/"/g,'\\"')+'"');
  queueRemoteCommand('report-email-set',args.join(' '),'reportEmailMsg').then(ok=>{if(ok)reportEmailMsg('reportEmailMsg','<div class="msg-ok">Save queued. Test to validate delivery.</div>');});}
function queueReportEmailTest(){
  queueRemoteCommand('report-email-test','','reportEmailMsg').then(ok=>{if(ok)reportEmailMsg('reportEmailMsg','<div class="msg-ok">Test queued. Check Command Queue for result (test email sent or failed).</div>');});}
function queueReportEmailClear(){
  if(!confirm('Clear report email config for this machine?'))return;
  queueRemoteCommand('report-email-clear','','reportEmailMsg').then(ok=>{if(ok){reportEmailMsg('reportEmailMsg','<div class="msg-ok">Clear queued.</div>');document.getElementById('reportEmailTo').value='';document.getElementById('reportEmailFrom').value='';document.getElementById('reportSmtpHost').value='';document.getElementById('reportSmtpPort').value='587';document.getElementById('reportSmtpUseTls').checked=true;document.getElementById('reportSmtpUser').value='';document.getElementById('reportSmtpPass').value='';}});}
async function delCmd(id){
  if(!confirm('Delete this command?'))return;
  try{const r=await fetch(API+'/commands/'+id,{method:'DELETE'});if(!r.ok)return;loadMachineCommands()}catch(e){reportUiError('Delete command failed',e)}
}
async function clearAllCommands(){
  if(!machineCommands.length)return;
  if(!confirm('Delete all '+machineCommands.length+' commands for this machine?'))return;
  const btn=document.getElementById('clearCmdsBtn');if(btn){btn.disabled=true;btn.textContent='Clearing...';}
  let ok=0;
  for(const c of machineCommands){
    try{const r=await fetch(API+'/commands/'+c.id,{method:'DELETE'});if(r.ok)ok++;}catch(_){}
  }
  if(btn){btn.disabled=false;btn.textContent='Clear All';}
  loadMachineCommands();
}
)BSAFE_JS2A" + R"BSAFE_JS2B(
async function disconnectMachine(scope,purgeReports){
  if(!selMachine)return;
  if(disconnectInFlight){
    const busyEl=document.getElementById('machAgentMsg');
    if(busyEl)busyEl.innerHTML='<div class="msg-err">Disconnect already in progress.</div>';
    return;
  }
  const machineToRemove=selMachine;
  const planToRemove=selPlan||'';
  const mode=(scope==='plan'&&planToRemove)?'plan':'machine';
  const target=(mode==='plan')?(machineToRemove+' / '+planToRemove):machineToRemove;
  const purge=!!purgeReports;
  const warn=purge?' This also removes historical reports for target.':'';
  if(!confirm('Disconnect "'+target+'" in '+mode+' mode?'+warn))return;
  const msgEl=document.getElementById('machAgentMsg');
  msgEl.innerHTML='';
  disconnectInFlight=true;
  const reqId=mkReqId();
  try{
    let url=API+'/agents/'+encodeURIComponent(machineToRemove);
    const qs=[];
    qs.push('scope='+encodeURIComponent(mode));
    if(mode==='plan')qs.push('plan='+encodeURIComponent(planToRemove));
    if(purge)qs.push('purgeReports=1');
    if(qs.length)url+='?'+qs.join('&');
    const r=await fetch(url,{method:'DELETE',headers:{'X-Request-Id':reqId}});
    const j=await r.json().catch(()=>({}));
    if(!r.ok){msgEl.innerHTML='<div class="msg-err">'+(j.error||'Disconnect failed.')+' (req '+reqId+')</div>';return}
    const planMatches=(v)=>mode!=='plan'||(normalizePlanName(v)===normalizePlanName(planToRemove));
    agents=agents.filter(a=>!(a.machine===machineToRemove&&planMatches(a.plan_name)));
    reports=reports.filter(rep=>!(rep.machine===machineToRemove&&planMatches(rep.plan_name)));
    activities=activities.filter(a=>!(a.machine===machineToRemove&&planMatches(a.plan_name)));

    renderSummary();renderActivity();renderAgents();renderMachines();renderTable();
    selMachine='';selPlan='';
    showTab('dashboard');
    document.getElementById('tabMachine').style.display='none';
    const rem=(j.removed||{});
    document.getElementById('refreshInfo').textContent='Disconnected '+target+' (agent='+(rem.agentFileRemoved?'yes':'no')+', reports='+(rem.reports||0)+', activities='+(rem.activities||0)+', commands='+(rem.commands||0)+')';
    msgEl.innerHTML='<div class="msg-ok">Disconnect completed. Request '+(j.requestId||reqId)+'.</div>';
    refresh();
  }catch(e){msgEl.innerHTML='<div class="msg-err">Error disconnecting client.</div>'}
  finally{disconnectInFlight=false}
}
async function checkSession(){
  try{const r=await fetch('/auth/me');if(!r.ok){window.location.href='/login';return}
    const j=await r.json();currentUser=j.username;currentRole=j.role;
    document.getElementById('userInfo').textContent=j.username+' ('+j.role+')';
    if(canManageUsers()){document.getElementById('tabUsers').style.display='';}
    if(canOperateAgents())loadManagerConfig();
  }catch(e){window.location.href='/login'}
}
function doLogout(){fetch('/auth/logout',{method:'POST'}).finally(()=>window.location.href='/login')}
function updateCmdArgsHint(){
  const op=document.getElementById('cmdOp').value;
  const args=document.getElementById('cmdArgs');
  const hint=document.getElementById('cmdArgsHint');
  if(!args||!hint)return;
  if(op==='backup'){
    args.placeholder='e.g. --volume C: --no-transient';
    hint.textContent='Backup example: --volume C: --no-transient';
  }else if(op==='restore'){
    args.placeholder='e.g. --manifest <path.bmf> --to C:\\RestoreTarget';
    hint.textContent='Restore example: --manifest <file> --to <path> (adjust for your workflow).';
  }else if(op==='license-activate'){
    args.placeholder='e.g. --license-key BSAFE-XXXX --dont-verify-cert';
    hint.textContent='Required: --license-key (server auto-set to '+LIC_SERVER_URL+')';
  }else if(op==='license-refresh'){
    args.placeholder='e.g. --dont-verify-cert';
    hint.textContent='Server auto-set to '+LIC_SERVER_URL+'.';
  }else if(op==='license-status'){
    args.placeholder='No extra args required';
    hint.textContent='Reads current machine license cache.';
  }else if(op==='license-clear-cache'){
    args.placeholder='No extra args required';
    hint.textContent='Clears local machine license cache (HKLM).';
  }else if(op==='diag'){
    args.placeholder='e.g. vss --volume C:';
    hint.textContent='Use subcommand in args, for example: vss --volume C:';
  }else if(op==='put-details'){
    args.placeholder='e.g. --repo D:\\BSAFERepo';
    hint.textContent='Refresh machine identity details in repo database.';
  }else if(op==='get-details'){
    args.placeholder='e.g. --repo D:\\BSAFERepo';
    hint.textContent='Read repo details (includes stored BitLocker keys if present).';
  }else if(op==='store-bitlocker'){
    args.placeholder='e.g. --repo D:\\BSAFERepo';
    hint.textContent='Collect BitLocker recovery keys from local drives and store in repo database.';
  }else if(op==='plan-add'){
    args.placeholder='e.g. --repo D:\\BSAFERepo --name nightly --plan-type incremental --schedule-mode daily --schedule-time 02:00';
    hint.textContent='Create scheduled plan on agent (UTC schedule).';
  }else if(op==='plan-update'){
    args.placeholder='e.g. --repo D:\\BSAFERepo --name nightly --schedule-mode weekly --schedule-time sun@02:00';
    hint.textContent='Update plan schedule or settings on agent.';
  }else if(op==='plan-delete'){
    args.placeholder='e.g. --repo D:\\BSAFERepo --name nightly';
    hint.textContent='Delete plan from agent repo.';
  }else if(op==='plan-list'){
    args.placeholder='e.g. --repo D:\\BSAFERepo';
    hint.textContent='List plans and schedules on agent.';
  }else if(op==='plan-run'){
    args.placeholder='e.g. --repo D:\\BSAFERepo --name nightly';
    hint.textContent='Run one plan immediately.';
  }else if(op==='report-email-get'){
    args.placeholder='e.g. --telemetry';
    hint.textContent='Use --telemetry for parseable output. Or use Report email section below.';
  }else if(op==='report-email-set'){
    args.placeholder='e.g. --report-email-to admin@example.com --report-smtp-host smtp.example.com --report-smtp-port 587 --report-smtp-use-tls';
    hint.textContent='Required: --report-email-to, --report-smtp-host. Optional: --report-email-from, --report-smtp-port, --report-smtp-use-tls/--report-smtp-no-tls, --report-smtp-user, --report-smtp-password. Or use Report email section.';
  }else if(op==='report-email-clear'){
    args.placeholder='No args';
    hint.textContent='Removes report email config from registry.';
  }else if(op==='report-email-test'){
    args.placeholder='No args';
    hint.textContent='Sends test email using saved settings. Check Command Queue for result.';
  }else{
    args.placeholder='e.g. --latest';
    hint.textContent='';
  }
}
)BSAFE_JS2B" + R"BSAFE_JS3(
async function loadUsers(){
  try{const r=await fetch('/auth/users');if(!r.ok)return;const users=await r.json();
    let h='<table class="user-table"><thead><tr><th>Username</th><th>Role</th><th>Machine Scope</th><th>Group Scope</th><th>Created</th><th>Last Login</th><th>Actions</th></tr></thead><tbody>';
    for(const u of users){const unameSafe=jsAttrString(u.username);
      h+='<tr><td>'+escHtml(u.username)+'</td><td>'+escHtml(u.role)+'</td><td>'+escHtml(u.scopeMachines||'-')+'</td><td>'+escHtml(u.scopeGroups||'-')+'</td><td>'+fmtTs(u.created)+'</td><td>'+fmtTs(u.lastLogin)+'</td><td>';
      if(u.username!=='admin'||users.filter(x=>x.role==='admin').length>1)h+='<button class="btn btn-danger btn-sm" onclick="delUser(\''+unameSafe+'\')">Delete</button> ';
      h+='<button class="btn btn-sm" style="background:var(--surface2);color:var(--text);border:1px solid var(--border)" onclick="resetPw(\''+unameSafe+'\')">Reset PW</button>';
      h+='</td></tr>'}h+='</tbody></table>';document.getElementById('userTableWrap').innerHTML=h}catch(e){reportUiError('Load users failed',e)}
}
async function addUser(){const u=document.getElementById('newUser').value.trim();const p=document.getElementById('newUserPw').value;const r=document.getElementById('newUserRole').value;
  const sm=document.getElementById('newUserScopeMachines').value.trim();
  const sg=document.getElementById('newUserScopeGroups').value.trim();
  if(!u||!p){umsg('Username and password required.','err');return}
  if(p.length<8){umsg('Password must be at least 8 characters.','err');return}
  try{const res=await fetch('/auth/users',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({username:u,password:p,role:r,scopeMachines:sm,scopeGroups:sg})});const j=await res.json();
    if(!res.ok){umsg(j.error||'Failed.','err');return}umsg('User added.','ok');document.getElementById('newUser').value='';document.getElementById('newUserPw').value='';document.getElementById('newUserScopeMachines').value='';document.getElementById('newUserScopeGroups').value='';loadUsers()}catch(e){umsg('Error.','err')}
}
async function delUser(name){if(!confirm('Delete user "'+name+'"?'))return;
  const reqId=mkReqId();
  try{const r=await fetch('/auth/users/'+encodeURIComponent(name),{method:'DELETE',headers:{'X-Request-Id':reqId}});const j=await r.json();if(!r.ok){umsg((j.error||'Failed.')+' (req '+reqId+')','err');return}umsg('Deleted (req '+(j.requestId||reqId)+').','ok');loadUsers()}catch(e){umsg('Error.','err')}
}
async function resetPw(name){const np=prompt('New password for '+name+':');if(!np)return;
  const reqId=mkReqId();
  try{const r=await fetch('/auth/users/'+encodeURIComponent(name)+'/reset-password',{method:'POST',headers:{'Content-Type':'application/json','X-Request-Id':reqId},body:JSON.stringify({newPassword:np})});const j=await r.json();if(!r.ok){umsg((j.error||'Failed.')+' (req '+reqId+')','err');return}umsg('Password reset (req '+(j.requestId||reqId)+').','ok')}catch(e){umsg('Error.','err')}
}
function umsg(m,t){document.getElementById('userMsg').innerHTML='<div class="msg-'+(t==='ok'?'ok':'err')+'">'+escHtml(String(m==null?'':m))+'</div>'}
async function loadGroups(){
  try{
    const r=await fetch(API+'/groups');
    if(!r.ok)return;
    groups=await r.json();
    let h='';
    if(!groups.length){h='<div class="empty" style="padding:1rem">No groups defined.</div>';}
    else{
      h='<table class="user-table"><thead><tr><th>Group</th><th>Description</th><th>Machines</th><th>Actions</th></tr></thead><tbody>';
      for(const g of groups){
        const machines=(g.machines||[]);
        let mHtml='-';
        if(machines.length){
          mHtml=machines.map(m=>{
            const mEnc=encodeURIComponent(m),gEnc=encodeURIComponent(g.name);
            return '<span style="display:inline-flex;align-items:center;gap:.35rem;margin-right:.4rem">'+escHtml(m)+' <button class="btn btn-danger btn-sm" onclick="delGroupMemberByEnc(\''+gEnc+'\',\''+mEnc+'\')">x</button></span>';
          }).join('');
        }
        const gEnc=encodeURIComponent(g.name);
        h+='<tr><td>'+escHtml(g.name)+'</td><td>'+escHtml(g.description||'')+'</td><td>'+mHtml+'</td><td><button class="btn btn-danger btn-sm" onclick="delGroupByEnc(\''+gEnc+'\')">Delete Group</button></td></tr>';
      }
      h+='</tbody></table>';
    }
    document.getElementById('groupTableWrap').innerHTML=h;
  }catch(e){reportUiError('Load groups failed',e)}
}
async function addGroup(){
  const name=document.getElementById('newGroupName').value.trim();
  const description=document.getElementById('newGroupDesc').value.trim();
  if(!name){umsg('Group name required.','err');return}
  try{
    const r=await fetch(API+'/groups',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({name,description})});
    const j=await r.json().catch(()=>({}));
    if(!r.ok){umsg(j.error||'Group update failed.','err');return}
    umsg('Group saved.','ok');
    loadGroups();
  }catch(e){umsg('Error.','err')}
}
async function addGroupMember(){
  const group=document.getElementById('newGroupMemberGroup').value.trim();
  const machine=document.getElementById('newGroupMemberMachine').value.trim();
  if(!group||!machine){umsg('Group and machine are required.','err');return}
  try{
    const r=await fetch(API+'/groups/memberships',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({group,machine})});
    const j=await r.json().catch(()=>({}));
    if(!r.ok){umsg(j.error||'Membership update failed.','err');return}
    umsg('Machine added to group.','ok');
    loadGroups();
  }catch(e){umsg('Error.','err')}
}
async function delGroup(name){
  if(!confirm('Delete group "'+name+'" and all memberships?'))return;
  try{
    const r=await fetch(API+'/groups?name='+encodeURIComponent(name),{method:'DELETE'});
    const j=await r.json().catch(()=>({}));
    if(!r.ok){umsg(j.error||'Delete failed.','err');return}
    umsg('Group deleted.','ok');
    loadGroups();
  }catch(e){umsg('Error.','err')}
}
async function delGroupByEnc(nameEnc){
  return delGroup(decodeURIComponent(nameEnc||''));
}
async function delGroupMember(group,machine){
  if(!group||!machine)return;
  if(!confirm('Remove machine "'+machine+'" from group "'+group+'"?'))return;
  try{
    const r=await fetch(API+'/groups/memberships?group='+encodeURIComponent(group)+'&machine='+encodeURIComponent(machine),{method:'DELETE'});
    const j=await r.json().catch(()=>({}));
    if(!r.ok){umsg(j.error||'Delete membership failed.','err');return}
    umsg('Group membership removed.','ok');
    loadGroups();
  }catch(e){umsg('Error.','err')}
}
async function delGroupMemberByEnc(groupEnc,machineEnc){
  return delGroupMember(decodeURIComponent(groupEnc||''),decodeURIComponent(machineEnc||''));
}
async function changeMyPw(){const cur=document.getElementById('cpCur').value;const np=document.getElementById('cpNew').value;const nc=document.getElementById('cpConf').value;
  if(!cur||!np){document.getElementById('cpMsg').innerHTML='<div class="msg-err">Fill all fields.</div>';return}
  if(np!==nc){document.getElementById('cpMsg').innerHTML='<div class="msg-err">Passwords do not match.</div>';return}
  if(np.length<8){document.getElementById('cpMsg').innerHTML='<div class="msg-err">Min 8 characters.</div>';return}
  try{const r=await fetch('/auth/change-password',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({currentPassword:cur,newPassword:np})});const j=await r.json();
    if(!r.ok){document.getElementById('cpMsg').innerHTML='<div class="msg-err">'+(j.error||'Failed.')+'</div>';return}
    document.getElementById('cpMsg').innerHTML='<div class="msg-ok">Password changed.</div>';document.getElementById('cpCur').value='';document.getElementById('cpNew').value='';document.getElementById('cpConf').value=''}catch(e){document.getElementById('cpMsg').innerHTML='<div class="msg-err">Error.</div>'}
}
function clearAgentSearch(){agentSearchTerm='';const el=document.getElementById('agentSearch');if(el)el.value='';renderAgents()}
function clearMachineSearch(){machineSearchTerm='';const el=document.getElementById('machineSearch');if(el)el.value='';renderMachines()}
const _agentSearchEl=document.getElementById('agentSearch');
if(_agentSearchEl)_agentSearchEl.addEventListener('input',()=>{agentSearchTerm=_agentSearchEl.value||'';renderAgents()});
const _machineSearchEl=document.getElementById('machineSearch');
if(_machineSearchEl)_machineSearchEl.addEventListener('input',()=>{machineSearchTerm=_machineSearchEl.value||'';renderMachines()});
function initPwToggles(){
  var eyeOn='<svg class="pw-icon-on" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M1 12s4-8 11-8 11 8 11 8-4 8-11 8-11-8-11-8z"/><circle cx="12" cy="12" r="3"/></svg>';
  var eyeOff='<svg class="pw-icon-off" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2"><path d="M17.94 17.94A10.07 10.07 0 0112 20c-7 0-11-8-11-8a18.45 18.45 0 015.06-5.94M9.9 4.24A9.12 9.12 0 0112 4c7 0 11 8 11 8a18.5 18.5 0 01-2.16 3.19m-6.72-1.07a3 3 0 11-4.24-4.24"/><line x1="1" y1="1" x2="23" y2="23"/></svg>';
  document.querySelectorAll('.pw-wrap').forEach(function(w){if(w.querySelector('.pw-toggle-btn'))return;var i=w.querySelector('input[type="password"]');if(!i)return;var b=document.createElement('button');b.type='button';b.className='pw-toggle-btn';b.setAttribute('aria-label','Show password');b.setAttribute('title','Show password');b.innerHTML=eyeOn+eyeOff;b.onclick=function(){var v=i.type==='text';i.type=v?'password':'text';w.classList.toggle('pw-visible',!v);b.setAttribute('aria-label',v?'Show password':'Hide password');b.setAttribute('title',v?'Show password':'Hide password');};w.appendChild(b);});
}
checkSession();updateCmdArgsHint();initPwToggles();refresh();setInterval(refresh,10000);
</script></body></html>
)BSAFE_JS3";

// ---------------------------------------------------------------------------
// HTTP parsing (uses Connection abstraction)
// ---------------------------------------------------------------------------

struct HttpRequest {
  std::string method;
  std::string path;
  std::string rawTarget;
  std::unordered_map<std::string, std::string> headers;
  std::string body;
};

struct HttpResponse {
  int status = 200;
  std::string statusText = "OK";
  std::string contentType = "text/html; charset=utf-8";
  std::string body;
  std::vector<std::string> extraHeaders;
};

static const size_t kMaxLineLen = 8192;

static bool conn_recv_line(Connection& c, std::string& line, int timeout_ms = 10000) {
  line.clear();
  char ch;
  DWORD t = (DWORD)timeout_ms;
  setsockopt(c.sock, SOL_SOCKET, SO_RCVTIMEO, (const char*)&t, sizeof(t));
  while (true) {
    int n = c.Recv(&ch, 1);
    if (n <= 0) return !line.empty();
    if (ch == '\n') return true;
    if (ch != '\r') {
      if (line.size() >= kMaxLineLen) return false;
      line += ch;
    }
  }
}

static bool conn_recv_exact(Connection& c, std::string& buf, size_t count) {
  buf.resize(count);
  size_t got = 0;
  while (got < count) {
    int n = c.Recv(&buf[got], (int)(count - got));
    if (n <= 0) return false;
    got += n;
  }
  return true;
}

static HttpRequest parse_request(Connection& c) {
  HttpRequest req;
  std::string requestLine;
  if (!conn_recv_line(c, requestLine)) return req;

  size_t sp1 = requestLine.find(' ');
  size_t sp2 = requestLine.find(' ', sp1 + 1);
  if (sp1 == std::string::npos) return req;
  req.method = requestLine.substr(0, sp1);
  if (sp2 != std::string::npos) req.path = requestLine.substr(sp1 + 1, sp2 - sp1 - 1);
  else req.path = requestLine.substr(sp1 + 1);
  req.rawTarget = req.path;

  // Normalize path for routing: strip query string, ensure leading slash, lowercase
  size_t q = req.path.find('?');
  if (q != std::string::npos) req.path.resize(q);
  while (!req.path.empty() && req.path[0] == ' ') req.path.erase(0, 1);
  if (req.path.empty() || req.path[0] != '/') req.path = "/" + req.path;
  for (char& ch : req.path) ch = (char)tolower((unsigned char)ch);

  std::string hdr;
  int hdrCount = 0;
  while (conn_recv_line(c, hdr) && !hdr.empty()) {
    if (++hdrCount > 100) return req;
    size_t colon = hdr.find(':');
    if (colon == std::string::npos) continue;
    std::string key = hdr.substr(0, colon);
    std::string val = hdr.substr(colon + 1);
    while (!val.empty() && val[0] == ' ') val.erase(val.begin());
    for (char& ch : key) ch = (char)tolower((unsigned char)ch);
    req.headers[key] = val;
  }

  auto it = req.headers.find("content-length");
  if (it != req.headers.end()) {
    size_t len = 0;
    try { len = std::stoull(it->second); } catch (...) {}
    if (len > 0 && len < 10 * 1024 * 1024) {
      conn_recv_exact(c, req.body, len);
    }
  }
  return req;
}

static void send_response(Connection& c, const HttpResponse& resp) {
  std::ostringstream o;
  o << "HTTP/1.1 " << resp.status << " " << resp.statusText << "\r\n";
  o << "Content-Type: " << resp.contentType << "\r\n";
  o << "Content-Length: " << resp.body.size() << "\r\n";
  o << "Access-Control-Allow-Headers: X-Api-Key, Content-Type\r\n";
  o << "Access-Control-Allow-Methods: GET, POST, DELETE, OPTIONS\r\n";
  o << "X-Content-Type-Options: nosniff\r\n";
  o << "X-Frame-Options: DENY\r\n";
  o << "Cache-Control: no-store\r\n";
  o << "Connection: close\r\n";
  for (const auto& h : resp.extraHeaders) o << h << "\r\n";
  o << "\r\n";
  std::string header = o.str();
  c.Send(header.data(), (int)header.size());
  if (!resp.body.empty()) {
    c.Send(resp.body.data(), (int)resp.body.size());
  }
}

// ---------------------------------------------------------------------------
// WebSocket protocol (RFC 6455)
// ---------------------------------------------------------------------------

enum WsOpcode : uint8_t { WS_CONTINUATION=0, WS_TEXT=1, WS_BINARY=2, WS_CLOSE=8, WS_PING=9, WS_PONG=10 };

struct WsFrame {
  WsOpcode opcode = WS_TEXT;
  std::string payload;
  bool fin = true;
};

static bool ws_recv_exact(Connection& c, uint8_t* buf, size_t count) {
  size_t got = 0;
  while (got < count) {
    int n = c.Recv((char*)buf + got, (int)(count - got));
    if (n <= 0) return false;
    got += n;
  }
  return true;
}

static bool ws_read_frame(Connection& c, WsFrame& f) {
  uint8_t hdr[2];
  if (!ws_recv_exact(c, hdr, 2)) return false;
  f.fin = (hdr[0] & 0x80) != 0;
  f.opcode = (WsOpcode)(hdr[0] & 0x0F);
  bool masked = (hdr[1] & 0x80) != 0;
  uint64_t len = hdr[1] & 0x7F;
  if (len == 126) {
    uint8_t ext[2];
    if (!ws_recv_exact(c, ext, 2)) return false;
    len = ((uint64_t)ext[0] << 8) | ext[1];
  } else if (len == 127) {
    uint8_t ext[8];
    if (!ws_recv_exact(c, ext, 8)) return false;
    len = 0;
    for (int i = 0; i < 8; ++i) len = (len << 8) | ext[i];
  }
  if (len > 1024 * 1024) return false; // 1 MB limit
  uint8_t mask[4] = {};
  if (masked) {
    if (!ws_recv_exact(c, mask, 4)) return false;
  }
  f.payload.resize((size_t)len);
  if (len > 0) {
    if (!ws_recv_exact(c, (uint8_t*)f.payload.data(), (size_t)len)) return false;
    if (masked) {
      for (size_t i = 0; i < (size_t)len; ++i)
        f.payload[i] ^= mask[i & 3];
    }
  }
  return true;
}

static bool ws_send_frame(Connection& c, WsOpcode op, const std::string& payload) {
  size_t len = payload.size();
  uint8_t hdr[10];
  int hdrLen = 0;
  hdr[0] = 0x80 | (uint8_t)op; // FIN + opcode
  if (len < 126) {
    hdr[1] = (uint8_t)len;
    hdrLen = 2;
  } else if (len < 65536) {
    hdr[1] = 126;
    hdr[2] = (uint8_t)(len >> 8);
    hdr[3] = (uint8_t)(len & 0xFF);
    hdrLen = 4;
  } else {
    hdr[1] = 127;
    for (int i = 0; i < 8; ++i) hdr[2 + i] = (uint8_t)(len >> (56 - 8 * i));
    hdrLen = 10;
  }
  if (c.Send((const char*)hdr, hdrLen) <= 0) return false;
  if (len > 0 && c.Send(payload.data(), (int)len) <= 0) return false;
  return true;
}

static std::string ws_compute_accept_key(const std::string& clientKey) {
  const std::string magic = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
  std::string combined = clientKey + magic;
  BCRYPT_ALG_HANDLE hAlg = nullptr;
  BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA1_ALGORITHM, nullptr, 0);
  BCRYPT_HASH_HANDLE hHash = nullptr;
  BCryptCreateHash(hAlg, &hHash, nullptr, 0, nullptr, 0, 0);
  BCryptHashData(hHash, (PUCHAR)combined.data(), (ULONG)combined.size(), 0);
  uint8_t digest[20];
  BCryptFinishHash(hHash, digest, 20, 0);
  BCryptDestroyHash(hHash);
  BCryptCloseAlgorithmProvider(hAlg, 0);
  DWORD b64Len = 0;
  CryptBinaryToStringA(digest, 20, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, nullptr, &b64Len);
  std::string b64(b64Len, '\0');
  CryptBinaryToStringA(digest, 20, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, &b64[0], &b64Len);
  b64.resize(b64Len);
  return b64;
}

// ---------------------------------------------------------------------------
// WebSocket connected-client registry
// ---------------------------------------------------------------------------

struct WsClient {
  std::string machine;
  Connection* conn = nullptr;
  std::mutex sendMtx;
  std::mutex cvMtx;
  std::condition_variable cv;
  std::queue<std::string> outbox;
  std::atomic<bool> alive{true};
};

static std::mutex g_wsClientsMtx;
static std::unordered_map<std::string, std::shared_ptr<WsClient>> g_wsClients;

static void ws_register_client(const std::string& machine, std::shared_ptr<WsClient> client) {
  std::lock_guard<std::mutex> lock(g_wsClientsMtx);
  auto it = g_wsClients.find(machine);
  if (it != g_wsClients.end()) it->second->alive.store(false);
  g_wsClients[machine] = client;
}

static void ws_unregister_client(const std::string& machine, const std::shared_ptr<WsClient>& client) {
  std::lock_guard<std::mutex> lock(g_wsClientsMtx);
  auto it = g_wsClients.find(machine);
  if (it != g_wsClients.end() && it->second == client) g_wsClients.erase(it);
}

static void ws_push_to_machine(const std::string& machine, const std::string& json) {
  std::shared_ptr<WsClient> client;
  {
    std::lock_guard<std::mutex> lock(g_wsClientsMtx);
    auto it = g_wsClients.find(machine);
    if (it == g_wsClients.end()) return;
    client = it->second;
  }
  {
    std::lock_guard<std::mutex> lock(client->cvMtx);
    client->outbox.push(json);
  }
  client->cv.notify_one();
}

// ws_command_json is defined after RemoteCommand struct (below)
struct RemoteCommand;
static std::string ws_command_json(const RemoteCommand& c);

// ---------------------------------------------------------------------------
// Password hashing (PBKDF2-SHA256 via BCrypt)
// ---------------------------------------------------------------------------

static std::string random_hex(int bytes) {
  std::vector<BYTE> buf(bytes);
  NTSTATUS st = BCryptGenRandom(nullptr, buf.data(), (ULONG)bytes, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
  if (st < 0) {
    throw std::runtime_error("BCryptGenRandom failed");
  }
  std::string out;
  out.reserve(bytes * 2);
  for (BYTE b : buf) {
    char h[3]; sprintf_s(h, "%02x", b);
    out += h;
  }
  return out;
}

static std::vector<uint8_t> hex_decode(const std::string& hex) {
  std::vector<uint8_t> out;
  out.reserve(hex.size() / 2);
  for (size_t i = 0; i + 1 < hex.size(); i += 2) {
    unsigned val = 0;
    sscanf_s(hex.c_str() + i, "%2x", &val);
    out.push_back((uint8_t)val);
  }
  return out;
}

static std::string hex_encode(const uint8_t* data, size_t len) {
  std::string out;
  out.reserve(len * 2);
  for (size_t i = 0; i < len; ++i) {
    char h[3]; sprintf_s(h, "%02x", data[i]);
    out += h;
  }
  return out;
}

static std::string pbkdf2_hash(const std::string& password, const std::string& saltHex, int iterations = 100000) {
  auto salt = hex_decode(saltHex);
  BCRYPT_ALG_HANDLE hAlg = nullptr;
  BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG);
  uint8_t derived[32]{};
  BCryptDeriveKeyPBKDF2(hAlg, (PUCHAR)password.data(), (ULONG)password.size(),
                        salt.data(), (ULONG)salt.size(), (ULONGLONG)iterations, derived, 32, 0);
  BCryptCloseAlgorithmProvider(hAlg, 0);
  return hex_encode(derived, 32);
}

static std::string hash_password(const std::string& password, std::string& outSalt) {
  outSalt = random_hex(16);
  return pbkdf2_hash(password, outSalt);
}

static bool constant_time_eq(const std::string& a, const std::string& b);

static bool verify_password(const std::string& password, const std::string& storedHash, const std::string& salt) {
  return constant_time_eq(pbkdf2_hash(password, salt), storedHash);
}

// ---------------------------------------------------------------------------
// User database (XML file: users.bst)
// ---------------------------------------------------------------------------

struct UserRecord {
  std::string username;
  std::string passwordHash;
  std::string salt;
  std::string role; // superadmin, admin, operator, auditor, readonly, user
  std::string scopeMachines; // CSV of machine names
  std::string scopeGroups;   // CSV of group names
  bool mustChangePassword = false;
  std::string created;
  std::string lastLogin;
};

static fs::path users_db_path(const fs::path& dataDir) {
  return dataDir / "users.bst";
}

static std::string xml_escape(const std::string& s) {
  std::string out;
  for (char c : s) {
    if (c == '&') out += "&amp;";
    else if (c == '<') out += "&lt;";
    else if (c == '>') out += "&gt;";
    else if (c == '"') out += "&quot;";
    else out += c;
  }
  return out;
}

static std::string xml_unescape(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '&') {
      if (s.compare(i, 5, "&amp;") == 0)  { out += '&'; i += 4; }
      else if (s.compare(i, 4, "&lt;") == 0)   { out += '<'; i += 3; }
      else if (s.compare(i, 4, "&gt;") == 0)   { out += '>'; i += 3; }
      else if (s.compare(i, 6, "&quot;") == 0)  { out += '"'; i += 5; }
      else if (s.compare(i, 6, "&apos;") == 0)  { out += '\''; i += 5; }
      else out += s[i];
    } else {
      out += s[i];
    }
  }
  return out;
}

static std::string xml_attr(const std::string& xml, const std::string& tag, const std::string& attr) {
  std::string open = "<" + tag + " ";
  size_t pos = 0;
  while ((pos = xml.find(open, pos)) != std::string::npos) {
    size_t end = xml.find("/>", pos);
    if (end == std::string::npos) end = xml.find(">", pos);
    if (end == std::string::npos) break;
    std::string elem = xml.substr(pos, end - pos);
    std::string key = attr + "=\"";
    size_t kp = elem.find(key);
    if (kp != std::string::npos) {
      kp += key.size();
      size_t ep = elem.find('"', kp);
      if (ep != std::string::npos) return xml_unescape(elem.substr(kp, ep - kp));
    }
    pos = end + 1;
  }
  return "";
}

static std::vector<UserRecord> load_users(const fs::path& dbPath) {
  std::vector<UserRecord> users;
  std::ifstream f(dbPath, std::ios::binary);
  if (!f) return users;
  std::string xml((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());

  size_t pos = 0;
  while ((pos = xml.find("<user ", pos)) != std::string::npos) {
    size_t end = xml.find("/>", pos);
    if (end == std::string::npos) end = xml.find("</user>", pos);
    if (end == std::string::npos) break;
    std::string elem = xml.substr(pos, end + 2 - pos);
    UserRecord u;
    u.username = xml_attr(elem, "user", "username");
    u.passwordHash = xml_attr(elem, "user", "hash");
    u.salt = xml_attr(elem, "user", "salt");
    u.role = normalize_role(xml_attr(elem, "user", "role"));
    u.scopeMachines = xml_attr(elem, "user", "scopeMachines");
    u.scopeGroups = xml_attr(elem, "user", "scopeGroups");
    u.created = xml_attr(elem, "user", "created");
    u.lastLogin = xml_attr(elem, "user", "lastLogin");
    std::string mcp = xml_attr(elem, "user", "mustChangePassword");
    u.mustChangePassword = (mcp == "true" || mcp == "1");
    if (!u.username.empty()) users.push_back(u);
    pos = end + 2;
  }
  return users;
}

static void save_users(const fs::path& dbPath, const std::vector<UserRecord>& users) {
  fs::path tmpPath = dbPath;
  tmpPath += ".tmp";
  {
    std::ofstream f(tmpPath, std::ios::binary | std::ios::trunc);
    f << "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n";
    f << "<bsafe_users version=\"1\">\n";
    for (const auto& u : users) {
      f << "  <user username=\"" << xml_escape(u.username)
        << "\" hash=\"" << xml_escape(u.passwordHash)
        << "\" salt=\"" << xml_escape(u.salt)
        << "\" role=\"" << xml_escape(u.role)
        << "\" scopeMachines=\"" << xml_escape(u.scopeMachines)
        << "\" scopeGroups=\"" << xml_escape(u.scopeGroups)
        << "\" mustChangePassword=\"" << (u.mustChangePassword ? "true" : "false")
        << "\" created=\"" << xml_escape(u.created)
        << "\" lastLogin=\"" << xml_escape(u.lastLogin)
        << "\"/>\n";
    }
    f << "</bsafe_users>\n";
    f.flush();
  }
  std::error_code ec;
  fs::rename(tmpPath, dbPath, ec);
  if (ec) {
    fs::copy_file(tmpPath, dbPath, fs::copy_options::overwrite_existing, ec);
    fs::remove(tmpPath, ec);
  }
}

static void ensure_default_admin(const fs::path& dataDir) {
  std::lock_guard<std::mutex> ulock(g_userDbMtx);
  fs::path dbPath = users_db_path(dataDir);
  auto users = load_users(dbPath);
  for (const auto& u : users) {
    std::string r = normalize_role(u.role);
    if (r == "admin" || r == "superadmin") return; // at least one privileged admin exists
  }
  UserRecord admin;
  admin.username = "admin";
  std::string salt;
  admin.passwordHash = hash_password("bsafe", salt);
  admin.salt = salt;
  admin.role = "admin";
  admin.mustChangePassword = true;
  admin.created = iso_utc_now();
  users.push_back(admin);
  save_users(dbPath, users);
  std::cout << "  Created default admin user (password: bsafe)\n";
}

// ---------------------------------------------------------------------------
// Password reset via file
// ---------------------------------------------------------------------------

static bool check_admin_reset_file(const fs::path& dataDir) {
  fs::path resetFile = dataDir / "RESET_ADMIN_PASSWORD";
  std::error_code ec;
  if (!fs::exists(resetFile, ec)) return false;

  runtime_log(dataDir, "RESET_ADMIN_PASSWORD file detected - resetting admin password to default.");

  std::lock_guard<std::mutex> ulock(g_userDbMtx);
  fs::path dbPath = users_db_path(dataDir);
  auto users = load_users(dbPath);

  bool found = false;
  for (auto& u : users) {
    if (u.username == "admin") {
      std::string salt;
      u.passwordHash = hash_password("bsafe", salt);
      u.salt = salt;
      u.mustChangePassword = true;
      found = true;
      break;
    }
  }

  if (!found) {
    UserRecord admin;
    admin.username = "admin";
    std::string salt;
    admin.passwordHash = hash_password("bsafe", salt);
    admin.salt = salt;
    admin.role = "admin";
    admin.mustChangePassword = true;
    admin.created = iso_utc_now();
    users.push_back(admin);
  }

  save_users(dbPath, users);

  // Delete the reset file
  fs::remove(resetFile, ec);
  if (ec) {
    std::cerr << "  Warning: could not delete RESET_ADMIN_PASSWORD file: " << ec.message() << "\n";
  } else {
    std::cout << "  Admin password reset to 'bsafe' (will be prompted to change on login).\n";
    std::cout << "  Reset file deleted.\n" << std::flush;
  }
  return true;
}

// ---------------------------------------------------------------------------
// Session management
// ---------------------------------------------------------------------------

struct Session {
  std::string token;
  std::string username;
  std::string role;
  bool mustChangePassword = false;
  time_t created = 0;
  time_t lastAccess = 0;
};

static const int kSessionTimeoutSeconds = 3600 * 8; // 8 hours
static const int kSessionAbsoluteMaxSeconds = 3600 * 24; // 24 hours absolute lifetime

struct SessionStore {
  std::mutex mtx;
  std::unordered_map<std::string, Session> sessions;

  std::string create(const std::string& username, const std::string& role, bool mustChange) {
    std::lock_guard<std::mutex> lock(mtx);
    Session s;
    s.token = random_hex(32);
    s.username = username;
    s.role = role;
    s.mustChangePassword = mustChange;
    s.created = time(nullptr);
    s.lastAccess = s.created;
    sessions[s.token] = s;
    return s.token;
  }

  bool validate(const std::string& token, Session& out) {
    std::lock_guard<std::mutex> lock(mtx);
    auto it = sessions.find(token);
    if (it == sessions.end()) return false;
    time_t now = time(nullptr);
    if ((now - it->second.lastAccess > kSessionTimeoutSeconds) ||
        (now - it->second.created > kSessionAbsoluteMaxSeconds)) {
      sessions.erase(it);
      return false;
    }
    it->second.lastAccess = now;
    out = it->second;
    return true;
  }

  void remove(const std::string& token) {
    std::lock_guard<std::mutex> lock(mtx);
    sessions.erase(token);
  }

  void clearExpired() {
    std::lock_guard<std::mutex> lock(mtx);
    time_t now = time(nullptr);
    for (auto it = sessions.begin(); it != sessions.end();) {
      if ((now - it->second.lastAccess > kSessionTimeoutSeconds) ||
          (now - it->second.created > kSessionAbsoluteMaxSeconds))
        it = sessions.erase(it);
      else
        ++it;
    }
  }

  void updateMustChange(const std::string& username, bool val) {
    std::lock_guard<std::mutex> lock(mtx);
    for (auto& kv : sessions) {
      if (kv.second.username == username)
        kv.second.mustChangePassword = val;
    }
  }

  void revokeUserSessions(const std::string& username, const std::string& exceptToken = "") {
    std::lock_guard<std::mutex> lock(mtx);
    for (auto it = sessions.begin(); it != sessions.end();) {
      if (it->second.username == username && (exceptToken.empty() || it->first != exceptToken)) {
        it = sessions.erase(it);
      } else {
        ++it;
      }
    }
  }
};

static std::string get_cookie(const HttpRequest& req, const std::string& name) {
  auto it = req.headers.find("cookie");
  if (it == req.headers.end()) return "";
  std::string cookies = it->second;
  size_t start = 0;
  while (start < cookies.size()) {
    size_t end = cookies.find(';', start);
    if (end == std::string::npos) end = cookies.size();
    std::string part = trim_copy(cookies.substr(start, end - start));
    size_t eq = part.find('=');
    if (eq != std::string::npos) {
      std::string key = trim_copy(part.substr(0, eq));
      if (key == name) return part.substr(eq + 1);
    }
    start = end + 1;
  }
  return "";
}

static std::string session_cookie_name(bool tlsEnabled) {
  return tlsEnabled ? "__Host-bsafe_session" : "bsafe_session";
}

static std::string make_session_cookie_header(const std::string& token, bool tlsEnabled) {
  std::string hdr = "Set-Cookie: " + session_cookie_name(tlsEnabled) + "=" + token
                  + "; Path=/; HttpOnly; SameSite=Strict";
  if (tlsEnabled) hdr += "; Secure";
  return hdr;
}

static std::string make_session_cookie_clear_header(bool tlsEnabled) {
  std::string hdr = "Set-Cookie: " + session_cookie_name(tlsEnabled)
                  + "=; Path=/; HttpOnly; SameSite=Strict; Max-Age=0";
  if (tlsEnabled) hdr += "; Secure";
  return hdr;
}

static bool valid_session_token_format(const std::string& token) {
  if (token.size() != 64) return false; // random_hex(32)
  for (unsigned char c : token) {
    if (!std::isxdigit(c)) return false;
  }
  return true;
}

static std::string get_session_cookie_token(const HttpRequest& req, bool tlsEnabled) {
  std::string token = get_cookie(req, session_cookie_name(tlsEnabled));
  // Backward compatibility for clients holding a previous cookie name.
  if (token.empty() && tlsEnabled) token = get_cookie(req, "bsafe_session");
  if (token.empty() && !tlsEnabled) token = get_cookie(req, "__Host-bsafe_session");
  if (!valid_session_token_format(token)) return "";
  return token;
}

static std::string query_param(const std::string& path, const std::string& key) {
  size_t q = path.find('?');
  if (q == std::string::npos) return "";
  std::string want = key + "=";
  size_t searchFrom = q + 1;
  while (true) {
    size_t p = path.find(want, searchFrom);
    if (p == std::string::npos) return "";
    if (p == q + 1 || path[p - 1] == '&') {
      p += want.size();
      size_t e = path.find('&', p);
      if (e == std::string::npos) e = path.size();
      return url_decode_component(path.substr(p, e - p));
    }
    searchFrom = p + 1;
  }
}

// ---------------------------------------------------------------------------
// Server state and request handler
// ---------------------------------------------------------------------------

// Remote command queued by dashboard for an agent to execute
struct RemoteCommand {
  std::string id;         // unique id
  std::string machine;    // target machine
  std::string planName;   // target plan on machine
  std::string command;    // backup, verify, gc, repack, etc.
  std::string args;       // extra args (e.g. "--volume C:")
  std::string scheduleUtc; // optional deferred execution time (UTC ISO-8601)
  std::string correlationId; // trace id from dashboard request
  std::string status;     // pending, running, completed, failed
  std::string createdUtc;
  std::string createdBy;  // dashboard user
  std::string resultMsg;  // filled by agent
  std::string finishedUtc;
  uint32_t ackCount = 0;
  uint32_t resultCount = 0;
  uint32_t duplicateAckCount = 0;
  uint32_t duplicateResultCount = 0;
};

static std::string ws_command_json(const RemoteCommand& c) {
  std::ostringstream o;
  o << "{\"type\":\"command\",\"id\":\"" << json_escape(c.id)
    << "\",\"command\":\"" << json_escape(c.command)
    << "\",\"args\":\"" << json_escape(c.args)
    << "\",\"plan_name\":\"" << json_escape(c.planName)
    << "\",\"correlation_id\":\"" << json_escape(c.correlationId) << "\"}";
  return o.str();
}

// Live activity event from agents (in-memory only, not persisted)
struct ActivityEntry {
  std::string operation;    // backup, restore, verify, gc, repack
  std::string status;       // running, success, failure, cancelled
  std::string machine;
  std::string volume;
  std::string planName;
  std::string planType;
  std::string phase;
  std::string timestampUtc;
  uint64_t bytesProcessed = 0;
  int progressPct = -1;
  uint64_t avgBps = 0;
  uint64_t winBps = 0;
  uint64_t etaSec = 0;
  uint64_t elapsedSec = 0;
  std::string errorMessage;
  time_t receivedAt = 0;    // server-side wall clock for expiry
};

struct GroupMembership {
  std::string groupName;
  std::string description;
  std::string machine;
};

struct ServerState {
  fs::path dataDir;
  std::string apiKey;
  bool tlsEnabled = false;
  std::mutex mtx;
  std::mutex stateFileMtx;
  SessionStore sessions;

  // Live activity: keyed by "machine|operation|volume" for upsert
  std::mutex activityMtx;
  std::unordered_map<std::string, ActivityEntry> activities;

  // Remote command queue
  std::mutex cmdMtx;
  std::vector<RemoteCommand> commands;

  // Machine groups and memberships
  std::mutex groupMtx;
  std::vector<GroupMembership> groups;

  // Heartbeat tracking: machine -> last heartbeat info (in-memory)
  struct HeartbeatInfo {
    std::string version;
    std::string os;
    uint64_t uptimeSec = 0;
    std::string lastSeenUtc;
    bool licensed = false;
    std::string licenseState;
    std::string licensePlan;
    std::string licensePlanId;
    bool licenseClearQueuedForUnreachable = false;
  };
  std::mutex heartbeatMtx;
  std::unordered_map<std::string, HeartbeatInfo> heartbeats;

  std::mutex loginMtx;
  struct LoginAttempt { int failures = 0; time_t lockoutUntil = 0; };
  std::unordered_map<std::string, LoginAttempt> loginAttempts;
  bool checkLoginAllowed(const std::string& user) {
    std::lock_guard<std::mutex> lock(loginMtx);
    auto it = loginAttempts.find(user);
    if (it == loginAttempts.end()) return true;
    return time(nullptr) >= it->second.lockoutUntil;
  }
  void recordLoginFailure(const std::string& user) {
    std::lock_guard<std::mutex> lock(loginMtx);
    auto& a = loginAttempts[user];
    a.failures++;
    if (a.failures >= 5) a.lockoutUntil = time(nullptr) + (std::min)(30 * a.failures, 3600);
  }
  void clearLoginFailures(const std::string& user) {
    std::lock_guard<std::mutex> lock(loginMtx);
    loginAttempts.erase(user);
  }
  void pruneLoginAttempts() {
    std::lock_guard<std::mutex> lock(loginMtx);
    time_t now = time(nullptr);
    for (auto it = loginAttempts.begin(); it != loginAttempts.end(); ) {
      if (it->second.lockoutUntil > 0 && it->second.lockoutUntil < now - 3600) it = loginAttempts.erase(it);
      else ++it;
    }
  }
};

static fs::path unified_state_path(const ServerState& st) { return st.dataDir / "manager_state.db.jsonl"; }

static std::vector<std::string> read_jsonl_lines(const fs::path& p) {
  std::vector<std::string> out;
  std::ifstream f(p, std::ios::binary);
  if (!f) return out;
  std::string line;
  while (std::getline(f, line)) {
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
    if (!line.empty()) out.push_back(line);
  }
  return out;
}

static bool write_jsonl_lines_atomic(const fs::path& p, const std::vector<std::string>& lines) {
  std::error_code ec;
  fs::create_directories(p.parent_path(), ec);
  fs::path tmp = p;
  tmp += ".tmp";
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    for (const auto& line : lines) f << line << "\n";
    f.flush();
    if (!f.good()) return false;
  }
  fs::rename(tmp, p, ec);
  if (ec) {
    ec.clear();
    fs::remove(p, ec);
    ec.clear();
    fs::rename(tmp, p, ec);
  }
  if (ec) {
    std::error_code ec2;
    fs::remove(tmp, ec2);
    return false;
  }
  return true;
}

static std::string json_with_kind(const std::string& json, const std::string& kind) {
  std::string j = trim_copy(json);
  size_t end = j.rfind('}');
  if (end == std::string::npos) return "{\"kind\":\"" + json_escape(kind) + "\"}";
  j.insert(end, ",\"kind\":\"" + json_escape(kind) + "\"");
  return j;
}

static std::vector<std::string> read_state_kind_lines(ServerState& st, const std::string& kind) {
  std::lock_guard<std::mutex> lock(st.stateFileMtx);
  std::vector<std::string> out;
  auto lines = read_jsonl_lines(unified_state_path(st));
  for (const auto& line : lines) {
    if (iequals_ascii(jget_str(line, "kind"), kind)) out.push_back(line);
  }
  return out;
}

static bool write_state_kind_lines(ServerState& st, const std::string& kind, const std::vector<std::string>& kindLines) {
  std::lock_guard<std::mutex> lock(st.stateFileMtx);
  auto lines = read_jsonl_lines(unified_state_path(st));
  std::vector<std::string> merged;
  merged.reserve(lines.size() + kindLines.size());
  for (const auto& line : lines) {
    if (!iequals_ascii(jget_str(line, "kind"), kind)) merged.push_back(line);
  }
  merged.insert(merged.end(), kindLines.begin(), kindLines.end());
  return write_jsonl_lines_atomic(unified_state_path(st), merged);
}

static void save_groups_state(ServerState& st) {
  std::vector<std::string> lines;
  {
    std::lock_guard<std::mutex> lock(st.groupMtx);
    lines.reserve(st.groups.size());
    for (const auto& g : st.groups) {
      std::ostringstream o;
      o << "{\"group\":\"" << json_escape(g.groupName)
        << "\",\"description\":\"" << json_escape(g.description)
        << "\",\"machine\":\"" << json_escape(g.machine) << "\"}";
      lines.push_back(json_with_kind(o.str(), "group_membership"));
    }
  }
  write_state_kind_lines(st, "group_membership", lines);
}

static void load_groups_state(ServerState& st) {
  std::vector<GroupMembership> out;
  auto lines = read_state_kind_lines(st, "group_membership");
  for (const auto& json : lines) {
    GroupMembership g;
    g.groupName = trim_copy(jget_str(json, "group"));
    g.description = trim_copy(jget_str(json, "description"));
    g.machine = trim_copy(jget_str(json, "machine"));
    if (!g.groupName.empty()) out.push_back(g);
  }
  std::lock_guard<std::mutex> lock(st.groupMtx);
  st.groups.swap(out);
}

static bool upsert_group(ServerState& st, const std::string& groupName, const std::string& description) {
  if (!valid_name_field(groupName, 64)) return false;
  std::lock_guard<std::mutex> lock(st.groupMtx);
  bool found = false;
  for (auto& g : st.groups) {
    if (iequals_ascii(g.groupName, groupName)) {
      g.groupName = groupName;
      g.description = description;
      found = true;
    }
  }
  if (!found) {
    GroupMembership g;
    g.groupName = groupName;
    g.description = description;
    g.machine = "";
    st.groups.push_back(g);
  }
  return true;
}

static bool add_machine_to_group(ServerState& st, const std::string& groupName, const std::string& machine) {
  if (!valid_name_field(groupName, 64) || !valid_name_field(machine, 128)) return false;
  std::lock_guard<std::mutex> lock(st.groupMtx);
  bool foundGroup = false;
  bool foundMembership = false;
  std::string desc;
  for (const auto& g : st.groups) {
    if (iequals_ascii(g.groupName, groupName)) {
      foundGroup = true;
      if (desc.empty()) desc = g.description;
      if (!g.machine.empty() && iequals_ascii(g.machine, machine)) foundMembership = true;
    }
  }
  if (!foundGroup) {
    GroupMembership meta;
    meta.groupName = groupName;
    meta.description = "";
    meta.machine = "";
    st.groups.push_back(meta);
  }
  if (!foundMembership) {
    GroupMembership m;
    m.groupName = groupName;
    m.description = desc;
    m.machine = machine;
    st.groups.push_back(m);
  }
  return true;
}

static size_t remove_machine_from_group(ServerState& st, const std::string& groupName, const std::string& machine) {
  std::lock_guard<std::mutex> lock(st.groupMtx);
  size_t removed = 0;
  for (auto it = st.groups.begin(); it != st.groups.end(); ) {
    if (iequals_ascii(it->groupName, groupName) && iequals_ascii(it->machine, machine) && !it->machine.empty()) {
      it = st.groups.erase(it);
      ++removed;
    } else {
      ++it;
    }
  }
  return removed;
}

static size_t delete_group(ServerState& st, const std::string& groupName) {
  std::lock_guard<std::mutex> lock(st.groupMtx);
  size_t removed = 0;
  for (auto it = st.groups.begin(); it != st.groups.end(); ) {
    if (iequals_ascii(it->groupName, groupName)) {
      it = st.groups.erase(it);
      ++removed;
    } else {
      ++it;
    }
  }
  return removed;
}

static bool machine_in_group(ServerState& st, const std::string& machine, const std::string& groupName) {
  std::lock_guard<std::mutex> lock(st.groupMtx);
  for (const auto& g : st.groups) {
    if (iequals_ascii(g.groupName, groupName) && !g.machine.empty() && iequals_ascii(g.machine, machine)) return true;
  }
  return false;
}

static std::string groups_json(ServerState& st) {
  struct GroupView {
    std::string name;
    std::string desc;
    std::vector<std::string> machines;
  };
  std::vector<GroupView> views;
  {
    std::lock_guard<std::mutex> lock(st.groupMtx);
    for (const auto& g : st.groups) {
      auto it = std::find_if(views.begin(), views.end(), [&](const GroupView& v){ return iequals_ascii(v.name, g.groupName); });
      if (it == views.end()) {
        GroupView v;
        v.name = g.groupName;
        v.desc = g.description;
        if (!g.machine.empty()) v.machines.push_back(g.machine);
        views.push_back(v);
      } else {
        if (!g.description.empty()) it->desc = g.description;
        if (!g.machine.empty()) {
          bool dup = false;
          for (const auto& m : it->machines) if (iequals_ascii(m, g.machine)) { dup = true; break; }
          if (!dup) it->machines.push_back(g.machine);
        }
      }
    }
  }
  std::sort(views.begin(), views.end(), [](const GroupView& a, const GroupView& b){ return ascii_lower_copy(a.name) < ascii_lower_copy(b.name); });
  std::ostringstream o;
  o << "[";
  for (size_t i = 0; i < views.size(); ++i) {
    if (i) o << ",";
    o << "{\"name\":\"" << json_escape(views[i].name)
      << "\",\"description\":\"" << json_escape(views[i].desc)
      << "\",\"machines\":[";
    for (size_t j = 0; j < views[i].machines.size(); ++j) {
      if (j) o << ",";
      o << "\"" << json_escape(views[i].machines[j]) << "\"";
    }
    o << "]}";
  }
  o << "]";
  return o.str();
}

static bool user_can_access_machine(ServerState& st, const Session& session, const std::string& machine) {
  std::string role = normalize_role(session.role);
  if (role == "superadmin" || role == "admin") return true;
  if (!valid_name_field(machine, 128)) return false;
  auto users = load_users(users_db_path(st.dataDir));
  auto it = std::find_if(users.begin(), users.end(), [&](const UserRecord& u){ return u.username == session.username; });
  if (it == users.end()) return false;
  auto machineScopes = split_csv_tokens(it->scopeMachines);
  auto groupScopes = split_csv_tokens(it->scopeGroups);
  if (machineScopes.empty() && groupScopes.empty()) return true;
  for (const auto& m : machineScopes) if (iequals_ascii(m, machine)) return true;
  for (const auto& g : groupScopes) if (machine_in_group(st, machine, g)) return true;
  return false;
}

// Upsert an activity event. Terminal statuses (success, failure, cancelled) are
// kept for 2 minutes so the dashboard can show the final state, then expired.
static void upsert_activity(ServerState& st, const std::string& json) {
  std::string op     = jget_str(json, "operation");
  std::string status = jget_str(json, "status");
  std::string machine= jget_str(json, "machine");
  std::string volume = jget_str(json, "volume");
  std::string planName = jget_str(json, "plan_name");
  std::string planType = jget_str(json, "plan_type");
  if (planName.empty()) planName = "default";

  ActivityEntry ae;
  ae.operation     = op;
  ae.status        = status;
  ae.machine       = machine;
  ae.volume        = volume;
  ae.planName      = planName;
  ae.planType      = planType;
  ae.phase         = jget_str(json, "phase");
  ae.timestampUtc  = jget_str(json, "timestamp");
  ae.errorMessage  = jget_str(json, "error");
  ae.receivedAt    = time(nullptr);

  // Parse numeric fields (these are unquoted in JSON, use jget_u64)
  ae.bytesProcessed = jget_u64(json, "bytes_processed");
  ae.progressPct    = (int)jget_u64(json, "progress_pct");
  ae.avgBps         = jget_u64(json, "avg_bps");
  ae.winBps         = jget_u64(json, "win_bps");
  ae.etaSec         = jget_u64(json, "eta_sec");
  ae.elapsedSec     = jget_u64(json, "elapsed_sec");
  // progress_pct defaults to -1 when unknown; 0 in JSON means "start"
  // but jget_u64 returns 0 for missing keys too, so re-check if key is present
  if (json.find("\"progress_pct\"") == std::string::npos) ae.progressPct = -1;

  std::string key = machine + "|" + planName + "|" + op + "|" + volume;

  std::lock_guard<std::mutex> lock(st.activityMtx);

  // Expire old terminal entries (> 2 min)
  time_t now = time(nullptr);
  for (auto it = st.activities.begin(); it != st.activities.end(); ) {
    const auto& e = it->second;
    bool terminal = (e.status != "running");
    if (terminal && (now - e.receivedAt) > 120) {
      it = st.activities.erase(it);
    } else {
      ++it;
    }
  }

  st.activities[key] = ae;

  // Persist activities as a single transactional state file.
  std::vector<std::string> lines;
  lines.reserve(st.activities.size());
  for (const auto& kv : st.activities) {
    const auto& e = kv.second;
    std::ostringstream o;
    o << "{\"operation\":\"" << json_escape(e.operation)
      << "\",\"status\":\"" << json_escape(e.status)
      << "\",\"machine\":\"" << json_escape(e.machine)
      << "\",\"volume\":\"" << json_escape(e.volume)
      << "\",\"plan_name\":\"" << json_escape(e.planName)
      << "\",\"plan_type\":\"" << json_escape(e.planType)
      << "\",\"phase\":\"" << json_escape(e.phase)
      << "\",\"timestamp\":\"" << json_escape(e.timestampUtc)
      << "\",\"bytes_processed\":" << e.bytesProcessed
      << ",\"progress_pct\":" << e.progressPct
      << ",\"avg_bps\":" << e.avgBps
      << ",\"win_bps\":" << e.winBps
      << ",\"eta_sec\":" << e.etaSec
      << ",\"elapsed_sec\":" << e.elapsedSec
      << ",\"error\":\"" << json_escape(e.errorMessage)
      << "\",\"received_at\":" << (uint64_t)e.receivedAt << "}";
    lines.push_back(json_with_kind(o.str(), "activity"));
  }
  write_state_kind_lines(st, "activity", lines);
}

static std::string load_activities_json(ServerState& st) {
  std::lock_guard<std::mutex> lock(st.activityMtx);
  time_t now = time(nullptr);

  // Expire stale terminal entries
  for (auto it = st.activities.begin(); it != st.activities.end(); ) {
    const auto& e = it->second;
    bool terminal = (e.status != "running");
    if (terminal && (now - e.receivedAt) > 120) {
      it = st.activities.erase(it);
    } else {
      ++it;
    }
  }

  std::ostringstream o;
  o << "[";
  bool first = true;
  for (const auto& kv : st.activities) {
    const auto& e = kv.second;
    if (!first) o << ",";
    first = false;
    o << "{\"operation\":\"" << json_escape(e.operation)
      << "\",\"status\":\"" << json_escape(e.status)
      << "\",\"machine\":\"" << json_escape(e.machine)
      << "\",\"volume\":\"" << json_escape(e.volume)
      << "\",\"plan_name\":\"" << json_escape(e.planName)
      << "\",\"plan_type\":\"" << json_escape(e.planType)
      << "\",\"phase\":\"" << json_escape(e.phase)
      << "\",\"timestamp\":\"" << json_escape(e.timestampUtc)
      << "\",\"bytes_processed\":" << e.bytesProcessed
      << ",\"progress_pct\":" << e.progressPct
      << ",\"avg_bps\":" << e.avgBps
      << ",\"win_bps\":" << e.winBps
      << ",\"eta_sec\":" << e.etaSec
      << ",\"elapsed_sec\":" << e.elapsedSec;
    if (!e.errorMessage.empty())
      o << ",\"error\":\"" << json_escape(e.errorMessage) << "\"";
    o << "}";
  }
  o << "]";
  return o.str();
}

static void load_activities_state(ServerState& st) {
  std::lock_guard<std::mutex> lock(st.activityMtx);
  st.activities.clear();
  auto lines = read_state_kind_lines(st, "activity");
  for (const auto& json : lines) {
    ActivityEntry ae;
    ae.operation = jget_str(json, "operation");
    ae.status = jget_str(json, "status");
    ae.machine = jget_str(json, "machine");
    ae.volume = jget_str(json, "volume");
    ae.planName = jget_str(json, "plan_name");
    if (ae.planName.empty()) ae.planName = "default";
    ae.planType = jget_str(json, "plan_type");
    ae.phase = jget_str(json, "phase");
    ae.timestampUtc = jget_str(json, "timestamp");
    ae.errorMessage = jget_str(json, "error");
    ae.bytesProcessed = jget_u64(json, "bytes_processed");
    ae.progressPct = (int)jget_u64(json, "progress_pct");
    ae.avgBps = jget_u64(json, "avg_bps");
    ae.winBps = jget_u64(json, "win_bps");
    ae.etaSec = jget_u64(json, "eta_sec");
    ae.elapsedSec = jget_u64(json, "elapsed_sec");
    if (json.find("\"progress_pct\"") == std::string::npos) ae.progressPct = -1;
    ae.receivedAt = (time_t)jget_u64(json, "received_at");
    if (ae.receivedAt == 0) ae.receivedAt = time(nullptr);
    std::string key = ae.machine + "|" + ae.planName + "|" + ae.operation + "|" + ae.volume;
    st.activities[key] = ae;
  }
}

// ---------------------------------------------------------------------------
// Remote command queue helpers
// ---------------------------------------------------------------------------

static std::string gen_cmd_id() {
  // Simple unique ID: timestamp + random hex
  char buf[64];
  SYSTEMTIME st;
  GetSystemTime(&st);
  sprintf_s(buf, "%04d%02d%02d%02d%02d%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
  std::string id(buf);
  return id + "-" + random_hex(16);
}

static void save_commands_to_disk(ServerState& st) {
  std::vector<std::string> lines;
  lines.reserve(st.commands.size());
  for (const auto& c : st.commands) {
    std::ostringstream f;
    f << "{\"id\":\"" << json_escape(c.id) << "\",\"machine\":\"" << json_escape(c.machine)
      << "\",\"plan_name\":\"" << json_escape(c.planName)
      << "\",\"command\":\"" << json_escape(c.command) << "\",\"args\":\"" << json_escape(c.args)
      << "\",\"schedule_utc\":\"" << json_escape(c.scheduleUtc)
      << "\",\"correlation_id\":\"" << json_escape(c.correlationId)
      << "\",\"status\":\"" << json_escape(c.status) << "\",\"created\":\"" << json_escape(c.createdUtc)
      << "\",\"createdBy\":\"" << json_escape(c.createdBy) << "\",\"result\":\"" << json_escape(c.resultMsg)
      << "\",\"finished\":\"" << json_escape(c.finishedUtc)
      << "\",\"ack_count\":" << c.ackCount
      << ",\"result_count\":" << c.resultCount
      << ",\"dup_ack_count\":" << c.duplicateAckCount
      << ",\"dup_result_count\":" << c.duplicateResultCount << "}";
    lines.push_back(json_with_kind(f.str(), "command"));
  }
  write_state_kind_lines(st, "command", lines);
}

static void load_commands_from_disk(ServerState& st) {
  auto lines = read_state_kind_lines(st, "command");
  for (const auto& json : lines) {
    RemoteCommand c;
    c.id          = jget_str(json, "id");
    c.machine     = jget_str(json, "machine");
    c.planName    = jget_str(json, "plan_name");
    if (c.planName.empty()) c.planName = "default";
    c.command     = jget_str(json, "command");
    c.args        = jget_str(json, "args");
    c.scheduleUtc = trim_copy(jget_str(json, "schedule_utc"));
    c.correlationId = jget_str(json, "correlation_id");
    c.status      = jget_str(json, "status");
    c.createdUtc  = jget_str(json, "created");
    c.createdBy   = jget_str(json, "createdBy");
    c.resultMsg   = jget_str(json, "result");
    c.finishedUtc = jget_str(json, "finished");
    c.ackCount = (uint32_t)jget_u64(json, "ack_count");
    c.resultCount = (uint32_t)jget_u64(json, "result_count");
    c.duplicateAckCount = (uint32_t)jget_u64(json, "dup_ack_count");
    c.duplicateResultCount = (uint32_t)jget_u64(json, "dup_result_count");
    if (!c.id.empty()) st.commands.push_back(c);
  }
  // Sort newest first
  std::sort(st.commands.begin(), st.commands.end(),
    [](const RemoteCommand& a, const RemoteCommand& b){ return a.createdUtc > b.createdUtc; });
}

static std::string commands_json_for_machine(ServerState& st, const std::string& machine, const std::string& planName) {
  std::lock_guard<std::mutex> lock(st.cmdMtx);
  std::ostringstream o;
  o << "[";
  bool first = true;
  for (const auto& c : st.commands) {
    if (!machine.empty() && !iequals_ascii(c.machine, machine)) continue;
    if (!planName.empty() && !iequals_ascii(c.planName, planName)) continue;
    if (!first) o << ",";
    first = false;
    o << "{\"id\":\"" << json_escape(c.id) << "\",\"machine\":\"" << json_escape(c.machine)
      << "\",\"plan_name\":\"" << json_escape(c.planName)
      << "\",\"command\":\"" << json_escape(c.command) << "\",\"args\":\"" << json_escape(c.args)
      << "\",\"schedule_utc\":\"" << json_escape(c.scheduleUtc)
      << "\",\"correlation_id\":\"" << json_escape(c.correlationId)
      << "\",\"status\":\"" << json_escape(c.status) << "\",\"created\":\"" << json_escape(c.createdUtc)
      << "\",\"createdBy\":\"" << json_escape(c.createdBy) << "\",\"result\":\"" << json_escape(c.resultMsg)
      << "\",\"finished\":\"" << json_escape(c.finishedUtc)
      << "\",\"ack_count\":" << c.ackCount
      << ",\"result_count\":" << c.resultCount
      << ",\"dup_ack_count\":" << c.duplicateAckCount
      << ",\"dup_result_count\":" << c.duplicateResultCount << "}";
  }
  o << "]";
  return o.str();
}

static std::string pending_commands_json(ServerState& st, const std::string& machine, const std::string& planName) {
  std::lock_guard<std::mutex> lock(st.cmdMtx);
  std::ostringstream o;
  o << "[";
  bool first = true;
  const std::string nowUtc = iso_utc_now();
  for (const auto& c : st.commands) {
    const bool due = c.scheduleUtc.empty() || c.scheduleUtc <= nowUtc;
    if (iequals_ascii(c.machine, machine) && c.status == "pending" && due) {
      if (!first) o << ",";
      first = false;
      o << "{\"id\":\"" << json_escape(c.id) << "\",\"command\":\"" << json_escape(c.command)
        << "\",\"args\":\"" << json_escape(c.args) << "\",\"plan_name\":\"" << json_escape(c.planName)
        << "\",\"schedule_utc\":\"" << json_escape(c.scheduleUtc)
        << "\",\"correlation_id\":\"" << json_escape(c.correlationId) << "\"}";
    }
  }
  o << "]";
  return o.str();
}

static void save_report(ServerState& st, const std::string& json) {
  std::lock_guard<std::mutex> lock(st.mtx);
  auto lines = read_state_kind_lines(st, "report");
  lines.push_back(json_with_kind(json, "report"));
  // Keep bounded report history.
  if (lines.size() > 5000) lines.erase(lines.begin(), lines.begin() + (lines.size() - 5000));
  write_state_kind_lines(st, "report", lines);
}

static std::string load_reports_json(ServerState& st) {
  std::lock_guard<std::mutex> lock(st.mtx);
  auto lines = read_state_kind_lines(st, "report");
  if (lines.size() > 500) lines.erase(lines.begin(), lines.end() - 500);

  std::ostringstream o;
  o << "[\n";
  bool first = true;
  for (size_t i = 0; i < lines.size(); ++i) {
    std::string json = lines[i];
    while (!json.empty() && (json.back() == '\n' || json.back() == '\r')) json.pop_back();
    if (!first) o << ",\n";
    o << json;
    first = false;
  }
  o << "\n]";
  return o.str();
}

// ---------------------------------------------------------------------------
// Agent registration
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// Emergency token storage (per machine + repo)
// ---------------------------------------------------------------------------

static void save_emergency_token(ServerState& st, const std::string& machine,
                                const std::string& repoPath, const std::string& tokenFileBase64) {
  std::lock_guard<std::mutex> lock(st.stateFileMtx);
  auto lines = read_jsonl_lines(unified_state_path(st));
  std::vector<std::string> kept;
  kept.reserve(lines.size());
  std::string newLine = "{\"machine\":\"" + json_escape(machine)
    + "\",\"repo_path\":\"" + json_escape(repoPath)
    + "\",\"token_file_b64\":\"" + json_escape(tokenFileBase64)
    + "\",\"updated_at\":\"" + iso_utc_now() + "\"}";
  newLine = json_with_kind(newLine, "emergency_token");
  bool replaced = false;
  for (const auto& line : lines) {
    if (!iequals_ascii(jget_str(line, "kind"), "emergency_token")) {
      kept.push_back(line);
      continue;
    }
    std::string m = trim_copy(jget_str(line, "machine"));
    std::string r = trim_copy(jget_str(line, "repo_path"));
    if (iequals_ascii(m, machine) && iequals_ascii(r, repoPath)) {
      kept.push_back(newLine);
      replaced = true;
    } else {
      kept.push_back(line);
    }
  }
  if (!replaced) kept.push_back(newLine);
  write_jsonl_lines_atomic(unified_state_path(st), kept);
}

static bool get_emergency_token(ServerState& st, const std::string& machine,
                               const std::string& repoPath, std::string& tokenFileBase64Out) {
  auto lines = read_state_kind_lines(st, "emergency_token");
  for (const auto& line : lines) {
    std::string m = trim_copy(jget_str(line, "machine"));
    std::string r = trim_copy(jget_str(line, "repo_path"));
    if (iequals_ascii(m, machine) && iequals_ascii(r, repoPath)) {
      tokenFileBase64Out = jget_str(line, "token_file_b64");
      return true;
    }
  }
  return false;
}

static std::vector<std::pair<std::string, std::string>> list_emergency_tokens(ServerState& st,
                                                                             const std::string& machine) {
  std::vector<std::pair<std::string, std::string>> out;
  auto lines = read_state_kind_lines(st, "emergency_token");
  for (const auto& line : lines) {
    std::string m = trim_copy(jget_str(line, "machine"));
    if (!iequals_ascii(m, machine)) continue;
    std::string r = trim_copy(jget_str(line, "repo_path"));
    std::string u = trim_copy(jget_str(line, "updated_at"));
    out.push_back({r, u});
  }
  return out;
}

static std::vector<uint8_t> base64_decode_standard(const std::string& in) {
  static auto b64val = [](char c) -> int {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
  };
  std::string s = in;
  while ((s.size() % 4) != 0) s.push_back('=');
  std::vector<uint8_t> out;
  int val = 0, valb = -8;
  for (unsigned char c : s) {
    if (c == '=') break;
    int d = b64val((char)c);
    if (d < 0) return {};
    val = (val << 6) + d;
    valb += 6;
    if (valb >= 0) {
      out.push_back((uint8_t)((val >> valb) & 0xFF));
      valb -= 8;
    }
  }
  return out;
}

// ---------------------------------------------------------------------------
// Agent registration
// ---------------------------------------------------------------------------

static void save_agent(ServerState& st, const std::string& json) {
  std::lock_guard<std::mutex> lock(st.mtx);
  std::string machine = trim_copy(jget_str(json, "machine"));
  if (machine.empty()) machine = "unknown";
  std::string planName = trim_copy(jget_str(json, "plan_name"));
  if (planName.empty()) planName = "default";
  std::string normalized = json;
  if (planName.empty()) {
    size_t end = normalized.rfind('}');
    if (end != std::string::npos) {
      normalized.insert(end, ",\"plan_name\":\"default\",\"plan_type\":\"incremental\"");
    }
  }
  auto lines = read_state_kind_lines(st, "agent");
  bool replaced = false;
  for (auto& line : lines) {
    std::string m = trim_copy(jget_str(line, "machine"));
    std::string p = trim_copy(jget_str(line, "plan_name"));
    if (p.empty()) p = "default";
    if (iequals_ascii(m, machine) && iequals_ascii(p, planName)) {
      line = json_with_kind(normalized, "agent");
      replaced = true;
      break;
    }
  }
  if (!replaced) lines.push_back(json_with_kind(normalized, "agent"));
  write_state_kind_lines(st, "agent", lines);
}

static size_t remove_reports_for_agent(ServerState& st, const std::string& machine, const std::string& planName) {
  std::lock_guard<std::mutex> lock(st.mtx);
  auto lines = read_state_kind_lines(st, "report");
  std::vector<std::string> kept;
  kept.reserve(lines.size());
  size_t removed = 0;
  for (const auto& json : lines) {
    RunReport rr = report_from_json(json);
    const std::string rrPlan = rr.planName.empty() ? "default" : rr.planName;
    const bool m = iequals_ascii(rr.machine, machine);
    const bool p = planName.empty() || iequals_ascii(rrPlan, planName);
    if (m && p) ++removed;
    else kept.push_back(json);
  }
  if (removed > 0) write_state_kind_lines(st, "report", kept);
  return removed;
}

static bool remove_agent(ServerState& st, const std::string& machine, const std::string& planName,
                         bool purgeReports = false,
                         size_t* outReportsRemoved = nullptr,
                         size_t* outActivitiesRemoved = nullptr,
                         size_t* outCommandsRemoved = nullptr) {
  bool removedAgentFile = false;
  {
    std::lock_guard<std::mutex> lock(st.mtx);
    auto lines = read_state_kind_lines(st, "agent");
    std::vector<std::string> kept;
    kept.reserve(lines.size());
    for (const auto& line : lines) {
      std::string m = trim_copy(jget_str(line, "machine"));
      std::string p = trim_copy(jget_str(line, "plan_name"));
      if (p.empty()) p = "default";
      const bool match = iequals_ascii(m, machine) && (planName.empty() || iequals_ascii(p, planName));
      if (match) {
        removedAgentFile = true;
      } else {
        kept.push_back(line);
      }
    }
    if (removedAgentFile) write_state_kind_lines(st, "agent", kept);
  }

  size_t removedActivities = 0;
  {
    std::lock_guard<std::mutex> lock(st.activityMtx);
    for (auto it = st.activities.begin(); it != st.activities.end(); ) {
      if (iequals_ascii(it->second.machine, machine) &&
          (planName.empty() || iequals_ascii(it->second.planName, planName))) {
        it = st.activities.erase(it);
        ++removedActivities;
      } else {
        ++it;
      }
    }
  }

  size_t removedCommands = 0;
  {
    std::lock_guard<std::mutex> lock(st.cmdMtx);
    for (auto it = st.commands.begin(); it != st.commands.end(); ) {
      if (iequals_ascii(it->machine, machine) &&
          (planName.empty() || iequals_ascii(it->planName, planName))) {
        it = st.commands.erase(it);
        ++removedCommands;
      } else {
        ++it;
      }
    }
    if (removedCommands > 0) save_commands_to_disk(st);
  }

  size_t removedReports = 0;
  if (purgeReports) {
    removedReports = remove_reports_for_agent(st, machine, planName);
  }

  if (outReportsRemoved) *outReportsRemoved = removedReports;
  if (outActivitiesRemoved) *outActivitiesRemoved = removedActivities;
  if (outCommandsRemoved) *outCommandsRemoved = removedCommands;
  return removedAgentFile;
}

namespace AgentService {
struct DisconnectResult {
  bool found = false;
  bool agentFileRemoved = false;
  size_t reports = 0;
  size_t activities = 0;
  size_t commands = 0;
};

static DisconnectResult Disconnect(ServerState& st, const std::string& machine, const std::string& planName, bool purgeReports) {
  DisconnectResult r{};
  r.agentFileRemoved = remove_agent(st, machine, planName, purgeReports, &r.reports, &r.activities, &r.commands);
  r.found = r.agentFileRemoved || r.reports > 0 || r.activities > 0 || r.commands > 0;
  return r;
}
} // namespace AgentService

namespace CommandService {
static RemoteCommand Queue(ServerState& st, const std::string& machine, const std::string& planName,
                           const std::string& command, const std::string& args, const std::string& scheduleUtc,
                           const std::string& createdBy, const std::string& correlationId) {
  RemoteCommand c;
  c.id = gen_cmd_id();
  c.machine = machine;
  c.planName = planName;
  c.command = command;
  c.args = args;
  c.scheduleUtc = trim_copy(scheduleUtc);
  c.correlationId = correlationId;
  c.status = "pending";
  c.createdUtc = iso_utc_now();
  c.createdBy = createdBy;
  {
    std::lock_guard<std::mutex> lock(st.cmdMtx);
    st.commands.insert(st.commands.begin(), c);
    save_commands_to_disk(st);
  }
  // Push to WebSocket-connected agent if command is immediately due
  if (c.scheduleUtc.empty() || c.scheduleUtc <= iso_utc_now()) {
    ws_push_to_machine(machine, ws_command_json(c));
  }
  return c;
}
} // namespace CommandService

namespace AuditService {
static void Record(ServerState& st, const std::string& action, const std::string& actor,
                   const std::string& target, const std::string& outcome,
                   const std::string& requestId, const std::string& detail) {
  audit_event(st.dataDir, action, actor, target, outcome, requestId, detail);
}
} // namespace AuditService

static std::string inject_heartbeat(const std::string& json, ServerState& st) {
  std::string machine = trim_copy(jget_str(json, "machine"));
  std::string lastSeen;
  std::string hbVersion;
  std::string hbOs;
  uint64_t uptimeSec = 0;
  bool licensed = false;
  std::string licenseState;
  std::string licensePlan;
  std::string licensePlanId;
  {
    std::lock_guard<std::mutex> lock(st.heartbeatMtx);
    auto it = st.heartbeats.find(machine);
    if (it != st.heartbeats.end()) {
      lastSeen = it->second.lastSeenUtc;
      hbVersion = it->second.version;
      hbOs = it->second.os;
      uptimeSec = it->second.uptimeSec;
      licensed = it->second.licensed;
      licenseState = it->second.licenseState;
      licensePlan = it->second.licensePlan;
      licensePlanId = it->second.licensePlanId;
    }
  }
  if (lastSeen.empty()) return json;
  size_t end = json.rfind('}');
  if (end == std::string::npos) return json;
  std::string extra;
  extra += ",\"last_seen\":\"" + json_escape(lastSeen) + "\"";
  extra += ",\"uptime_sec\":" + std::to_string(uptimeSec);
  if (!hbVersion.empty() && jget_str(json, "version").empty())
    extra += ",\"version\":\"" + json_escape(hbVersion) + "\"";
  if (!hbOs.empty() && jget_str(json, "os").empty())
    extra += ",\"os\":\"" + json_escape(hbOs) + "\"";
  extra += ",\"licensed\":" + std::string(licensed ? "true" : "false");
  if (!licenseState.empty() && jget_str(json, "license_state").empty())
    extra += ",\"license_state\":\"" + json_escape(licenseState) + "\"";
  if (!licensePlan.empty() && jget_str(json, "license_plan").empty())
    extra += ",\"license_plan\":\"" + json_escape(licensePlan) + "\"";
  if (!licensePlanId.empty() && jget_str(json, "license_plan_id").empty())
    extra += ",\"license_plan_id\":\"" + json_escape(licensePlanId) + "\"";
  std::string out = json;
  out.insert(end, extra);
  return out;
}

static std::string load_agents_json(ServerState& st) {
  std::lock_guard<std::mutex> lock(st.mtx);
  auto lines = read_state_kind_lines(st, "agent");

  std::ostringstream o;
  o << "[\n";
  bool first = true;
  for (const auto& line : lines) {
    std::string json = line;
    while (!json.empty() && (json.back() == '\n' || json.back() == '\r')) json.pop_back();
    json = inject_heartbeat(json, st);
    if (!first) o << ",\n";
    o << json;
    first = false;
  }
  o << "\n]";
  return o.str();
}

static std::string load_reports_json_scoped(ServerState& st, const Session& session) {
  std::string role = normalize_role(session.role);
  if (role == "superadmin" || role == "admin") return load_reports_json(st);
  std::lock_guard<std::mutex> lock(st.mtx);
  auto lines = read_state_kind_lines(st, "report");
  std::ostringstream o;
  o << "[";
  bool first = true;
  for (const auto& line : lines) {
    RunReport rr = report_from_json(line);
    if (!user_can_access_machine(st, session, rr.machine)) continue;
    std::string json = line;
    while (!json.empty() && (json.back() == '\n' || json.back() == '\r')) json.pop_back();
    if (!first) o << ",";
    o << json;
    first = false;
  }
  o << "]";
  return o.str();
}

static std::string load_agents_json_scoped(ServerState& st, const Session& session) {
  std::string role = normalize_role(session.role);
  if (role == "superadmin" || role == "admin") return load_agents_json(st);
  std::lock_guard<std::mutex> lock(st.mtx);
  auto lines = read_state_kind_lines(st, "agent");
  std::ostringstream o;
  o << "[";
  bool first = true;
  for (const auto& line : lines) {
    std::string machine = trim_copy(jget_str(line, "machine"));
    if (!user_can_access_machine(st, session, machine)) continue;
    std::string json = line;
    while (!json.empty() && (json.back() == '\n' || json.back() == '\r')) json.pop_back();
    json = inject_heartbeat(json, st);
    if (!first) o << ",";
    o << json;
    first = false;
  }
  o << "]";
  return o.str();
}

static std::string load_activities_json_scoped(ServerState& st, const Session& session) {
  std::string role = normalize_role(session.role);
  if (role == "superadmin" || role == "admin") return load_activities_json(st);
  std::lock_guard<std::mutex> lock(st.activityMtx);
  std::ostringstream o;
  o << "[";
  bool first = true;
  for (const auto& kv : st.activities) {
    const auto& e = kv.second;
    if (!user_can_access_machine(st, session, e.machine)) continue;
    if (!first) o << ",";
    first = false;
    o << "{\"operation\":\"" << json_escape(e.operation)
      << "\",\"status\":\"" << json_escape(e.status)
      << "\",\"machine\":\"" << json_escape(e.machine)
      << "\",\"volume\":\"" << json_escape(e.volume)
      << "\",\"plan_name\":\"" << json_escape(e.planName)
      << "\",\"plan_type\":\"" << json_escape(e.planType)
      << "\",\"phase\":\"" << json_escape(e.phase)
      << "\",\"timestamp\":\"" << json_escape(e.timestampUtc)
      << "\",\"bytes_processed\":" << e.bytesProcessed
      << ",\"progress_pct\":" << e.progressPct;
    if (!e.errorMessage.empty()) o << ",\"error\":\"" << json_escape(e.errorMessage) << "\"";
    o << "}";
  }
  o << "]";
  return o.str();
}

static std::string commands_json_scoped(ServerState& st, const Session& session, const std::string& machine, const std::string& planName) {
  std::string role = normalize_role(session.role);
  if (role == "superadmin" || role == "admin") return commands_json_for_machine(st, machine, planName);
  std::lock_guard<std::mutex> lock(st.cmdMtx);
  std::ostringstream o;
  o << "[";
  bool first = true;
  for (const auto& c : st.commands) {
    if (!machine.empty() && !iequals_ascii(c.machine, machine)) continue;
    if (!planName.empty() && !iequals_ascii(c.planName, planName)) continue;
    if (!user_can_access_machine(st, session, c.machine)) continue;
    if (!first) o << ",";
    first = false;
    o << "{\"id\":\"" << json_escape(c.id) << "\",\"machine\":\"" << json_escape(c.machine)
      << "\",\"plan_name\":\"" << json_escape(c.planName)
      << "\",\"command\":\"" << json_escape(c.command) << "\",\"args\":\"" << json_escape(c.args)
      << "\",\"schedule_utc\":\"" << json_escape(c.scheduleUtc)
      << "\",\"correlation_id\":\"" << json_escape(c.correlationId)
      << "\",\"status\":\"" << json_escape(c.status) << "\",\"created\":\"" << json_escape(c.createdUtc)
      << "\",\"createdBy\":\"" << json_escape(c.createdBy) << "\",\"result\":\"" << json_escape(c.resultMsg)
      << "\",\"finished\":\"" << json_escape(c.finishedUtc) << "\"}";
  }
  o << "]";
  return o.str();
}

// ---------------------------------------------------------------------------
// Update distribution (managed mode): read current release from data-dir
// ---------------------------------------------------------------------------

static const char* kUpdateApiVersion = "2026-02-20";
static const char* kUpdateCheckContract = "updates.check.v1";

// Returns true if releaseVer > currentVer (semver-style comparison).
static bool version_greater(const std::string& releaseVer, const std::string& currentVer) {
  auto parse = [](const std::string& s, std::vector<int>& out) {
    out.clear();
    std::string t;
    for (char c : s) {
      if (c == '.' || c == '-' || c == '+') {
        if (!t.empty()) { try { out.push_back(std::stoi(t)); } catch (...) { out.push_back(0); } t.clear(); }
        if (c != '.') break;
      } else if (c >= '0' && c <= '9') t += c;
    }
    if (!t.empty()) { try { out.push_back(std::stoi(t)); } catch (...) { out.push_back(0); } }
  };
  std::vector<int> r, c;
  parse(releaseVer, r);
  parse(currentVer, c);
  size_t n = (std::max)(r.size(), c.size());
  for (size_t i = 0; i < n; ++i) {
    int rv = (i < r.size()) ? r[i] : 0;
    int cv = (i < c.size()) ? c[i] : 0;
    if (rv > cv) return true;
    if (rv < cv) return false;
  }
  return false;
}

struct UpdateRelease {
  std::string version;
  std::string sha256;
  std::string notes;
  bool valid = false;
};

static UpdateRelease read_update_current(const fs::path& dataDir) {
  UpdateRelease out;
  fs::path p = dataDir / "updates" / "current.json";
  std::ifstream f(p, std::ios::binary);
  if (!f) return out;
  std::string content((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  f.close();
  std::string v = trim_copy(jget_str(content, "version"));
  if (v.empty() || v.size() > 64) return out;
  out.version = v;
  out.sha256 = trim_copy(jget_str(content, "sha256"));
  if (out.sha256.size() > 128) out.sha256.clear();
  out.notes = trim_copy(jget_str(content, "notes"));
  if (out.notes.size() > 2048) out.notes.resize(2048);
  out.valid = true;
  return out;
}

// Safe for path: only digits and dots, no path traversal.
static bool is_safe_version_string(const std::string& s) {
  if (s.empty() || s.size() > 32) return false;
  for (char c : s) if (c != '.' && (c < '0' || c > '9')) return false;
  return true;
}

// ---------------------------------------------------------------------------
// Request handler
// ---------------------------------------------------------------------------

static HttpResponse json_error(int status, const std::string& statusText, const std::string& msg) {
  HttpResponse r;
  r.status = status;
  r.statusText = statusText;
  r.contentType = "application/json";
  r.body = "{\"error\":\"" + json_escape(msg) + "\"}\n";
  return r;
}

static HttpResponse json_ok(const std::string& body = "{\"status\":\"ok\"}\n") {
  HttpResponse r;
  r.contentType = "application/json";
  r.body = body;
  return r;
}

static HttpResponse redirect(const std::string& location) {
  HttpResponse r;
  r.status = 302;
  r.statusText = "Found";
  r.extraHeaders.push_back("Location: " + location);
  r.body = "";
  return r;
}

static bool constant_time_eq(const std::string& a, const std::string& b) {
  volatile unsigned char diff = (unsigned char)(a.size() ^ b.size());
  size_t len = (std::min)(a.size(), b.size());
  for (size_t i = 0; i < len; ++i)
    diff |= (unsigned char)(a[i] ^ b[i]);
  return diff == 0;
}

static bool check_api_key(const ServerState& st, const HttpRequest& req) {
  if (st.apiKey.empty()) return true;
  auto it = req.headers.find("x-api-key");
  return (it != req.headers.end() && constant_time_eq(it->second, st.apiKey));
}

// ---------------------------------------------------------------------------
// WebSocket connection handler (/ws/agent)
// ---------------------------------------------------------------------------

static void ws_process_heartbeat(ServerState& st, const std::string& json) {
  std::string machine = trim_copy(jget_str(json, "machine"));
  if (machine.empty()) return;
  if (!valid_name_field(machine, 128)) {
    runtime_log(st.dataDir, "WS: heartbeat rejected (invalid machine name length or chars)");
    return;
  }
  bool licenseServerUnreachable = jget_bool(json, "license_server_unreachable", false);
  bool shouldQueueClear = false;
  {
    std::lock_guard<std::mutex> lock(st.heartbeatMtx);
    auto& hb = st.heartbeats[machine];
    hb.version = trim_copy(jget_str(json, "version"));
    hb.os = trim_copy(jget_str(json, "os"));
    std::string uptimeStr = trim_copy(jget_str(json, "uptime_sec"));
    if (!uptimeStr.empty()) {
      try { hb.uptimeSec = (uint64_t)std::stoull(uptimeStr); } catch (...) {}
    }
    hb.licensed = jget_bool(json, "licensed", false);
    hb.licenseState = trim_copy(jget_str(json, "license_state"));
    hb.licensePlan = trim_copy(jget_str(json, "license_plan"));
    hb.licensePlanId = trim_copy(jget_str(json, "license_plan_id"));
    hb.lastSeenUtc = iso_utc_now();
    if (licenseServerUnreachable && !hb.licenseClearQueuedForUnreachable) {
      hb.licenseClearQueuedForUnreachable = true;
      shouldQueueClear = true;
    }
  }
  if (shouldQueueClear) {
    CommandService::Queue(st, machine, "", "license-clear-cache", "", "", "system", "");
    runtime_log(st.dataDir, "Queued license-clear-cache for " + machine + " (agent reported license server unreachable)");
  }
}

static void ws_process_ack(ServerState& st, const std::string& json) {
  std::string cmdId = trim_copy(jget_str(json, "commandId"));
  if (cmdId.empty()) return;
  std::lock_guard<std::mutex> lock(st.cmdMtx);
  for (auto& c : st.commands) {
    if (c.id == cmdId) {
      c.ackCount++;
      if (c.status == "pending") c.status = "running";
      else c.duplicateAckCount++;
      save_commands_to_disk(st);
      runtime_log(st.dataDir, "WS: command " + cmdId + " ack");
      return;
    }
  }
}

static void ws_process_result(ServerState& st, const std::string& json) {
  std::string cmdId = trim_copy(jget_str(json, "commandId"));
  std::string status = trim_copy(jget_str(json, "status"));
  std::string msg = jget_str(json, "message");
  std::string corr = jget_str(json, "correlation_id");
  if (cmdId.empty() || (status != "completed" && status != "failed")) return;
  std::lock_guard<std::mutex> lock(st.cmdMtx);
  for (auto& c : st.commands) {
    if (c.id == cmdId) {
      c.resultCount++;
      if (c.status == "completed" || c.status == "failed" || c.status == "expired") {
        c.duplicateResultCount++;
      } else {
        c.status = status;
        c.resultMsg = msg;
        if (!corr.empty()) c.correlationId = corr;
        c.finishedUtc = iso_utc_now();
      }
      save_commands_to_disk(st);
      runtime_log(st.dataDir, "WS: command " + cmdId + " " + status + ": " + msg);
      return;
    }
  }
}

static bool handle_websocket(ServerState& st, Connection& conn, const HttpRequest& req) {
  auto upg = req.headers.find("upgrade");
  if (upg == req.headers.end()) return false;
  std::string upgVal = upg->second;
  for (auto& ch : upgVal) ch = (char)tolower((unsigned char)ch);
  if (upgVal != "websocket") return false;
  if (req.path != "/ws/agent") return false;

  // Authenticate with API key
  if (!st.apiKey.empty()) {
    auto keyIt = req.headers.find("x-api-key");
    if (keyIt == req.headers.end() || !constant_time_eq(keyIt->second, st.apiKey)) {
      HttpResponse err;
      err.status = 403; err.statusText = "Forbidden";
      err.body = "Invalid API key";
      send_response(conn, err);
      return true;
    }
  }

  // Get machine identity from header
  std::string machine;
  {
    auto it = req.headers.find("x-machine");
    if (it != req.headers.end()) machine = trim_copy(it->second);
  }
  if (machine.empty()) {
    HttpResponse err;
    err.status = 400; err.statusText = "Bad Request";
    err.body = "X-Machine header required";
    send_response(conn, err);
    return true;
  }

  auto keyIt = req.headers.find("sec-websocket-key");
  if (keyIt == req.headers.end()) {
    HttpResponse err;
    err.status = 400; err.statusText = "Bad Request";
    err.body = "Missing Sec-WebSocket-Key";
    send_response(conn, err);
    return true;
  }

  std::string acceptKey = ws_compute_accept_key(trim_copy(keyIt->second));
  std::ostringstream hdr;
  hdr << "HTTP/1.1 101 Switching Protocols\r\n"
      << "Upgrade: websocket\r\n"
      << "Connection: Upgrade\r\n"
      << "Sec-WebSocket-Accept: " << acceptKey << "\r\n"
      << "\r\n";
  std::string hdrStr = hdr.str();
  conn.Send(hdrStr.data(), (int)hdrStr.size());

  auto client = std::make_shared<WsClient>();
  client->machine = machine;
  client->conn = &conn;
  ws_register_client(machine, client);
  runtime_log(st.dataDir, "WS: agent connected: " + machine);

  // Push any already-pending commands for this machine
  {
    std::lock_guard<std::mutex> lock(st.cmdMtx);
    const std::string nowUtc = iso_utc_now();
    for (const auto& c : st.commands) {
      const bool due = c.scheduleUtc.empty() || c.scheduleUtc <= nowUtc;
      if (iequals_ascii(c.machine, machine) && c.status == "pending" && due) {
        std::lock_guard<std::mutex> olock(client->cvMtx);
        client->outbox.push(ws_command_json(c));
      }
    }
  }
  client->cv.notify_one();

  // Set a shorter recv timeout so the read loop can check outbox and send pings
  DWORD timeout = 2000;
  setsockopt(conn.sock, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout, sizeof(timeout));

  auto lastPing = std::chrono::steady_clock::now();
  auto lastPong = lastPing;

  while (client->alive.load() && !g_cancel.load()) {
    // Drain outbox
    {
      std::queue<std::string> batch;
      {
        std::lock_guard<std::mutex> lock(client->cvMtx);
        std::swap(batch, client->outbox);
      }
      while (!batch.empty()) {
        std::lock_guard<std::mutex> slock(client->sendMtx);
        if (!ws_send_frame(conn, WS_TEXT, batch.front())) goto done;
        batch.pop();
      }
    }

    // Try to read a frame (may time out after 2s)
    {
      WsFrame f;
      if (ws_read_frame(conn, f)) {
        if (f.opcode == WS_CLOSE) break;
        if (f.opcode == WS_PONG) {
          lastPong = std::chrono::steady_clock::now();
        } else if (f.opcode == WS_PING) {
          std::lock_guard<std::mutex> slock(client->sendMtx);
          ws_send_frame(conn, WS_PONG, f.payload);
        } else if (f.opcode == WS_TEXT && !f.payload.empty()) {
          std::string type = jget_str(f.payload, "type");
          if (type == "heartbeat") ws_process_heartbeat(st, f.payload);
          else if (type == "ack") ws_process_ack(st, f.payload);
          else if (type == "result") ws_process_result(st, f.payload);
          else if (type == "pong") lastPong = std::chrono::steady_clock::now();
        }
      }
      // recv returned <= 0: timeout or error; check if we should continue
    }

    // Send periodic ping every 30s
    auto now = std::chrono::steady_clock::now();
    if (std::chrono::duration_cast<std::chrono::seconds>(now - lastPing).count() >= 30) {
      lastPing = now;
      std::lock_guard<std::mutex> slock(client->sendMtx);
      if (!ws_send_frame(conn, WS_PING, "")) goto done;
    }

    // Stale client: no pong for 90s
    if (std::chrono::duration_cast<std::chrono::seconds>(now - lastPong).count() >= 90) {
      runtime_log(st.dataDir, "WS: stale agent (no pong in 90s): " + machine);
      break;
    }
  }

done:
  ws_unregister_client(machine, client);
  runtime_log(st.dataDir, "WS: agent disconnected: " + machine);
  // Send close frame (best effort)
  try { ws_send_frame(conn, WS_CLOSE, ""); } catch (...) {}
  return true;
}

static HttpResponse handle_request(ServerState& st, const HttpRequest& req) {
  HttpResponse resp;

  if (req.method == "OPTIONS") {
    resp.status = 204;
    resp.statusText = "No Content";
    resp.body = "";
    return resp;
  }

  // Health check (no auth required)
  if (req.method == "GET" && req.path == "/api/health") {
    return json_ok("{\"status\":\"ok\"}\n");
  }

  // -----------------------------------------------------------------------
  // Auth endpoints (no session required)
  // -----------------------------------------------------------------------

  if (req.method == "GET" && req.path == "/login") {
    resp.body = load_static_file_prefer_datadir(st.dataDir, "login.html", std::string(kLoginHtml));
    return resp;
  }

  if (req.method == "POST" && req.path == "/auth/login") {
    std::string user = trim_copy(jget_str(req.body, "username"));
    std::string pass = jget_str(req.body, "password");
    if (!valid_name_field(user, 64) || !valid_text_field(pass, 512)) return json_error(400, "Bad Request", "Missing or invalid credentials.");
    if (!st.checkLoginAllowed(user)) return json_error(429, "Too Many Requests", "Too many login failures. Try again later.");

    std::lock_guard<std::mutex> ulock(g_userDbMtx);
    fs::path dbPath = users_db_path(st.dataDir);
    auto users = load_users(dbPath);
    for (auto& u : users) {
      if (u.username == user && verify_password(pass, u.passwordHash, u.salt)) {
        std::string token = st.sessions.create(u.username, u.role, u.mustChangePassword);
        u.lastLogin = iso_utc_now();
        save_users(dbPath, users);

        resp.contentType = "application/json";
        resp.extraHeaders.push_back(make_session_cookie_header(token, st.tlsEnabled));
        if (u.mustChangePassword) {
          resp.body = "{\"status\":\"ok\",\"mustChangePassword\":true}\n";
        } else {
          resp.body = "{\"status\":\"ok\",\"mustChangePassword\":false}\n";
        }
        st.clearLoginFailures(user);
        runtime_log(st.dataDir, "Login: " + user);
        return resp;
      }
    }
    st.recordLoginFailure(user);
    return json_error(401, "Unauthorized", "Invalid username or password.");
  }

  if (req.method == "POST" && req.path == "/auth/logout") {
    std::string token = get_session_cookie_token(req, st.tlsEnabled);
    if (!token.empty()) st.sessions.remove(token);
    resp.extraHeaders.push_back(make_session_cookie_clear_header(st.tlsEnabled));
    // Clear both names so migrations between Secure/non-Secure cookie naming do not leave stale sessions.
    resp.extraHeaders.push_back(make_session_cookie_clear_header(!st.tlsEnabled));
    return json_ok();
  }

  // -----------------------------------------------------------------------
  // Agent API endpoints (use API key, not session)
  // -----------------------------------------------------------------------

  if (req.method == "POST" && req.path == "/api/report") {
    if (!check_api_key(st, req)) return json_error(403, "Forbidden", "Access denied.");
    std::string machine = trim_copy(jget_str(req.body, "machine"));
    std::string op = trim_copy(jget_str(req.body, "operation"));
    std::string result = trim_copy(jget_str(req.body, "result"));
    if (!valid_name_field(machine, 128) || !valid_name_field(op, 48) || !valid_name_field(result, 32)) {
      return json_error(400, "Bad Request", "Invalid report payload.");
    }
    save_report(st, req.body);
    return json_ok();
  }

  if (req.method == "POST" && req.path == "/api/register") {
    if (!check_api_key(st, req)) return json_error(403, "Forbidden", "Access denied.");
    std::string machine = trim_copy(jget_str(req.body, "machine"));
    std::string planName = trim_copy(jget_str(req.body, "plan_name"));
    if (!valid_name_field(machine, 128)) return json_error(400, "Bad Request", "machine is required.");
    if (!planName.empty() && !valid_name_field(planName, 64, true)) return json_error(400, "Bad Request", "Invalid plan_name.");
    save_agent(st, req.body);
    if (planName.empty()) planName = "default";
    runtime_log(st.dataDir, "Agent registered: " + machine + " plan=" + planName);
    std::string v = kVersion;
    return json_ok("{\"status\":\"ok\",\"server\":\"BSAFE_Manager\",\"version\":\"" + v + "\"}\n");
  }

  if (req.method == "POST" && req.path == "/api/unregister") {
    if (!check_api_key(st, req)) return json_error(403, "Forbidden", "Access denied.");
    std::string machine = trim_copy(jget_str(req.body, "machine"));
    std::string planName = trim_copy(jget_str(req.body, "plan_name"));
    if (!valid_name_field(machine, 128)) return json_error(400, "Bad Request", "machine is required.");
    if (!planName.empty() && !valid_name_field(planName, 64, true)) return json_error(400, "Bad Request", "Invalid plan_name.");
    size_t removedActs = 0, removedCmds = 0;
    bool removed = remove_agent(st, machine, planName, false, nullptr, &removedActs, &removedCmds);
    runtime_log(st.dataDir, "Agent unregistered: " + machine + (planName.empty() ? "" : (" plan=" + planName)) +
                           " (agent_file=" + (removed ? "yes" : "no") +
                           ", reports=" + std::to_string(removedActs) +
                           ", activities=" + std::to_string(removedCmds) +
                           ", commands=" + std::to_string(removedCmds) + ")");
    return json_ok("{\"status\":\"ok\"}\n");
  }

  if (req.method == "GET" && req.path == "/api/status") {
    if (!check_api_key(st, req))
      return json_ok("{\"status\":\"running\"}\n");
    std::string v = kVersion;
    return json_ok("{\"status\":\"running\",\"version\":\"" + v + "\"}\n");
  }

  // Agent update check (managed distribution): same contract as licensing server.
  if (req.method == "POST" && req.path == "/api/updates/check") {
    if (!check_api_key(st, req)) return json_error(403, "Forbidden", "Access denied.");
    std::string currentVersion = trim_copy(jget_str(req.body, "currentVersion"));
    if (currentVersion.empty()) currentVersion = "0.0.0.0";
    std::string channel = trim_copy(jget_str(req.body, "channel"));
    if (channel.empty()) channel = "stable";
    UpdateRelease release = read_update_current(st.dataDir);
    bool updateAvailable = false;
    std::string version, downloadUrl, sha256, notes, mode = "managed", scheduleUtc;
    if (release.valid && version_greater(release.version, currentVersion)) {
      updateAvailable = true;
      version = release.version;
      sha256 = release.sha256;
      notes = release.notes;
      std::string host = "localhost";
      auto hit = req.headers.find("host");
      if (hit != req.headers.end() && !hit->second.empty()) host = trim_copy(hit->second);
      std::string scheme = st.tlsEnabled ? "https" : "http";
      downloadUrl = scheme + "://" + host + "/api/updates/download/" + version;
    }
    std::ostringstream o;
    o << "{\"apiVersion\":\"" << kUpdateApiVersion << "\",\"contract\":\"" << kUpdateCheckContract
      << "\",\"status\":\"ok\",\"errorCode\":\"ok\",\"message\":\"\",\"updateAvailable\":" << (updateAvailable ? "true" : "false")
      << ",\"channel\":\"" << json_escape(channel) << "\",\"version\":\"" << json_escape(version)
      << "\",\"downloadUrl\":\"" << json_escape(downloadUrl) << "\",\"sha256\":\"" << json_escape(sha256)
      << "\",\"notes\":\"" << json_escape(notes) << "\",\"mode\":\"" << json_escape(mode)
      << "\",\"scheduleUtc\":\"" << json_escape(scheduleUtc) << "\"}";
    HttpResponse r;
    r.contentType = "application/json";
    r.body = o.str() + "\n";
    return r;
  }

  // Serve MSI for managed distribution. File: <data-dir>/updates/releases/BSAFE_Installer_<version>.msi
  if (req.method == "GET" && req.path.rfind("/api/updates/download/", 0) == 0) {
    if (!check_api_key(st, req)) return json_error(403, "Forbidden", "Access denied.");
    std::string version = req.path.substr(22); // after "/api/updates/download/"
    if (!is_safe_version_string(version)) return json_error(400, "Bad Request", "Invalid version.");
    fs::path msiPath = st.dataDir / "updates" / "releases" / ("BSAFE_Installer_" + version + ".msi");
    std::error_code ec;
    if (!fs::is_regular_file(msiPath, ec)) return json_error(404, "Not Found", "Release file not found.");
    std::ifstream f(msiPath, std::ios::binary | std::ios::ate);
    if (!f) return json_error(500, "Internal Server Error", "Could not read release file.");
    std::streamsize size = f.tellg();
    f.seekg(0, std::ios::beg);
    if (size <= 0 || size > 1024 * 1024 * 1024) { f.close(); return json_error(404, "Not Found", "Release file not found."); }
    HttpResponse r;
    r.status = 200;
    r.statusText = "OK";
    r.contentType = "application/octet-stream";
    r.extraHeaders.push_back("Content-Disposition: attachment; filename=\"BSAFE_Installer_" + version + ".msi\"");
    r.body.resize((size_t)size);
    if (!f.read(&r.body[0], size)) { r.body.clear(); return json_error(500, "Internal Server Error", "Could not read release file."); }
    return r;
  }

  if (req.method == "POST" && req.path == "/api/activity") {
    if (!check_api_key(st, req)) return json_error(403, "Forbidden", "Access denied.");
    std::string machine = trim_copy(jget_str(req.body, "machine"));
    std::string op      = trim_copy(jget_str(req.body, "operation"));
    std::string status  = trim_copy(jget_str(req.body, "status"));
    if (!valid_name_field(machine, 128) || !valid_name_field(op, 48) || !valid_name_field(status, 16)) {
      return json_error(400, "Bad Request", "Invalid activity payload.");
    }
    if (status != "running" && status != "success" && status != "failure" && status != "cancelled") {
      return json_error(400, "Bad Request", "Invalid activity status.");
    }
    upsert_activity(st, req.body);
    runtime_log(st.dataDir, "Activity: " + machine + " " + op + " -> " + status);
    return json_ok();
  }

  // Agent heartbeat (updates last-seen time and machine info)
  if (req.method == "POST" && req.path == "/api/heartbeat") {
    if (!check_api_key(st, req)) return json_error(403, "Forbidden", "Access denied.");
    std::string machine = trim_copy(jget_str(req.body, "machine"));
    if (!valid_name_field(machine, 128)) return json_error(400, "Bad Request", "machine is required.");
    bool licenseServerUnreachable = jget_bool(req.body, "license_server_unreachable", false);
    bool shouldQueueClear = false;
    {
      std::lock_guard<std::mutex> lock(st.heartbeatMtx);
      auto& hb = st.heartbeats[machine];
      hb.version = trim_copy(jget_str(req.body, "version"));
      hb.os = trim_copy(jget_str(req.body, "os"));
      std::string uptimeStr = trim_copy(jget_str(req.body, "uptime_sec"));
      if (!uptimeStr.empty()) {
        try { hb.uptimeSec = (uint64_t)std::stoull(uptimeStr); } catch (...) {}
      }
      hb.licensed = jget_bool(req.body, "licensed", false);
      hb.licenseState = trim_copy(jget_str(req.body, "license_state"));
      hb.licensePlan = trim_copy(jget_str(req.body, "license_plan"));
      hb.licensePlanId = trim_copy(jget_str(req.body, "license_plan_id"));
      hb.lastSeenUtc = iso_utc_now();
      if (licenseServerUnreachable && !hb.licenseClearQueuedForUnreachable) {
        hb.licenseClearQueuedForUnreachable = true;
        shouldQueueClear = true;
      }
    }
    if (shouldQueueClear) {
      CommandService::Queue(st, machine, "", "license-clear-cache", "", "", "system", "");
      runtime_log(st.dataDir, "Queued license-clear-cache for " + machine + " (agent reported license server unreachable)");
    }
    runtime_log(st.dataDir, "Heartbeat: " + machine);
    return json_ok();
  }

  // Agent uploads emergency token: POST /api/machines/:machineId/emergency-token
  if (req.method == "POST" && req.path.rfind("/api/machines/", 0) == 0 &&
      req.path.find("/emergency-token") != std::string::npos) {
    if (!check_api_key(st, req)) return json_error(403, "Forbidden", "Access denied.");
    size_t prefixLen = 14;  // "/api/machines/"
    size_t suffixPos = req.path.find("/emergency-token");
    if (suffixPos == std::string::npos || suffixPos <= prefixLen) {
      return json_error(400, "Bad Request", "Invalid path.");
    }
    std::string machine = url_decode_component(req.path.substr(prefixLen, suffixPos - prefixLen));
    std::string repoPath = trim_copy(jget_str(req.body, "repoPath"));
    std::string tokenFileB64 = trim_copy(jget_str(req.body, "tokenFile"));
    if (!valid_name_field(machine, 128)) return json_error(400, "Bad Request", "Invalid machine.");
    if (!valid_text_field(repoPath, 1024)) return json_error(400, "Bad Request", "repoPath is required (max 1024 chars).");
    if (tokenFileB64.empty()) return json_error(400, "Bad Request", "tokenFile (base64) is required.");
    if (tokenFileB64.size() > 256 * 1024) return json_error(400, "Bad Request", "tokenFile too large.");
    save_emergency_token(st, machine, repoPath, tokenFileB64);
    runtime_log(st.dataDir, "Emergency token uploaded: " + machine + " repo=" + repoPath);
    return json_ok();
  }

  // Agent polls for pending remote commands
  if (req.method == "GET" && req.path.rfind("/api/commands/pending", 0) == 0) {
    if (!check_api_key(st, req)) return json_error(403, "Forbidden", "Access denied.");
    std::string machine = jget_str(req.body, "machine");
    std::string planName = jget_str(req.body, "plan_name");
    std::string qm = query_param(req.rawTarget, "machine");
    if (!qm.empty()) machine = qm;
    std::string qp = query_param(req.rawTarget, "plan");
    if (!qp.empty()) planName = qp;
    // Use X-Machine header as fallback
    {
      auto it = req.headers.find("x-machine");
      if (it != req.headers.end() && !it->second.empty()) machine = it->second;
    }
    {
      auto it = req.headers.find("x-plan");
      if (it != req.headers.end() && !it->second.empty()) planName = it->second;
    }
    if (!valid_name_field(machine, 128)) return json_error(400, "Bad Request", "machine is required.");
    if (!planName.empty() && !valid_name_field(planName, 64, true)) return json_error(400, "Bad Request", "Invalid plan.");
    return json_ok(pending_commands_json(st, machine, planName));
  }

  // Agent acknowledges command (marks as running)
  if (req.method == "POST" && req.path.rfind("/api/commands/", 0) == 0 && req.path.find("/ack") != std::string::npos) {
    if (!check_api_key(st, req)) return json_error(403, "Forbidden", "Access denied.");
    size_t s = 14, e = req.path.find("/ack");
    std::string cmdId = req.path.substr(s, e - s);
    if (!valid_name_field(cmdId, 96, true)) return json_error(400, "Bad Request", "Invalid command id.");
    std::lock_guard<std::mutex> lock(st.cmdMtx);
    for (auto& c : st.commands) {
      if (c.id == cmdId) {
        if (c.status == "pending") {
          c.ackCount++;
          c.status = "running";
          save_commands_to_disk(st);
          runtime_log(st.dataDir, "Command " + cmdId + " ack by agent");
          std::ostringstream j;
          j << "{\"status\":\"ok\",\"duplicate\":false,\"ack_count\":" << c.ackCount
            << ",\"dup_ack_count\":" << c.duplicateAckCount << "}\n";
          return json_ok(j.str());
        }
        // Idempotent ack: allow duplicate ack for already-running command.
        if (c.status == "running") {
          c.ackCount++;
          c.duplicateAckCount++;
          save_commands_to_disk(st);
          std::ostringstream j;
          j << "{\"status\":\"ok\",\"duplicate\":true,\"ack_count\":" << c.ackCount
            << ",\"dup_ack_count\":" << c.duplicateAckCount << "}\n";
          return json_ok(j.str());
        }
        return json_error(409, "Conflict", "Command already terminal.");
      }
    }
    return json_error(404, "Not Found", "Command not found or not pending.");
  }

  // Agent reports command result
  if (req.method == "POST" && req.path.rfind("/api/commands/", 0) == 0 && req.path.find("/result") != std::string::npos) {
    if (!check_api_key(st, req)) return json_error(403, "Forbidden", "Access denied.");
    size_t s = 14, e = req.path.find("/result");
    std::string cmdId = req.path.substr(s, e - s);
    std::string status = jget_str(req.body, "status");
    std::string msg = jget_str(req.body, "message");
    std::string corr = jget_str(req.body, "correlation_id");
    if (!valid_name_field(cmdId, 96, true)) return json_error(400, "Bad Request", "Invalid command id.");
    if (status != "completed" && status != "failed") return json_error(400, "Bad Request", "Invalid status.");
    if (!valid_text_field(msg, 4096, true)) return json_error(400, "Bad Request", "Invalid command result message.");
    if (!valid_text_field(corr, 128, true)) return json_error(400, "Bad Request", "Invalid correlation_id.");
    std::lock_guard<std::mutex> lock(st.cmdMtx);
    for (auto& c : st.commands) {
      if (c.id == cmdId) {
        if (c.status == "completed" || c.status == "failed" || c.status == "expired") {
          c.resultCount++;
          c.duplicateResultCount++;
          save_commands_to_disk(st);
          runtime_log(st.dataDir, "Command " + cmdId + " duplicate result ignored corr=" + corr + " existing_corr=" + c.correlationId);
          std::ostringstream j;
          j << "{\"status\":\"ok\",\"duplicate\":true,\"result_count\":" << c.resultCount
            << ",\"dup_result_count\":" << c.duplicateResultCount << "}\n";
          return json_ok(j.str());
        }
        c.resultCount++;
        c.status = status;
        c.resultMsg = msg;
        if (!corr.empty() && !c.correlationId.empty() && !iequals_ascii(c.correlationId, corr)) {
          runtime_log(st.dataDir, "Command " + cmdId + " correlation override old=" + c.correlationId + " new=" + corr);
        }
        if (!corr.empty()) c.correlationId = corr;
        c.finishedUtc = iso_utc_now();
        save_commands_to_disk(st);
        runtime_log(st.dataDir, "Command " + cmdId + " " + status + " corr=" + c.correlationId + ": " + msg);
        std::ostringstream j;
        j << "{\"status\":\"ok\",\"duplicate\":false,\"result_count\":" << c.resultCount
          << ",\"dup_result_count\":" << c.duplicateResultCount << "}\n";
        return json_ok(j.str());
      }
    }
    return json_error(404, "Not Found", "Command not found.");
  }

  // -----------------------------------------------------------------------
  // Session-protected routes (dashboard, user management)
  // -----------------------------------------------------------------------

  std::string sessionToken = get_session_cookie_token(req, st.tlsEnabled);
  Session session;
  if (!st.sessions.validate(sessionToken, session)) {
    // Not logged in: redirect browser to login, return 401 for API
    if (req.path.rfind("/api/", 0) == 0 || req.path.rfind("/auth/", 0) == 0) {
      return json_error(401, "Unauthorized", "Not logged in.");
    }
    return redirect("/login");
  }

  // If user must change password, only allow change-password and logout
  if (session.mustChangePassword &&
      req.path != "/auth/change-password" && req.path != "/auth/me") {
    if (req.path.rfind("/api/", 0) == 0 || req.path.rfind("/auth/", 0) == 0) {
      return json_error(403, "Forbidden", "Must change password first.");
    }
    return redirect("/login");
  }

  // Auth: who am I?
  if (req.method == "GET" && req.path == "/auth/me") {
    auto users = load_users(users_db_path(st.dataDir));
    std::string scopeMachines, scopeGroups;
    for (const auto& u : users) {
      if (u.username == session.username) {
        scopeMachines = u.scopeMachines;
        scopeGroups = u.scopeGroups;
        break;
      }
    }
    return json_ok("{\"username\":\"" + session.username + "\",\"role\":\"" + normalize_role(session.role) +
                   "\",\"scopeMachines\":\"" + json_escape(scopeMachines) +
                   "\",\"scopeGroups\":\"" + json_escape(scopeGroups) +
                   "\",\"mustChangePassword\":" + (session.mustChangePassword ? "true" : "false") + "}\n");
  }

  // Auth: change own password
  if (req.method == "POST" && req.path == "/auth/change-password") {
    std::string newPw = jget_str(req.body, "newPassword");
    if (newPw.empty() || newPw.size() < 8) return json_error(400, "Bad Request", "Password must be at least 8 characters.");

    std::lock_guard<std::mutex> ulock(g_userDbMtx);
    fs::path dbPath = users_db_path(st.dataDir);
    auto users = load_users(dbPath);

    if (!session.mustChangePassword) {
      std::string curPw = jget_str(req.body, "currentPassword");
      bool verified = false;
      for (const auto& u : users) {
        if (u.username == session.username && verify_password(curPw, u.passwordHash, u.salt)) {
          verified = true;
          break;
        }
      }
      if (!verified) return json_error(401, "Unauthorized", "Current password is incorrect.");
    }

    for (auto& u : users) {
      if (u.username == session.username) {
        std::string salt;
        u.passwordHash = hash_password(newPw, salt);
        u.salt = salt;
        u.mustChangePassword = false;
        break;
      }
    }
    save_users(dbPath, users);
    st.sessions.updateMustChange(session.username, false);
    // Invalidate other sessions after a credential change.
    st.sessions.revokeUserSessions(session.username, sessionToken);
    return json_ok();
  }

  // Dashboard
  if (req.method == "GET" && (req.path == "/" || req.path == "/index.html")) {
    resp.body = load_static_file_prefer_datadir(st.dataDir, "dashboard.html", kDashboardHtml);
    return resp;
  }

  // Dashboard API
  if (req.method == "GET" && req.path == "/api/manager/config") {
    if (!role_can_operate_agents(session.role)) return json_error(403, "Forbidden", "Operator access required.");
    resp.contentType = "application/json";
    resp.body = "{\"apiKey\":\"" + json_escape(st.apiKey) + "\"}\n";
    return resp;
  }

  if (req.method == "GET" && req.path == "/api/reports") {
    resp.contentType = "application/json";
    resp.body = load_reports_json_scoped(st, session);
    return resp;
  }

  if (req.method == "GET" && req.path == "/api/agents") {
    resp.contentType = "application/json";
    resp.body = load_agents_json_scoped(st, session);
    return resp;
  }

  if (req.method == "GET" && req.path == "/api/groups") {
    if (!role_can_manage_groups(session.role)) return json_error(403, "Forbidden", "Admin access required.");
    resp.contentType = "application/json";
    resp.body = groups_json(st);
    return resp;
  }

  if (req.method == "POST" && req.path == "/api/groups") {
    if (!role_can_manage_groups(session.role)) return json_error(403, "Forbidden", "Admin access required.");
    std::string group = trim_copy(jget_str(req.body, "name"));
    std::string desc = trim_copy(jget_str(req.body, "description"));
    if (!valid_name_field(group, 64)) return json_error(400, "Bad Request", "Invalid group name.");
    upsert_group(st, group, desc);
    save_groups_state(st);
    return json_ok();
  }

  if (req.method == "DELETE" && req.path == "/api/groups") {
    if (!role_can_manage_groups(session.role)) return json_error(403, "Forbidden", "Admin access required.");
    std::string group = trim_copy(query_param(req.rawTarget, "name"));
    if (!valid_name_field(group, 64)) return json_error(400, "Bad Request", "Invalid group name.");
    size_t removed = delete_group(st, group);
    save_groups_state(st);
    if (removed == 0) return json_error(404, "Not Found", "Group not found.");
    return json_ok();
  }

  if (req.method == "POST" && req.path == "/api/groups/memberships") {
    if (!role_can_manage_groups(session.role)) return json_error(403, "Forbidden", "Admin access required.");
    std::string group = trim_copy(jget_str(req.body, "group"));
    std::string machine = trim_copy(jget_str(req.body, "machine"));
    if (!add_machine_to_group(st, group, machine)) return json_error(400, "Bad Request", "Invalid group or machine.");
    save_groups_state(st);
    return json_ok();
  }

  if (req.method == "DELETE" && req.path == "/api/groups/memberships") {
    if (!role_can_manage_groups(session.role)) return json_error(403, "Forbidden", "Admin access required.");
    std::string group = trim_copy(query_param(req.rawTarget, "group"));
    std::string machine = trim_copy(query_param(req.rawTarget, "machine"));
    if (!valid_name_field(group, 64) || !valid_name_field(machine, 128)) return json_error(400, "Bad Request", "Invalid group or machine.");
    size_t removed = remove_machine_from_group(st, group, machine);
    save_groups_state(st);
    if (removed == 0) return json_error(404, "Not Found", "Membership not found.");
    return json_ok();
  }

  if (req.method == "DELETE" && req.path.rfind("/api/agents/", 0) == 0) {
    if (!role_can_operate_agents(session.role)) return json_error(403, "Forbidden", "Operator access required.");
    std::string requestId;
    {
      auto hit = req.headers.find("x-request-id");
      requestId = (hit != req.headers.end()) ? trim_copy(hit->second) : "";
      if (requestId.empty()) requestId = gen_request_id();
    }
    std::string machineAndQuery = req.rawTarget.size() >= 12 ? req.rawTarget.substr(12) : "";
    size_t q = machineAndQuery.find('?');
    std::string machine = url_decode_component(machineAndQuery.substr(0, q));
    std::string planName = query_param(req.rawTarget, "plan");
    std::string scope = trim_copy(query_param(req.rawTarget, "scope"));
    if (scope.empty()) scope = planName.empty() ? "machine" : "plan";
    bool scopePlan = iequals_ascii(scope, "plan");
    if (scopePlan && planName.empty()) return json_error(400, "Bad Request", "scope=plan requires plan query parameter.");
    if (!scopePlan) planName.clear();
    std::string purgeParam = trim_copy(query_param(req.rawTarget, "purgeReports"));
    bool purgeReports = false;
    if (!purgeParam.empty()) {
      std::string p = ascii_lower_copy(purgeParam);
      purgeReports = (p == "1" || p == "true" || p == "yes");
    }
    machine = trim_copy(machine);
    planName = trim_copy(planName);
    if (!valid_name_field(machine, 128)) return json_error(400, "Bad Request", "machine is required.");
    if (!planName.empty() && !valid_name_field(planName, 64, true)) return json_error(400, "Bad Request", "Invalid plan.");
    if (!user_can_access_machine(st, session, machine)) return json_error(403, "Forbidden", "Machine is outside your scope.");
    auto dr = AgentService::Disconnect(st, machine, planName, purgeReports);
    if (!dr.found) {
      AuditService::Record(st, "agent.disconnect", session.username, machine + (planName.empty() ? "" : ("/" + planName)), "not_found", requestId,
                  "scope=" + scope + ",purgeReports=" + (purgeReports ? "1" : "0"));
      return json_error(404, "Not Found", "Agent not found.");
    }
    runtime_log(st.dataDir, "Agent disconnected by " + session.username + ": " + machine +
                           (planName.empty() ? "" : (" plan=" + planName)) +
                           " (agent_file=" + std::string(dr.agentFileRemoved ? "yes" : "no") +
                           ", reports=" + std::to_string(dr.reports) +
                           ", activities=" + std::to_string(dr.activities) +
                           ", commands=" + std::to_string(dr.commands) + ")");
    AuditService::Record(st, "agent.disconnect", session.username, machine + (planName.empty() ? "" : ("/" + planName)), "ok", requestId,
                "scope=" + scope + ",purgeReports=" + (purgeReports ? "1" : "0") +
                ",agent=" + (dr.agentFileRemoved ? "1" : "0") +
                ",reports=" + std::to_string(dr.reports) +
                ",activities=" + std::to_string(dr.activities) +
                ",commands=" + std::to_string(dr.commands));
    std::ostringstream ob;
    ob << "{\"status\":\"ok\",\"requestId\":\"" << json_escape(requestId)
       << "\",\"mode\":\"" << (scopePlan ? "plan" : "machine")
       << "\",\"machine\":\"" << json_escape(machine)
       << "\",\"plan\":\"" << json_escape(planName)
       << "\",\"removed\":{\"agentFileRemoved\":" << (dr.agentFileRemoved ? "true" : "false")
       << ",\"reports\":" << dr.reports
       << ",\"activities\":" << dr.activities
       << ",\"commands\":" << dr.commands << "}}\n";
    return json_ok(ob.str());
  }

  // List emergency tokens for a machine: GET /api/machines/:id/emergency-tokens
  if (req.method == "GET" && req.path.rfind("/api/machines/", 0) == 0 &&
      req.path.find("/emergency-tokens") != std::string::npos) {
    if (!role_can_operate_agents(session.role)) return json_error(403, "Forbidden", "Operator access required.");
    size_t prefixLen = 14;
    size_t suffixPos = req.path.find("/emergency-tokens");
    if (suffixPos == std::string::npos || suffixPos <= prefixLen) {
      return json_error(400, "Bad Request", "Invalid path.");
    }
    std::string machine = url_decode_component(req.path.substr(prefixLen, suffixPos - prefixLen));
    machine = trim_copy(machine);
    if (!valid_name_field(machine, 128)) return json_error(400, "Bad Request", "Invalid machine.");
    if (!user_can_access_machine(st, session, machine)) return json_error(403, "Forbidden", "Machine is outside your scope.");
    auto tokens = list_emergency_tokens(st, machine);
    std::ostringstream o;
    o << "[";
    for (size_t i = 0; i < tokens.size(); ++i) {
      if (i > 0) o << ",";
      o << "{\"repoPath\":\"" << json_escape(tokens[i].first)
        << "\",\"updatedAt\":\"" << json_escape(tokens[i].second) << "\"}";
    }
    o << "]";
    resp.contentType = "application/json";
    resp.body = o.str() + "\n";
    return resp;
  }

  // Download emergency token: GET /api/machines/:id/emergency-token?repo=...
  if (req.method == "GET" && req.path.rfind("/api/machines/", 0) == 0 &&
      req.path.find("/emergency-token") != std::string::npos &&
      req.path.find("/emergency-tokens") == std::string::npos) {
    if (!role_can_operate_agents(session.role)) return json_error(403, "Forbidden", "Operator access required.");
    size_t prefixLen = 14;
    size_t suffixPos = req.path.find("/emergency-token");
    if (suffixPos == std::string::npos || suffixPos <= prefixLen) {
      return json_error(400, "Bad Request", "Invalid path.");
    }
    std::string machine = url_decode_component(req.path.substr(prefixLen, suffixPos - prefixLen));
    machine = trim_copy(machine);
    std::string repoPath = trim_copy(query_param(req.rawTarget, "repo"));
    if (!valid_name_field(machine, 128)) return json_error(400, "Bad Request", "Invalid machine.");
    if (!valid_text_field(repoPath, 1024)) return json_error(400, "Bad Request", "repo query parameter is required.");
    if (!user_can_access_machine(st, session, machine)) return json_error(403, "Forbidden", "Machine is outside your scope.");
    std::string tokenB64;
    if (!get_emergency_token(st, machine, repoPath, tokenB64)) {
      return json_error(404, "Not Found", "No emergency token found for this machine and repo.");
    }
    auto raw = base64_decode_standard(tokenB64);
    if (raw.empty()) return json_error(500, "Internal Server Error", "Failed to decode token.");
    resp.body.assign(raw.begin(), raw.end());
    resp.contentType = "application/octet-stream";
    resp.extraHeaders.push_back("Content-Disposition: attachment; filename=\"bsafe-emergency.token\"");
    return resp;
  }

  if (req.method == "GET" && req.path == "/api/activity") {
    resp.contentType = "application/json";
    resp.body = load_activities_json_scoped(st, session);
    return resp;
  }

  // List commands for a machine: GET /api/commands?machine=X (or all)
  if (req.method == "GET" && req.path.rfind("/api/commands", 0) == 0 && req.path.find("pending") == std::string::npos) {
    std::string machine;
    std::string planName;
    machine = query_param(req.rawTarget, "machine");
    planName = query_param(req.rawTarget, "plan");
    resp.contentType = "application/json";
    resp.body = commands_json_scoped(st, session, machine, planName);
    return resp;
  }

  // Create command: POST /api/commands (admin only)
  if (req.method == "POST" && req.path == "/api/commands") {
    if (!role_can_operate_agents(session.role)) return json_error(403, "Forbidden", "Operator access required.");
    std::string requestId;
    {
      auto hit = req.headers.find("x-request-id");
      requestId = (hit != req.headers.end()) ? trim_copy(hit->second) : "";
      if (requestId.empty()) requestId = gen_request_id();
    }
    std::string machine = trim_copy(jget_str(req.body, "machine"));
    std::string planName = trim_copy(jget_str(req.body, "plan_name"));
    if (planName.empty()) planName = "default";
    std::string command = jget_str(req.body, "command");
    std::string args    = trim_copy(jget_str(req.body, "args"));
    std::string scheduleUtc = trim_copy(jget_str(req.body, "schedule_utc"));
    if (!valid_name_field(machine, 128) || !valid_name_field(command, 32)) return json_error(400, "Bad Request", "machine and command required.");
    if (!valid_name_field(planName, 64, true)) return json_error(400, "Bad Request", "Invalid plan_name.");
    if (!user_can_access_machine(st, session, machine)) return json_error(403, "Forbidden", "Machine is outside your scope.");
    if (!valid_text_field(args, 2048, true)) return json_error(400, "Bad Request", "args too long.");
    if (!valid_text_field(scheduleUtc, 64, true)) return json_error(400, "Bad Request", "schedule_utc too long.");
    if (!scheduleUtc.empty() && !normalize_iso_utc_seconds(scheduleUtc, scheduleUtc)) {
      return json_error(400, "Bad Request", "schedule_utc must be an ISO UTC timestamp (example: 2026-02-20T19:30:00Z).");
    }
    if (args.find_first_of("&|<>`^%$();\n\r\t") != std::string::npos) return json_error(400, "Bad Request", "args contain unsupported shell metacharacters.");
    // Validate command is a known BSAFE operation
    static const char* allowed[] = {
      "backup","restore","verify","gc","repack","status","diag",
      "put-details","get-details","store-bitlocker",
      "plan-add","plan-update","plan-delete","plan-list","plan-run",
      "license-status","license-refresh","license-clear-cache","license-activate","license-upload-emergency","license-load-emergency",
      nullptr
    };
    bool valid = false;
    for (int i = 0; allowed[i]; i++) if (command == allowed[i]) { valid = true; break; }
    if (!valid) return json_error(400, "Bad Request", "Unknown command. Allowed: backup, restore, verify, gc, repack, status, diag, put-details, get-details, store-bitlocker, plan-add, plan-update, plan-delete, plan-list, plan-run, license-status, license-refresh, license-clear-cache, license-activate.");
    if (command == "license-activate" && args.find("--license-key") == std::string::npos) {
      return json_error(400, "Bad Request", "license-activate requires --license-key in args.");
    }
    if ((command == "license-activate" || command == "license-refresh") &&
        args.find("--license-server") == std::string::npos) {
      args = "--license-server \"https://www.bsafesoft.com\" " + args;
    }
    RemoteCommand c = CommandService::Queue(st, machine, planName, command, args, scheduleUtc, session.username, requestId);
    runtime_log(st.dataDir, "Command queued: " + command + " for " + machine +
                           " plan=" + planName + " by " + session.username);
    AuditService::Record(st, "command.queue", session.username, machine + "/" + planName, "ok", requestId, command + " " + args);
    return json_ok("{\"id\":\"" + c.id + "\",\"requestId\":\"" + json_escape(requestId) + "\"}\n");
  }

  // Delete command: DELETE /api/commands/<id>
  if (req.method == "DELETE" && req.path.rfind("/api/commands/", 0) == 0 &&
      req.path.find("/ack") == std::string::npos && req.path.find("/result") == std::string::npos) {
    if (!role_can_operate_agents(session.role)) return json_error(403, "Forbidden", "Operator access required.");
    std::string requestId;
    {
      auto hit = req.headers.find("x-request-id");
      requestId = (hit != req.headers.end()) ? trim_copy(hit->second) : "";
      if (requestId.empty()) requestId = gen_request_id();
    }
    std::string cmdId = req.path.substr(14); // after "/api/commands/"
    std::lock_guard<std::mutex> lock(st.cmdMtx);
    auto it = std::find_if(st.commands.begin(), st.commands.end(), [&](const RemoteCommand& c){ return c.id == cmdId; });
    if (it == st.commands.end()) return json_error(404, "Not Found", "Command not found.");
    if (!user_can_access_machine(st, session, it->machine)) return json_error(403, "Forbidden", "Machine is outside your scope.");
    std::string target = it->machine + "/" + it->planName + " " + it->command;
    st.commands.erase(it);
    save_commands_to_disk(st);
    AuditService::Record(st, "command.delete", session.username, target, "ok", requestId, "cmdId=" + cmdId);
    return json_ok("{\"status\":\"ok\",\"requestId\":\"" + json_escape(requestId) + "\"}\n");
  }

  // Command quick actions.
  if (req.method == "POST" && req.path.rfind("/api/commands/", 0) == 0 &&
      (req.path.find("/run-now") != std::string::npos ||
       req.path.find("/skip-once") != std::string::npos ||
       req.path.find("/reschedule") != std::string::npos)) {
    if (!role_can_operate_agents(session.role)) return json_error(403, "Forbidden", "Operator access required.");
    const bool doRunNow = req.path.find("/run-now") != std::string::npos;
    const bool doSkipOnce = req.path.find("/skip-once") != std::string::npos;
    const bool doReschedule = req.path.find("/reschedule") != std::string::npos;
    size_t s = 14;
    size_t e = std::string::npos;
    if (doRunNow) e = req.path.find("/run-now");
    else if (doSkipOnce) e = req.path.find("/skip-once");
    else e = req.path.find("/reschedule");
    if (e == std::string::npos || e <= s) return json_error(400, "Bad Request", "Invalid command action path.");
    std::string cmdId = req.path.substr(s, e - s);
    std::string reschedUtc;
    if (doReschedule) {
      reschedUtc = trim_copy(jget_str(req.body, "schedule_utc"));
      if (!valid_text_field(reschedUtc, 64, true)) return json_error(400, "Bad Request", "schedule_utc too long.");
      if (!normalize_iso_utc_seconds(reschedUtc, reschedUtc)) {
        return json_error(400, "Bad Request", "schedule_utc must be an ISO UTC timestamp (example: 2026-02-20T19:30:00Z).");
      }
    }
    std::lock_guard<std::mutex> lock(st.cmdMtx);
    auto it = std::find_if(st.commands.begin(), st.commands.end(), [&](const RemoteCommand& c){ return c.id == cmdId; });
    if (it == st.commands.end()) return json_error(404, "Not Found", "Command not found.");
    if (!user_can_access_machine(st, session, it->machine)) return json_error(403, "Forbidden", "Machine is outside your scope.");
    if (it->status != "pending") return json_error(409, "Conflict", "Only pending commands can be changed.");
    if (doRunNow) {
      it->scheduleUtc.clear();
    } else if (doSkipOnce) {
      if (it->scheduleUtc.empty()) return json_error(400, "Bad Request", "Command is not scheduled.");
      std::string shifted;
      if (!add_hours_to_iso_utc(it->scheduleUtc, 24, shifted)) return json_error(400, "Bad Request", "Invalid existing schedule.");
      it->scheduleUtc = shifted;
    } else {
      it->scheduleUtc = reschedUtc;
    }
    save_commands_to_disk(st);
    return json_ok("{\"status\":\"ok\"}\n");
  }

  // -----------------------------------------------------------------------
  // Admin-only: user management
  // -----------------------------------------------------------------------

  if (req.path.rfind("/auth/users", 0) == 0 && !role_can_manage_users(session.role)) {
    return json_error(403, "Forbidden", "Admin access required.");
  }

  // List users
  if (req.method == "GET" && req.path == "/auth/users") {
    fs::path dbPath = users_db_path(st.dataDir);
    auto users = load_users(dbPath);
    std::ostringstream o;
    o << "[";
    for (size_t i = 0; i < users.size(); ++i) {
      if (i > 0) o << ",";
      o << "{\"username\":\"" << users[i].username
        << "\",\"role\":\"" << users[i].role
        << "\",\"scopeMachines\":\"" << json_escape(users[i].scopeMachines)
        << "\",\"scopeGroups\":\"" << json_escape(users[i].scopeGroups)
        << "\",\"created\":\"" << users[i].created
        << "\",\"lastLogin\":\"" << users[i].lastLogin
        << "\",\"mustChangePassword\":" << (users[i].mustChangePassword ? "true" : "false") << "}";
    }
    o << "]";
    return json_ok(o.str());
  }

  // Add user
  if (req.method == "POST" && req.path == "/auth/users") {
    std::string user = jget_str(req.body, "username");
    std::string pass = jget_str(req.body, "password");
    std::string role = normalize_role(jget_str(req.body, "role"));
    std::string scopeMachines = trim_copy(jget_str(req.body, "scopeMachines"));
    std::string scopeGroups = trim_copy(jget_str(req.body, "scopeGroups"));
    if (user.empty() || pass.empty()) return json_error(400, "Bad Request", "Username and password required.");
    if (pass.size() < 8) return json_error(400, "Bad Request", "Password must be at least 8 characters.");
    for (char c : user) {
      if (!isalnum((unsigned char)c) && c != '_' && c != '-' && c != '.')
        return json_error(400, "Bad Request", "Username may only contain letters, digits, underscore, dash, dot.");
    }

    std::lock_guard<std::mutex> ulock(g_userDbMtx);
    fs::path dbPath = users_db_path(st.dataDir);
    auto users = load_users(dbPath);
    for (const auto& u : users) {
      if (u.username == user) return json_error(409, "Conflict", "User already exists.");
    }
    UserRecord u;
    u.username = user;
    std::string salt;
    u.passwordHash = hash_password(pass, salt);
    u.salt = salt;
    u.role = role;
    u.scopeMachines = scopeMachines;
    u.scopeGroups = scopeGroups;
    u.mustChangePassword = false;
    u.created = iso_utc_now();
    users.push_back(u);
    save_users(dbPath, users);
    return json_ok();
  }

  // Delete user: /auth/users/<username>
  if (req.method == "DELETE" && req.path.rfind("/auth/users/", 0) == 0) {
    std::string requestId;
    {
      auto hit = req.headers.find("x-request-id");
      requestId = (hit != req.headers.end()) ? trim_copy(hit->second) : "";
      if (requestId.empty()) requestId = gen_request_id();
    }
    std::string rawPath = req.rawTarget;
    { size_t qp = rawPath.find('?'); if (qp != std::string::npos) rawPath.resize(qp); }
    size_t usrPos = rawPath.find("/auth/users/");
    std::string target = (usrPos != std::string::npos) ? rawPath.substr(usrPos + 12) : req.path.substr(12);
    if (target.empty()) return json_error(400, "Bad Request", "Username required.");
    if (target == session.username) return json_error(400, "Bad Request", "Cannot delete yourself.");

    std::lock_guard<std::mutex> ulock(g_userDbMtx);
    fs::path dbPath = users_db_path(st.dataDir);
    auto users = load_users(dbPath);
    auto it = std::find_if(users.begin(), users.end(), [&](const UserRecord& u){ return u.username == target; });
    if (it == users.end()) return json_error(404, "Not Found", "User not found.");
    users.erase(it);
    save_users(dbPath, users);
    st.sessions.revokeUserSessions(target);
    audit_event(st.dataDir, "user.delete", session.username, target, "ok", requestId, "");
    return json_ok("{\"status\":\"ok\",\"requestId\":\"" + json_escape(requestId) + "\"}\n");
  }

  // Reset password: /auth/users/<username>/reset-password
  if (req.method == "POST" && req.path.find("/reset-password") != std::string::npos &&
      req.path.rfind("/auth/users/", 0) == 0) {
    std::string requestId;
    {
      auto hit = req.headers.find("x-request-id");
      requestId = (hit != req.headers.end()) ? trim_copy(hit->second) : "";
      if (requestId.empty()) requestId = gen_request_id();
    }
    std::string rpRaw = req.rawTarget;
    { size_t qp = rpRaw.find('?'); if (qp != std::string::npos) rpRaw.resize(qp); }
    size_t rpUsrPos = rpRaw.find("/auth/users/");
    size_t rpNameEnd = rpRaw.find("/reset-password");
    std::string target = (rpUsrPos != std::string::npos && rpNameEnd != std::string::npos)
      ? rpRaw.substr(rpUsrPos + 12, rpNameEnd - (rpUsrPos + 12))
      : req.path.substr(12, req.path.find("/reset-password") - 12);
    std::string newPw = jget_str(req.body, "newPassword");
    if (target.empty() || newPw.empty()) return json_error(400, "Bad Request", "Username and new password required.");
    if (newPw.size() < 8) return json_error(400, "Bad Request", "Password must be at least 8 characters.");

    std::lock_guard<std::mutex> ulock(g_userDbMtx);
    fs::path dbPath = users_db_path(st.dataDir);
    auto users = load_users(dbPath);
    bool found = false;
    for (auto& u : users) {
      if (u.username == target) {
        std::string salt;
        u.passwordHash = hash_password(newPw, salt);
        u.salt = salt;
        u.mustChangePassword = true;
        found = true;
        break;
      }
    }
    if (!found) return json_error(404, "Not Found", "User not found.");
    save_users(dbPath, users);
    st.sessions.revokeUserSessions(target);
    audit_event(st.dataDir, "user.reset_password", session.username, target, "ok", requestId, "");
    return json_ok("{\"status\":\"ok\",\"requestId\":\"" + json_escape(requestId) + "\"}\n");
  }

  resp.status = 404;
  resp.statusText = "Not Found";
  resp.contentType = "text/plain";
  resp.body = "Not found.\n";
  return resp;
}

// ---------------------------------------------------------------------------
// API key generation
// ---------------------------------------------------------------------------

static std::string generate_api_key() {
  return random_hex(32);
}

// ---------------------------------------------------------------------------
// Help
// ---------------------------------------------------------------------------

static void print_help() {
  std::cout <<
    "BSAFE Manager v" << kVersion << "\n"
    "\n"
    "Usage:\n"
    "  BSAFE_Manager.exe [options]\n"
    "\n"
    "OPTIONS:\n"
    "  --port N              Listen port (default: 8443)\n"
    "  --bind ADDR           Bind address (default: 0.0.0.0)\n"
    "  --api-key KEY         API key for agent authentication (auto-generated if omitted)\n"
    "  --data-dir PATH       Directory for report storage (default: .\\bsafe-server-data)\n"
    "\n"
    "TLS/HTTPS (default: auto-generates a self-signed certificate):\n"
    "  --cert FILE           Certificate file: .pfx/.p12 (PKCS#12) or .pem/.crt (PEM)\n"
    "  --cert-key FILE       Private key file (PEM) - required when --cert is a PEM cert\n"
    "  --cert-password PASS  Password for PFX/P12 file (default: empty)\n"
    "  --no-tls              Disable TLS, use plain HTTP (not recommended)\n"
    "\n"
    "  --help                Show this help\n"
    "\n"
    "CERTIFICATE FORMATS:\n"
    "  PFX/P12 (Windows native):  --cert server.pfx --cert-password mypass\n"
    "  PEM (cert + key):          --cert server.crt --cert-key server.key\n"
    "  Self-signed (default):     auto-generated, saved to <data-dir>\\server.pfx\n"
    "\n"
    "For self-signed certs, configure agents with: set-server ... --dont-verify-cert\n"
    "\n"
    "Agent configuration (machine-level, no repo required):\n"
    "  bsafe set-server --server-url https://<host>:<port> --api-key <key>\n"
    "Optional repo-scoped config:\n"
    "  bsafe set-server --repo <path> --server-url https://<host>:<port> --api-key <key>\n"
    "\n"
    "Dashboard:\n"
    "  Open https://localhost:<port>/ in a web browser.\n"
    "  Default login: admin / bsafe\n"
    "\n"
    "Password reset:\n"
    "  If you lose the admin password, create an empty file named\n"
    "  RESET_ADMIN_PASSWORD in the data directory. The server detects it\n"
    "  within 5 seconds, resets the admin password to 'bsafe', and deletes\n"
    "  the file. The admin will be prompted to change the password on login.\n";
}

// ---------------------------------------------------------------------------
// Entry point
// ---------------------------------------------------------------------------

int main(int argc, char** argv) {
  uint16_t port = 8443;
  std::string bindAddr = "0.0.0.0";
  std::string apiKey;
  std::string dataDir;
  std::string certFile;
  std::string certKeyFile;
  std::string certPassword;
  bool noTls = false;

  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    auto need = [&](const char* name) -> std::string {
      if (i + 1 >= argc) {
        std::cerr << "ERROR: " << name << " requires a value.\n";
        exit(2);
      }
      return argv[++i];
    };

    if (arg == "--port") {
      port = (uint16_t)std::stoul(need("--port"));
    } else if (arg == "--bind") {
      bindAddr = need("--bind");
    } else if (arg == "--api-key") {
      apiKey = need("--api-key");
    } else if (arg == "--data-dir") {
      dataDir = need("--data-dir");
    } else if (arg == "--cert") {
      certFile = need("--cert");
    } else if (arg == "--cert-key") {
      certKeyFile = need("--cert-key");
    } else if (arg == "--cert-password") {
      certPassword = need("--cert-password");
    } else if (arg == "--no-tls") {
      noTls = true;
    } else if (arg == "--help" || arg == "-h" || arg == "/?") {
      print_help();
      return 0;
    } else {
      std::cerr << "Unknown argument: " << arg << "\n";
      print_help();
      return 1;
    }
  }

  ServerState st;
  st.dataDir = dataDir.empty() ? fs::current_path() / "bsafe-server-data" : fs::path(dataDir);
  st.apiKey = apiKey;

  // Auto-generate or load API key
  if (st.apiKey.empty()) {
    fs::path keyFile = st.dataDir / "api_key.txt";
    std::error_code ec;
    fs::create_directories(st.dataDir, ec);
    std::ifstream kf(keyFile);
    if (kf) {
      std::getline(kf, st.apiKey);
      kf.close();
    }
    if (st.apiKey.empty()) {
      st.apiKey = generate_api_key();
      std::ofstream of(keyFile, std::ios::trunc);
      if (of) of << st.apiKey << "\n";
    }
  }

  // Ensure default admin user exists
  {
    std::error_code ec;
    fs::create_directories(st.dataDir, ec);
  }
  ensure_default_admin(st.dataDir);
  check_admin_reset_file(st.dataDir);
  load_commands_from_disk(st);
  load_activities_state(st);
  load_groups_state(st);

  // Load TLS certificate
  bool useTls = !noTls;
  st.tlsEnabled = useTls;
  TlsServer tlsServer;
  PCCERT_CONTEXT cert = nullptr;

  if (useTls) {
    std::cout << "TLS mode: ";
    if (!certFile.empty()) {
      fs::path cp(certFile);
      std::wstring ext = cp.extension().wstring();
      for (auto& c : ext) c = towlower(c);
      if (ext == L".pfx" || ext == L".p12") {
        std::cout << "loading PFX/P12 certificate...\n";
        cert = load_pfx_cert(cp, widen(certPassword));
      } else {
        // PEM cert (+ key file)
        if (certKeyFile.empty()) {
          std::cerr << "ERROR: PEM certificate requires --cert-key <keyfile>.\n";
          return 2;
        }
        std::cout << "loading PEM certificate...\n";
        cert = load_pem_cert(cp, fs::path(certKeyFile));
      }
    } else {
      std::cout << "self-signed\n";
      cert = load_or_generate_self_signed(st.dataDir);
    }

    if (!cert) {
      std::cerr << "ERROR: Failed to load or generate TLS certificate.\n";
      return 2;
    }

    if (!tlsServer.Init(cert)) {
      std::cerr << "ERROR: Failed to initialize SChannel TLS.\n";
      return 2;
    }
  }

  // Winsock init
  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
    std::cerr << "WSAStartup failed.\n";
    return 2;
  }

  SOCKET listenSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (listenSock == INVALID_SOCKET) {
    std::cerr << "socket() failed: " << WSAGetLastError() << "\n";
    WSACleanup();
    return 2;
  }

  int yes = 1;
  setsockopt(listenSock, SOL_SOCKET, SO_REUSEADDR, (const char*)&yes, sizeof(yes));

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  inet_pton(AF_INET, bindAddr.c_str(), &addr.sin_addr);

  if (bind(listenSock, (sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR) {
    std::cerr << "bind() failed on " << bindAddr << ":" << port << " - " << WSAGetLastError() << "\n";
    closesocket(listenSock);
    WSACleanup();
    return 2;
  }

  if (listen(listenSock, SOMAXCONN) == SOCKET_ERROR) {
    std::cerr << "listen() failed: " << WSAGetLastError() << "\n";
    closesocket(listenSock);
    WSACleanup();
    return 2;
  }

  std::string proto = useTls ? "https" : "http";
  std::cout << "\nBSAFE Management Server v" << kVersion << "\n";
  std::cout << "Listening on " << proto << "://" << bindAddr << ":" << port << "/\n";
  std::cout << "TLS: " << (useTls ? "ENABLED" : "disabled") << "\n";
  std::string maskedKey = st.apiKey.size() > 8 ? (st.apiKey.substr(0, 4) + "..." + st.apiKey.substr(st.apiKey.size() - 4)) : st.apiKey;
  std::cout << "API key: " << maskedKey << "\n";
  std::cout << "Data dir: " << narrow(st.dataDir.wstring()) << "\n";
  std::cout << "\nAgent config:\n";
  std::cout << "  bsafe set-server --server-url " << proto << "://<this-host>:" << port << " --api-key " << st.apiKey << "\n";
  std::cout << "  (optional repo-scoped override) bsafe set-server --repo <path> --server-url " << proto << "://<this-host>:" << port << " --api-key " << st.apiKey << "\n";
  std::cout << "\nDashboard:\n";
  std::cout << "  " << proto << "://localhost:" << port << "/\n";
  std::cout << "  Default login: admin / bsafe\n";
  std::cout << "\nPassword reset:\n";
  std::cout << "  To reset admin password, create an empty file:\n";
  std::cout << "  " << narrow((st.dataDir / "RESET_ADMIN_PASSWORD").wstring()) << "\n";
  std::cout << "  The server will detect it within 5 seconds, reset the password, and delete the file.\n";
  std::cout << "\nPress Ctrl+C to stop.\n" << std::flush;
  runtime_log(st.dataDir, "Server started on " + proto + "://" + bindAddr + ":" + std::to_string(port));

  SetConsoleCtrlHandler(console_handler, TRUE);

  // Background thread: periodic admin reset file check + session cleanup + command expiry
  std::thread bgThread([&st]() {
    int tick = 0;
    while (!g_cancel.load()) {
      Sleep(5000);
      ++tick;
      check_admin_reset_file(st.dataDir);
      if (tick % 12 == 0) st.sessions.clearExpired(); // every 60s
      if (tick % 720 == 0) { // every hour: expire stale pending commands (>24h old), prune old finished commands (>7d)
        std::string cutoff, pruneCutoff;
        if (add_hours_to_iso_utc(iso_utc_now(), -24, cutoff)) {
          std::lock_guard<std::mutex> lock(st.cmdMtx);
          for (auto& c : st.commands) {
            if (c.status == "pending" && !c.createdUtc.empty() && c.createdUtc < cutoff) {
              c.status = "expired";
              c.resultMsg = "Command expired (pending > 24h without agent pickup)";
              c.finishedUtc = iso_utc_now();
            }
          }
          if (add_hours_to_iso_utc(iso_utc_now(), -168, pruneCutoff)) {
            st.commands.erase(
              std::remove_if(st.commands.begin(), st.commands.end(),
                [&](const RemoteCommand& rc) {
                  return (rc.status == "expired" || rc.status == "completed" || rc.status == "failed")
                    && !rc.finishedUtc.empty() && rc.finishedUtc < pruneCutoff;
                }),
              st.commands.end());
            save_commands_to_disk(st);
          }
        }
        st.pruneLoginAttempts();
      }
    }
  });

  while (!g_cancel.load()) {
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(listenSock, &fds);
    timeval tv;
    tv.tv_sec = 1;
    tv.tv_usec = 0;
    int sel = select(0, &fds, nullptr, nullptr, &tv);
    if (sel <= 0) continue;

    SOCKET client = accept(listenSock, nullptr, nullptr);
    if (client == INVALID_SOCKET) continue;

    std::thread([client, &st, useTls, &tlsServer]() {
      g_activeClientHandlers.fetch_add(1);
      auto done = [&]() {
        shutdown(client, SD_BOTH);
        closesocket(client);
        g_activeClientHandlers.fetch_sub(1);
      };
      TlsConn tlsConn;
      try {
        Connection conn;
        conn.sock = client;

        if (useTls) {
          tlsConn.sock = client;
          if (!tlsConn.Handshake(tlsServer)) {
            tlsConn.Close();
            done();
            return;
          }
          conn.tls = &tlsConn;
        }

        HttpRequest req = parse_request(conn);
        if (!req.method.empty()) {
          if (handle_websocket(st, conn, req)) {
            // WebSocket session completed; connection stays open until handler returns
          } else {
            HttpResponse resp = handle_request(st, req);
            send_response(conn, resp);
          }
        }

        if (useTls) tlsConn.Close();
        done();
      } catch (...) {
        if (useTls) try { tlsConn.Close(); } catch (...) {}
        done();
      }
    }).detach();
  }

  std::cout << "\nShutting down...\n";
  if (bgThread.joinable()) bgThread.join();
  DWORD waitMs = 0;
  while (g_activeClientHandlers.load() > 0 && waitMs < 10000) {
    Sleep(100);
    waitMs += 100;
  }
  closesocket(listenSock);
  if (useTls) tlsServer.Cleanup();
  if (cert) CertFreeCertificateContext(cert);
  WSACleanup();
  return 0;
}
