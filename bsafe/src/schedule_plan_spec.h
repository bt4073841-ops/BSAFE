#pragma once

#include <cstddef>
#include <string>

// Shared schedule string normalization and mode inference for IPC (Manager UI, service plan_add/update).

namespace bsafe_schedule_spec {

inline std::string lower_ascii(std::string v) {
  for (char& c : v)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  return v;
}

inline std::string trim_copy(const std::string& s) {
  size_t b = 0;
  while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) b++;
  size_t e = s.size();
  while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) e--;
  return s.substr(b, e - b);
}

inline bool is_hhmm_utc(const std::string& s) {
  if (s.size() != 5 || s[2] != ':') return false;
  if (s[0] < '0' || s[0] > '2' || s[1] < '0' || s[1] > '9' || s[3] < '0' || s[3] > '5' || s[4] < '0' || s[4] > '9')
    return false;
  const int hh = (s[0] - '0') * 10 + (s[1] - '0');
  return hh >= 0 && hh <= 23;
}

inline bool is_weekly_spec_utc(const std::string& s) {
  const size_t at = s.find('@');
  if (at == std::string::npos) return false;
  const std::string day = lower_ascii(s.substr(0, at));
  const std::string timePart = s.substr(at + 1);
  if (!(day == "mon" || day == "tue" || day == "wed" || day == "thu" || day == "fri" || day == "sat" || day == "sun")) {
    return false;
  }
  return is_hhmm_utc(timePart);
}

inline bool is_custom_spec_utc(const std::string& s) {
  const size_t at1 = s.find('@');
  if (at1 == std::string::npos) return false;
  const size_t at2 = s.find('@', at1 + 1);
  if (at2 == std::string::npos) return false;
  const std::string daysStr = lower_ascii(s.substr(0, at1));
  const std::string interval = lower_ascii(s.substr(at1 + 1, at2 - (at1 + 1)));
  const std::string window = s.substr(at2 + 1);
  if (daysStr.empty()) return false;
  static const char* const weekdays[] = {"mon", "tue", "wed", "thu", "fri", "sat", "sun"};
  std::string d = daysStr;
  size_t pos = 0;
  bool any = false;
  while (pos < d.size()) {
    size_t comma = d.find(',', pos);
    std::string part = (comma == std::string::npos) ? d.substr(pos) : d.substr(pos, comma - pos);
    while (!part.empty() && part.back() == ' ') part.pop_back();
    while (!part.empty() && part.front() == ' ') part.erase(0, 1);
    bool ok = false;
    for (const char* w : weekdays)
      if (part == w) {
        ok = true;
        any = true;
        break;
      }
    if (!ok && !part.empty()) return false;
    pos = (comma == std::string::npos) ? d.size() : comma + 1;
  }
  if (!any) return false;
  if (interval != "1h" && interval != "2h" && interval != "4h" && interval != "6h" && interval != "12h" &&
      interval != "24h") {
    return false;
  }
  const size_t dash = window.find('-');
  if (dash == std::string::npos || dash == 0 || dash + 1 >= window.size()) return false;
  return is_hhmm_utc(trim_copy(window.substr(0, dash))) && is_hhmm_utc(trim_copy(window.substr(dash + 1)));
}

// Manager historically sent mon,tue@daily@02:00; agent and scheduler expect mon,tue@24h@02:00-02:00 (custom).
inline void normalize_manager_schedule_spec(std::string& spec) {
  std::string s = lower_ascii(spec);
  for (;;) {
    const auto pos = s.find("@daily@");
    if (pos == std::string::npos) break;
    s.replace(pos, 7, "@24h@");
  }
  const size_t at1 = s.find('@');
  if (at1 == std::string::npos) {
    spec = std::move(s);
    return;
  }
  const size_t at2 = s.find('@', at1 + 1);
  if (at2 == std::string::npos) {
    spec = std::move(s);
    return;
  }
  std::string window = trim_copy(s.substr(at2 + 1));
  if (window.find('-') == std::string::npos && is_hhmm_utc(window)) s = s.substr(0, at2 + 1) + window + "-" + window;
  spec = std::move(s);
}

// When mode is "none" and spec is non-empty, set mode from shape (Manager sends time only).
inline void infer_mode_if_none(std::string& mode, const std::string& spec) {
  if (mode != "none" || spec.empty()) return;
  if (is_custom_spec_utc(spec))
    mode = "custom";
  else if (is_weekly_spec_utc(spec))
    mode = "weekly";
  else if (is_hhmm_utc(spec))
    mode = "daily";
}

}  // namespace bsafe_schedule_spec
