// Copyright (C) BSAFE Software
//
// registry_secret: a tiny abstraction for "store a string in HKLM
// the registry in a way that is not plaintext on disk." Today the
// agent historically stored ManagerApiKey, AgentToken, PairingSecret,
// ReportSmtpPassword, ReportSmtpOAuthClientSecret, LicenseKey, and
// EntitlementToken as REG_SZ plaintext under HKLM. AgentToken,
// PairingSecret, ReportSmtpPassword, and ReportSmtpOAuthClientSecret
// now use this module's DPAPI wrappers. The audit grievance
// from BENDOC task 7 ("Single secrets/crypto module with vetted
// primitives") and the explicit follow-up item in CODEBASE_AUDIT.md
// ("plaintext secrets in the registry") both apply.
//
// Threat model (what this does and does NOT address):
//
//   * In scope: an attacker who reads `HKLM\SOFTWARE\bsafe\Config`
//     offline (e.g. via a stolen system32\config\SOFTWARE hive copy,
//     a backup of the registry, or a misconfigured ACL that exposes
//     the keys to a non-admin SID) cannot recover the secrets. DPAPI
//     with CRYPTPROTECT_LOCAL_MACHINE ties the wrapping key to the
//     machine's DPAPI master key (which itself is sealed to the
//     machine credentials / TPM-bound on supported hardware).
//
//   * Out of scope: an attacker with code execution as LocalSystem
//     (or any admin user) on the live machine. DPAPI is by design a
//     "protect at rest" primitive, not a privilege boundary on the
//     running host. Defending against on-host attackers is the job
//     of process isolation, AppLocker, and the IPC trust model
//     (CRYPTPROTECT_LOCAL_MACHINE was chosen deliberately so the CLI
//     can still read what the service wrote without a privilege
//     escalation; the protection is uniform within the machine).
//
//   * Out of scope: physical theft of an unlocked machine. Bitlocker
//     and the OS sign-in screen own that surface.
//
// Why classic DPAPI and not NCryptProtectSecret / "DPAPI-NG":
//
//   * The repo already uses CryptProtectData + CRYPTPROTECT_LOCAL_MACHINE
//     in two places (service MachineIdProtected, settings Credentials\Blob)
//     and the operational behaviour is well understood. Reusing the same
//     pattern keeps key-management invariants consistent.
//   * NCryptProtectSecret adds protector descriptors (SID, certificate,
//     LOCAL=user/LOCAL=machine), which we do not need and which require
//     more careful failure-mode handling. Future migration is possible
//     behind this same interface if a real requirement appears.
//
// Storage layout:
//
//   * Legacy plaintext value:  HKLM\<path>\<Name>           REG_SZ
//   * Protected value:         HKLM\<path>\<Name>Enc        REG_BINARY
//
//   The Enc suffix is a deliberate, well-known marker. Co-existence is
//   required during the upgrade window:
//
//     - write_protected_string ALWAYS deletes the legacy plaintext
//       value as part of the same call so a single migrating client
//       cannot leave half-state behind.
//     - read_protected_string prefers <Name>Enc; if absent it falls
//       back to <Name>, decrypts (== identity for the legacy path),
//       opportunistically writes <Name>Enc, deletes <Name>, and
//       returns the value. This is the "transparent upgrade on next
//       read" path; it is idempotent and crash-safe (worst case the
//       legacy value is left in place and the upgrade happens on the
//       next read).
//
// Downgrade hazard: a deployment that rolls back to a service version
// predating this module will NOT see the <Name>Enc value (legacy
// readers only know REG_SZ <Name>) and will behave as if the secret
// is unset. The migration story is therefore strictly forward; this
// is acceptable because the legacy plaintext path will be removed in
// a subsequent release once the floor version is bumped. CODEBASE_AUDIT.md
// records this trade-off so an operator does not get surprised.
//
// API surface intentionally small: one read, one write, one delete.
// Callers MUST treat the returned plaintext as a secret (do not log
// it, do not concatenate it into JSON-with-tracing fields, do not
// store it on disk anywhere outside the wrappers below).

#pragma once

#include <windows.h>

#include <string>

namespace bsafe::service::secret {

// Read the secret string at root\path\<name>. Returns the plaintext
// value if either the protected variant (<name>Enc) or the legacy
// plaintext variant (<name>) is present. Returns `fallback` if both
// are absent or if the protected variant fails to decrypt.
//
// As a side effect, if the legacy plaintext variant is present and
// the protected variant is absent OR decrypts to a value that
// disagrees with the legacy one, the legacy value is encrypted and
// written to <name>Enc and the legacy <name> is deleted. This is
// the in-place upgrade described in the header doc.
//
// All conversions are UTF-8 in / out; the underlying registry value
// is stored as UTF-16 plaintext (legacy) or raw DPAPI bytes wrapping
// the UTF-8 byte string (protected). The asymmetry is intentional:
// REG_SZ has always been UTF-16 in this repo, and the DPAPI blob is
// already opaque so storing the UTF-8 byte string inside it costs
// nothing and avoids spurious conversion errors.
std::string ReadProtectedString(HKEY root,
                                const wchar_t* path,
                                const wchar_t* name,
                                const std::string& fallback = "");

// Atomically (open key, write protected value, delete legacy value)
// persist `value` as the protected variant. The legacy plaintext
// REG_SZ <name> is removed as part of the same call. Returns true
// on success, false on any registry or DPAPI error.
//
// If `value` is empty the call BEHAVES THE SAME AS DeleteProtectedString
// (both <name> and <name>Enc removed). This matches the existing
// SetString semantics where empty was treated as "write empty value"
// but here empty almost always means "the caller is clearing the
// secret" and we cannot tell the difference; defaulting to delete is
// the secure-by-default choice.
bool WriteProtectedString(HKEY root,
                          const wchar_t* path,
                          const wchar_t* name,
                          const std::string& value);

// Delete BOTH the protected (<name>Enc) and the legacy (<name>)
// registry values. Returns true if the key existed and both values
// were either absent or successfully removed; false on hard
// registry errors. A missing key or already-absent values are
// considered success.
bool DeleteProtectedString(HKEY root,
                           const wchar_t* path,
                           const wchar_t* name);

// Low-level primitives. Exposed for unit testing and for the rare
// caller that needs to wrap a non-registry-resident secret (e.g.
// when migrating a file-backed legacy store). Do not use these in
// new call sites; prefer ReadProtectedString / WriteProtectedString
// so the registry layout invariants are owned in one place.
//
// Protect: wraps `plaintext` with CryptProtectData and
// CRYPTPROTECT_LOCAL_MACHINE; writes the raw ciphertext bytes into
// `out`. Returns false on DPAPI error.
bool ProtectSecret(const std::string& plaintext, std::string& out_ciphertext);

// Unprotect: inverse of ProtectSecret. Returns false on DPAPI error
// (including the "ciphertext was produced on a different machine"
// case, which CryptUnprotectData reports as ERROR_INVALID_DATA).
bool UnprotectSecret(const std::string& ciphertext, std::string& out_plaintext);

}  // namespace bsafe::service::secret
