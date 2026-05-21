using System.Windows.Input;

namespace bsafe_ui.Mvvm;

/// <summary>
/// Lightweight ICommand that delegates Execute / CanExecute to caller-
/// supplied lambdas. Enables view models to expose button-click handlers
/// as bindable properties (Command="{Binding StartBackupCommand}")
/// instead of code-behind event handlers.
///
/// Why hand-rolled. We deliberately avoid pulling in
/// CommunityToolkit.Mvvm or Prism just for ICommand. The BSAFE UI ships
/// self-contained and an extra dependency adds 1-2 MB to the installer
/// for a 50-line class. If a future view model needs async commands
/// with progress reporting or composite command chaining, that's the
/// time to bring in a framework.
///
/// Threading. RaiseCanExecuteChanged must be invoked on the UI thread;
/// view models that update enabled state from background work should
/// marshal the call via Dispatcher.Invoke. WPF subscribes to
/// CanExecuteChanged via CommandManager.RequerySuggested for properties
/// that change due to focus/keyboard events (e.g. text box edits), so
/// many cases need no explicit RaiseCanExecuteChanged call.
/// </summary>
public sealed class RelayCommand : ICommand
{
    private readonly Action<object?> _execute;
    private readonly Predicate<object?>? _canExecute;

    public RelayCommand(Action execute, Func<bool>? canExecute = null)
        : this(_ => execute(), canExecute is null ? null : new Predicate<object?>(_ => canExecute()))
    {
    }

    public RelayCommand(Action<object?> execute, Predicate<object?>? canExecute = null)
    {
        _execute = execute ?? throw new ArgumentNullException(nameof(execute));
        _canExecute = canExecute;
    }

    public event EventHandler? CanExecuteChanged
    {
        add { CommandManager.RequerySuggested += value; }
        remove { CommandManager.RequerySuggested -= value; }
    }

    public bool CanExecute(object? parameter) => _canExecute is null || _canExecute(parameter);
    public void Execute(object? parameter) => _execute(parameter);

    public void RaiseCanExecuteChanged() => CommandManager.InvalidateRequerySuggested();
}
