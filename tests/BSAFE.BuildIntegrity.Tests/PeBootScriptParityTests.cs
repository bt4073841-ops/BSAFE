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
        var repoRoot = RepoTestPaths.FindRepoRoot();
        var script = Path.Combine(repoRoot, "tools", "Verify-PeBootScriptParity.ps1");
        Assert.True(File.Exists(script), $"Expected script at: {script}");

        var shell = PowerShellLocator.ResolveExecutable();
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
}
