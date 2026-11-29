namespace Bsafe.PeBuilder.Tests;

public sealed class PeBundleLayoutGuardTests : IDisposable
{
    private readonly string _root = Path.Combine(Path.GetTempPath(), "pebundle-" + Guid.NewGuid().ToString("N"));

    public PeBundleLayoutGuardTests()
    {
        Directory.CreateDirectory(Path.Combine(_root, "tools"));
        Directory.CreateDirectory(Path.Combine(_root, "bsafe_ui", "RecoveryMedia"));
        File.WriteAllText(Path.Combine(_root, "tools", "Build-RecoveryIso.ps1"), "#");
        File.WriteAllText(Path.Combine(_root, "tools", "Run-BuildRecoveryIso-Ui.ps1"), "#");
        File.WriteAllText(Path.Combine(_root, "bsafe_ui", "RecoveryMedia", "BootHidden.vbs"), "");
        File.WriteAllText(Path.Combine(_root, "bsafe_ui", "RecoveryMedia", "BootPeCoreFragment.vbs"), "");
    }

    public void Dispose()
    {
        try
        {
            Directory.Delete(_root, recursive: true);
        }
        catch
        {
            /* best effort */
        }
    }

    [Fact]
    public void CollectMissingLayoutIssues_empty_when_bundle_complete()
    {
        var issues = PeBundleLayoutGuard.CollectMissingLayoutIssues(_root);
        Assert.Empty(issues);
    }

    [Fact]
    public void CollectMissingLayoutIssues_reports_missing_core_file()
    {
        File.Delete(Path.Combine(_root, "tools", "Build-RecoveryIso.ps1"));
        var issues = PeBundleLayoutGuard.CollectMissingLayoutIssues(_root);
        Assert.Contains(issues, s => s.Contains("Build script", StringComparison.Ordinal));
    }

    [Fact]
    public void CollectMissingLayoutIssues_accepts_flat_RecoveryMedia()
    {
        var alt = Path.Combine(Path.GetTempPath(), "pebundle-alt-" + Guid.NewGuid().ToString("N"));
        try
        {
            Directory.CreateDirectory(Path.Combine(alt, "tools"));
            Directory.CreateDirectory(Path.Combine(alt, "RecoveryMedia"));
            File.WriteAllText(Path.Combine(alt, "tools", "Build-RecoveryIso.ps1"), "#");
            File.WriteAllText(Path.Combine(alt, "tools", "Run-BuildRecoveryIso-Ui.ps1"), "#");
            File.WriteAllText(Path.Combine(alt, "RecoveryMedia", "BootHidden.vbs"), "");
            File.WriteAllText(Path.Combine(alt, "RecoveryMedia", "BootPeCoreFragment.vbs"), "");

            var issues = PeBundleLayoutGuard.CollectMissingLayoutIssues(alt);
            Assert.Empty(issues);
        }
        finally
        {
            try
            {
                Directory.Delete(alt, recursive: true);
            }
            catch
            {
                /* ignore */
            }
        }
    }
}
