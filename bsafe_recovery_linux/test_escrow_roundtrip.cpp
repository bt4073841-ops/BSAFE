// Self-test: build BSFRKE1 v1 escrow with repo crypto helpers, then UnwrapEscrowFile (OpenSSL builds only).

#include "repo_crypto_linux.hpp"
#include "repo_escrow_linux.hpp"
#include "repo_paths.hpp"

#include <array>
#include <cstdint>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

void append_u32_le(std::vector<uint8_t>& buf, uint32_t v) {
  buf.push_back(static_cast<uint8_t>(v & 0xffu));
  buf.push_back(static_cast<uint8_t>((v >> 8) & 0xffu));
  buf.push_back(static_cast<uint8_t>((v >> 16) & 0xffu));
  buf.push_back(static_cast<uint8_t>((v >> 24) & 0xffu));
}

void write_repo_encrypted_v2(const fs::path& repoRoot) {
  fs::create_directories(bsafe::repo::RepoManifestsDir(repoRoot));
  std::ofstream f(bsafe::repo::RepoEncryptedMarkerPath(repoRoot), std::ios::binary | std::ios::trunc);
  if (!f) throw std::runtime_error("write repo.encrypted");
  constexpr uint8_t kVer = 2;
  std::array<uint8_t, 16> salt{};
  for (size_t i = 0; i < salt.size(); ++i) salt[i] = static_cast<uint8_t>(i + 1);
  uint32_t iterations = 200000;
  f.write(reinterpret_cast<const char*>(&kVer), 1);
  f.write(reinterpret_cast<const char*>(salt.data()), salt.size());
  f.write(reinterpret_cast<const char*>(&iterations), sizeof(iterations));
  if (!f) throw std::runtime_error("write repo.encrypted failed");
}

void write_bsfrke1_file(const fs::path& escrowPath, const fs::path& repoRoot, const std::string& bindingOverrideUtf8,
                        const std::array<uint8_t, 32>& chunkKey, const char* recoveryPw, size_t recoveryPwLen,
                        uint32_t escrowIterations) {
  static constexpr char kMagic[8] = {'B', 'S', 'F', 'R', 'K', 'E', '1', '\0'};
  static constexpr uint32_t kFmt = 1u;

  std::array<uint8_t, 16> escrowSalt{};
  for (size_t i = 0; i < escrowSalt.size(); ++i) escrowSalt[i] = static_cast<uint8_t>(0x30 + (i & 0xf));

  auto wrapKey = bsafe::repo_crypto::DeriveKeyPbkdf2Sha256(recoveryPw, recoveryPwLen, escrowSalt.data(),
                                                             escrowSalt.size(), escrowIterations);

  std::array<uint8_t, 12> iv{};
  for (size_t i = 0; i < iv.size(); ++i) iv[i] = static_cast<uint8_t>(7 + i);

  std::array<uint8_t, 32> cipher{};
  std::array<uint8_t, 16> tag{};
  if (!bsafe::repo_crypto::Aes256GcmEncrypt(wrapKey.data(), iv.data(), chunkKey.data(), chunkKey.size(), cipher.data(),
                                           tag.data())) {
    bsafe::repo_crypto::SecureZero(wrapKey.data(), wrapKey.size());
    throw std::runtime_error("Aes256GcmEncrypt escrow payload failed");
  }
  bsafe::repo_crypto::SecureZero(wrapKey.data(), wrapKey.size());

  std::array<uint8_t, 32> binding = bsafe::recovery_escrow_linux::RepoBindingHash(repoRoot, bindingOverrideUtf8);

  std::vector<uint8_t> out;
  out.insert(out.end(), kMagic, kMagic + 8);
  append_u32_le(out, kFmt);
  out.insert(out.end(), escrowSalt.begin(), escrowSalt.end());
  append_u32_le(out, escrowIterations);
  out.insert(out.end(), binding.begin(), binding.end());
  out.insert(out.end(), iv.begin(), iv.end());
  out.insert(out.end(), cipher.begin(), cipher.end());
  out.insert(out.end(), tag.begin(), tag.end());

  std::ofstream wf(escrowPath, std::ios::binary | std::ios::trunc);
  if (!wf) throw std::runtime_error("open escrow out");
  wf.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size()));
  if (!wf) throw std::runtime_error("write escrow");
}

} // namespace

int main() {
#ifndef BSAFE_HAVE_OPENSSL
  std::cerr << "SKIP: OpenSSL not enabled for this build.\n";
  return 0;
#else
  try {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    fs::path tmp = fs::temp_directory_path() / ("bsafe_escrow_selftest_" + std::to_string(stamp));
    fs::path repo = tmp / "repo";
    fs::path escrowFile = tmp / "kit.bsescrow";
    struct Clean {
      fs::path p;
      ~Clean() {
        if (p.empty()) return;
        std::error_code ec;
        fs::remove_all(p, ec);
      }
    } clean{tmp};

    fs::create_directories(repo);
    write_repo_encrypted_v2(repo);

    const std::string bindingOverride = "e:\\selftest\\escrow-repo";
    std::array<uint8_t, 32> chunkKey{};
    for (size_t i = 0; i < chunkKey.size(); ++i) chunkKey[i] = static_cast<uint8_t>(i ^ 0x5au);

    const char* goodPw = "unittest1!";
    constexpr uint32_t escrowIt = 60000u; // above BSFRKE1 50k minimum; keep CI fast
    write_bsfrke1_file(escrowFile, repo, bindingOverride, chunkKey, goodPw, std::strlen(goodPw), escrowIt);

    if (fs::file_size(escrowFile) != 124) {
      std::cerr << "FAIL: escrow file size " << fs::file_size(escrowFile) << "\n";
      return 1;
    }

    std::array<uint8_t, 32> unwrapped =
        bsafe::recovery_escrow_linux::UnwrapEscrowFile(repo, escrowFile, std::string(goodPw), bindingOverride);
    if (unwrapped != chunkKey) {
      std::cerr << "FAIL: unwrapped key mismatch\n";
      return 1;
    }

    try {
      bsafe::recovery_escrow_linux::UnwrapEscrowFile(repo, escrowFile, "badpass9!", bindingOverride);
      std::cerr << "FAIL: wrong password should throw\n";
      return 1;
    } catch (const std::runtime_error&) {
    }

    try {
      bsafe::recovery_escrow_linux::UnwrapEscrowFile(repo, escrowFile, std::string(goodPw), "x:\\wrong\\binding");
      std::cerr << "FAIL: wrong binding should throw\n";
      return 1;
    } catch (const std::runtime_error&) {
    }

    std::cout << "OK escrow BSFRKE1 round-trip\n";
    return 0;
  } catch (const std::exception& ex) {
    std::cerr << "FAIL: " << ex.what() << "\n";
    return 1;
  }
#endif
}
