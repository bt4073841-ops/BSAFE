using System.Threading.Tasks;

namespace bsafe_ui.Flows;

public interface IBackupWizardOperations
{
    void RenderPlanListForWizard();

    Task RefreshPlansAsync();

    Task SavePlanAsync();

    Task SaveDestinationAsync();

    bool CanAdvanceFromPlanBasics();

    bool CanSavePlanForm();

    bool CanSaveDestinationForm();
}
