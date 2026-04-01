using System.Runtime.InteropServices;
using System.Windows;

namespace bsafe_ui;

/// <summary>
/// Interaction logic for App.xaml. Single-instance: second launch activates the first and exits.
/// No background threads or blocking calls that could deadlock with the service/exe.
/// </summary>
public partial class App : System.Windows.Application
{
#if BSAFE_RECOVERY_MEDIA
    static App()
    {
        // WinPE / minimal GPU drivers: avoid HW-accelerated composition crashes with tiled ImageBrush and WIC decode.
        Environment.SetEnvironmentVariable("WPF_DISABLE_HW_ACCELERATION", "1");
    }

    private static readonly System.Threading.Mutex SingleInstanceMutex = new(false, @"Global\BSAFE_RecoveryUI_SingleInstance");
#else
    private static readonly System.Threading.Mutex SingleInstanceMutex = new(false, @"Global\BSAFE_Agent_SingleInstance");
#endif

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
#if BSAFE_RECOVERY_MEDIA
            var hwnd = FindWindow(null, "BSAFE Recovery");
#else
            var hwnd = FindWindow(null, "BSAFE Agent");
#endif
            if (hwnd != IntPtr.Zero)
            {
                ShowWindow(hwnd, SW_RESTORE);
                SetForegroundWindow(hwnd);
            }
            System.Windows.MessageBox.Show(
#if BSAFE_RECOVERY_MEDIA
                "BSAFE Recovery is already running.\nIf you don't see it, check the taskbar or close the other instance from Task Manager.",
#else
                "BSAFE Agent is already running.\nIf you don't see it, check the taskbar or close the other instance from Task Manager.",
#endif
                "Already running",
                MessageBoxButton.OK,
                MessageBoxImage.Information);
            Shutdown(1);
            return;
        }
        base.OnStartup(e);
    }
}

