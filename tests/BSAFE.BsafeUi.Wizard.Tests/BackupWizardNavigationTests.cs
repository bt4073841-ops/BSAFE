using bsafe_ui.Flows;
using Xunit;

namespace BSAFE.BsafeUi.Wizard.Tests;

/// <summary>
/// Guards the backup wizard breadcrumb step model (coordinator in MainWindow.WizardFlows).
/// </summary>
public sealed class BackupWizardNavigationTests
{
    public static TheoryData<string, int, int> ViewAndSubStepToLogicalStep => new()
    {
        { "intro", 0, BackupWizardNavigation.StepStart },
        { "INTRO", 0, BackupWizardNavigation.StepStart },
        { "destination", 0, BackupWizardNavigation.StepWhere },
        { "LIST", 0, BackupWizardNavigation.StepPlans },
        { "plan", 0, BackupWizardNavigation.StepWhat },
        { "PLAN", 1, BackupWizardNavigation.StepWhen },
        { "list", 0, BackupWizardNavigation.StepPlans },
        { "unknown", 0, BackupWizardNavigation.StepStart },
    };

    [Theory]
    [MemberData(nameof(ViewAndSubStepToLogicalStep))]
    public void GetLogicalStepNumber_maps_view_and_plan_substep(string view, int planSubStep, int expected)
    {
        Assert.Equal(expected, BackupWizardNavigation.GetLogicalStepNumber(view, planSubStep));
    }
}
