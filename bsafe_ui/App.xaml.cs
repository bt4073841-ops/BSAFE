using System.IO;
using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;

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

        Window? splash = null;
        try
        {
            splash = CreateBannerSplashWindow();
            splash.Show();
        }
        catch
        {
            try { splash?.Close(); } catch { /* ignore */ }
            splash = null;
        }

        var main = new MainWindow();
        MainWindow = main;
        if (splash != null)
        {
            var splashRef = splash;
            var closed = false;
            main.ContentRendered += OnMainContentRendered;
            main.Closed += (_, _) =>
            {
                try { splashRef.Close(); } catch { /* already closed or disposed */ }
            };

            void OnMainContentRendered(object? _, EventArgs __)
            {
                if (closed) return;
                closed = true;
                main.ContentRendered -= OnMainContentRendered;
                try { splashRef.Close(); } catch { /* ignore */ }
            }
        }

        main.Show();
    }

    /// <summary>Brand splash (banner) until the main window has rendered; uses <c>Assets\banner-main.png</c> next to the exe.</summary>
    private static Window CreateBannerSplashWindow()
    {
        var brandBg = new SolidColorBrush(System.Windows.Media.Color.FromRgb(16, 18, 36));
        UIElement root;
        try
        {
            var path = Path.Combine(AppContext.BaseDirectory, "Assets", "banner-main.png");
            if (File.Exists(path))
            {
                var bmp = new BitmapImage();
                bmp.BeginInit();
                bmp.CacheOption = BitmapCacheOption.OnLoad;
                bmp.UriSource = new Uri(path, UriKind.Absolute);
                bmp.EndInit();
                bmp.Freeze();
                var img = new System.Windows.Controls.Image
                {
                    Source = bmp,
                    Stretch = Stretch.Uniform,
                    MaxWidth = 520,
                    MaxHeight = 280
                };
                root = new Border
                {
                    Background = brandBg,
                    Padding = new Thickness(28, 32, 28, 32),
                    Child = img
                };
            }
            else
                root = CreateSplashFallback(brandBg);
        }
        catch
        {
            root = CreateSplashFallback(brandBg);
        }

        return new Window
        {
            Title = "BSAFE",
            WindowStyle = WindowStyle.None,
            ResizeMode = ResizeMode.NoResize,
            WindowStartupLocation = WindowStartupLocation.CenterScreen,
            ShowInTaskbar = false,
            Topmost = true,
            Background = brandBg,
            SizeToContent = SizeToContent.WidthAndHeight,
            Content = root
        };
    }

    private static UIElement CreateSplashFallback(System.Windows.Media.Brush brandBg)
    {
        return new Border
        {
            Background = brandBg,
            Padding = new Thickness(40, 36, 40, 36),
            Child = new TextBlock
            {
                Text = "BSAFE",
                Foreground = System.Windows.Media.Brushes.White,
                FontSize = 28,
                FontWeight = FontWeights.SemiBold
            }
        };
    }
}
