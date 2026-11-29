using System.Windows;
using bsafe_ui.Mvvm;

namespace bsafe_ui.ViewModels;

/// <summary>
/// One navigable section in the agent's main window (Backup, Recover,
/// Manage, License, Logs, About, ...). Today the section bodies are
/// still built imperatively by MainWindow.Build*Section() methods; this
/// descriptor wraps the resulting UIElement so the chrome (nav button
/// row, currently-selected indicator, content area) can be bound to a
/// collection of descriptors in the view model rather than maintained
/// in two parallel dictionaries (_sections + _navButtons) on
/// MainWindow.
///
/// On-show callback. Several sections refresh state when they become
/// visible (e.g. License re-fetches the activation snapshot, Recover
/// reloads the wizard's destination tree). The descriptor exposes a
/// nullable callback so the view model can fire it when ActiveSection
/// changes, without the view having to switch over section ids.
/// </summary>
public sealed class SectionDescriptor : ViewModelBase
{
    private bool _isActive;

    public SectionDescriptor(string id, string title, UIElement content, Action? onShown = null)
    {
        if (string.IsNullOrWhiteSpace(id))
            throw new ArgumentException("Section id is required.", nameof(id));
        if (string.IsNullOrWhiteSpace(title))
            throw new ArgumentException("Section title is required.", nameof(title));
        Id = id;
        Title = title;
        Content = content ?? throw new ArgumentNullException(nameof(content));
        OnShown = onShown;
    }

    public string Id { get; }
    public string Title { get; }
    public UIElement Content { get; }
    public Action? OnShown { get; }

    /// <summary>True when this section is the currently visible one.</summary>
    public bool IsActive
    {
        get => _isActive;
        set => SetField(ref _isActive, value);
    }
}
