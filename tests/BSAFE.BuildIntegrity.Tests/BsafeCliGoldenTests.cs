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

        var (code, stdout, _) = Run(exe, "not_a_real_command_for_ci");
        Assert.Equal(1, code);
        Assert.Contains("USAGE:", stdout, StringComparison.Ordinal);
    }

    [SkippableFact]
    public void Bsafe_diag_repo_fixture_exits_zero_with_ok()
    {
        var exe = ReleaseBsafeExe;
        Skip.IfNot(File.Exists(exe), $"Missing {exe}. Build Release|x64 first (MSBuild or CI).");
        Assert.True(Directory.Exists(FixtureRepo), $"Missing fixture: {FixtureRepo}");

        var (code, stdout, _) = Run(exe, "diag", "repo", "--repo", FixtureRepo);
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
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            WorkingDirectory = RepoRoot
        };
        foreach (var a in args)
            psi.ArgumentList.Add(a);

        using var p = Process.Start(psi);
        Assert.NotNull(p);
        var stdout = p.StandardOutput.ReadToEnd();
        var stderr = p.StandardError.ReadToEnd();
        p.WaitForExit();
        return (p.ExitCode, stdout, stderr);
    }
}
