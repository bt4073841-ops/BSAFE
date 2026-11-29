using Xunit;

namespace BSAFE.BuildIntegrity.Tests;

/// <summary>
/// Ensures the public customer launch checklist exists and companion docs are still present.
/// Shop / licensing-php companions are intentionally out of this tree.
/// </summary>
public sealed class CustomerLaunchDocsTests
{
    private static readonly string[] RequiredLaunchDocMarkers =
    [
        "Customer launch checklist",
        "## A. Trust and release readiness",
        "## B. Product embarrassment-risk scenarios",
        "## C. Extended product checklist",
        "## D. Security verification each release",
        "## E. Automation in CI",
        "## F. Recovery media (hardware)"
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
            Path.Combine(repoRoot, "docs", "developer", "ops", "SECURITY_CHECKLIST.html"),
            Path.Combine(repoRoot, "docs", "operations", "RECOVERY_HARDWARE_VALIDATION.md"),
            Path.Combine(repoRoot, "tools", "Verify-PeBootScriptParity.ps1")
        };

        foreach (var p in required)
            Assert.True(File.Exists(p), $"Linked companion doc or script missing: {p}");
    }
}
