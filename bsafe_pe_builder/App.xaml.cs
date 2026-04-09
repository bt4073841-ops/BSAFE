using System.Text;
using System.Windows;
using System.Windows.Threading;

namespace Bsafe.PeBuilder;

public partial class App : Application
{
    protected override void OnStartup(StartupEventArgs e)
    {
        DispatcherUnhandledException += OnDispatcherUnhandledException;
        AppDomain.CurrentDomain.UnhandledException += OnUnhandledException;
        base.OnStartup(e);
    }

    private static string FormatExceptionChain(Exception ex)
    {
        var sb = new StringBuilder();
        for (var cur = ex; cur != null; cur = cur.InnerException)
        {
            if (sb.Length > 0) sb.Append("\n\nCaused by: ");
            sb.Append(cur.GetType().Name).Append(": ").Append(cur.Message);
        }

        return sb.ToString();
    }

    private static void OnDispatcherUnhandledException(object sender, DispatcherUnhandledExceptionEventArgs e)
    {
        try
        {
            MessageBox.Show(
                "BSAFE PE Builder hit an error:\n\n" + FormatExceptionChain(e.Exception),
                "BSAFE PE Builder",
                MessageBoxButton.OK,
                MessageBoxImage.Error);
        }
        catch
        {
            // ignore
        }

        e.Handled = true;
    }

    private static void OnUnhandledException(object? sender, UnhandledExceptionEventArgs e)
    {
        if (e.ExceptionObject is not Exception ex) return;
        try
        {
            MessageBox.Show(
                "BSAFE PE Builder hit a fatal error:\n\n" + FormatExceptionChain(ex),
                "BSAFE PE Builder",
                MessageBoxButton.OK,
                MessageBoxImage.Error);
        }
        catch
        {
            // ignore
        }
    }
}
