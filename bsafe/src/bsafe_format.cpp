#include "bsafe_format.h"

#include "bsafe_common.h"
#include "bsafe_crypto.h"

#include <cstring>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

bool ParseIsoTimestamp(const std::string& s, std::tm& out) {
  if (s.size() < 10) return false;
  auto dig = [&](int i)->int { return (s[i] >= '0' && s[i] <= '9') ? (s[i] - '0') : -1; };
  for (int i : {0, 1, 2, 3, 5, 6, 8, 9}) if (dig(i) < 0) return false;
  int Y = dig(0) * 1000 + dig(1) * 100 + dig(2) * 10 + dig(3);
  int M = dig(5) * 10 + dig(6);
  int D = dig(8) * 10 + dig(9);
  int hh = 0, mm = 0, ss = 0;
  size_t tpos = s.find('T');
  if (tpos != std::string::npos && tpos + 8 < s.size()) {
    auto d2 = [&](size_t idx)->int {
      if (idx + 1 >= s.size()) return -1;
      int a = (s[idx] >= '0' && s[idx] <= '9') ? s[idx] - '0' : -1;
      int b = (s[idx + 1] >= '0' && s[idx + 1] <= '9') ? s[idx + 1] - '0' : -1;
      if (a < 0 || b < 0) return -1;
      return a * 10 + b;
    };
    int a = d2(tpos + 1), b = d2(tpos + 4), c = d2(tpos + 7);
    if (a >= 0 && b >= 0 && c >= 0) { hh = a; mm = b; ss = c; }
  }
  std::tm tm{};
  tm.tm_year = Y - 1900;
  tm.tm_mon = M - 1;
  tm.tm_mday = D;
  tm.tm_hour = hh;
  tm.tm_min = mm;
  tm.tm_sec = ss;
  out = tm;
  return true;
}

std::time_t TimeUtcFromTm(const std::tm& tm) {
  std::tm copy = tm;
  return _mkgmtime(&copy);
}

std::time_t TimeTFromFileTime(const fs::file_time_type& ftime) {
  auto sctp = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
    ftime - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
  return std::chrono::system_clock::to_time_t(sctp);
}

std::string FormatSizeBytes(uint64_t bytes) {
  if (bytes >= 1024ULL * 1024 * 1024 * 1024) {
    uint64_t t = bytes / (1024ULL * 1024 * 1024 * 1024);
    return std::to_string(t) + " TiB";
  }
  if (bytes >= 1024ULL * 1024 * 1024) {
    uint64_t g = bytes / (1024ULL * 1024 * 1024);
    return std::to_string(g) + " GiB";
  }
  if (bytes >= 1024ULL * 1024) {
    uint64_t m = bytes / (1024ULL * 1024);
    return std::to_string(m) + " MiB";
  }
  return std::to_string(bytes) + " B";
}

std::wstring SanitizeFilenameComponent(std::wstring s) {
  auto bad = [](wchar_t ch) -> bool {
    // Windows reserved characters for filenames: < > : " / \ | ? *
    switch (ch) {
      case L'<': case L'>': case L':': case L'"':
      case L'/': case L'\\': case L'|': case L'?': case L'*':
        return true;
      default:
        break;
    }
    // Control characters are not allowed.
    return (ch >= 0 && ch < 32);
  };

  for (auto& ch : s) {
    if (bad(ch) || ch == L'{' || ch == L'}') ch = L'_';
  }

  // Trim leading spaces (defensive).
  while (!s.empty() && s.front() == L' ') s.erase(s.begin());

  // Windows forbids trailing space or dot in a filename component.
  while (!s.empty() && (s.back() == L' ' || s.back() == L'.')) s.pop_back();

  if (s.empty()) s = L"volume";
  if (s.size() > 160) s.resize(160);
  return s;
}

static std::string read_first_line_utf8(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  if (!f) throw std::runtime_error("Failed to open manifest: " + narrow(p.wstring()));
  std::string line;
  std::getline(f, line);
  return line;
}

static bool extract_u64(const std::string& s, const char* key, uint64_t& out) {
  std::string k = std::string("\"") + key + "\":";
  size_t pos = s.find(k);
  if (pos == std::string::npos) return false;
  pos += k.size();
  while (pos < s.size() && s[pos] == ' ') pos++;
  size_t start = pos;
  while (pos < s.size() && (s[pos] >= '0' && s[pos] <= '9')) pos++;
  if (pos == start) return false;
  out = std::stoull(s.substr(start, pos-start));
  return true;
}

static bool extract_u32(const std::string& s, const char* key, uint32_t& out) {
  uint64_t v = 0;
  if (!extract_u64(s, key, v)) return false;
  if (v > 0xFFFFFFFFull) return false;
  out = (uint32_t)v;
  return true;
}

static bool extract_str(const std::string& s, const char* key, std::string& out) {
  std::string k = std::string("\"") + key + "\":\"";
  size_t pos = s.find(k);
  if (pos == std::string::npos) return false;
  pos += k.size();
  size_t end = s.find("\"", pos);
  if (end == std::string::npos) return false;
  out = s.substr(pos, end-pos);
  return true;
}

ManifestMeta ReadManifestMeta(const fs::path& manifestPath) {
  std::string line = read_first_line_utf8(manifestPath);
  ManifestMeta m{};

  uint64_t ver = 0, size = 0;
  uint32_t chunk = 0;
  if (!extract_u64(line, "ver", ver)) throw std::runtime_error("Manifest missing meta.ver");
  if (ver > 0xFFFFFFFFull) throw std::runtime_error("Manifest meta.ver out of range");
  if (!extract_u64(line, "size", size)) throw std::runtime_error("Manifest missing meta.size");
  if (!extract_u32(line, "chunk", chunk)) throw std::runtime_error("Manifest missing or invalid meta.chunk");

  m.ver = (uint32_t)ver;
  m.size = size;
  m.chunk = chunk;

  extract_str(line, "ts", m.ts);
  extract_str(line, "machine", m.machine);
  extract_str(line, "volume", m.volume);
  extract_str(line, "fs", m.fs);
  extract_str(line, "mode", m.mode);
  extract_str(line, "parent", m.parent);
  uint32_t depth = 0;
  if (extract_u32(line, "chain_depth", depth)) m.chainDepth = depth;
  return m;
}

void ReadManifestEntries(const fs::path& manifestPath, std::vector<ManifestEntry>& out) {
  std::ifstream f(manifestPath, std::ios::binary);
  if (!f) throw std::runtime_error("Failed to open manifest: " + narrow(manifestPath.wstring()));

  std::string line;
  if (!std::getline(f, line)) throw std::runtime_error("Manifest empty");

  while (std::getline(f, line)) {
    if (line.empty()) continue;
    if (line.find("\"seal\"") != std::string::npos) continue;
    if (line.find("\"machine_info\"") != std::string::npos) continue;

    uint64_t off=0;
    uint64_t len=0;
    std::string shaHex;

    if (!extract_u64(line, "off", off)) throw std::runtime_error("Manifest record missing off");
    if (!extract_u64(line, "len", len)) throw std::runtime_error("Manifest record missing len");
    if (len > 0xFFFFFFFFull) throw std::runtime_error("Manifest record len out of range");
    if (!extract_str(line, "sha", shaHex)) throw std::runtime_error("Manifest record missing sha");

    ManifestEntry e{};
    e.off = off;
    e.len = (uint32_t)len;
    if (!hex_decode_32(shaHex, e.sha)) throw std::runtime_error("Bad sha hex in manifest");
    out.push_back(e);
  }
}

fs::path RepoDataDir(const fs::path& repoRoot) { return repoRoot / "repo"; }
fs::path RepoPacksDir(const fs::path& repoRoot) { return RepoDataDir(repoRoot) / "packs"; }
fs::path RepoManifestsDir(const fs::path& repoRoot) { return RepoDataDir(repoRoot) / "manifests"; }
fs::path RepoManifestsTempDir(const fs::path& repoRoot) { return RepoManifestsDir(repoRoot) / "incomplete"; }
fs::path RepoIndexPath(const fs::path& repoRoot) { return RepoManifestsDir(repoRoot) / "index.bsi"; }
fs::path RepoIndexChkPath(const fs::path& repoRoot) { return RepoManifestsDir(repoRoot) / "index.bsi.chk"; }
fs::path RepoBstPath(const fs::path& repoRoot) { return repoRoot / "bsafe.bst"; }
fs::path RepoLogDir(const fs::path& repoRoot) { return RepoDataDir(repoRoot) / "logs"; }
fs::path RepoLogPath(const fs::path& repoRoot) { return RepoLogDir(repoRoot) / "bsafe.log"; }
fs::path RepoBootDir(const fs::path& repoRoot) { return RepoDataDir(repoRoot) / "boot"; }
fs::path RepoPeDriversDir(const fs::path& repoRoot) { return RepoDataDir(repoRoot) / "pe-drivers"; }
fs::path RepoDisksDir(const fs::path& repoRoot) { return RepoDataDir(repoRoot) / "disks"; }

static fs::path safe_repo_file_in_dir(const fs::path& repoRoot, const fs::path& parentDir,
                                      const std::wstring& untrustedFilename, const wchar_t* requiredExt,
                                      const char* kindLabel) {
  const std::wstring s = untrustedFilename;
  bool bad = s.empty() || s.size() > 4096 || s == L"." || s == L"..";
  for (wchar_t c : s) {
    if (c == L'/' || c == L'\\' || c == L':') { bad = true; break; }
  }
  if (bad) {
    throw std::runtime_error(std::string(kindLabel) + ": refusing filename with invalid characters: " + narrow(s));
  }
  fs::path fname(s);
  std::wstring ext = fname.extension().wstring();
  for (auto& c : ext)
    if (c >= L'A' && c <= L'Z') c = (wchar_t)(c - L'A' + L'a');
  if (!requiredExt || ext != requiredExt) {
    throw std::runtime_error(std::string(kindLabel) + ": filename must end with " + narrow(requiredExt) + ": " + narrow(s));
  }

  fs::path joined = parentDir / fname;
  std::error_code wec;
  fs::path canonJoined = fs::weakly_canonical(joined, wec);
  fs::path canonDir = fs::weakly_canonical(parentDir, wec);
  if (wec) {
    throw std::runtime_error(std::string(kindLabel) + ": failed to resolve path: " + narrow(joined.wstring()));
  }
  const std::wstring jp = canonJoined.wstring();
  const std::wstring dp = canonDir.wstring();
  if (jp.size() < dp.size() || jp.compare(0, dp.size(), dp) != 0) {
    throw std::runtime_error(std::string(kindLabel) + ": path escapes repo directory: " + narrow(joined.wstring()));
  }
  return joined;
}

fs::path SafeRepoManifestPath(const fs::path& repoRoot, const std::wstring& filename) {
  return safe_repo_file_in_dir(repoRoot, RepoManifestsDir(repoRoot), filename, L".bsm", "manifest");
}

fs::path SafeRepoDiskManifestPath(const fs::path& repoRoot, const std::wstring& filename) {
  return safe_repo_file_in_dir(repoRoot, RepoDisksDir(repoRoot), filename, L".bdm", "disk manifest");
}

fs::path RepoGcDir(const fs::path& repoRoot) { return RepoDataDir(repoRoot) / "gc"; }
fs::path RepoLockPath(const fs::path& repoRoot) { return RepoDataDir(repoRoot) / "repo.lock"; }
fs::path RepoReportsDir(const fs::path& repoRoot) { return RepoDataDir(repoRoot) / "reports"; }

std::wstring PackName(uint32_t id) {
  wchar_t b[32];
  swprintf_s(b, L"%06u.bspack", id);
  return b;
}
fs::path PackPath(const fs::path& repoRoot, uint32_t id) {
  return RepoPacksDir(repoRoot) / PackName(id);
}


namespace {
uint64_t parse_uint_after_key(const std::string& line, const std::string& key) {
  size_t bp = line.find(key);
  if (bp == std::string::npos) return 0;
  bp += key.size();
  while (bp < line.size() && line[bp] == ' ') bp++;
  uint64_t v = 0;
  bool any = false;
  while (bp < line.size() && line[bp] >= '0' && line[bp] <= '9') {
    any = true;
    v = v * 10 + (uint64_t)(line[bp] - '0');
    bp++;
  }
  return any ? v : 0;
}

bool extract_hex_after_key(const std::string& line, const std::string& key,
                           std::array<uint8_t, 32>& out) {
  size_t p = line.find(key);
  if (p == std::string::npos) return false;
  p += key.size();
  if (p + 64 > line.size()) return false;
  std::string hex = line.substr(p, 64);
  return hex_decode_32(hex, out);
}
} // namespace

bool ReadManifestSeal(const fs::path& manifestPath, ManifestSeal& out) {
  out = ManifestSeal{};
  std::ifstream f(manifestPath, std::ios::binary);
  if (!f) throw std::runtime_error("Failed to open manifest: " + narrow(manifestPath.wstring()));

  std::string line;
  // skip meta
  if (!std::getline(f, line)) return false;

  while (std::getline(f, line)) {
    if (line.find("\"seal\"") == std::string::npos) continue;

    // v2: manifest_sha256 (preferred, cheap). When present, parse and return.
    std::array<uint8_t, 32> sha{};
    if (extract_hex_after_key(line, "\"manifest_sha256\":\"", sha)) {
      out.version = 2;
      out.streamSha = sha;
      out.bytes = parse_uint_after_key(line, "\"bytes\":");
      out.entries = parse_uint_after_key(line, "\"entries\":");
      out.present = true;
      return true;
    }

    // v1 legacy: stream_sha256 over plaintext chunk bytes (verify must read packs).
    if (extract_hex_after_key(line, "\"stream_sha256\":\"", sha)) {
      out.version = 1;
      out.streamSha = sha;
      out.bytes = parse_uint_after_key(line, "\"bytes\":");
      out.present = true;
      return true;
    }
  }
  return false;
}

// Deduplicate manifest entries by offset, keeping the LAST entry for each
// offset. This matches the restore reader's last-wins semantics in
// bsafe_manifest_chain.cpp so a sealed manifest hash never disagrees with the
// bytes that would actually be served at restore time.
//
// Duplicates only arise in the resume corner case: SaveBackupStateAtomic
// flushes the resume cursor on a 64 MiB boundary, but manifest lines are
// written per chunk, so a crash after writing a chunk line but before the
// next state save causes those chunks to be re-emitted on resume.
//
// The output preserves the order of FIRST occurrence so the seal hash is
// deterministic regardless of how many times an offset was rewritten.
std::vector<ManifestEntry> CanonicalManifestEntries(
    const std::vector<ManifestEntry>& entries) {
  // Walk once to find the latest entry per offset.
  std::unordered_map<uint64_t, size_t> latestIndex;
  latestIndex.reserve(entries.size());
  for (size_t i = 0; i < entries.size(); ++i) {
    latestIndex[entries[i].off] = i;  // last assignment wins
  }
  // Walk again to emit in first-seen order so the seal is stable.
  std::vector<ManifestEntry> out;
  out.reserve(latestIndex.size());
  std::unordered_set<uint64_t> emitted;
  emitted.reserve(latestIndex.size());
  for (size_t i = 0; i < entries.size(); ++i) {
    uint64_t off = entries[i].off;
    if (!emitted.insert(off).second) continue;
    out.push_back(entries[latestIndex[off]]);
  }
  return out;
}

std::array<uint8_t, 32> ComputeManifestSealV2(const std::vector<ManifestEntry>& entries) {
  // Dedup so a resume that re-emits a small tail still produces the seal hash
  // that verify will reproduce from the same dedup'd entry set.
  auto canonical = CanonicalManifestEntries(entries);
  Sha256Stream s;
  uint8_t buf[8 + 4 + 32];
  for (const auto& e : canonical) {
    // 8 bytes off LE
    for (int i = 0; i < 8; ++i) buf[i] = (uint8_t)((e.off >> (i * 8)) & 0xff);
    // 4 bytes len LE
    for (int i = 0; i < 4; ++i) buf[8 + i] = (uint8_t)((e.len >> (i * 8)) & 0xff);
    // 32 bytes sha
    std::memcpy(buf + 12, e.sha.data(), 32);
    s.Update(buf, sizeof(buf));
  }
  return s.Final();
}

std::string BuildManifestSealV2Line(const std::vector<ManifestEntry>& entries) {
  // Use the same canonical dedup'd set for the entries count and byte total
  // so {entries, bytes, manifest_sha256} are all internally consistent.
  auto canonical = CanonicalManifestEntries(entries);
  uint64_t bytes = 0;
  for (const auto& e : canonical) bytes += e.len;
  // Recompute the hash directly here from the dedup'd set rather than calling
  // ComputeManifestSealV2(entries) (which would dedup again -- correct, but
  // wasteful) to avoid the redundant pass.
  Sha256Stream s;
  uint8_t buf[8 + 4 + 32];
  for (const auto& e : canonical) {
    for (int i = 0; i < 8; ++i) buf[i] = (uint8_t)((e.off >> (i * 8)) & 0xff);
    for (int i = 0; i < 4; ++i) buf[8 + i] = (uint8_t)((e.len >> (i * 8)) & 0xff);
    std::memcpy(buf + 12, e.sha.data(), 32);
    s.Update(buf, sizeof(buf));
  }
  auto dig = s.Final();
  std::ostringstream out;
  out << "{\"seal\":{\"manifest_sha256\":\"" << hex_encode(dig.data(), dig.size())
      << "\",\"entries\":" << (unsigned long long)canonical.size()
      << ",\"bytes\":" << (unsigned long long)bytes
      << ",\"v\":2}}\n";
  return out.str();
}
