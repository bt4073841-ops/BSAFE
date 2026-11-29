// Copyright (C) BSAFE Software
//
// RegistrySettings: thin typed wrappers around RegQueryValueExW /
// RegSetValueExW so the rest of the service does not have to repeat the
// open / query / close dance and the UTF-8 <-> UTF-16 conversion at every
// call site.
//
// Lives behind a free-function API (not a class) because the underlying
// registry hive is process-wide and stateless; instantiating an object
// would buy nothing. Keeping these as named functions in a namespace makes
// future test stubs / fakes straightforward (link a different .cpp that
// implements the same prototypes against an in-memory store).

#pragma once

#include <windows.h>

#include <string>

namespace bsafe::service::registry {

// Returns the string at root\path\name, or `fallback` if absent / wrong
// type. Truncates silently at 1023 wide chars (matches historical limit).
std::string GetString(HKEY root,
                      const wchar_t* path,
                      const wchar_t* name,
                      const std::string& fallback = "");

// Returns the DWORD at root\path\name as int, or `fallback`.
int GetDword(HKEY root,
             const wchar_t* path,
             const wchar_t* name,
             int fallback);

// Returns the registry value as int via string parse, or `fallback`. Used
// for legacy entries that were written as REG_SZ instead of REG_DWORD.
int GetIntFromString(HKEY root,
                     const wchar_t* path,
                     const wchar_t* name,
                     int fallback);

// Atomically creates the key if missing then writes value as REG_SZ.
// Returns true on success.
bool SetString(HKEY root,
               const wchar_t* path,
               const wchar_t* name,
               const std::string& value);

// Deletes value (does nothing if missing). Returns true on success.
bool DeleteValue(HKEY root,
                 const wchar_t* path,
                 const wchar_t* name);

// Parses a registry string as a boolean. Treats "", "0", "false", "no",
// "off" (case-insensitive) as false; everything else as true. The
// `fallback` is used only when the input is empty so callers can encode
// "missing value means X."
bool ParseBool(const std::string& v, bool fallback);

}  // namespace bsafe::service::registry
