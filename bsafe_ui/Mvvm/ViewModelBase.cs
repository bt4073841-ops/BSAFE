using System.ComponentModel;
using System.Runtime.CompilerServices;

namespace bsafe_ui.Mvvm;

/// <summary>
/// Minimal MVVM base class. Implements INotifyPropertyChanged with a
/// SetField helper so derived view models can write:
///
///   private string _name = "";
///   public string Name { get => _name; set => SetField(ref _name, value); }
///
/// This is the foundation for BENDOC Task 2 (replace the programmatic UI
/// in MainWindow.xaml.cs with bindable XAML + view models). Kept
/// deliberately small so it has no MVVM-framework dependency; the BSAFE
/// UI ships as a single-file self-contained app and adding
/// CommunityToolkit.Mvvm or Prism would bloat the install for marginal
/// gain. If a future view model needs source generators or messaging,
/// we'll add the package then; for now, hand-rolled INPC keeps the
/// dependency surface minimal.
/// </summary>
public abstract class ViewModelBase : INotifyPropertyChanged
{
    public event PropertyChangedEventHandler? PropertyChanged;

    protected void OnPropertyChanged([CallerMemberName] string? propertyName = null)
    {
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(propertyName));
    }

    /// <summary>
    /// Assigns <paramref name="value"/> to <paramref name="field"/> when
    /// the value actually changes (using the default EqualityComparer),
    /// raises PropertyChanged for the calling property, and returns
    /// whether a change occurred. Prevents redundant UI updates and
    /// notify storms when a view model property is re-assigned to its
    /// current value.
    /// </summary>
    protected bool SetField<T>(ref T field, T value, [CallerMemberName] string? propertyName = null)
    {
        if (System.Collections.Generic.EqualityComparer<T>.Default.Equals(field, value))
            return false;
        field = value;
        OnPropertyChanged(propertyName);
        return true;
    }
}
