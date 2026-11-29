using System.Threading.Tasks;

namespace bsafe_ui.Flows;

public interface IBackupWizardOperations
{
    void RenderPlanListForWizard();

    Task RefreshPlansAsync();

    Task SavePlanAsync();

    Task<bool> AdvanceFromDestinationWizardAsync();

    bool CanAdvanceFromDestinationWizard();

    bool CanAdvanceFromPlanBasics();

    bool CanSavePlanForm();
}
