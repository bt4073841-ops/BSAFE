// Copyright (C) BSAFE Software

#include "recover_authz.h"

#include <filesystem>
#include <string>
#include <vector>

namespace bsafe::service {

namespace fs = std::filesystem;

namespace {

constexpr size_t kMaxLivePathChars = 32000;

wchar_t ToUpperAscii(wchar_t c) {
  if (c >= L'a' && c <= L'z') return static_cast<wchar_t>(c - L'a' + L'A');
  return c;
}

bool StartsWithIgnoreCase(const std::wstring& s, const std::wstring& prefix) {
  if (s.size() < prefix.size()) return false;
  for (size_t i = 0; i < prefix.size(); ++i) {
    if (ToUpperAscii(s[i]) != ToUpperAscii(prefix[i])) return false;
  }
  return true;
}

std::wstring NormalizeSeparators(std::wstring p) {
  for (auto& c : p) {
    if (c == L'/') c = L'\\';
  }
  while (p.size() > 1 && (p.back() == L'\\' || p.back() == L'/')) {
    if (p.size() == 3 && p[1] == L':') break;
    p.pop_back();
  }
  return p;
}

// Strip a leading \\?\ for local drive device paths only (not \\?\UNC\).
std::wstring StripLocalDevicePrefix(std::wstring p) {
  if (StartsWithIgnoreCase(p, L"\\\\?\\") && p.size() >= 7 && p[5] == L':' &&
      (p[6] == L'\\' || p[6] == L'/')) {
    // \\?\C:\...
    p = p.substr(4);
  }
  return p;
}

bool ContainsNulOrBadControls(const std::wstring& p) {
  for (wchar_t c : p) {
    if (c == L'\0' || c < 0x20) return true;
  }
  return false;
}

HANDLE DuplicateAsImpersonation(HANDLE token, std::string& err) {
  if (!token) {
    err = "null token";
    return nullptr;
  }
  TOKEN_TYPE typ = TokenPrimary;
  DWORD len = sizeof(typ);
  if (!GetTokenInformation(token, TokenType, &typ, sizeof(typ), &len)) {
    typ = TokenPrimary;
  }
  HANDLE out = nullptr;
  if (typ == TokenImpersonation) {
    if (!DuplicateHandle(GetCurrentProcess(), token, GetCurrentProcess(), &out, 0, FALSE,
                         DUPLICATE_SAME_ACCESS)) {
      err = "DuplicateHandle failed (" + std::to_string(GetLastError()) + ")";
      return nullptr;
    }
    return out;
  }
  if (!DuplicateToken(token, SecurityImpersonation, &out)) {
    err = "DuplicateToken failed (" + std::to_string(GetLastError()) + ")";
    return nullptr;
  }
  return out;
}

struct ImpersonationGuard {
  bool active = false;
  ~ImpersonationGuard() {
    if (active) RevertToSelf();
  }
};

bool AccessCheckPath(HANDLE impersonation_token,
                     const std::wstring& path,
                     DWORD desired_access,
                     std::string& err) {
  // Read the SD while impersonating so we do not rely on SYSTEM bypassing
  // ACLs the caller cannot see (and we fail closed if the caller cannot).
  ImpersonationGuard guard;
  if (!SetThreadToken(nullptr, impersonation_token)) {
    err = "SetThreadToken failed (" + std::to_string(GetLastError()) + ")";
    return false;
  }
  guard.active = true;

  DWORD needed = 0;
  SetLastError(0);
  GetFileSecurityW(path.c_str(),
                   OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                   nullptr, 0, &needed);
  if (needed == 0) {
    err = "GetFileSecurity size failed (" + std::to_string(GetLastError()) + ")";
    return false;
  }
  std::vector<unsigned char> buf(needed);
  if (!GetFileSecurityW(path.c_str(),
                        OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION |
                            DACL_SECURITY_INFORMATION,
                        buf.data(), needed, &needed)) {
    err = "GetFileSecurity failed (" + std::to_string(GetLastError()) + ")";
    return false;
  }

  RevertToSelf();
  guard.active = false;

  GENERIC_MAPPING mapping = {FILE_GENERIC_READ, FILE_GENERIC_WRITE, FILE_GENERIC_EXECUTE,
                             FILE_ALL_ACCESS};
  DWORD access = desired_access;
  MapGenericMask(&access, &mapping);

  PRIVILEGE_SET privs{};
  DWORD priv_len = sizeof(privs);
  DWORD granted = 0;
  BOOL status = FALSE;
  if (!AccessCheck(buf.data(), impersonation_token, access, &mapping, &privs, &priv_len, &granted,
                   &status)) {
    err = "AccessCheck failed (" + std::to_string(GetLastError()) + ")";
    return false;
  }
  return status == TRUE;
}

RecoverLiveAccessResult Fail(RecoverAccessDeniedReason reason,
                             const std::string& message,
                             RecoverLiveAccessResult base = {}) {
  base.allowed = false;
  base.reason = reason;
  base.error_code = RecoverAccessErrorCode(reason);
  base.message = message;
  return base;
}

}  // namespace

bool IsRejectedRemotePath(const std::wstring& path) {
  std::wstring p = NormalizeSeparators(path);
  if (p.size() < 2 || p[0] != L'\\' || p[1] != L'\\') return false;

  // \\?\UNC\server\share  and  \\.\UNC\server\share
  if (StartsWithIgnoreCase(p, L"\\\\?\\UNC\\") || StartsWithIgnoreCase(p, L"\\\\.\\UNC\\")) {
    return true;
  }
  // Local device namespace: \\?\C:\... or \\.\C:\...
  if ((StartsWithIgnoreCase(p, L"\\\\?\\") || StartsWithIgnoreCase(p, L"\\\\.\\")) &&
      p.size() >= 7 && p[5] == L':' && (p[6] == L'\\' || p[6] == L'/')) {
    return false;
  }
  // \\?\Volume{guid}\... is local volume device path — allow for canonicalize;
  // GetVolumePathNameW still has to resolve it.
  if (StartsWithIgnoreCase(p, L"\\\\?\\VOLUME{") || StartsWithIgnoreCase(p, L"\\\\.\\VOLUME{")) {
    return false;
  }
  // Anything else starting with \\ is UNC / named pipe / atypical remote.
  return true;
}

const char* RecoverAccessErrorCode(RecoverAccessDeniedReason reason) {
  switch (reason) {
    case RecoverAccessDeniedReason::kEmptyPath:
    case RecoverAccessDeniedReason::kUncOrRemote:
    case RecoverAccessDeniedReason::kInvalidPath:
      return "error.recover.path_invalid";
    case RecoverAccessDeniedReason::kAccessDenied:
      return "error.recover.access_denied";
    case RecoverAccessDeniedReason::kTokenFailed:
      return "error.recover.token_failed";
    case RecoverAccessDeniedReason::kNone:
    default:
      return "";
  }
}

RecoverLiveAccessResult CanonicalizeLivePath(const std::wstring& live_path) {
  RecoverLiveAccessResult r;
  if (live_path.size() > kMaxLivePathChars) {
    return Fail(RecoverAccessDeniedReason::kInvalidPath, "path is too long");
  }
  if (ContainsNulOrBadControls(live_path)) {
    return Fail(RecoverAccessDeniedReason::kInvalidPath, "path contains invalid characters");
  }
  std::wstring raw = NormalizeSeparators(live_path);
  if (raw.empty()) {
    return Fail(RecoverAccessDeniedReason::kEmptyPath, "path is empty");
  }
  if (IsRejectedRemotePath(raw)) {
    return Fail(RecoverAccessDeniedReason::kUncOrRemote,
                "remote / UNC paths are not supported for self-service recover (v1)");
  }

  raw = StripLocalDevicePrefix(raw);
  if (IsRejectedRemotePath(raw)) {
    return Fail(RecoverAccessDeniedReason::kUncOrRemote,
                "remote / UNC paths are not supported for self-service recover (v1)");
  }

  std::error_code ec;
  fs::path p(raw);
  const bool exists = fs::exists(p, ec);
  ec.clear();
  fs::path canon = exists ? fs::canonical(p, ec) : fs::weakly_canonical(p, ec);
  if (ec) {
    ec.clear();
    canon = fs::absolute(p, ec);
    if (ec) {
      return Fail(RecoverAccessDeniedReason::kInvalidPath, "cannot resolve path");
    }
  }
  r.canonical_path = NormalizeSeparators(canon.wstring());
  r.canonical_path = StripLocalDevicePrefix(r.canonical_path);
  r.target_exists = fs::exists(r.canonical_path, ec) && !ec;
  if (r.canonical_path.empty()) {
    return Fail(RecoverAccessDeniedReason::kInvalidPath, "resolved path is empty");
  }
  if (IsRejectedRemotePath(r.canonical_path)) {
    return Fail(RecoverAccessDeniedReason::kUncOrRemote,
                "resolved path is remote; not supported for self-service recover (v1)", r);
  }
  // After resolve, must look like a drive path or volume device path.
  const bool driveForm =
      r.canonical_path.size() >= 3 && r.canonical_path[1] == L':' &&
      (r.canonical_path[2] == L'\\' || r.canonical_path[2] == L'/');
  const bool volumeForm = StartsWithIgnoreCase(r.canonical_path, L"\\\\?\\VOLUME{") ||
                          StartsWithIgnoreCase(r.canonical_path, L"\\\\.\\VOLUME{");
  if (!driveForm && !volumeForm) {
    return Fail(RecoverAccessDeniedReason::kInvalidPath, "resolved path is not a local volume path",
                r);
  }
  r.allowed = true;
  r.reason = RecoverAccessDeniedReason::kNone;
  return r;
}

RecoverLiveAccessResult CheckLiveWriteAccess(HANDLE token, const std::wstring& live_path) {
  auto canon = CanonicalizeLivePath(live_path);
  if (!canon.allowed) return canon;

  HANDLE process_token = nullptr;
  HANDLE owned_primary = nullptr;
  if (!token) {
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE, &process_token)) {
      return Fail(RecoverAccessDeniedReason::kTokenFailed,
                  "OpenProcessToken failed (" + std::to_string(GetLastError()) + ")", canon);
    }
    owned_primary = process_token;
    token = process_token;
  }

  std::string tok_err;
  HANDLE imp = DuplicateAsImpersonation(token, tok_err);
  if (owned_primary) CloseHandle(owned_primary);
  if (!imp) {
    return Fail(RecoverAccessDeniedReason::kTokenFailed, tok_err, canon);
  }

  RecoverLiveAccessResult out = canon;
  std::string check_err;

  if (out.target_exists) {
    if (!AccessCheckPath(imp, out.canonical_path, FILE_GENERIC_WRITE, check_err)) {
      CloseHandle(imp);
      return Fail(RecoverAccessDeniedReason::kAccessDenied,
                  check_err.empty() ? "write access denied on target" : check_err, out);
    }
    out.checked_as_create = false;
  } else {
    fs::path leaf(out.canonical_path);
    fs::path parent = leaf.parent_path();
    if (parent.empty()) {
      CloseHandle(imp);
      return Fail(RecoverAccessDeniedReason::kInvalidPath, "missing parent directory", out);
    }
    std::error_code ec;
    if (!fs::exists(parent, ec) || ec || !fs::is_directory(parent, ec)) {
      CloseHandle(imp);
      return Fail(RecoverAccessDeniedReason::kInvalidPath, "parent directory does not exist", out);
    }
    ec.clear();
    fs::path parent_canon = fs::canonical(parent, ec);
    if (!ec) parent = parent_canon;
    out.parent_path = NormalizeSeparators(parent.wstring());
    if (IsRejectedRemotePath(out.parent_path)) {
      CloseHandle(imp);
      return Fail(RecoverAccessDeniedReason::kUncOrRemote, "parent path is remote", out);
    }

    if (!AccessCheckPath(imp, out.parent_path, FILE_ADD_FILE, check_err)) {
      CloseHandle(imp);
      return Fail(RecoverAccessDeniedReason::kAccessDenied,
                  check_err.empty() ? "create access denied on parent" : check_err, out);
    }
    out.checked_as_create = true;
  }

  CloseHandle(imp);
  out.allowed = true;
  out.reason = RecoverAccessDeniedReason::kNone;
  out.error_code.clear();
  out.message = out.checked_as_create ? "create allowed on parent" : "write allowed on target";
  return out;
}

}  // namespace bsafe::service
