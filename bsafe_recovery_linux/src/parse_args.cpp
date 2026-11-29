#include "parse_args.h"

#include <cstdint>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

uint64_t parse_size_bytes_utf8(const std::string& s) {
  if (s.empty()) throw std::runtime_error("Empty size value");
  size_t idx = 0;
  while (idx < s.size() && (s[idx] == ' ' || s[idx] == '\t')) ++idx;
  const size_t start = idx;
  while (idx < s.size() && s[idx] >= '0' && s[idx] <= '9') ++idx;
  if (idx == start) throw std::runtime_error("Invalid size: " + s);
  unsigned long long v = std::stoull(s.substr(start, idx - start), nullptr, 10);
  while (idx < s.size() && (s[idx] == ' ' || s[idx] == '\t')) ++idx;
  uint64_t mult = 1;
  if (idx < s.size()) {
    char c = s[idx];
    if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    if (c == 'K')
      mult = 1024ull;
    else if (c == 'M')
      mult = 1024ull * 1024ull;
    else if (c == 'G')
      mult = 1024ull * 1024ull * 1024ull;
    else if (c == 'T')
      mult = 1024ull * 1024ull * 1024ull * 1024ull;
    else
      throw std::runtime_error("Invalid size suffix (use K/M/G/T): " + s);
    ++idx;
  }
  if (idx != s.size()) throw std::runtime_error("Invalid size: " + s);
  if (v > UINT64_MAX / mult) throw std::runtime_error("Size overflow: " + s);
  return static_cast<uint64_t>(v) * mult;
}

} // namespace

bool ArgvHasTelemetryFlag(int argc, char** argv) {
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--telemetry") == 0) return true;
  }
  return false;
}

static std::string norm_volume(std::string v) {
  if (v.size() >= 3 && (v[2] == '\\' || v[2] == '/')) v = v.substr(0, 2);
  if (v.size() != 2 || v[1] != ':') throw std::runtime_error("--volume must be like C:");
  if (v[0] >= 'a' && v[0] <= 'z') v[0] = (char)(v[0] - 'a' + 'A');
  return v;
}

LinuxRecoveryArgs ParseLinuxArgs(int argc, char** argv) {
  LinuxRecoveryArgs a;
  if (argc < 2) {
    a.help = true;
    return a;
  }
  a.cmd = argv[1];

  for (int i = 2; i < argc; ++i) {
    std::string k = argv[i];
    auto need = [&](const char* name) -> std::string {
      if (i + 1 >= argc) throw std::runtime_error(std::string("Missing value for ") + name);
      return std::string(argv[++i]);
    };

    if (k == "--help" || k == "-h") a.help = true;
    else if (k == "--telemetry") a.telemetry = true;
    else if (k == "--repo") a.repo = need("--repo");
    else if (k == "--volume") a.filterVolume = norm_volume(need("--volume"));
    else if (k == "--list-disks") a.listDisks = true;
    else if (k == "--manifest") a.manifestArg = need("--manifest");
    else if (k == "--at") a.atPrefix = need("--at");
    else if (k == "--latest") a.useLatest = true;
    else if (k == "--disk-manifest") a.diskManifestArg = need("--disk-manifest");
    else if (k == "--list-dir") a.listDir = true;
    else if (k == "--path") a.pathArg = need("--path");
    else if (k == "--out") a.outPath = need("--out");
    else if (k == "--password") a.passwordSource = need("--password");
    else if (k == "--recovery-escrow" || k == "--escrow-file") {
      a.recoveryEscrowOptionGiven = true;
      std::string p = need(k.c_str());
      while (!p.empty() && (p.back() == ' ' || p.back() == '\t')) p.pop_back();
      size_t lead = 0;
      while (lead < p.size() && (p[lead] == ' ' || p[lead] == '\t')) ++lead;
      if (lead) p.erase(0, lead);
      if (p.empty()) {
        throw std::runtime_error(std::string("Empty path for ") + k + " (escrow file path is required).");
      }
      a.recoveryEscrowPath = std::move(p);
    }
    else if (k == "--recovery-password") a.recoveryPasswordSource = need("--recovery-password");
    else if (k == "--escrow-binding-repo-path") a.escrowBindingRepoPath = need("--escrow-binding-repo-path");
    else if (k == "--best-effort") a.bestEffort = true;
    else if (k == "--out-size") a.outSizeBytes = parse_size_bytes_utf8(need("--out-size"));
    else if (k == "--extra-free") a.extraFreeBytes = parse_size_bytes_utf8(need("--extra-free"));
    else if (k == "--restore-workers") {
      std::string w = need("--restore-workers");
      a.restoreWorkers = static_cast<uint32_t>(std::stoul(w, nullptr, 10));
    } else if (k == "--restore-pack-order")
      a.restorePackOrder = true;
    else if (k == "--i-know-this-will-erase-the-disk")
      a.iKnowThisWillEraseTheDisk = true;
    else if (k == "--format")
      a.format = need("--format");
    else if (k == "--quick")
      a.verifyQuick = true;
    else if (k == "--check-seal")
      a.verifyCheckSeal = true;
    else throw std::runtime_error("Unknown option: " + k);
  }

  if (!a.escrowBindingRepoPath.empty() && a.recoveryEscrowPath.empty()) {
    throw std::runtime_error("--escrow-binding-repo-path requires --recovery-escrow or --escrow-file.");
  }
  if (!a.recoveryPasswordSource.empty() && a.recoveryEscrowPath.empty()) {
    throw std::runtime_error("--recovery-password requires --recovery-escrow or --escrow-file.");
  }

  return a;
}

void PrintLinuxRecoveryHelp() {
  std::cout
      <<          "bsafe-recovery (Linux) - recovery subset; see docs/developer/bsafe/RECOVERY_LINUX_PORT.md\n"
         "\n"
         "Encrypted repos: use --password for the agent repo passphrase, or --recovery-escrow / --escrow-file\n"
         "with the recovery-kit .bsescrow. The escrow envelope is --recovery-password when set; otherwise\n"
         "--password is used as the envelope (not PBKDF of the original repo passphrase).\n"
         "\n"
         "Usage:\n"
         "  bsafe-recovery list --repo <path> [--manifest <file.bsm|.bdm>|--at <prefix>|--latest]\n"
         "                      [--volume C:] [--list-disks] [--telemetry]\n"
         "  bsafe-recovery list-disk-volumes --repo <path> --disk-manifest <file.bdm> [--telemetry]\n"
         "  bsafe-recovery repo-preview --repo <path>\n"
         "  bsafe-recovery browse --repo <path> (--manifest|--at|--latest) --list-dir [--path \\\\dir]\n"
         "      [--password ...] [--recovery-escrow|--escrow-file <.bsescrow>] [--recovery-password ...]\n"
         "      [--escrow-binding-repo-path <utf8>] [--best-effort] [--telemetry]\n"
         "      (if the .bscat catalog is missing, walks the volume's NTFS MFT to build one\n"
         "       on demand and persists it under repo/manifests/catalogs/ for next time;\n"
         "       credentials required iff the repo is encrypted: --password or escrow file + envelope passphrase)\n"
         "  bsafe-recovery get --repo <path> (--manifest|--at|--latest) --path \\\\file --out <local>\n"
         "      [--password ... | --recovery-escrow|--escrow-file <.bsescrow> [--recovery-password ...]] [--best-effort]\n"
         "  bsafe-recovery restore --repo <path> (--manifest|--at|--latest|--disk-manifest <file.bdm>) --out <image|/dev/...>\n"
         "      [--format raw|vhd|vhd-dynamic|vhdx|vhdx-dynamic] (default: from --out extension, else raw)\n"
         "      [--out-size <bytes|NK|NM|NG|NT>] [--extra-free <size>] [--restore-workers N] [--restore-pack-order]\n"
         "      [--password ... | --recovery-escrow|--escrow-file ... [--recovery-password ...]] [--best-effort]\n"
         "      [--i-know-this-will-erase-the-disk] (required for block devices)\n"
         "  bsafe-recovery verify --repo <path> (--manifest|--at|--latest) [--quick] [--check-seal]\n"
         "      [--password ... | --recovery-escrow|--escrow-file ... [--recovery-password ...]]\n"
         "  bsafe-recovery version [--telemetry]\n"
         "  bsafe-recovery help\n";
}
