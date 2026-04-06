using System.Threading.Tasks;

namespace bsafe_ui.Flows;

/// <summary>Recover wizard step navigation, breadcrumb, and footer chrome.</summary>
public interface IRecoverFlow
{
    int CurrentStep { get; }

    void ShowStep(int step);

    void GoBack();

    Task GoPrimaryAsync();

    /// <summary>Recompute breadcrumb and footer for <see cref="CurrentStep"/>.</summary>
    void RefreshChrome();
}
