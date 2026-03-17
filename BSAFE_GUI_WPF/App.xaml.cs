using System.Runtime.InteropServices;
using System.Windows;

namespace BSAFE_GUI_WPF;

/// <summary>
/// Interaction logic for App.xaml. Single-instance: second launch activates the first and exits.
/// No background threads or blocking calls that could deadlock with the service/exe.
/// </summary>
public partial class App : System.Windows.Application
{
    private static readonly System.Threading.Mutex SingleInstanceMutex = new(false, @"Global\BSAFE_Configurator_SingleInstance");

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern IntPtr FindWindow(string? lpClassName, string? lpWindowName);

    [DllImport("user32.dll")]
    private static extern bool SetForegroundWindow(IntPtr hWnd);

    [DllImport("user32.dll")]
    private static extern bool ShowWindow(IntPtr hWnd, int nCmdShow);

    private const int SW_RESTORE = 9;

    protected override void OnStartup(StartupEventArgs e)
    {
        if (!SingleInstanceMutex.WaitOne(0, false))
        {
            var hwnd = FindWindow(null, "BSAFE Configurator");
            if (hwnd != IntPtr.Zero)
            {
                ShowWindow(hwnd, SW_RESTORE);
                SetForegroundWindow(hwnd);
            }
            System.Windows.MessageBox.Show(
                "BSAFE Configurator is already running.\nIf you don't see it, check the taskbar or close the other instance from Task Manager.",
                "Already running",
                MessageBoxButton.OK,
                MessageBoxImage.Information);
            Shutdown(1);
            return;
        }
        base.OnStartup(e);
    }
}

