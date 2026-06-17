#include "cmd_verify.h"

#include "bsafe_common.h"
#include "bsafe_crypto.h"
#include "bsafe_log.h"
#include "bsafe_machine_output.h"
#include "bsafe_repo.h"
#include "bsafe_format.h"
#include "engine_verify.h"
#include "bsafe_net.h"
#include "bsafe_report.h"
#include "bsafe_recovery.h"
#include "cmd_escrow_helpers.h"

#include <iostream>
#include <chrono>
#include <set>

namespace {
struct VerifyReporter final : Engine::Reporter {
  bool machine = false;
  uint64_t lastReported = 0;
  std::chrono::steady_clock::time_point lastHumanStats = std::chrono::steady_clock::now();
  uint64_t lastEta = 0;
  void Progress(uint64_t current, uint64_t total) override {
    // caller already downsampled, but be defensive
    if (current == lastReported) return;
    lastReported = current;
    if (machine) Machine::progress(true, current, total);
    else {
      const uint64_t curMiB = current / (1024ull * 1024ull);
      const uint64_t totMiB = total / (1024ull * 1024ull);
      Log::Info("verify", "Verified: " + std::to_string(curMiB) + " MiB / " + std::to_string(totMiB) + " MiB");
      std::cout << "Verified: " << curMiB << " MiB / " << totMiB << " MiB\n";
    }
  }
  void Phase(const std::string&, uint64_t, uint64_t) override {}
  void Stats(uint64_t avg, uint64_t win, uint64_t eta, uint64_t elapsed) override {
    if (machine) {
      Machine::stats2(true, avg, win, eta, elapsed);
      return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - lastHumanStats < std::chrono::seconds(2) && eta == lastEta) return;
    lastHumanStats = now;
    lastEta = eta;
    const uint64_t winMiB = win / (1024ull * 1024ull);
    std::cout << "Rate: " << winMiB << " MiB/s"
              << " ETA: " << eta << "s"
              << " Elapsed: " << elapsed << "s\n";
  }
};
} // namespace

int cmd_verify(const Args& args) {
  RunReport report;
  report.operation = "verify";
  report.machine = get_stable_machine_id();
  report.startedUtc = narrow(iso_utc_now());
  auto t0 = std::chrono::steady_clock::now();
  std::string activityPlan = args.planName.empty() ? "default" : args.planName;
  const bool skipRepoSideEffects = args.noRepoSideEffects || args.noReg || running_on_winpe();

  // Notify dashboard: verify starting
  if (!args.repo.empty() && !skipRepoSideEffects) {
    activityPlan = Recovery::ResolvePrimaryPlanName(fs::path(args.repo), args.planName);
    report.planName = activityPlan;
    Report::ActivityEvent ae; ae.operation="verify"; ae.status="running";
    ae.machine=report.machine; ae.planName=activityPlan; ae.timestampUtc=report.startedUtc;
    Report::PushActivity(fs::path(args.repo), ae);
  }

  try {
    ConnectIfRequested(args);
    if (args.repo.empty()) throw std::runtime_error(kRepoRequiredMsg);

    fs::path repoRoot(args.repo);
    activityPlan = Recovery::ResolvePrimaryPlanName(repoRoot, args.planName);
    report.planName = activityPlan;

    auto escrowUnlock = CmdEscrow::OpenUnlockIfRequested(args, repoRoot);

    const bool markerEncrypted = IsRepoEncrypted(repoRoot);
    const bool encryptedChunks = RepoHasEncryptedChunksBestEffort(repoRoot);
    if (encryptedChunks && !markerEncrypted) {
      throw std::runtime_error("Repo appears to contain encrypted chunks but repo.encrypted marker is missing or invalid. Repo is inconsistent and cannot be safely verified.");
    }
    std::string passwordSource = args.passwordSource;
    if (markerEncrypted && passwordSource.empty() && !escrowUnlock.has_value()) {
      std::wstring storedPass;
      if (Recovery::GetRepoEncryptPassword(repoRoot.wstring(), storedPass) && !storedPass.empty()) {
        passwordSource = narrow(storedPass);
        SecureZeroMemory(storedPass.data(), storedPass.size() * sizeof(wchar_t));
        Log::Info("verify", "Using encryption password from Windows Credential Manager.");
      }
    }
    if (markerEncrypted && passwordSource.empty() && !escrowUnlock.has_value()) {
      throw std::runtime_error(
        "Repo is encrypted but no decryption key supplied (missing --password). "
        "BSAFE does not prompt. Use --password env:VAR, --password file:path, --password stdin, or --password <literal>, "
        "or offline unlock with --recovery-escrow (--escrow-file) and --recovery-password, or the same passphrase via --password.");
    }

    if (!passwordSource.empty() && PasswordSourceIsLiteral(passwordSource) && IsRepoEncrypted(repoRoot)) {
      Log::Warn("verify", kPasswordCliWarn);
      if (!args.telemetryOutput) std::cerr << kPasswordCliWarn << "\n";
    }

    DecryptionKeyGuard keyGuard;
    const uint8_t* decryptionKey = LoadDecryptionKeyIfNeeded(repoRoot, passwordSource, keyGuard) ? keyGuard.key.data() : nullptr;

    InstallConsoleCancelHandler();

    if (args.verifyPackHashAll) {
      if (args.checkSeal) throw std::runtime_error("--pack-hash-all cannot be used with --check-seal");
      if (args.verifyQuick) throw std::runtime_error("--pack-hash-all cannot be used with --quick");
      if (args.verifyIndexOnly) throw std::runtime_error("--pack-hash-all cannot be used with --index-only");

      if (!args.telemetryOutput) {
        std::wcout << L"Verifying all packs in repo: " << repoRoot.wstring() << L"\n";
      }

      VerifyReporter rep;
      rep.machine = args.telemetryOutput;

      Engine::VerifyPackHashOptions po{};
      po.repoRoot = repoRoot;
      Engine::VerifyPackHashResult pr = Engine::VerifyPacksByTrailerSha256(po, &rep);

      bool failed = (pr.bad != 0);
      Log::Info("verify", "Pack verify complete. OK=" + std::to_string(pr.ok) + " bad=" + std::to_string(pr.bad));
      if (args.telemetryOutput) {
        if (failed) Machine::result_fail(true, "bad_packs=" + std::to_string(pr.bad));
        else Machine::result_ok(true);
        Machine::key(true, "OK", pr.ok);
        if (pr.bad) Machine::key(true, "BAD", pr.bad);
        Machine::key(true, "BYTES", pr.bytesHashed);
      } else {
        std::cout << "Pack verify complete. OK=" << pr.ok << " bad=" << pr.bad << "\n";
      }
      auto t1 = std::chrono::steady_clock::now();
      report.finishedUtc = narrow(iso_utc_now());
      report.durationSeconds = (uint64_t)std::chrono::duration_cast<std::chrono::seconds>(t1 - t0).count();
      report.bytesProcessed = pr.bytesHashed;
      report.chunksOk = pr.ok;
      report.chunksBad = pr.bad;
      report.result = failed ? "failure" : "success";
      if (failed) report.errorMessage = "bad_packs=" + std::to_string(pr.bad);
      if (!skipRepoSideEffects) Report::Submit(repoRoot, report);
      if (!skipRepoSideEffects) {
        Report::ActivityEvent ae; ae.operation="verify"; ae.status=report.result;
        ae.machine=report.machine; ae.planName=activityPlan; ae.timestampUtc=report.finishedUtc;
        Report::PushActivity(repoRoot, ae);
      }
      return failed ? 3 : 0;
    }

    fs::path manifestPath = ResolveManifestPath(repoRoot, args.manifestPath, args.at, args.useLatest);
    if (!args.telemetryOutput) {
      std::wcout << L"Verifying manifest: " << manifestPath.wstring() << L"\n";
    }

    if (args.verifyPackHash) {
      if (args.checkSeal) throw std::runtime_error("--pack-hash cannot be used with --check-seal");
      if (args.verifyQuick) throw std::runtime_error("--pack-hash cannot be used with --quick");
      if (args.verifyIndexOnly) throw std::runtime_error("--pack-hash cannot be used with --index-only");

      // Build list of packs referenced by this manifest (via index lookup).
      ManifestMeta meta = ReadManifestMeta(manifestPath);
      (void)meta;
      std::vector<ManifestEntry> entries;
      ReadManifestEntries(manifestPath, entries);

      IndexReader index(repoRoot);
      std::set<uint32_t> packSet;
      uint64_t missing = 0;
      for (const auto& e : entries) {
        ChunkLoc loc{};
        if (!index.TryGet(e.sha, loc)) { missing++; continue; }
        packSet.insert(loc.packId);
      }
      if (missing != 0) {
        throw std::runtime_error("Manifest references " + std::to_string(missing) + " chunks missing from index; cannot pack-hash reliably");
      }

      std::vector<uint32_t> packIds(packSet.begin(), packSet.end());
      if (!args.telemetryOutput) {
        std::cout << "Packs to verify: " << packIds.size() << "\n";
      }

      VerifyReporter rep;
      rep.machine = args.telemetryOutput;

      Engine::VerifyPackHashOptions po{};
      po.repoRoot = repoRoot;
      po.packIds = std::move(packIds);
      Engine::VerifyPackHashResult pr = Engine::VerifyPacksByTrailerSha256(po, &rep);

      bool failed = (pr.bad != 0);
      Log::Info("verify", "Pack verify complete. OK=" + std::to_string(pr.ok) + " bad=" + std::to_string(pr.bad));
      if (args.telemetryOutput) {
        if (failed) Machine::result_fail(true, "bad_packs=" + std::to_string(pr.bad));
        else Machine::result_ok(true);
        Machine::key(true, "OK", pr.ok);
        if (pr.bad) Machine::key(true, "BAD", pr.bad);
        Machine::key(true, "BYTES", pr.bytesHashed);
      } else {
        std::cout << "Pack verify complete. OK=" << pr.ok << " bad=" << pr.bad << "\n";
      }
      {
        auto t1 = std::chrono::steady_clock::now();
        report.finishedUtc = narrow(iso_utc_now());
        report.durationSeconds = (uint64_t)std::chrono::duration_cast<std::chrono::seconds>(t1 - t0).count();
        report.bytesProcessed = pr.bytesHashed;
        report.chunksOk = pr.ok;
        report.chunksBad = pr.bad;
        report.result = failed ? "failure" : "success";
        if (failed) report.errorMessage = "bad_packs=" + std::to_string(pr.bad);
        if (!skipRepoSideEffects) Report::Submit(repoRoot, report);
      }
      if (!skipRepoSideEffects) {
        Report::ActivityEvent ae; ae.operation="verify"; ae.status=report.result;
        ae.machine=report.machine; ae.planName=activityPlan; ae.timestampUtc=report.finishedUtc;
        Report::PushActivity(repoRoot, ae);
      }
      return failed ? 3 : 0;
    }

    Engine::VerifyOptions opt{};
    opt.repoRoot = repoRoot;
    opt.manifestPath = manifestPath;
    opt.checkSeal = args.checkSeal;
    // Audit W5.3: --quick now also payload-samples; --index-only is the legacy
    // metadata-only mode. Treat them as mutually exclusive at the CLI level.
    if (args.verifyQuick && args.verifyIndexOnly)
      throw std::runtime_error("--quick and --index-only are mutually exclusive");
    opt.quick = args.verifyQuick;
    opt.indexOnly = args.verifyIndexOnly;
    opt.quickSamplePct = args.verifyQuickSamplePct;
    opt.progressEvery = 4096;
    opt.decryptionKey = decryptionKey;
    // CRITICAL: warn loudly that quick/index-only modes are NOT integrity
    // verification. They check metadata and (for --quick) a small payload
    // sample; un-sampled chunk corruption will not be detected. Operators
    // sometimes wire `verify --quick` into automation thinking it is an
    // integrity check; this warning makes the limitation visible in logs.
    if (opt.indexOnly) {
      Log::Warn("verify",
                "--index-only checks metadata only; chunk payloads are NOT read or hashed. "
                "Use full verify (no flags) or `--pack-hash` for integrity validation.");
    } else if (opt.quick) {
      const unsigned pct = opt.quickSamplePct;
      if (pct < 100) {
        Log::Warn("verify",
                  "--quick samples only " + std::to_string(pct) +
                      "% of chunk payloads. Corruption in un-sampled chunks will not be detected. "
                      "Use full verify (no flags) for integrity validation.");
      }
    }

    VerifyReporter rep;
    rep.machine = args.telemetryOutput;
    Engine::VerifyResult r = Engine::VerifyManifest(opt, &rep);

    bool sealBad = r.sealChecked && !r.sealOk;
    bool failed = (r.bad != 0) || sealBad;

    Log::Info("verify", "Verify complete. OK=" + std::to_string(r.ok) + " bad=" + std::to_string(r.bad)
              + " seal_checked=" + (r.sealChecked ? "yes" : "no") + " seal_ok=" + (r.sealOk ? "yes" : "no"));
    if (args.telemetryOutput) {
      if (failed) {
        std::string reason;
        if (r.bad != 0) reason += "bad_blocks=" + std::to_string(r.bad);
        if (sealBad) { if (!reason.empty()) reason += " "; reason += "seal_mismatch"; }
        Machine::result_fail(true, reason);
      } else {
        Machine::result_ok(true);
      }
      Machine::key(true, "OK", r.ok);
      if (r.bad != 0) Machine::key(true, "BAD", r.bad);
      if (r.sealChecked) Machine::key(true, "SEAL_OK", r.sealOk ? "yes" : "no");
      if (r.sampled != 0 || r.sampledBad != 0) {
        Machine::key(true, "SAMPLED", r.sampled);
        Machine::key(true, "SAMPLED_BAD", r.sampledBad);
      }
    } else {
      std::cout << "Verify complete. OK=" << r.ok << " bad=" << r.bad;
      if (r.sealChecked) std::cout << " seal=" << (r.sealOk ? "OK" : "MISMATCH");
      if (r.sampled != 0 || r.sampledBad != 0)
        std::cout << " sampled=" << r.sampled << " sample_bad=" << r.sampledBad;
      std::cout << "\n";
    }
    {
      auto t1 = std::chrono::steady_clock::now();
      report.finishedUtc = narrow(iso_utc_now());
      report.durationSeconds = (uint64_t)std::chrono::duration_cast<std::chrono::seconds>(t1 - t0).count();
      report.chunksOk = r.ok;
      report.chunksBad = r.bad;
      report.manifest = narrow(manifestPath.filename().wstring());
      report.result = failed ? "failure" : "success";
      if (failed) {
        std::string reason;
        if (r.bad != 0) reason += "bad_blocks=" + std::to_string(r.bad);
        if (sealBad) { if (!reason.empty()) reason += " "; reason += "seal_mismatch"; }
        report.errorMessage = reason;
      }
      if (!skipRepoSideEffects) Report::Submit(repoRoot, report);
    }
    if (!skipRepoSideEffects) {
      Report::ActivityEvent ae; ae.operation="verify"; ae.status=report.result;
      ae.machine=report.machine; ae.planName=activityPlan; ae.timestampUtc=report.finishedUtc;
      Report::PushActivity(repoRoot, ae);
    }
    return failed ? 3 : 0;
  } catch (const std::exception& ex) {
    Log::Error("verify", ex.what());
    if (args.telemetryOutput) Machine::result_fail(true, ex.what());
    else std::cerr << "ERROR: " << ex.what() << "\n";
    {
      auto t1 = std::chrono::steady_clock::now();
      report.finishedUtc = narrow(iso_utc_now());
      report.durationSeconds = (uint64_t)std::chrono::duration_cast<std::chrono::seconds>(t1 - t0).count();
      report.result = "failure";
      report.errorMessage = ex.what();
      if (!args.repo.empty() && !skipRepoSideEffects) Report::Submit(fs::path(args.repo), report);
    }
    if (!args.repo.empty() && !skipRepoSideEffects) {
      Report::ActivityEvent ae; ae.operation="verify"; ae.status="failure";
      ae.machine=report.machine; ae.planName=activityPlan; ae.errorMessage=ex.what();
      ae.timestampUtc=report.finishedUtc;
      Report::PushActivity(fs::path(args.repo), ae);
    }
    return 2;
  }
}
