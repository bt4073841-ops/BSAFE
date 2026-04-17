using System.Diagnostics;
using Xunit;

namespace BSAFE.BuildIntegrity.Tests;

/// <summary>
/// Non-destructive checks on <c>tools/Build-RecoveryIso.ps1</c> and its satellite files (no ADK, no copype).
/// </summary>
public sealed class BuildRecoveryIsoScriptTests
{
    private static string RepoRoot => RepoTestPaths.FindRepoRoot();

    [Fact]
    public void Build_RecoveryIso_ps1_parses_without_errors()
    {
        var script = Path.Combine(RepoRoot, "tools", "Build-RecoveryIso.ps1");
        Assert.True(File.Exists(script), $"Expected: {script}");

        var shell = PowerShellLocator.ResolveExecutable();
        Assert.True(shell != null, "PowerShell not found.");

        var psi = new ProcessStartInfo
        {
            FileName = shell,
            UseShellExecute = false,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            WorkingDirectory = RepoRoot
        };
        psi.Environment["BSAFE_PARSE_SCRIPT"] = Path.GetFullPath(script);
        psi.ArgumentList.Add("-NoProfile");
        psi.ArgumentList.Add("-ExecutionPolicy");
        psi.ArgumentList.Add("Bypass");
        psi.ArgumentList.Add("-Command");
        psi.ArgumentList.Add(
            "$f = $env:BSAFE_PARSE_SCRIPT; $tok=$null; $errs=$null; " +
            "[void][System.Management.Automation.Language.Parser]::ParseFile($f, [ref]$tok, [ref]$errs); " +
            "if ($errs -and $errs.Count -gt 0) { $errs | ForEach-Object { $_.Message }; exit 1 }; exit 0");

        using var p = Process.Start(psi);
        Assert.NotNull(p);
        var stdout = p.StandardOutput.ReadToEnd();
        var stderr = p.StandardError.ReadToEnd();
        p.WaitForExit();
        Assert.True(
            p.ExitCode == 0,
            $"Parser exit {p.ExitCode}. stdout:{Environment.NewLine}{stdout}{Environment.NewLine}stderr:{Environment.NewLine}{stderr}");
    }

    [Fact]
    public void Run_BuildRecoveryIso_Ui_ps1_parses_without_errors()
    {
        var script = Path.Combine(RepoRoot, "tools", "Run-BuildRecoveryIso-Ui.ps1");
        Assert.True(File.Exists(script), $"Expected: {script}");

        var shell = PowerShellLocator.ResolveExecutable();
        Assert.True(shell != null, "PowerShell not found.");

        var psi = new ProcessStartInfo
        {
            FileName = shell,
            UseShellExecute = false,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            WorkingDirectory = RepoRoot
        };
        psi.Environment["BSAFE_PARSE_SCRIPT"] = Path.GetFullPath(script);
        psi.ArgumentList.Add("-NoProfile");
        psi.ArgumentList.Add("-ExecutionPolicy");
        psi.ArgumentList.Add("Bypass");
        psi.ArgumentList.Add("-Command");
        psi.ArgumentList.Add(
            "$f = $env:BSAFE_PARSE_SCRIPT; $tok=$null; $errs=$null; " +
            "[void][System.Management.Automation.Language.Parser]::ParseFile($f, [ref]$tok, [ref]$errs); " +
            "if ($errs -and $errs.Count -gt 0) { $errs | ForEach-Object { $_.Message }; exit 1 }; exit 0");

        using var p = Process.Start(psi);
        Assert.NotNull(p);
        var stdout = p.StandardOutput.ReadToEnd();
        var stderr = p.StandardError.ReadToEnd();
        p.WaitForExit();
        Assert.True(
            p.ExitCode == 0,
            $"Parser exit {p.ExitCode}. stdout:{Environment.NewLine}{stdout}{Environment.NewLine}stderr:{Environment.NewLine}{stderr}");
    }

    [Fact]
    public void Build_RecoveryIso_companion_files_present()
    {
        var tools = Path.Combine(RepoRoot, "tools");
        Assert.True(File.Exists(Path.Combine(tools, "Build-RecoveryIso.ps1")));
        Assert.True(File.Exists(Path.Combine(tools, "Run-BuildRecoveryIso-Ui.ps1")));
        Assert.True(File.Exists(Path.Combine(tools, "Verify-PeBootScriptParity.ps1")));
        Assert.True(File.Exists(Path.Combine(tools, "recovery-pe", "BSAFE-PE-Drivers-README.txt")));
    }

    [Fact]
    public void Build_RecoveryIso_declares_skip_source_build_switch()
    {
        var script = Path.Combine(RepoRoot, "tools", "Build-RecoveryIso.ps1");
        var text = File.ReadAllText(script);
        Assert.Contains("SkipSourceBuild", text, StringComparison.Ordinal);
        Assert.Contains("param(", text, StringComparison.OrdinalIgnoreCase);
    }

    [Fact]
    public void Build_RecoveryIso_pe_builder_Adk_forwarding_parameters_stay_in_sync()
    {
        var script = File.ReadAllText(Path.Combine(RepoRoot, "tools", "Build-RecoveryIso.ps1"));
        var main = File.ReadAllText(Path.Combine(RepoRoot, "bsafe_pe_builder", "MainWindow.xaml.cs"));
        Assert.Contains("$BsafeAdkCopypeCmd", script, StringComparison.Ordinal);
        Assert.Contains("$BsafeAdkMakeWinPeMediaCmd", script, StringComparison.Ordinal);
        Assert.Contains("-BsafeAdkCopypeCmd", main, StringComparison.Ordinal);
        Assert.Contains("-BsafeAdkMakeWinPeMediaCmd", main, StringComparison.Ordinal);
        Assert.Contains("$RecoveryIsoPath", script, StringComparison.Ordinal);
        Assert.Contains("-RecoveryIsoPath", main, StringComparison.Ordinal);
    }
}
