#pragma once

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

#include "bsafe_corr.h"

namespace BsafeStructuredLog {

enum class Level { Debug, Info, Warn, Error };

inline const char* level_text(Level level) {
  switch (level) {
    case Level::Debug: return "DEBUG";
    case Level::Info:  return "INFO";
    case Level::Warn:  return "WARN";
    case Level::Error: return "ERROR";
    default: return "INFO";
  }
}

inline std::string json_escape(const std::string& s) {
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
      std::snprintf(buf, sizeof(buf), "\\u%04x", (unsigned)c);
      out += buf;
    } else {
      out.push_back((char)c);
    }
  }
  return out;
}

inline std::string utc_now_iso8601_ms() {
  auto now = std::chrono::system_clock::now();
  auto t = std::chrono::system_clock::to_time_t(now);
  auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()) % 1000;
  std::tm tm_buf{};
#ifdef _WIN32
  if (gmtime_s(&tm_buf, &t) != 0) return "";
#else
  if (!gmtime_r(&t, &tm_buf)) return "";
#endif
  std::ostringstream o;
  o << std::put_time(&tm_buf, "%Y-%m-%dT%H:%M:%S")
    << '.' << std::setfill('0') << std::setw(3) << ms.count() << 'Z';
  return o.str();
}

inline std::mutex& log_mutex() {
  static std::mutex m;
  return m;
}

inline void write_line(
    const std::filesystem::path& log_path,
    Level level,
    const std::string& source,
    const std::string& component,
    const std::string& msg,
    const std::vector<std::pair<std::string, std::string>>& extra_fields = {}) {
  const std::string ts = utc_now_iso8601_ms();
  std::ostringstream line;
  line << "{\"ts\":\"" << json_escape(ts) << "\""
       << ",\"level\":\"" << level_text(level) << "\""
       << ",\"source\":\"" << json_escape(source) << "\""
       << ",\"component\":\"" << json_escape(component) << "\""
       << ",\"msg\":\"" << json_escape(msg) << "\"";
#ifdef _WIN32
  line << ",\"pid\":" << (unsigned long)GetCurrentProcessId()
       << ",\"tid\":" << (unsigned long)GetCurrentThreadId();
#endif
  // Auto-attach the current correlation id (BENDOC Task 8). When a
  // bsafe::corr::Scope is active on this thread every log line picks
  // up its id automatically; threads outside a Scope emit no opId
  // field so a grep can distinguish "explicitly correlated" lines
  // from incidental background output without producing false hits.
  // An opId explicitly passed via extra_fields takes precedence over
  // the thread-local value so callers can deliberately stamp a
  // foreign id (e.g. when replaying or proxying an operation).
  bool extra_has_op_id = false;
  for (const auto& kv : extra_fields) {
    if (kv.first == "opId") { extra_has_op_id = true; break; }
  }
  if (!extra_has_op_id) {
    const std::string& cur = bsafe::corr::Current();
    if (!cur.empty()) {
      line << ",\"opId\":\"" << json_escape(cur) << "\"";
    }
  }
  for (const auto& kv : extra_fields) {
    line << ",\"" << json_escape(kv.first) << "\":\"" << json_escape(kv.second) << "\"";
  }
  line << "}";

  std::lock_guard<std::mutex> lock(log_mutex());
  std::error_code ec;
  std::filesystem::create_directories(log_path.parent_path(), ec);
  std::ofstream f(log_path, std::ios::app | std::ios::binary);
  if (f) {
    f << line.str() << "\n";
  }

  if (level == Level::Warn || level == Level::Error) {
    std::cerr << "[" << ts << "] " << level_text(level)
              << " [" << source << ":" << component << "] "
              << msg << "\n";
  }
}

} // namespace BsafeStructuredLog
