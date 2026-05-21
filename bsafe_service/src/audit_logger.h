// Copyright (C) BSAFE Software
//
// AuditLogger: a tiny abstraction over the audit log so extracted modules
// do not have to link against BsafeStructuredLog or know the audit file
// path.
//
// Why bother? The new modules (IpcServer, ManagerSession, ...) need to
// report problems ("ipc denied", "ws connect failed", "manager 401") to
// the same place service_main.cpp's `append_audit_log()` writes to today.
// Embedding `BsafeStructuredLog::write_line(updater_dir() / ..., ...)`
// inside every extracted module would:
//   * couple every module to the audit-file path constant,
//   * make it impossible to unit-test the module without a real disk
//     ProgramData layout, and
//   * defeat the eventual move to a centralized JSONL logger with
//     correlation IDs (architectural recommendation #8).
//
// The shape is intentionally tiny: an enum class with the three levels
// the codebase actually uses, plus a std::function<...> alias. service_main
// constructs ONE concrete logger that forwards to append_audit_log() and
// passes it (by value) into each module it builds.

#pragma once

#include <functional>
#include <string>

namespace bsafe::service::log {

enum class LogLevel { Info, Warn, Error };

// Callback signature for the audit sink. Implementations must be
// thread-safe (called from worker threads + the main thread). Move-only
// messages are intentional to discourage accidental copies in hot paths.
using Logger = std::function<void(std::string msg, LogLevel level)>;

// Convenience constants so call sites don't keep typing the namespace.
inline constexpr LogLevel kInfo = LogLevel::Info;
inline constexpr LogLevel kWarn = LogLevel::Warn;
inline constexpr LogLevel kError = LogLevel::Error;

}  // namespace bsafe::service::log
