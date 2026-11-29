using Xunit;

namespace BSAFE.BuildIntegrity.Tests;

/// <summary>
/// Static contracts for the Manager machine dashboard backup wizard (HTML + JS).
/// Catches accidental removal of wizard shell IDs or split-plan steps without running a browser.
/// </summary>
public sealed class ManagerBackupWizardContractTests
{
    private static readonly string[] RequiredBackupWizardHtmlIds =
    [
        "bkWizardFooter", "bkWizardBackBtn", "bkWizardNextBtn",
        "bkPlanStepWhat", "bkPlanStepWhen", "bkHome", "bkDest", "bkPlanForm", "bkPlanList"
    ];

    private static readonly string[] RequiredBackupWizardJsMarkers =
    [
        "function bkWizardShowStep", "function bkWizardNext", "function bkWizardBack",
        "function bkWizardTryAdvanceDestination", "bkWizardStep",
        "case 4:", "bkPlanStepWhat", "bkPlanStepWhen"
    ];

    [Fact]
    public void Dashboard_backup_panel_has_wizard_shell_and_split_plan_steps()
    {
        var repoRoot = RepoTestPaths.FindRepoRoot();
        var htmlPath = Path.Combine(repoRoot, "bsafe_manager", "static", "dashboard.html");
        Assert.True(File.Exists(htmlPath), $"Expected dashboard at {htmlPath}");
        var html = File.ReadAllText(htmlPath);

        foreach (var id in RequiredBackupWizardHtmlIds)
        {
            Assert.True(
                html.Contains($"id=\"{id}\"", StringComparison.Ordinal) ||
                html.Contains($"id='{id}'", StringComparison.Ordinal),
                $"dashboard.html should define element id `{id}` for the backup wizard.");
        }

        Assert.Contains("bkWizardBack()", html, StringComparison.Ordinal);
        Assert.Contains("bkWizardNext()", html, StringComparison.Ordinal);
    }

    [Fact]
    public void Manager_js_defines_backup_wizard_navigation()
    {
        var repoRoot = RepoTestPaths.FindRepoRoot();
        var jsPath = Path.Combine(repoRoot, "bsafe_manager", "static", "js", "manager.js");
        Assert.True(File.Exists(jsPath), $"Expected manager.js at {jsPath}");
        var js = File.ReadAllText(jsPath);

        foreach (var needle in RequiredBackupWizardJsMarkers)
            Assert.Contains(needle, js, StringComparison.Ordinal);
    }
}
