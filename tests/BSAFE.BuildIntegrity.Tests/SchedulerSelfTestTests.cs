using System.Diagnostics;
using Xunit;

namespace BSAFE.BuildIntegrity.Tests;

/// <summary>
/// Audit W10.1 (3.1 P2): regression coverage for the BSAFE scheduler's
/// schedule arithmetic.
///
/// The audit flagged "Scheduler uses GetLocalTime, no DST or sleep/resume
/// regression tests". The real risk is that a refactor in
/// <c>bsafe_service/src/service_main.cpp</c> silently breaks the catch-up
/// window (e.g. flips a strict <c>&gt;</c> to <c>&gt;=</c>) and customers
/// either get a missed nightly backup that doesn't reappear, or a stale
/// plan firing hours after its slot when the laptop wakes up. Both have
/// happened to other backup vendors and both are fail-quiet.
///
/// The C++ side now ships a deterministic <c>--self-test-scheduler</c>
/// entry point that runs the live <c>compute_next_run_utc</c> /
/// <c>get_due_schedule_slot</c> helpers against synthetic SYSTEMTIME
/// inputs (DST boundaries, exact-minute, late-but-inside-window,
/// late-and-outside-window, before-slot, weekly day mismatch, month
/// rollover). This .NET test just runs the binary and asserts exit zero;
/// the actual assertions live next to the helpers they protect.
///
/// Skipped automatically when <c>bsafe_service.exe</c> is not built (so a
/// non-Windows or no-MSBuild lane keeps running the rest of the suite).
/// </summary>
public sealed class SchedulerSelfTestTests
{
    private static string RepoRoot => RepoTestPaths.FindRepoRoot();

    private static string ServiceExe =>
        Path.GetFullPath(Path.Combine(RepoRoot, "artifacts", "native", "x64", "Release", "bsafe_service.exe"));

    [SkippableFact]
    public void Scheduler_self_test_passes()
    {
        Skip.IfNot(File.Exists(ServiceExe), $"Missing {ServiceExe}. Build Release|x64 first.");

        var psi = new ProcessStartInfo
        {
            FileName = ServiceExe,
            UseShellExecute = false,
            RedirectStandardInput = true,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            CreateNoWindow = true,
            WorkingDirectory = RepoRoot,
        };
        psi.ArgumentList.Add("--self-test-scheduler");

        using var p = Process.Start(psi);
        Assert.NotNull(p);
        try { p.StandardInput.Close(); } catch { /* best-effort */ }

        // Drain stdout / stderr concurrently to avoid the same pipe-buffer
        // deadlock the CLI golden tests document.
        var stdoutTask = Task.Run(() => p!.StandardOutput.ReadToEnd());
        var stderrTask = Task.Run(() => p!.StandardError.ReadToEnd());

        if (!p!.WaitForExit(60_000))
        {
            try { p.Kill(entireProcessTree: true); } catch { /* best-effort */ }
            p.WaitForExit(5_000);
            throw new Xunit.Sdk.XunitException("bsafe_service.exe --self-test-scheduler did not exit within 60s.");
        }
        Task.WaitAll(new[] { stdoutTask, stderrTask }, 30_000);

        var combined = stdoutTask.Result + "\n" + stderrTask.Result;
        Assert.True(p.ExitCode == 0,
            $"Scheduler self-test failed (exit {p.ExitCode}). Output:\n{combined}");
        // Belt-and-braces: the C++ side prints "[scheduler self-test] OK"
        // on success. If exit was 0 but the banner is missing we treat
        // that as a regression too (e.g. the flag silently became a no-op).
        Assert.Contains("[scheduler self-test] OK", combined, StringComparison.Ordinal);
    }
}
