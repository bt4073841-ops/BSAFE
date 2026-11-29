#include "bsafe_log.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <sstream>

#ifdef _WIN32
#include <windows.h>
#endif

namespace Log {

namespace {

std::mutex g_mutex;
std::ofstream g_file;
fs::path g_filePath;
Level g_minLevel = Level::Info;
size_t g_maxBytesPerFile = 10 * 1024 * 1024;  // 10 MiB
size_t g_maxBackupFiles = 5;
bool g_fileFailed = false;

// UTC timestamp in ISO 8601: 2025-02-07T12:34:56.123Z
std::string timestamp_utc_iso8601() {
  auto now = std::chrono::system_clock::now();
  auto t = std::chrono::system_clock::to_time_t(now);
  auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
    now.time_since_epoch()) % 1000;
  std::tm tm_buf;
#ifdef _WIN32
  if (gmtime_s(&tm_buf, &t) != 0) return "";
#else
  if (!gmtime_r(&t, &tm_buf)) return "";
#endif
  std::ostringstream oss;
  oss << std::put_time(&tm_buf, "%Y-%m-%dT%H:%M:%S");
  oss << '.' << std::setfill('0') << std::setw(3) << ms.count() << 'Z';
  return oss.str();
}

// Escape for JSON string value: \ " and control chars
std::string escape_json(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (unsigned char c : s) {
    if (c == '\\') out += "\\\\";
    else if (c == '"') out += "\\\"";
    else if (c == '\n') out += "\\n";
    else if (c == '\r') out += "\\r";
    else if (c == '\t') out += "\\t";
    else if (c < 32) {
      char buf[8];
      std::snprintf(buf, sizeof(buf), "\\u%04x", c);
      out += buf;
    }
    else out += c;
  }
  return out;
}

const char* level_str(Level l) {
  switch (l) {
    case Level::Debug: return "DEBUG";
    case Level::Info:  return "INFO";
    case Level::Warn:  return "WARN";
    case Level::Error: return "ERROR";
    default: return "?";
  }
}

// Rotate: g_file is open and at end. Close, rename .log -> .log.1, .log.1 -> .log.2, ..., open new .log.
void rotate_locked() {
  if (!g_file.is_open() || g_filePath.empty()) return;
  g_file.close();
  g_file.clear();

  std::error_code ec;
  for (size_t i = g_maxBackupFiles; i > 0; --i) {
    fs::path src = (i == 1) ? g_filePath : fs::path(g_filePath.wstring() + L"." + std::to_wstring(i - 1));
    fs::path dst = fs::path(g_filePath.wstring() + L"." + std::to_wstring(i));
    if (i == 1) {
      if (fs::exists(g_filePath, ec)) {
        ec.clear();
        fs::rename(g_filePath, dst, ec);
        if (ec) std::cerr << "[BSAFE] Log rotation rename failed: " << ec.message() << "\n";
      }
    } else {
      if (fs::exists(src, ec)) {
        ec.clear();
        fs::rename(src, dst, ec);
        if (ec) std::cerr << "[BSAFE] Log rotation rename failed: " << ec.message() << "\n";
      }
    }
  }

  g_file.open(g_filePath, std::ios::out | std::ios::trunc);
  if (!g_file.good()) {
    g_fileFailed = true;
    std::cerr << "[BSAFE] Failed to open log file after rotation: " << narrow(g_filePath.wstring()) << "\n";
  } else {
    g_fileFailed = false;
  }
}

// Call with g_mutex held. Returns true if line was written to file (and possibly stderr).
void write_locked(Level level, const std::string& component, const std::string& msg) {
  if (level < g_minLevel) return;

  const std::string ts = timestamp_utc_iso8601();
  const std::string levelS = level_str(level);
  const std::string msgEsc = escape_json(msg);
  const std::string compEsc = component.empty() ? "" : escape_json(component);

#ifdef _WIN32
  const unsigned long pid = GetCurrentProcessId();
  const unsigned long tid = GetCurrentThreadId();
#else
  const unsigned long pid = static_cast<unsigned long>(getpid());
  const unsigned long tid = 0;
#endif

  // JSON line for file (one object per line for easy parsing)
  std::ostringstream json;
  json << "{\"ts\":\"" << ts << "\",\"level\":\"" << levelS << "\",\"pid\":" << pid;
  if (tid != 0) json << ",\"tid\":" << tid;
  if (!component.empty()) json << ",\"component\":\"" << compEsc << "\"";
  json << ",\"msg\":\"" << msgEsc << "\"}";
  std::string line = json.str();

  if (g_file.is_open() && g_file.good() && !g_fileFailed) {
    // Rotation check
    g_file.seekp(0, std::ios::end);
    std::streampos pos = g_file.tellp();
    if (pos >= 0 && static_cast<size_t>(pos) >= g_maxBytesPerFile) {
      rotate_locked();
    }
    if (g_file.is_open() && g_file.good()) {
      g_file << line << "\n";
      g_file.flush();
      if (!g_file.good()) g_fileFailed = true;
    }
  }

  if (level >= Level::Warn) {
    std::ostringstream human;
    human << "[" << ts << "] " << levelS << " ";
    if (!component.empty()) human << "[" << component << "] ";
    human << msg;
    std::cerr << human.str() << "\n";
    std::cerr.flush();
  }
}

void write(Level level, const std::string& component, const std::string& msg) {
  std::lock_guard<std::mutex> lock(g_mutex);
  write_locked(level, component, msg);
}

} // namespace

void Init(const fs::path& logFilePath) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (g_file.is_open()) g_file.close();
  g_filePath = logFilePath;
  g_fileFailed = false;
  if (!logFilePath.empty()) {
    g_file.open(logFilePath, std::ios::out | std::ios::app);
    if (!g_file.good()) {
      g_fileFailed = true;
      std::cerr << "[BSAFE] Failed to open log file: " << narrow(logFilePath.wstring()) << "\n";
    }
  }
}

void SetLogFile(const fs::path& path) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (g_file.is_open()) {
    g_file.close();
    g_file.clear();
  }
  g_filePath = path;
  g_fileFailed = false;
  if (!path.empty()) {
    g_file.open(path, std::ios::out | std::ios::app);
    if (!g_file.good()) {
      g_fileFailed = true;
      std::cerr << "[BSAFE] Failed to open log file: " << narrow(path.wstring()) << "\n";
    }
  }
}

void Shutdown() {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (g_file.is_open()) {
    g_file.close();
  }
  g_filePath.clear();
  g_fileFailed = false;
}

void SetMinLevel(Level minLevel) {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_minLevel = minLevel;
}

void SetRotation(size_t maxBytesPerFile, size_t maxBackupFiles) {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_maxBytesPerFile = (maxBytesPerFile > 0) ? maxBytesPerFile : (10 * 1024 * 1024);
  g_maxBackupFiles = (maxBackupFiles > 0) ? maxBackupFiles : 5;
}

void Debug(const std::string& msg) { write(Level::Debug, "", msg); }
void Info(const std::string& msg)  { write(Level::Info, "", msg); }
void Warn(const std::string& msg)  { write(Level::Warn, "", msg); }
void Error(const std::string& msg) { write(Level::Error, "", msg); }

void Debug(const std::string& component, const std::string& msg) { write(Level::Debug, component, msg); }
void Info(const std::string& component, const std::string& msg)  { write(Level::Info, component, msg); }
void Warn(const std::string& component, const std::string& msg)  { write(Level::Warn, component, msg); }
void Error(const std::string& component, const std::string& msg) { write(Level::Error, component, msg); }

void ErrorAndThrow(const std::string& msg) {
  Error(msg);
  throw std::runtime_error(msg);
}

void ErrorAndThrow(const std::string& component, const std::string& msg) {
  Error(component, msg);
  throw std::runtime_error(msg);
}

} // namespace Log
