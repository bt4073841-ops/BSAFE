#include "repo_recovery_escrow.h"

#include "bsafe_common.h"
#include "bsafe_crypto.h"
#include "bsafe_recovery.h"
#include "bsafe_repo.h"

#include <fstream>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace {

constexpr size_t kFileHeaderBytes = 8 + 4 + 16 + 4 + 32 + kEncIVBytes + 32 + kEncTagBytes;

static void append_u32_le(std::vector<uint8_t>& buf, uint32_t v) {
  buf.push_back(static_cast<uint8_t>(v & 0xffu));
  buf.push_back(static_cast<uint8_t>((v >> 8) & 0xffu));
  buf.push_back(static_cast<uint8_t>((v >> 16) & 0xffu));
  buf.push_back(static_cast<uint8_t>((v >> 24) & 0xffu));
}

static uint32_t read_u32_le(const uint8_t* p) {
  uint32_t v = 0;
  v |= (uint32_t)p[0];
  v |= (uint32_t)p[1] << 8;
  v |= (uint32_t)p[2] << 16;
  v |= (uint32_t)p[3] << 24;
  return v;
}

static std::vector<uint8_t> read_file_all_binary(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  if (!f) throw std::runtime_error("Cannot read escrow file: " + narrow(p.wstring()));
  f.seekg(0, std::ios::end);
  std::streamoff sz = f.tellg();
  if (sz < 0 || (size_t)sz != kFileHeaderBytes) throw std::runtime_error("Invalid escrow file size.");
  f.seekg(0, std::ios::beg);
  std::vector<uint8_t> buf((size_t)sz);
  f.read(reinterpret_cast<char*>(buf.data()), sz);
  if (!f || f.gcount() != sz)
    throw std::runtime_error("Failed to read escrow file: " + narrow(p.wstring()));
  return buf;
}

} // namespace

namespace bsafe::recovery_escrow {

std::array<uint8_t, 32> RepoBindingHash(const fs::path& repoRoot,
                                        const std::wstring& bindingPathOverrideUtf16) {
  RepoEncryptionParams ep{};
  if (!ReadRepoEncryptionParams(repoRoot, ep))
    throw std::runtime_error("repo.encrypted not found or invalid (binding hash needs repo PBKDF parameters).");

  // If the operator supplies the path string that was used at escrow-create
  // time (typically the "Credential-normalized repo key" line from
  // recovery_kit.txt), normalize it the same way and use it instead of the
  // current repo root. Otherwise re-derive from the current path.
  std::wstring norm = bindingPathOverrideUtf16.empty()
                          ? Recovery::NormalizeRepoRootCredKeyUtf16(repoRoot.wstring())
                          : Recovery::NormalizeRepoRootCredKeyUtf16(bindingPathOverrideUtf16);
  std::string pu = narrow(norm);

  std::vector<uint8_t> buf;
  buf.reserve(ep.salt.size() + 4 + pu.size());
  buf.insert(buf.end(), ep.salt.begin(), ep.salt.end());
  append_u32_le(buf, ep.iterations);
  buf.insert(buf.end(), pu.begin(), pu.end());
  return sha256_bytes(buf.data(), buf.size());
}

void CreateEscrowFile(const fs::path& repoRoot, const std::array<uint8_t, 32>& repoKey,
                      const std::string& recoverySecretUtf8, const fs::path& outFilePath,
                      uint32_t escrowIterations) {
  if (recoverySecretUtf8.size() < 8) throw std::runtime_error("Recovery passphrase must be at least 8 characters.");
  if (escrowIterations < 50000u || escrowIterations > 20'000'000u)
    throw std::runtime_error("Escrow PBKDF2 iteration count out of allowed range.");

  std::array<uint8_t, 32> binding = RepoBindingHash(repoRoot);

  std::vector<uint8_t> escrowSalt(16);
  fill_random(escrowSalt.data(), escrowSalt.size());
  auto escrowWrapKey = derive_key_pbkdf2_sha256(recoverySecretUtf8.c_str(), recoverySecretUtf8.size(), escrowSalt.data(),
                                                escrowSalt.size(), escrowIterations);

  std::array<uint8_t, kEncIVBytes> iv{};
  std::array<uint8_t, kEncTagBytes> tag{};
  fill_random(iv.data(), iv.size());
  std::array<uint8_t, 32> cipher{};
  if (!aes256_gcm_encrypt(escrowWrapKey.data(), iv.data(), repoKey.data(), repoKey.size(), cipher.data(), tag.data())) {
    SecureZeroMemory(escrowWrapKey.data(), escrowWrapKey.size());
    throw std::runtime_error("AES-GCM encrypt (escrow) failed.");
  }
  SecureZeroMemory(escrowWrapKey.data(), escrowWrapKey.size());

  static constexpr char kMagic[8] = {'B', 'S', 'F', 'R', 'K', 'E', '1', '\0'};

  ensure_parent_dir(outFilePath);
  std::vector<uint8_t> outBuf;
  outBuf.reserve(kFileHeaderBytes);
  outBuf.insert(outBuf.end(), kMagic, kMagic + 8);
  append_u32_le(outBuf, kFormatVersion);
  outBuf.insert(outBuf.end(), escrowSalt.begin(), escrowSalt.end());
  append_u32_le(outBuf, escrowIterations);
  outBuf.insert(outBuf.end(), binding.begin(), binding.end());
  outBuf.insert(outBuf.end(), iv.begin(), iv.end());
  outBuf.insert(outBuf.end(), cipher.begin(), cipher.end());
  outBuf.insert(outBuf.end(), tag.begin(), tag.end());

  std::ofstream f(outFilePath, std::ios::binary | std::ios::trunc);
  if (!f) throw std::runtime_error("Cannot write escrow file: " + narrow(outFilePath.wstring()));
  f.write(reinterpret_cast<const char*>(outBuf.data()), static_cast<std::streamsize>(outBuf.size()));
  if (!f) throw std::runtime_error("Write escrow file failed.");
}

std::array<uint8_t, 32> UnwrapEscrowFile(const fs::path& repoRoot, const fs::path& escrowFilePath,
                                         const std::string& recoverySecretUtf8,
                                         const std::wstring& bindingPathOverrideUtf16) {
  if (recoverySecretUtf8.size() < 8) throw std::runtime_error("Recovery passphrase must be at least 8 characters.");

  std::vector<uint8_t> blob = read_file_all_binary(escrowFilePath);
  static constexpr char kMagic[8] = {'B', 'S', 'F', 'R', 'K', 'E', '1', '\0'};
  if (blob.size() < 8 || memcmp(blob.data(), kMagic, 8) != 0) throw std::runtime_error("Not a BSFRKE1 escrow file.");
  uint32_t ver = read_u32_le(blob.data() + 8);
  if (ver != kFormatVersion) throw std::runtime_error("Unsupported escrow format version.");

  const uint8_t* escrowSalt = blob.data() + 12;
  uint32_t escrowIterations = read_u32_le(blob.data() + 28);
  if (escrowIterations < 50000u || escrowIterations > 20'000'000u)
    throw std::runtime_error("Escrow PBKDF2 iteration count in file is invalid.");

  const uint8_t* fileBinding = blob.data() + 32;
  std::array<uint8_t, 32> expectBind = RepoBindingHash(repoRoot, bindingPathOverrideUtf16);
  if (memcmp(fileBinding, expectBind.data(), 32) != 0) {
    if (bindingPathOverrideUtf16.empty()) {
      throw std::runtime_error(
          "Escrow binding mismatch: file was not created for this repo path/repo.encrypted parameters "
          "(or repo was re-keyed without a fresh escrow file). If this repo was relocated, re-run with "
          "--escrow-binding-repo-path \"<value from recovery_kit.txt 'Credential-normalized repo key'>\".");
    }
    throw std::runtime_error(
        "Escrow binding mismatch even with --escrow-binding-repo-path: ensure the override matches the "
        "agent's original 'Credential-normalized repo key' verbatim and that repo.encrypted has not been "
        "re-keyed since the escrow was created.");
  }

  auto escrowWrapKey = derive_key_pbkdf2_sha256(recoverySecretUtf8.c_str(), recoverySecretUtf8.size(),
                                                escrowSalt, 16u, escrowIterations);

  const uint8_t* iv = blob.data() + 64;
  const uint8_t* cipher = blob.data() + 64 + kEncIVBytes;
  const uint8_t* tag = blob.data() + 64 + kEncIVBytes + 32;
  std::array<uint8_t, 32> plain{};
  bool ok =
      aes256_gcm_decrypt(escrowWrapKey.data(), iv, cipher, 32, tag, plain.data());
  SecureZeroMemory(escrowWrapKey.data(), escrowWrapKey.size());
  if (!ok) throw std::runtime_error("Escrow decrypt failed (wrong recovery passphrase or corrupt file).");
  return plain;
}

UnlockScope::UnlockScope(const fs::path& repoRoot, const fs::path& escrowFilePath,
                         const std::string& recoverySecretUtf8,
                         const std::wstring& bindingPathOverrideUtf16) {
  std::array<uint8_t, 32> k =
      UnwrapEscrowFile(repoRoot, escrowFilePath, recoverySecretUtf8, bindingPathOverrideUtf16);
  Recovery::PushRepoDecryptKeyOverride(k.data());
  SecureZeroMemory(k.data(), k.size());
  installed_ = true;
}

UnlockScope::~UnlockScope() {
  if (installed_) Recovery::ClearRepoDecryptKeyOverride();
}

UnlockScope::UnlockScope(UnlockScope&& o) noexcept : installed_(o.installed_) {
  o.installed_ = false;
}

UnlockScope& UnlockScope::operator=(UnlockScope&& o) noexcept {
  if (this != &o) {
    if (installed_) Recovery::ClearRepoDecryptKeyOverride();
    installed_ = o.installed_;
    o.installed_ = false;
  }
  return *this;
}

void ExportRecoveryKit(const fs::path& repoRoot, const fs::path& outDirectory, const std::string& operatorLabel) {
  ensure_dir(outDirectory);

  std::ostringstream body;
  body << "# BSAFE recovery kit metadata (no cryptographic secrets).\n";
  body << "# Generated UTC: " << narrow(iso_utc_now()) << "\n";
  body << "# Operator/system label: " << operatorLabel << "\n\n";

  body << "## Repo filesystem path (as passed to BSAFE)\n";
  body << narrow(repoRoot.wstring()) << "\n\n";

  body << "## Credential-normalized repo key (CredManRepoEncrypt normalization / escrow binding suffix)\n";
  body << narrow(Recovery::NormalizeRepoRootCredKeyUtf16(repoRoot.wstring())) << "\n\n";

  RepoEncryptionParams ep{};
  bool haveEp = ReadRepoEncryptionParams(repoRoot, ep);
  body << "## repo.encrypted (public PBKDF parameters)\n";
  if (haveEp) {
    body << "salt_hex\t" << hex_encode(ep.salt.data(), ep.salt.size()) << "\n";
    body << "iterations\t" << ep.iterations << "\n";
  } else {
    body << "not_present_or_invalid\n";
  }
  body << "\n";

  body << "## Latest snapshot pointer\n";
  std::wstring latest = Recovery::ReadLatestFromBst(repoRoot);
  if (latest.empty()) body << "(unavailable_or_repo_database_not_readable_plaintext_latest)\n\n";
  else body << narrow(latest) << "\n\n";

  body << "## Runbooks\n";
  body << "- Decrypt BST / chunks with escrow: --recovery-escrow or --escrow-file <path>, with --recovery-password or the same passphrase via --password.\n";
  body << "- Create or rotate escrow offline file: recovery-kit escrow-create .\n";

  fs::path outTxt = outDirectory / "recovery_kit.txt";
  std::ofstream wf(outTxt, std::ios::binary | std::ios::trunc);
  if (!wf) throw std::runtime_error("Cannot write " + narrow(outTxt.wstring()));
  std::string s = body.str();
  wf.write(s.data(), static_cast<std::streamsize>(s.size()));
  if (!wf) throw std::runtime_error("Write recovery_kit.txt failed.");
}

} // namespace bsafe::recovery_escrow
