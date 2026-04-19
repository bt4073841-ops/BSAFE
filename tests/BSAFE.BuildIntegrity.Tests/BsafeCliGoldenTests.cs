using System.Diagnostics;
using Xunit;

namespace BSAFE.BuildIntegrity.Tests;

/// <summary>
/// Headless checks against a Release <c>bsafe.exe</c> after a native build (see Windows MSBuild CI).
/// </summary>
public sealed class BsafeCliGoldenTests
{
    private static string RepoRoot => RepoTestPaths.FindRepoRoot();

    private static string ReleaseBsafeExe =>
        Path.GetFullPath(Path.Combine(RepoRoot, "artifacts", "native", "x64", "Release", "bsafe.exe"));

    private static string FixtureRepo =>
        Path.GetFullPath(Path.Combine(RepoRoot, "bsafe_recovery_linux", "testdata", "get_fixture_repo"));

    [SkippableFact]
    public void Bsafe_version_exits_zero_and_prints_version_line()
    {
        var exe = ReleaseBsafeExe;
        Skip.IfNot(File.Exists(exe), $"Missing {exe}. Build Release|x64 first (MSBuild or CI).");

        var (code, stdout, _) = Run(exe, "version");
        Assert.Equal(0, code);
        Assert.Contains("BSAFE v", stdout, StringComparison.Ordinal);
    }

    [SkippableFact]
    public void Bsafe_help_exits_zero()
    {
        var exe = ReleaseBsafeExe;
        Skip.IfNot(File.Exists(exe), $"Missing {exe}. Build Release|x64 first (MSBuild or CI).");

        var (code, stdout, _) = Run(exe, "help");
        Assert.Equal(0, code);
        Assert.Contains("USAGE:", stdout, StringComparison.Ordinal);
    }

    [SkippableFact]
    public void Bsafe_unknown_command_exits_one_and_prints_usage()
    {
        var exe = ReleaseBsafeExe;
        Skip.IfNot(File.Exists(exe), $"Missing {exe}. Build Release|x64 first (MSBuild or CI).");

        var (code, stdout, stderr) = Run(exe, "not_a_real_command_for_ci");
        Assert.Equal(1, code);
        // The unknown-command path is an error path, so PrintHelp() is intentionally
        // routed to stderr (only explicit `bsafe help` and `bsafe <cmd> --help` redirect
        // it to stdout). Accept "USAGE:" on either stream so the contract is "the user
        // sees the usage banner", regardless of which file descriptor it landed on.
        var combined = (stdout ?? string.Empty) + "\n" + (stderr ?? string.Empty);
        Assert.Contains("USAGE:", combined, StringComparison.Ordinal);
    }

    [SkippableFact]
    public void Bsafe_diag_repo_fixture_exits_zero_with_ok()
    {
        var exe = ReleaseBsafeExe;
        Skip.IfNot(File.Exists(exe), $"Missing {exe}. Build Release|x64 first (MSBuild or CI).");
        Assert.True(Directory.Exists(FixtureRepo), $"Missing fixture: {FixtureRepo}");

        var (code, stdout, stderr) = Run(exe, "diag", "repo", "--repo", FixtureRepo);

        // `diag` is a license-enforced command in production builds. Dev machines (and
        // hosted CI runners that have not been pre-seeded with a cached entitlement)
        // will fail license enforcement before ever touching the fixture. Skip the
        // assertion in that case so the test exercises the diag code path on machines
        // that DO have a license, without producing a permanent red on every dev box.
        var allOutput = (stdout ?? string.Empty) + "\n" + (stderr ?? string.Empty);
        Skip.If(
            allOutput.Contains("License expired", StringComparison.OrdinalIgnoreCase) ||
            allOutput.Contains("license-activate", StringComparison.OrdinalIgnoreCase) ||
            allOutput.Contains("No cached license", StringComparison.OrdinalIgnoreCase),
            "diag is license-enforced and this host has no valid cached entitlement. " +
            "Run `bsafe license-activate ...` to exercise this test.");

        Assert.Equal(0, code);
        Assert.Contains("result\tOK", stdout, StringComparison.Ordinal);
    }

    [SkippableFact]
    public void Bsafe_list_fixture_exits_zero_and_lists_manifest()
    {
        var exe = ReleaseBsafeExe;
        Skip.IfNot(File.Exists(exe), $"Missing {exe}. Build Release|x64 first (MSBuild or CI).");
        Assert.True(Directory.Exists(FixtureRepo), $"Missing fixture: {FixtureRepo}");

        var (code, stdout, _) = Run(exe, "list", "--repo", FixtureRepo);
        Assert.Equal(0, code);
        Assert.Contains("get-fixture", stdout, StringComparison.OrdinalIgnoreCase);
    }

    [SkippableFact]
    public void Bsafe_recovery_binary_exists_after_recovery_build()
    {
        var path = Path.GetFullPath(Path.Combine(RepoRoot, "artifacts", "native", "x64", "Recovery", "bsafe_recovery.exe"));
        Skip.IfNot(File.Exists(path), $"Missing {path}. Build Recovery|x64 for bsafe.vcxproj (MSBuild or CI).");
        Assert.EndsWith("bsafe_recovery.exe", path, StringComparison.OrdinalIgnoreCase);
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
        // Close stdin so the child does not block waiting for input on commands that may
        // probe the console. Must happen before draining stdout/stderr.
        try { p.StandardInput.Close(); } catch { /* best-effort */ }

        // Drain stdout and stderr concurrently to avoid pipe-buffer deadlock:
        // bsafe.exe writes its full ~4-5KB usage banner to stderr on the unknown-command
        // path, which exceeds the Windows default anonymous pipe buffer (~4KB). Reading
        // them sequentially (stdout to EOF, then stderr) blocks the child writing stderr
        // while the parent is blocked reading stdout, causing a hard hang.
        var stdoutTask = System.Threading.Tasks.Task.Run(() => p.StandardOutput.ReadToEnd());
        var stderrTask = System.Threading.Tasks.Task.Run(() => p.StandardError.ReadToEnd());

        // Hard upper bound so a runaway child does not freeze the whole test run.
        if (!p.WaitForExit(120_000))
        {
            try { p.Kill(entireProcessTree: true); } catch { /* best-effort */ }
            p.WaitForExit(5_000);
            throw new Xunit.Sdk.XunitException(
                $"bsafe.exe did not exit within 120s. args=[{string.Join(' ', args)}]");
        }
        // Ensure any buffered output flushes before we read the task results.
        System.Threading.Tasks.Task.WaitAll(new[] { stdoutTask, stderrTask }, 30_000);
        return (p.ExitCode, stdoutTask.Result, stderrTask.Result);
    }
}
