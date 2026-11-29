using System.Collections.ObjectModel;
using System.Windows.Input;
using bsafe_ui.Mvvm;

namespace bsafe_ui.ViewModels;

/// <summary>
/// View model for MainWindow's chrome (nav + active section content).
///
/// SCOPE. This view model deliberately owns only the navigation surface
/// (which sections exist, which one is active, and how to switch). It
/// does NOT own backup/recover/manage state; those remain on
/// MainWindow.* partials in this commit. Once individual sections are
/// migrated to their own UserControls + ViewModels (BENDOC Task 2,
/// later sub-phases), this view model will hold child view models as
/// properties so SectionDescriptor.Content can be a DataTemplate-
/// resolved view instead of a hand-built UIElement.
///
/// Why expose Sections as ObservableCollection<SectionDescriptor>. The
/// ItemsControl-style binding ({Binding Sections}) gives WPF the seam
/// it needs to materialize tab buttons via a DataTemplate, which is
/// the prerequisite for retiring MainWindow.NavBtn() and its parallel
/// _navButtons dictionary in a future sub-phase.
/// </summary>
public sealed class MainWindowViewModel : ViewModelBase
{
    private SectionDescriptor? _activeSection;

    public MainWindowViewModel()
    {
        Sections = new ObservableCollection<SectionDescriptor>();
        SelectSectionCommand = new RelayCommand(SelectSection);
    }

    public ObservableCollection<SectionDescriptor> Sections { get; }

    /// <summary>
    /// Switches the active section. Accepts either a SectionDescriptor
    /// (when wired from {Binding SelectSectionCommand}
    /// CommandParameter="{Binding}") or a string section id (when fired
    /// from existing code that still keys by id).
    /// </summary>
    public ICommand SelectSectionCommand { get; }

    public SectionDescriptor? ActiveSection
    {
        get => _activeSection;
        private set
        {
            if (_activeSection == value) return;
            var previous = _activeSection;
            _activeSection = value;
            if (previous is not null) previous.IsActive = false;
            if (_activeSection is not null) _activeSection.IsActive = true;
            OnPropertyChanged();
            _activeSection?.OnShown?.Invoke();
        }
    }

    public void AddSection(SectionDescriptor section)
    {
        if (section is null) throw new ArgumentNullException(nameof(section));
        if (Sections.Any(s => string.Equals(s.Id, section.Id, StringComparison.OrdinalIgnoreCase)))
            throw new InvalidOperationException($"Section '{section.Id}' is already registered.");
        Sections.Add(section);
        ActiveSection ??= section;
    }

    public bool TrySelectSection(string sectionId)
    {
        var match = Sections.FirstOrDefault(s => string.Equals(s.Id, sectionId, StringComparison.OrdinalIgnoreCase));
        if (match is null) return false;
        ActiveSection = match;
        return true;
    }

    private void SelectSection(object? parameter)
    {
        switch (parameter)
        {
            case SectionDescriptor section:
                ActiveSection = section;
                break;
            case string id when !string.IsNullOrWhiteSpace(id):
                TrySelectSection(id);
                break;
        }
    }
}
