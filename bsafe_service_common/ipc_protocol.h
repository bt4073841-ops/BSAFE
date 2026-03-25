#pragma once

// Serialized line format is also used by the Local GUI Notify pipe; see BSAFE_LocalGuiNotify.md
// and local_gui_notify_protocol.h.

#include <map>
#include <sstream>
#include <string>

namespace BsafeIpc {

struct Message {
  std::string verb;
  std::map<std::string, std::string> fields;
};

inline std::string trim_copy(const std::string& s) {
  size_t b = 0;
  while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
  size_t e = s.size();
  while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
  return s.substr(b, e - b);
}

inline std::string escape(const std::string& v) {
  std::string o;
  o.reserve(v.size() + 8);
  for (char c : v) {
    if (c == '\\') o += "\\\\";
    else if (c == '\n') o += "\\n";
    else if (c == '=') o += "\\e";
    else o.push_back(c);
  }
  return o;
}

inline std::string unescape(const std::string& v) {
  std::string o;
  o.reserve(v.size());
  for (size_t i = 0; i < v.size(); ++i) {
    if (v[i] == '\\' && i + 1 < v.size()) {
      char n = v[++i];
      if (n == '\\') o.push_back('\\');
      else if (n == 'n') o.push_back('\n');
      else if (n == 'e') o.push_back('=');
      else o.push_back(n);
    } else {
      o.push_back(v[i]);
    }
  }
  return o;
}

inline std::string serialize(const Message& m) {
  std::ostringstream o;
  o << "verb=" << escape(m.verb) << "\n";
  for (const auto& kv : m.fields) {
    o << escape(kv.first) << "=" << escape(kv.second) << "\n";
  }
  o << "\n";
  return o.str();
}

inline bool parse(const std::string& text, Message& m) {
  m = Message{};
  std::istringstream in(text);
  std::string line;
  while (std::getline(in, line)) {
    line = trim_copy(line);
    if (line.empty()) break;
    size_t eq = line.find('=');
    if (eq == std::string::npos) continue;
    std::string k = unescape(line.substr(0, eq));
    std::string v = unescape(line.substr(eq + 1));
    if (k == "verb") m.verb = v;
    else m.fields[k] = v;
  }
  return !m.verb.empty();
}

inline std::string get(const Message& m, const std::string& key, const std::string& fallback = "") {
  auto it = m.fields.find(key);
  return (it == m.fields.end()) ? fallback : it->second;
}

}  // namespace BsafeIpc
