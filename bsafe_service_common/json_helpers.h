// Copyright (C) BSAFE Software
//
// Minimal header-only helpers for the bespoke JSON the BSAFE service
// emits and parses on the wire. These started life as `static`
// functions in service_main.cpp; they were promoted here so newly
// extracted service modules (UpdaterService, ManagerTransport, ...)
// can reuse them without duplicating the implementation or needing
// to link to service_main.
//
// Scope. These helpers cover the narrow set of shapes the service +
// manager protocol actually uses (top-level keys with string or
// scalar values, plus brace-matched nested objects). They are NOT a
// general JSON parser. Callers that need full parsing should plug in
// a real library; everyone else should stay on these helpers so the
// behavior remains consistent across modules.

#pragma once

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

namespace bsafe::jsonhelp {

// Audit MEDIUM-10: hard cap on nested `{` / `[` depth so a hostile
// peer cannot pin a CPU at O(n) by feeding us deeply-nested JSON
// (e.g. 1MB of opening braces). The on-the-wire payloads we actually
// emit / accept are <8 levels deep; 32 leaves comfortable headroom
// for future schema growth while making "ramp depth past this and
// the parser bails immediately" a one-line invariant.
inline constexpr int kMaxJsonNestingDepth = 32;

inline std::string trim_copy(std::string s) {
  auto notWs = [](unsigned char c) {
    return c != ' ' && c != '\t' && c != '\r' && c != '\n';
  };
  auto b = std::find_if(s.begin(), s.end(), notWs);
  auto e = std::find_if(s.rbegin(), s.rend(), notWs).base();
  if (b >= e) return {};
  return std::string(b, e);
}

// Extract a top-level string-or-scalar field by name. Matches the
// legacy behaviour exactly so existing call sites keep returning the
// same values (including stripping surrounding quotes and decoding
// the small set of escapes the wire actually uses).
inline std::string json_field(const std::string& json, const std::string& key) {
  std::string needle = "\"" + key + "\"";
  int depth = 0;
  std::size_t i = 0;
  while (i < json.size()) {
    char c = json[i];
    if (c == '{' || c == '[') {
      ++depth;
      // Audit MEDIUM-10: bail out on hostile depth. The legacy
      // implementation had no cap so a payload like "{{{{...{" of
      // ~1MB pinned a CPU walking the rest of the document
      // looking for the (unreachable) matching closer. The
      // missing-field contract is "return empty"; this is
      // indistinguishable from a missing key to all callers, so
      // there is no behaviour change for legitimate inputs.
      if (depth > kMaxJsonNestingDepth) return {};
      ++i;
      continue;
    }
    if (c == '}' || c == ']') {
      --depth;
      ++i;
      continue;
    }
    if (c == '"') {
      if (depth == 1 && json.compare(i, needle.size(), needle) == 0) {
        std::size_t p = i + needle.size();
        while (p < json.size() && (json[p] == ' ' || json[p] == '\t')) ++p;
        if (p < json.size() && json[p] == ':') {
          ++p;
          while (p < json.size() &&
                 (json[p] == ' ' || json[p] == '\n' || json[p] == '\r' ||
                  json[p] == '\t'))
            ++p;
          if (p < json.size() && json[p] == '"') {
            ++p;
            std::string out;
            bool esc = false;
            for (; p < json.size(); ++p) {
              if (esc) {
                out.push_back(json[p]);
                esc = false;
                continue;
              }
              if (json[p] == '\\') {
                esc = true;
                continue;
              }
              if (json[p] == '"') break;
              out.push_back(json[p]);
            }
            return out;
          }
          std::size_t e = p;
          while (e < json.size() && json[e] != ',' && json[e] != '}' &&
                 json[e] != '\n' && json[e] != '\r')
            ++e;
          return trim_copy(json.substr(p, e - p));
        }
      }
      ++i;
      while (i < json.size()) {
        if (json[i] == '\\') {
          i += 2;
          continue;
        }
        if (json[i] == '"') {
          ++i;
          break;
        }
        ++i;
      }
    } else {
      ++i;
    }
  }
  return {};
}

// Minimal escaper that matches the legacy service_main behaviour:
// double-quote, backslash, and the standard short escapes; anything
// else below 0x20 becomes \uXXXX; everything else is passed through
// as-is (callers send UTF-8 directly).
inline std::string json_escape(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 16);
  for (unsigned char c : s) {
    switch (c) {
      case '\"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\b':
        out += "\\b";
        break;
      case '\f':
        out += "\\f";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (c < 0x20) {
          char b[7];
          std::snprintf(b, sizeof(b), "\\u%04x", static_cast<unsigned>(c));
          out += b;
        } else {
          out.push_back(static_cast<char>(c));
        }
        break;
    }
  }
  return out;
}

// Extract a top-level object-valued field by name. Mirrors the
// hardened bsafe_manager `jget_object` (Audit W6.3); the previous
// substring-based implementation in bsafe_service could anchor on
// `"<key>"` bytes embedded in another string value and return the
// wrong subobject. This walks the document with a string state
// machine so:
//   * `<key>` is only considered when it sits at a structural-token
//     position (not inside an earlier string value);
//   * `\\` and `\"` escapes are skipped correctly inside both the
//     key being matched and any other string content;
//   * the inner brace scan honours strings so a `}` inside a value
//     can never close the object prematurely.
// Returns "{}" when no matching object-valued field exists at the
// top level (matches the legacy missing-field contract).
inline std::string extract_object_field(const std::string& json,
                                        const std::string& key) {
  const std::size_t n = json.size();
  std::size_t i = 0;
  while (i < n) {
    char c = json[i];
    if (c == '"') {
      const std::size_t strStart = i + 1;
      std::size_t k = strStart;
      const bool keyMatches =
          (n - k >= key.size()) &&
          (std::memcmp(json.data() + k, key.data(), key.size()) == 0) &&
          (k + key.size() < n) && (json[k + key.size()] == '"');
      while (k < n) {
        char x = json[k];
        if (x == '\\' && k + 1 < n) {
          k += 2;
          continue;
        }
        if (x == '"') {
          ++k;
          break;
        }
        ++k;
      }
      i = k;
      if (!keyMatches) continue;

      while (i < n && (json[i] == ' ' || json[i] == '\t' ||
                       json[i] == '\r' || json[i] == '\n'))
        ++i;
      if (i >= n || json[i] != ':') continue;
      ++i;
      while (i < n && (json[i] == ' ' || json[i] == '\t' ||
                       json[i] == '\r' || json[i] == '\n'))
        ++i;
      if (i >= n || json[i] != '{') continue;

      const std::size_t start = i;
      int depth = 0;
      bool inStr = false;
      while (i < n) {
        char x = json[i];
        if (inStr) {
          if (x == '\\' && i + 1 < n) {
            i += 2;
            continue;
          }
          if (x == '"') inStr = false;
          ++i;
          continue;
        }
        if (x == '"') {
          inStr = true;
          ++i;
          continue;
        }
        if (x == '{') {
          ++depth;
          // Audit MEDIUM-10: same depth cap as `json_field`. The
          // missing-object contract is "{}", which downstream
          // callers already handle as "no usable object", so
          // refusing to scan past the cap is observationally
          // identical to the input not containing the key.
          if (depth > kMaxJsonNestingDepth) return "{}";
          ++i;
          continue;
        }
        if (x == '}') {
          --depth;
          ++i;
          if (depth == 0) return json.substr(start, i - start);
          continue;
        }
        ++i;
      }
      return "{}";
    }
    ++i;
  }
  return "{}";
}

}  // namespace bsafe::jsonhelp
