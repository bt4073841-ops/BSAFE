#include "cmd_pe_recovery_gui.h"

#include "args.h"
#include "bsafe_common.h"
#include "bsafe_format.h"
#include "bsafe_net.h"
#include "bsafe_recovery.h"
#include "bsafe_report.h"
#include "bsafe_repo.h"
#include "cmd_escrow_helpers.h"

#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <regex>
#include <sstream>

namespace {

std::string json_escape_str(const std::string& s) {
  std::string o;
  o.reserve(s.size() + 8);
  for (unsigned char c : s) {
    switch (c) {
      case '"':
        o += "\\\"";
        break;
      case '\\':
        o += "\\\\";
        break;
      case '\b':
        o += "\\b";
        break;
      case '\f':
        o += "\\f";
        break;
      case '\n':
        o += "\\n";
        break;
      case '\r':
        o += "\\r";
        break;
      case '\t':
        o += "\\t";
        break;
      default:
        if (c < 0x20) {
          static const char* hx = "0123456789abcdef";
          o += "\\u00";
          o.push_back(hx[c >> 4]);
          o.push_back(hx[c & 0xf]);
        } else {
          o.push_back(static_cast<char>(c));
        }
        break;
    }
  }
  return o;
}

std::string trunc_utf8(const std::string& s, size_t maxBytes) {
  if (s.size() <= maxBytes) return s;
  return s.substr(0, maxBytes) + "...";
}

bool repo_path_reachable_after_connect(const fs::path& repoRoot) {
  std::error_code ec;
  return fs::exists(repoRoot, ec) && fs::is_directory(repoRoot, ec);
}

}  // namespace

int cmd_repo_preview(const Args& args) {
  try {
    ConnectIfRequested(args);
    if (args.repo.empty()) throw std::runtime_error(kRepoRequiredMsg);

    fs::path repoRoot(args.repo);
    if (!repo_path_reachable_after_connect(repoRoot)) {
      std::cout << "{\"ok\":false,\"error\":\"" << json_escape_str(
                       "cannot reach repo path (for UNC, use --connect, --user, and --pass)") << "\"}\n";
      return 2;
    }

    // Honor --recovery-escrow / --escrow-file so the PE recovery UI (and any
    // operator running this command at the CLI) can preview encrypted repos
    // when only the offline escrow + recovery passphrase are available.
    // The unlock installs a process-wide repo decrypt key override that the
    // bse / chunk read paths pick up automatically; it tears down when the
    // optional<UnlockScope> goes out of scope at function exit.
    std::optional<bsafe::recovery_escrow::UnlockScope> escrowUnlock;
    try {
      escrowUnlock = CmdEscrow::OpenUnlockIfRequested(args, repoRoot);
    } catch (const std::exception& ex) {
      std::cout << "{\"ok\":false,\"error\":\"" << json_escape_str(std::string("escrow unlock failed: ") + ex.what())
                << "\"}\n";
      return 2;
    }

    std::ostringstream j;
    auto add = [&j](const char* key, const std::string& val) {
      if (val.empty()) return;
      j << ",\"" << key << "\":\"" << json_escape_str(val) << '"';
    };

    j << "{\"ok\":true";
    Recovery::MachineDetails d;
    if (Recovery::LoadDetailsFromRepo(repoRoot, d)) {
      add("computerName", narrow(d.computerName));
      add("dnsHostName", narrow(d.dnsHostName));
      add("systemVolume", narrow(d.systemVolume));
      add("volumes", trunc_utf8(narrow(d.volumes), 500));
      add("captureTimeIso", narrow(d.captureTimeIso));
      add("latestManifestFile", narrow(d.latestManifest));
      if (!d.latestManifest.empty()) {
        try {
          fs::path manPath = RepoManifestsDir(repoRoot) / fs::path(d.latestManifest).filename();
          ManifestMeta m = ReadManifestMeta(manPath);
          add("latestVolume", m.volume);
          add("latestFs", m.fs);
          add("latestTs", m.ts);
          add("latestMachine", m.machine);
        } catch (...) {
        }
      }
    }

    uint32_t manifestCount = 0;
    uint32_t diskManifestCount = 0;
    std::error_code ec;
    fs::path manDir = RepoManifestsDir(repoRoot);
    if (fs::exists(manDir, ec)) {
      for (const auto& de : fs::directory_iterator(manDir, ec)) {
        if (ec) break;
        if (de.is_regular_file(ec) && de.path().extension() == ".bsm")
          ++manifestCount;
      }
    }
    fs::path disksDir = RepoDisksDir(repoRoot);
    if (fs::exists(disksDir, ec)) {
      for (const auto& de : fs::directory_iterator(disksDir, ec)) {
        if (ec) break;
        if (de.is_regular_file(ec) && de.path().extension() == ".bdm")
          ++diskManifestCount;
      }
    }
    add("manifestCount", std::to_string(manifestCount));
    add("diskManifestCount", std::to_string(diskManifestCount));

    RunReport lastRun;
    if (Report::ReadLastRunFromBst(repoRoot, lastRun)) {
      add("lastOp", lastRun.operation);
      add("lastResult", lastRun.result);
      add("lastStarted", lastRun.startedUtc);
      add("lastFinished", lastRun.finishedUtc);
      add("lastDuration", std::to_string(lastRun.durationSeconds));
      if (!lastRun.errorMessage.empty())
        add("lastError", lastRun.errorMessage);
    }

    j << "}\n";
    std::cout << j.str();
    return 0;
  } catch (const std::exception& ex) {
    std::cout << "{\"ok\":false,\"error\":\"" << json_escape_str(ex.what()) << "\"}\n";
    return 2;
  }
}

int cmd_list_disk_volumes(const Args& args) {
  try {
    ConnectIfRequested(args);
    if (args.repo.empty()) throw std::runtime_error(kRepoRequiredMsg);
    if (args.diskManifestPath.empty()) throw std::runtime_error("--disk-manifest is required");

    fs::path repoRoot(args.repo);
    if (!repo_path_reachable_after_connect(repoRoot)) {
      return 2;
    }

    // See cmd_repo_preview for rationale: list-disk-volumes calls
    // ManifestUniqueStoredBytes which loads bsm/bse + reads chunks via the
    // index; without escrow unlock the per-volume "backupStored" column
    // silently collapses to zero on encrypted repos.
    std::optional<bsafe::recovery_escrow::UnlockScope> escrowUnlock;
    try {
      escrowUnlock = CmdEscrow::OpenUnlockIfRequested(args, repoRoot);
    } catch (...) {
      return 2;
    }

    fs::path safeBdm = fs::path(args.diskManifestPath).filename();
    if (safeBdm.empty() || safeBdm.native() == L"." || safeBdm.native() == L"..") return 2;
    std::wstring bdmExt = safeBdm.extension().wstring();
    if (bdmExt.empty() || _wcsicmp(bdmExt.c_str(), L".bdm") != 0) return 2;
    fs::path bdmPath = RepoDisksDir(repoRoot) / safeBdm;

    std::error_code ec;
    if (!fs::exists(bdmPath, ec)) return 2;

    std::ifstream f(bdmPath, std::ios::binary);
    std::string txt((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    // Keep in sync with .bdm writer (cmd_backup_disk): optional partition_role and extent_fingerprint before manifest.
    std::regex volRg(
        "\\{\\s*\"volume\"\\s*:\\s*\"([^\"]*)\"\\s*,"
        "\\s*\"fs\"\\s*:\\s*\"([^\"]*)\"\\s*,"
        "\\s*\"start\"\\s*:\\s*([0-9]+)\\s*,"
        "\\s*\"length\"\\s*:\\s*([0-9]+)\\s*,"
        "\\s*(?:\"partition_role\"\\s*:\\s*\"([^\"]*)\"\\s*,)?"
        "\\s*(?:\"extent_fingerprint\"\\s*:\\s*\"([^\"]*)\"\\s*,)?"
        "\\s*\"manifest\"\\s*:\\s*\"([^\"]*)\"\\s*\\}");
    auto it = std::sregex_iterator(txt.begin(), txt.end(), volRg);
    auto end = std::sregex_iterator();
    std::ostringstream out;
    std::unique_ptr<IndexReader> idx;
    try {
      idx = std::make_unique<IndexReader>(repoRoot);
    } catch (...) {
    }
    for (; it != end; ++it) {
      std::string manifest = (*it)[7].str();
      fs::path mp(manifest);
      fs::path bsmSafe = mp.filename();
      if (bsmSafe.empty() || bsmSafe.native() == L"." || bsmSafe.native() == L"..") continue;
      std::wstring bsmExt = bsmSafe.extension().wstring();
      if (bsmExt.empty() || _wcsicmp(bsmExt.c_str(), L".bsm") != 0) continue;
      std::string bsmName = bsmSafe.string();
      std::string volume = (*it)[1].str();
      std::string fsType = (*it)[2].str();
      std::string start = (*it)[3].str();
      std::string length = (*it)[4].str();
      std::string role = (*it)[5].str();
      uint64_t sizeBytes = 0;
      fs::path manPath = RepoManifestsDir(repoRoot) / bsmName;
      try {
        ManifestMeta m = ReadManifestMeta(manPath);
        sizeBytes = m.size;
      } catch (...) {
        try {
          sizeBytes = std::stoull(length);
        } catch (...) {
          sizeBytes = 0;
        }
      }
      uint64_t backupStored = 0;
      std::error_code ecMan;
      if (idx && fs::exists(manPath, ecMan)) {
        try {
          backupStored = ManifestUniqueStoredBytes(repoRoot, manPath, idx.get());
        } catch (...) {
        }
      }
      out << "VOL\t" << bsmName << "\t" << volume << "\t" << fsType << "\t" << role << "\t" << start << "\t" << sizeBytes << "\t"
          << backupStored << "\n";
    }
    std::cout << out.str();
    return 0;
  } catch (...) {
    return 2;
  }
}
