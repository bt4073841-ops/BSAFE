using System.Diagnostics;
using Xunit;

namespace BSAFE.BuildIntegrity.Tests;

/// <summary>
/// Ensures <c>BootHidden.vbs</c> stays aligned with <c>BootPeCoreFragment.vbs</c> via the same script ISO builds run first.
/// </summary>
public sealed class PeBootScriptParityTests
{
    [Fact]
    public void Verify_PeBootScriptParity_ps1_exits_zero()
    {
        var repoRoot = FindRepoRoot();
        var script = Path.Combine(repoRoot, "tools", "Verify-PeBootScriptParity.ps1");
        Assert.True(File.Exists(script), $"Expected script at: {script}");

        var shell = ResolvePowerShellExecutable();
        Assert.True(
            shell != null,
            "PowerShell not found (tried PATH for pwsh, then Windows powershell.exe). Install PowerShell or run this test on Windows.");

        var psi = new ProcessStartInfo
        {
            FileName = shell,
            UseShellExecute = false,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            WorkingDirectory = repoRoot
        };
        psi.ArgumentList.Add("-NoProfile");
        psi.ArgumentList.Add("-ExecutionPolicy");
        psi.ArgumentList.Add("Bypass");
        psi.ArgumentList.Add("-File");
        psi.ArgumentList.Add(script);
        psi.ArgumentList.Add("-RepoRoot");
        psi.ArgumentList.Add(repoRoot);

        using var p = Process.Start(psi);
        Assert.NotNull(p);
        var stdout = p.StandardOutput.ReadToEnd();
        var stderr = p.StandardError.ReadToEnd();
        p.WaitForExit();

        Assert.True(
            p.ExitCode == 0,
            $"Verify-PeBootScriptParity.ps1 exited {p.ExitCode}. stdout:{Environment.NewLine}{stdout}{Environment.NewLine}stderr:{Environment.NewLine}{stderr}");
    }

    private static string FindRepoRoot()
    {
        var dir = new DirectoryInfo(AppContext.BaseDirectory);
        while (dir != null)
        {
            var sln = Path.Combine(dir.FullName, "BSAFE.sln");
            if (File.Exists(sln))
                return dir.FullName;
            dir = dir.Parent;
        }

        throw new InvalidOperationException(
            "Could not find BSAFE.sln above the test output directory. Run tests from the repo (e.g. dotnet test tests/BSAFE.BuildIntegrity.Tests).");
    }

    private static string? ResolvePowerShellExecutable()
    {
        if (TryPathExecutable("pwsh", out var pwsh))
            return pwsh;
        if (OperatingSystem.IsWindows())
        {
            var winPs = Path.Combine(
                Environment.GetFolderPath(Environment.SpecialFolder.System),
                "WindowsPowerShell",
                "v1.0",
                "powershell.exe");
            if (File.Exists(winPs))
                return winPs;
        }

        if (TryPathExecutable("powershell", out var ps))
            return ps;

        return null;
    }

    private static bool TryPathExecutable(string name, out string fullPath)
    {
        fullPath = "";
        var pathVar = Environment.GetEnvironmentVariable("PATH");
        if (string.IsNullOrEmpty(pathVar))
            return false;

        var ext = OperatingSystem.IsWindows() ? ".exe" : "";
        foreach (var raw in pathVar.Split(Path.PathSeparator, StringSplitOptions.RemoveEmptyEntries))
        {
            var dir = raw.Trim('"');
            if (string.IsNullOrEmpty(dir))
                continue;
            var candidate = Path.Combine(dir, name + ext);
            if (File.Exists(candidate))
            {
                fullPath = candidate;
                return true;
            }
        }

        return false;
    }
}
