using System.Diagnostics;
using Xunit;

namespace BSAFE.BuildIntegrity.Tests;

/// <summary>
/// Black-box guard rails for the strict-by-default safety hardening.
///
/// These tests use the headless <c>bsafe.exe</c> built by the Windows MSBuild
/// CI step (Release|x64) plus the in-tree <c>get_fixture_repo</c> read-only
/// fixture. They are <see cref="SkippableFactAttribute"/>-gated so a developer
/// without a Release build can still run the rest of the suite.
///
/// Coverage:
///   * B1: <c>gc --dry-run</c> with <c>--keep-latest 1</c> on a one-snapshot
///     repo never lists the only manifest for deletion (regression for the
///     "keepLatest counted full paths" bug).
///   * B2: <c>gc</c> rejects <c>--keep-days 0</c> with a non-zero exit.
///   * B3: <c>gc</c> with an over-aggressive policy on a one-snapshot repo
///     still leaves the snapshot in place unless <c>--allow-empty-repo</c> is
///     passed (never-delete-last-snapshot guard).
///   * C2: <c>restore</c> default behaviour verifies per-chunk SHAs (we just
///     check the help text advertises <c>--no-verify-chunks</c> as the opt-out
///     so users discover the new default).
///   * C3: <c>restore</c> rejects partial restores by default unless the
///     caller passes <c>--allow-partial</c> (help text mentions both flags).
///   * C5: <c>restore-vhdx</c> refuses to overwrite an existing target unless
///     <c>--force</c> is supplied (help text contract).
///
/// D1/D2/D5/D7 exercise the manager HTTP/WS surface and a live token store,
/// which is out of scope for this CLI-only golden suite. They are covered by
/// inline asserts in <c>bsafe_manager/src/main.cpp</c> and the per-component
/// dev tests in that project.
/// </summary>
public sealed class BsafeStrictDefaultsTests
{
    private static string RepoRoot => RepoTestPaths.FindRepoRoot();

    private static string ReleaseBsafeExe =>
        Path.GetFullPath(Path.Combine(RepoRoot, "artifacts", "native", "x64", "Release", "bsafe.exe"));

    private static string FixtureRepo =>
        Path.GetFullPath(Path.Combine(RepoRoot, "bsafe_recovery_linux", "testdata", "get_fixture_repo"));

    [SkippableFact]
    public void Gc_dry_run_with_keepLatest_1_never_deletes_the_only_manifest()
    {
        var exe = ReleaseBsafeExe;
        Skip.IfNot(File.Exists(exe), $"Missing {exe}. Build Release|x64 first.");
        Assert.True(Directory.Exists(FixtureRepo), $"Missing fixture: {FixtureRepo}");

        var (code, stdout, stderr) = Run(exe, "gc", "--repo", FixtureRepo, "--keep-latest", "1", "--dry-run");

        // Either ok exit, or a soft-error if the fixture is read-only; the
        // critical contract is "no manifest is listed for deletion".
        var combined = stdout + "\n" + stderr;
        Assert.DoesNotContain("delete manifest get-fixture.bsm", combined, StringComparison.OrdinalIgnoreCase);
        Assert.DoesNotContain("would delete get-fixture.bsm", combined, StringComparison.OrdinalIgnoreCase);

        // Exit code 0 or 2 (validation) is fine; 1 (corruption) would be a regression.
        Assert.True(code == 0 || code == 2, $"Unexpected gc exit code {code}. stdout=\n{stdout}\nstderr=\n{stderr}");
    }

    [SkippableFact]
    public void Gc_with_keepDays_0_is_rejected()
    {
        var exe = ReleaseBsafeExe;
        Skip.IfNot(File.Exists(exe), $"Missing {exe}. Build Release|x64 first.");
        Assert.True(Directory.Exists(FixtureRepo), $"Missing fixture: {FixtureRepo}");

        var (code, stdout, stderr) = Run(exe, "gc", "--repo", FixtureRepo, "--keep-days", "0", "--dry-run");

        Assert.NotEqual(0, code);
        var combined = stdout + "\n" + stderr;
        Assert.True(
            combined.Contains("keep-days", StringComparison.OrdinalIgnoreCase) ||
            combined.Contains("retention", StringComparison.OrdinalIgnoreCase),
            $"Expected validation error mentioning keep-days/retention. stdout=\n{stdout}\nstderr=\n{stderr}");
    }

    [SkippableFact]
    public void Gc_never_deletes_the_only_snapshot_without_allow_empty_repo()
    {
        var exe = ReleaseBsafeExe;
        Skip.IfNot(File.Exists(exe), $"Missing {exe}. Build Release|x64 first.");
        Assert.True(Directory.Exists(FixtureRepo), $"Missing fixture: {FixtureRepo}");

        // keep-latest 0 is the most aggressive policy. Without --allow-empty-repo
        // the "never delete the last snapshot" guard must keep get-fixture.bsm.
        var (_, stdout, stderr) = Run(exe, "gc", "--repo", FixtureRepo, "--keep-latest", "0", "--dry-run");
        var combined = stdout + "\n" + stderr;

        // The guard message and the manifest filename should NOT both appear in
        // a "would delete" context. The simplest assertion: the planned
        // deletion list doesn't include the only manifest.
        Assert.DoesNotContain("delete manifest get-fixture.bsm", combined, StringComparison.OrdinalIgnoreCase);
        Assert.DoesNotContain("would delete get-fixture.bsm", combined, StringComparison.OrdinalIgnoreCase);
    }

    [SkippableFact]
    public void Restore_help_documents_strict_defaults_and_opt_outs()
    {
        var exe = ReleaseBsafeExe;
        Skip.IfNot(File.Exists(exe), $"Missing {exe}. Build Release|x64 first.");

        // C2 and C3: the restore command must surface the strict defaults so
        // users discover that they need to opt out (--no-verify-chunks for
        // C2, --allow-partial for C3) instead of silently getting the old
        // permissive behaviour.
        var (_, stdout, _) = Run(exe, "help", "restore");
        var help = stdout;
        Assert.Contains("--no-verify-chunks", help, StringComparison.OrdinalIgnoreCase);
        Assert.Contains("--allow-partial", help, StringComparison.OrdinalIgnoreCase);
    }

    [SkippableFact]
    public void Restore_vhdx_help_documents_force_flag_for_overwrite()
    {
        var exe = ReleaseBsafeExe;
        Skip.IfNot(File.Exists(exe), $"Missing {exe}. Build Release|x64 first.");

        // C5: restore-vhdx must require --force (or use CREATE_NEW). The
        // help output must mention --force so operators know how to opt
        // into overwrite.
        var (_, stdout, _) = Run(exe, "help", "restore-vhdx");
        Assert.Contains("--force", stdout, StringComparison.OrdinalIgnoreCase);
    }

    private static (int Code, string StdOut, string StdErr) Run(string exe, params string[] args)
    {
        var psi = new ProcessStartInfo
        {
            FileName = exe,
            UseShellExecute = false,
            RedirectStandardInput = true,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            CreateNoWindow = true,
            WorkingDirectory = RepoRoot
        };
        foreach (var a in args)
            psi.ArgumentList.Add(a);

        using var p = Process.Start(psi);
        Assert.NotNull(p);
        try { p.StandardInput.Close(); } catch { /* best-effort */ }

        // See BsafeCliGoldenTests.Run for the rationale: bsafe.exe writes a multi-KB
        // usage banner to stderr on several command paths (unknown command, --help that
        // falls through to PrintHelp, etc.). Sequential ReadToEnd of stdout then stderr
        // deadlocks against the Windows pipe buffer; drain both concurrently instead.
        var stdoutTask = System.Threading.Tasks.Task.Run(() => p.StandardOutput.ReadToEnd());
        var stderrTask = System.Threading.Tasks.Task.Run(() => p.StandardError.ReadToEnd());

        if (!p.WaitForExit(120_000))
        {
            try { p.Kill(entireProcessTree: true); } catch { /* best-effort */ }
            p.WaitForExit(5_000);
            throw new Xunit.Sdk.XunitException(
                $"bsafe.exe did not exit within 120s. args=[{string.Join(' ', args)}]");
        }
        System.Threading.Tasks.Task.WaitAll(new[] { stdoutTask, stderrTask }, 30_000);
        return (p.ExitCode, stdoutTask.Result, stderrTask.Result);
    }
}
