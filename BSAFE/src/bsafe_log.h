#pragma once

#include "bsafe_common.h"

#include <cstddef>
#include <string>

namespace Log {

enum class Level { Debug, Info, Warn, Error };

// Initialize logging. If logFilePath is empty, only Warn/Error go to stderr.
// Call once at startup. Thread-safe.
void Init(const fs::path& logFilePath = fs::path());

// Set or replace log file. No-op if path is empty. Triggers rotation check.
void SetLogFile(const fs::path& path);

// Flush and close log file; subsequent logs go to stderr only until SetLogFile again.
void Shutdown();

// Minimum level to write (default: Info).
void SetMinLevel(Level minLevel);

// Rotation: when current file exceeds maxBytesPerFile, rotate to .1, .2, ... (default 10 MiB, 5 backups).
void SetRotation(size_t maxBytesPerFile, size_t maxBackupFiles);

// --- Simple messages (component is empty in output)
void Debug(const std::string& msg);
void Info(const std::string& msg);
void Warn(const std::string& msg);
void Error(const std::string& msg);

// --- With component for filtering (e.g. "backup", "restore", "repo", "vss")
void Debug(const std::string& component, const std::string& msg);
void Info(const std::string& component, const std::string& msg);
void Warn(const std::string& component, const std::string& msg);
void Error(const std::string& component, const std::string& msg);

// Log error then throw std::runtime_error(msg). Use for fatal errors.
[[noreturn]] void ErrorAndThrow(const std::string& msg);
[[noreturn]] void ErrorAndThrow(const std::string& component, const std::string& msg);

} // namespace Log
