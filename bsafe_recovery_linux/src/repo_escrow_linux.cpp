#include "repo_escrow_linux.hpp"

#include "sha256_linux.hpp"

#include <cstring>
#include <fstream>
#include <stdexcept>
#include <type_traits>
#include <vector>

namespace bsafe::recovery_escrow_linux {

namespace {

constexpr size_t kEncIVBytes = 12;
constexpr size_t kEncTagBytes = 16;
constexpr size_t kFileHeaderBytes = 8 + 4 + 16 + 4 + 32 + kEncIVBytes + 32 + kEncTagBytes;
constexpr uint32_t kFormatVersion = 1u;

// C++17: path::u8string() is typically std::string. C++20: may be std::u8string; normalize to std::string (UTF-8 bytes).
std::string path_utf8_from_path(const std::filesystem::path& p) {
  auto u = p.lexically_normal().u8string();
#if defined(__cpp_char8_t)
  if constexpr (std::is_same_v<std::remove_cv_t<decltype(u)>, std::u8string>) {
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
  }
#endif
  return u;
}

void append_u32_le(std::vector<uint8_t>& buf, uint32_t v) {
  buf.push_back(static_cast<uint8_t>(v & 0xffu));
  buf.push_back(static_cast<uint8_t>((v >> 8) & 0xffu));
  buf.push_back(static_cast<uint8_t>((v >> 16) & 0xffu));
  buf.push_back(static_cast<uint8_t>((v >> 24) & 0xffu));
}

uint32_t read_u32_le(const uint8_t* p) {
  uint32_t v = 0;
  v |= (uint32_t)p[0];
  v |= (uint32_t)p[1] << 8;
  v |= (uint32_t)p[2] << 16;
  v |= (uint32_t)p[3] << 24;
  return v;
}

std::vector<uint8_t> read_file_all_binary(const std::filesystem::path& p) {
  std::ifstream f(p, std::ios::binary);
  if (!f) throw std::runtime_error("Cannot read escrow file: " + p.string());
  f.seekg(0, std::ios::end);
  std::streamoff sz = f.tellg();
  if (sz < 0 || static_cast<size_t>(sz) != kFileHeaderBytes)
    throw std::runtime_error("Invalid escrow file size (expected BSFRKE1 v1 header).");
  f.seekg(0, std::ios::beg);
  std::vector<uint8_t> buf(static_cast<size_t>(sz));
  f.read(reinterpret_cast<char*>(buf.data()), sz);
  if (!f || f.gcount() != sz) throw std::runtime_error("Failed to read escrow file: " + p.string());
  return buf;
}

} // namespace

std::string NormalizeRepoRootCredKeyUtf8(std::string_view pathUtf8) {
  if (pathUtf8.empty()) return "";
  std::filesystem::path p = std::filesystem::u8path(pathUtf8);
  std::string s = path_utf8_from_path(p);
  for (char& c : s) {
    if (c == '/') c = '\\';
  }
  while (s.size() > 1u && (s.back() == '\\' || s.back() == '/')) s.pop_back();
  for (char& c : s) {
    unsigned char u = static_cast<unsigned char>(c);
    if (u >= 'A' && u <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
  }
  return s;
}

static std::string binding_suffix_from_repo_root(const std::filesystem::path& repoRoot) {
  return NormalizeRepoRootCredKeyUtf8(path_utf8_from_path(repoRoot));
}

std::array<uint8_t, 32> RepoBindingHash(const std::filesystem::path& repoRoot,
                                        const std::string& bindingPathOverrideUtf8) {
  bsafe::repo_crypto::RepoEncryptionParams ep{};
  if (!bsafe::repo_crypto::ReadRepoEncryptionParams(repoRoot, ep))
    throw std::runtime_error("repo.encrypted not found or invalid (escrow binding needs repo PBKDF parameters).");

  std::string suffix =
      bindingPathOverrideUtf8.empty() ? binding_suffix_from_repo_root(repoRoot)
                                     : NormalizeRepoRootCredKeyUtf8(bindingPathOverrideUtf8);

  std::vector<uint8_t> buf;
  buf.reserve(ep.salt.size() + 4 + suffix.size());
  buf.insert(buf.end(), ep.salt.begin(), ep.salt.end());
  append_u32_le(buf, ep.iterations);
  buf.insert(buf.end(), suffix.begin(), suffix.end());
  return bsafe::sha256::hash_bytes(buf.data(), buf.size());
}

std::array<uint8_t, 32> UnwrapEscrowFile(const std::filesystem::path& repoRoot,
                                         const std::filesystem::path& escrowFilePath,
                                         const std::string& recoverySecretUtf8,
                                         const std::string& bindingPathOverrideUtf8) {
#ifndef BSAFE_HAVE_OPENSSL
  (void)repoRoot;
  (void)escrowFilePath;
  (void)recoverySecretUtf8;
  (void)bindingPathOverrideUtf8;
  throw std::runtime_error("Escrow unlock requires OpenSSL; rebuild bsafe-recovery with OpenSSL enabled.");
#else
  if (recoverySecretUtf8.size() < 8) throw std::runtime_error("Recovery passphrase must be at least 8 characters.");

  std::vector<uint8_t> blob = read_file_all_binary(escrowFilePath);
  static constexpr char kMagic[8] = {'B', 'S', 'F', 'R', 'K', 'E', '1', '\0'};
  if (blob.size() < 8 || std::memcmp(blob.data(), kMagic, 8) != 0)
    throw std::runtime_error("Not a BSFRKE1 escrow file.");
  uint32_t ver = read_u32_le(blob.data() + 8);
  if (ver != kFormatVersion) throw std::runtime_error("Unsupported escrow format version.");

  const uint8_t* escrowSalt = blob.data() + 12;
  uint32_t escrowIterations = read_u32_le(blob.data() + 28);
  if (escrowIterations < 50000u || escrowIterations > 20'000'000u)
    throw std::runtime_error("Escrow PBKDF2 iteration count in file is invalid.");

  const uint8_t* fileBinding = blob.data() + 32;
  std::array<uint8_t, 32> expectBind = RepoBindingHash(repoRoot, bindingPathOverrideUtf8);
  if (std::memcmp(fileBinding, expectBind.data(), 32) != 0) {
    throw std::runtime_error(
        "Escrow binding mismatch: file was not created for this repo path/repo.encrypted parameters "
        "(or repo was re-keyed without a fresh escrow file). If the repo moved or --repo is a different "
        "path string than on the machine that created the escrow, pass --escrow-binding-repo-path with "
        "the \"Credential-normalized repo key\" line from recovery_kit.txt.");
  }

  auto escrowWrapKey = bsafe::repo_crypto::DeriveKeyPbkdf2Sha256(
      recoverySecretUtf8.c_str(), recoverySecretUtf8.size(), escrowSalt, 16u, escrowIterations);

  const uint8_t* iv = blob.data() + 64;
  const uint8_t* cipher = blob.data() + 64 + kEncIVBytes;
  const uint8_t* tag = blob.data() + 64 + kEncIVBytes + 32;
  std::array<uint8_t, 32> plain{};
  bool ok = bsafe::repo_crypto::Aes256GcmDecrypt(escrowWrapKey.data(), iv, cipher, 32, tag, plain.data());
  bsafe::repo_crypto::SecureZero(escrowWrapKey.data(), escrowWrapKey.size());
  if (!ok) throw std::runtime_error("Escrow decrypt failed (wrong recovery passphrase or corrupt file).");
  return plain;
#endif
}

} // namespace bsafe::recovery_escrow_linux
