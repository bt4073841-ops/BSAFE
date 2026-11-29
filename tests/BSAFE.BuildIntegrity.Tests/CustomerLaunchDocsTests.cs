using Xunit;

namespace BSAFE.BuildIntegrity.Tests;

/// <summary>
/// Ensures the merged customer launch checklist exists and companion docs are still present.
/// </summary>
public sealed class CustomerLaunchDocsTests
{
    private static readonly string[] RequiredLaunchDocMarkers =
    [
        "Customer launch checklist",
        "## A. Trust and commercial readiness",
        "## B. Licensing portal (production)",
        "## C. Money path:",
        "## D. Top embarrassment-risk scenarios",
        "## E. Extended product checklist",
        "## F. Security verification each release",
        "## G. Automation in CI",
        "## H. Recovery media (hardware)"
    ];

    [Fact]
    public void Customer_launch_checklist_exists_and_has_expected_sections()
    {
        var repoRoot = RepoTestPaths.FindRepoRoot();
        var path = Path.Combine(repoRoot, "docs", "operations", "CUSTOMER_LAUNCH_CHECKLIST.md");
        Assert.True(File.Exists(path), $"Expected checklist at: {path}");

        var text = File.ReadAllText(path);
        foreach (var marker in RequiredLaunchDocMarkers)
        {
            Assert.True(
                text.Contains(marker, StringComparison.Ordinal),
                $"CUSTOMER_LAUNCH_CHECKLIST.md should contain `{marker}`.");
        }
    }

    [Fact]
    public void Customer_launch_checklist_companion_docs_exist()
    {
        var repoRoot = RepoTestPaths.FindRepoRoot();
        var required = new[]
        {
            Path.Combine(repoRoot, "docs", "developer", "RELEASE_READINESS.md"),
            Path.Combine(repoRoot, "docs", "developer", "licensing-php", "GO_LIVE_CHECKLIST.md"),
            Path.Combine(repoRoot, "docs", "developer", "ops", "RUNTIME_SMOKE_CHECKLIST.html"),
            Path.Combine(repoRoot, "docs", "developer", "ops", "SECURITY_CHECKLIST.html"),
            Path.Combine(repoRoot, "docs", "operations", "RECOVERY_HARDWARE_VALIDATION.md"),
            Path.Combine(repoRoot, "tools", "Verify-PeBootScriptParity.ps1")
        };

        foreach (var p in required)
            Assert.True(File.Exists(p), $"Linked companion doc or script missing: {p}");
    }
}
