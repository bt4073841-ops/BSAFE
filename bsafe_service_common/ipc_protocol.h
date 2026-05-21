#pragma once

// Serialized line format is also used by the Local GUI Notify pipe; see BSAFE_LocalGuiNotify.md
// and local_gui_notify_protocol.h.
//
// Audit LOW-12 / LOW-13: protocol semantics worth pinning down so
// future implementors (e.g. a C# reimplementation, a Rust client)
// produce identical results.
//
//   * Frame terminator: a blank line (a '\n' immediately after the
//     previous '\n', i.e. byte sequence "\n\n"). Values that legitimately
//     contain '\n' MUST be escaped as "\\n" so they cannot accidentally
//     produce a terminator.
//   * Key/value separator: the first unescaped '=' on a line. Bytes
//     of '=' inside keys or values are escaped as "\\e".
//   * Duplicate keys: LAST-WINS. `parse()` uses `std::map::operator[]`
//     which overwrites on collision, so a sender that emits the same
//     key twice on the wire ends up with the second value in the
//     parsed message. The C# clients (`LocalIpcClient.cs`,
//     `IntegrationIpcClient.cs`) use `Dictionary<string,string>`
//     assignment which has the same semantics; the contract is
//     deliberately the same across implementations.
//   * Empty values: `key=\n` (a key with no value bytes after the `=`)
//     is parsed as a present key whose value is the empty string. It
//     is NOT dropped; `get(m, key)` returns "" rather than the
//     fallback. Producers that want a key to be absent must omit the
//     line entirely.
//   * Trim semantics: the WHOLE LINE is trimmed of ASCII whitespace
//     before the first `=` is located, so a value with intentional
//     leading or trailing spaces will be silently de-spaced. This is
//     a known quirk (Audit MEDIUM-5 deferred); callers that need to
//     preserve edge spaces must escape them out-of-band today.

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
    // Whole-line trim (see header comment, Audit MEDIUM-5): values
    // with intentional leading/trailing whitespace lose those bytes.
    line = trim_copy(line);
    if (line.empty()) break;
    size_t eq = line.find('=');
    if (eq == std::string::npos) continue;
    std::string k = unescape(line.substr(0, eq));
    std::string v = unescape(line.substr(eq + 1));
    // Last-wins on duplicate keys (see header comment LOW-12).
    // `key=` (empty RHS) parses to a present key with v == "" and
    // is NOT dropped (see header comment LOW-13).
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
