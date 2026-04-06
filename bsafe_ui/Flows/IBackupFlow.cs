using System.Threading.Tasks;

namespace bsafe_ui.Flows;

public interface IBackupFlow
{
    string CurrentView { get; }

    int PlanWizardSubStep { get; }

    void SetPlanWizardSubStep(int subStep);

    void EnterHome();

    void EnterListView();

    void EnterPlanForm();

    void EnterDestinationView();

    void GoBack();

    Task GoPrimaryAsync();

    void RefreshChrome();

    void UpdatePlanPagesVisibility();
}
