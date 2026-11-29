#pragma once

// Minimal helpers for small tags in bsafe.bst and similar repo XML (no full parser).

#include <string>

namespace bsafe::repo_xml {

inline std::string ExtractTagInner(const std::string& xml, const char* tag) {
  const std::string open = std::string("<") + tag + ">";
  const std::string close = std::string("</") + tag + ">";
  size_t a = xml.find(open);
  if (a == std::string::npos) return {};
  a += open.size();
  size_t b = xml.find(close, a);
  if (b == std::string::npos) return {};
  return xml.substr(a, b - a);
}

inline std::string UnescapeBasic(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '&' && i + 1 < s.size()) {
      if (s.compare(i, 5, "&amp;") == 0) {
        out += '&';
        i += 4;
      } else if (s.compare(i, 4, "&lt;") == 0) {
        out += '<';
        i += 3;
      } else if (s.compare(i, 4, "&gt;") == 0) {
        out += '>';
        i += 3;
      } else if (s.compare(i, 6, "&quot;") == 0) {
        out += '"';
        i += 5;
      } else if (s.compare(i, 6, "&apos;") == 0) {
        out += '\'';
        i += 5;
      } else {
        out += s[i];
      }
    } else {
      out += s[i];
    }
  }
  return out;
}

inline void TrimAsciiWs(std::string& s) {
  while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
  size_t i = 0;
  while (i < s.size() && (s[i] == '\r' || s[i] == '\n' || s[i] == ' ' || s[i] == '\t')) ++i;
  if (i > 0) s = s.substr(i);
}

} // namespace bsafe::repo_xml
