using System.Threading.Tasks;

namespace bsafe_ui.Flows;

public interface IRecoverFlow
{
    int CurrentStep { get; }

    void ShowStep(int step);

    void GoBack();

    Task GoPrimaryAsync();

    void RefreshChrome();
}
