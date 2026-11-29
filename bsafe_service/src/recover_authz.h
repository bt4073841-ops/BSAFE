// Copyright (C) BSAFE Software
//
// Live-filesystem write gate for self-service recover. Callers must supply an
// impersonation or primary token for the interactive user (or nullptr to use
// the current process token — tests only). The service never grants recover
// on read-only live access.

#pragma once

#include <windows.h>

#include <string>

namespace bsafe::service {

enum class RecoverAccessDeniedReason {
  kNone = 0,
  kEmptyPath,
  kUncOrRemote,
  kInvalidPath,
  kAccessDenied,
  kTokenFailed,
};

struct RecoverLiveAccessResult {
  bool allowed = false;
  RecoverAccessDeniedReason reason = RecoverAccessDeniedReason::kNone;
  // Wire error code (error.recover.*) when !allowed.
  std::string error_code;
  std::string message;
  // Canonical (or weakly canonical) live path used for the check.
  std::wstring canonical_path;
  // Parent directory that was checked when the leaf was missing.
  std::wstring parent_path;
  bool target_exists = false;
  // true when AccessCheck was FILE_ADD_FILE on the parent.
  bool checked_as_create = false;
};

// True for UNC / remote forms that v1 self-service must reject, including
// \\server\share and \\?\UNC\server\share (device-namespace UNC).
bool IsRejectedRemotePath(const std::wstring& path);

// Canonicalize / sanitize a live path. Rejects empty and remote paths for v1.
// Does not perform AccessCheck.
RecoverLiveAccessResult CanonicalizeLivePath(const std::wstring& live_path);

// AccessCheck under `token` for write-or-create semantics:
//   - existing file/dir: FILE_GENERIC_WRITE (modify)
//   - missing leaf: FILE_ADD_FILE on parent (create)
// If `token` is nullptr, uses OpenProcessToken(GetCurrentProcess()).
// Reads the security descriptor while impersonating `token` so SYSTEM does not
// observe ACLs the caller cannot. AccessCheck uses an impersonation token.
RecoverLiveAccessResult CheckLiveWriteAccess(HANDLE token, const std::wstring& live_path);

const char* RecoverAccessErrorCode(RecoverAccessDeniedReason reason);

}  // namespace bsafe::service
