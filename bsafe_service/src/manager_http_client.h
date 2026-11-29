// Copyright (C) BSAFE Software
//
// ManagerHttpClient: thin facade over WinHTTP for Manager-bound POST/GET
// JSON exchanges and large file downloads.
//
// Why a class, not just free functions?
//   * The "skip cert verify" policy was previously read from a global
//     (HKLM\SOFTWARE\bsafe\Config\ManagerSkipCertVerify) inside every
//     post_json / get_json call. Now it's a Config field set at
//     construction so the cert decision is visible at the call site and a
//     unit test can construct a client with `skip_cert_verify = true`
//     without touching the registry.
//   * The response body cap (was hard-coded inline) is now a Config field
//     so callers that legitimately download larger payloads (e.g. agent
//     log replay) can raise it explicitly instead of editing a magic
//     constant in the middle of the function.
//   * The "build session -> connect -> open request -> send -> recv ->
//     read body" sequence was open-coded three times (post_json, get_json,
//     download_to_file_winhttp); pulling them behind one class collapses
//     the duplication.
//
// Error reporting. Failures return a populated `err` string. For HTTP
// non-2xx responses the err is built by FormatHttpError() so the UI gets a
// short "HTTP 401: agent token rejected, please re-pair" rather than a
// bare "HTTP 401".

#pragma once

#include <windows.h>
#include <winhttp.h>

#include <cstddef>
#include <filesystem>
#include <string>

namespace bsafe::service {

struct HttpResponse {
  unsigned int status = 0;
  std::string body;
  std::string err;  // empty on full success (2xx + complete body)
};

class ManagerHttpClient {
 public:
  struct Config {
    // Operator-set "do not verify TLS certificate" flag. Set this from
    // bsafe::service::manager::ShouldSkipCertVerify() at the composition
    // root; the HTTP client itself never reaches into the registry.
    bool skip_cert_verify = false;

    // Maximum response body bytes the client will read into memory. JSON
    // exchanges with the Manager are always tiny so 4 MiB is generous;
    // raise per-instance for endpoints that legitimately return larger
    // payloads. Body in excess of this is silently dropped (status code
    // is still returned).
    std::size_t max_response_bytes = 4 * 1024 * 1024;

    // User-Agent header sent with every request.
    std::wstring user_agent = L"BSAFEAgent/1.0";
  };

  explicit ManagerHttpClient(Config cfg = {}) : cfg_(std::move(cfg)) {}

  // POST `body` with Content-Type: application/json to `url`. `extra_headers`
  // is appended verbatim (each line terminated by \r\n; the wrapper
  // tolerates missing trailing \r\n).
  HttpResponse PostJson(const std::string& url,
                        const std::string& body,
                        const std::string& extra_headers = {}) const;

  // GET `url`. `extra_headers` as for PostJson.
  HttpResponse GetJson(const std::string& url,
                       const std::string& extra_headers = {}) const;

  // Stream `url` to `out_file`. Implements the .part + atomic rename
  // pattern: a transport error or truncated body never leaves a half-
  // written payload at the caller-visible path.
  //
  // Returns true on success; on failure populates `err` and removes any
  // .part file. `*err` may also carry the HTTP status reason if the server
  // responded with non-2xx.
  bool DownloadToFile(const std::string& url,
                      const std::filesystem::path& out_file,
                      std::string& err,
                      const std::string& extra_headers = {}) const;

 private:
  Config cfg_;
};

// Standalone error helpers. Exposed because they are also called from
// places that have a body but no client (e.g. licensing fallback inside
// the engine, post-mortem replay tools).

// Extract the most actionable human-readable reason from a JSON error
// body. Tries "detail", then "message", then "error" (Manager and license
// server both use one of these). Returns empty if the body is not JSON or
// has no recognizable reason field.
std::string ExtractJsonErrorReason(const std::string& body);

// "HTTP <status>: <reason>" with reason whitespace-normalized and capped
// at 240 chars so it fits in the UI badge tooltip on a single line.
std::string FormatHttpError(unsigned int status, const std::string& body);

// Apply the WinHTTP "trust any cert" flags to an open request handle.
// Public because download_to_file's optional cert bypass uses the same
// helper. Caller decides when to invoke.
void WinhttpApplyCertBypass(HINTERNET hReq);

}  // namespace bsafe::service
