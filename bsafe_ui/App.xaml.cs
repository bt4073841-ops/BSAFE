using System.IO;
using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;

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

    /// <summary>Minimum time the banner splash stays visible after first paint (seconds).</summary>
    private const double MinSplashVisibleSeconds = 2.6;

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

#if BSAFE_RECOVERY_MEDIA
        Window? splash = null;
        long splashFirstPaintMs = 0;
        try
        {
            splash = CreateBannerSplashWindow();
            splash.Show();
            splash.Activate();
            // Drain the queue through Render so the splash paints before MainWindow construction (BuildUi is heavy).
            Dispatcher.CurrentDispatcher.Invoke(() => { }, DispatcherPriority.Render);
            splashFirstPaintMs = Environment.TickCount64;
        }
        catch
        {
            try { splash?.Close(); } catch { /* ignore */ }
            splash = null;
        }
#else
        Grid? agentSplashPanel = null;
        long agentSplashFirstPaintMs = 0;
#endif

        var main = new MainWindow();
        MainWindow = main;

#if BSAFE_RECOVERY_MEDIA
        if (splash != null)
        {
            // Hide the main chrome until the first frame is ready, then hold the splash at least MinSplashVisibleSeconds.
            main.Opacity = 0;
            var splashRef = splash;
            var revealed = false;
            DispatcherTimer? splashHoldTimer = null;
            DispatcherTimer? splashFailSafeTimer = null;
            var holdScheduled = false;
            main.ContentRendered += OnMainContentRendered;
            main.Loaded += OnMainLoaded;
            main.Closed += (_, _) =>
            {
                splashHoldTimer?.Stop();
                splashFailSafeTimer?.Stop();
                try { splashRef.Close(); } catch { /* already closed or disposed */ }
            };

            void RevealMainAndCloseSplash()
            {
                if (revealed) return;
                revealed = true;
                splashHoldTimer?.Stop();
                splashFailSafeTimer?.Stop();
                main.ContentRendered -= OnMainContentRendered;
                main.Loaded -= OnMainLoaded;
                try { main.Opacity = 1; } catch { /* ignore */ }
                try { splashRef.Close(); } catch { /* ignore */ }
                try
                {
                    main.Activate();
                    _ = main.Focus();
                }
                catch
                {
                    /* ignore */
                }
            }

            void ScheduleSplashHoldFromNow()
            {
                if (revealed || holdScheduled) return;
                holdScheduled = true;
                var minMs = (long)(MinSplashVisibleSeconds * 1000.0);
                var elapsed = Environment.TickCount64 - splashFirstPaintMs;
                var waitMs = minMs - elapsed;
                if (waitMs <= 0)
                {
                    RevealMainAndCloseSplash();
                    return;
                }

                splashHoldTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(waitMs) };
                splashHoldTimer.Tick += (_, _) =>
                {
                    splashHoldTimer!.Stop();
                    RevealMainAndCloseSplash();
                };
                splashHoldTimer.Start();
            }

            void OnMainLoaded(object? _, RoutedEventArgs __)
            {
                // Some WinPE environments can delay ContentRendered; Loaded is enough to schedule reveal.
                ScheduleSplashHoldFromNow();
            }

            void OnMainContentRendered(object? _, EventArgs __)
            {
                ScheduleSplashHoldFromNow();
            }

            splashFailSafeTimer = new DispatcherTimer
            {
                Interval = TimeSpan.FromSeconds(Math.Max(MinSplashVisibleSeconds + 3.0, 6.0))
            };
            splashFailSafeTimer.Tick += (_, _) =>
            {
                splashFailSafeTimer!.Stop();
                RevealMainAndCloseSplash();
            };
            splashFailSafeTimer.Start();
        }
#else
        try
        {
            agentSplashPanel = CreateBannerSplashPanel();
            agentSplashFirstPaintMs = main.AttachAgentStartupSplashPanel(agentSplashPanel);
        }
        catch
        {
            agentSplashPanel = null;
        }

        if (agentSplashPanel != null)
        {
            var agentRevealed = false;
            DispatcherTimer? agentSplashHoldTimer = null;
            DispatcherTimer? agentSplashFailSafeTimer = null;
            var agentHoldScheduled = false;
            main.ContentRendered += OnAgentMainContentRendered;
            main.Loaded += OnAgentMainLoaded;
            main.Closed += (_, _) =>
            {
                agentSplashHoldTimer?.Stop();
                agentSplashFailSafeTimer?.Stop();
                try { main.RemoveAgentStartupSplash(); } catch { /* ignore */ }
            };

            void RevealAgentMainAndRemoveSplash()
            {
                if (agentRevealed) return;
                agentRevealed = true;
                agentSplashHoldTimer?.Stop();
                agentSplashFailSafeTimer?.Stop();
                main.ContentRendered -= OnAgentMainContentRendered;
                main.Loaded -= OnAgentMainLoaded;
                try { main.RemoveAgentStartupSplash(); } catch { /* ignore */ }
                try
                {
                    main.Activate();
                    _ = main.Focus();
                }
                catch
                {
                    /* ignore */
                }
            }

            void ScheduleAgentSplashHoldFromNow()
            {
                if (agentRevealed || agentHoldScheduled) return;
                agentHoldScheduled = true;
                var minMs = (long)(MinSplashVisibleSeconds * 1000.0);
                var elapsed = Environment.TickCount64 - agentSplashFirstPaintMs;
                var waitMs = minMs - elapsed;
                if (waitMs <= 0)
                {
                    RevealAgentMainAndRemoveSplash();
                    return;
                }

                agentSplashHoldTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(waitMs) };
                agentSplashHoldTimer.Tick += (_, _) =>
                {
                    agentSplashHoldTimer!.Stop();
                    RevealAgentMainAndRemoveSplash();
                };
                agentSplashHoldTimer.Start();
            }

            void OnAgentMainLoaded(object? _, RoutedEventArgs __)
            {
                // Loaded fallback for environments where ContentRendered may be delayed.
                ScheduleAgentSplashHoldFromNow();
            }

            void OnAgentMainContentRendered(object? _, EventArgs __)
            {
                ScheduleAgentSplashHoldFromNow();
            }

            agentSplashFailSafeTimer = new DispatcherTimer
            {
                Interval = TimeSpan.FromSeconds(Math.Max(MinSplashVisibleSeconds + 3.0, 6.0))
            };
            agentSplashFailSafeTimer.Tick += (_, _) =>
            {
                agentSplashFailSafeTimer!.Stop();
                RevealAgentMainAndRemoveSplash();
            };
            agentSplashFailSafeTimer.Start();
        }
#endif

        main.Show();
    }

    /// <summary>Brand splash panel (banner) shared by recovery full-screen window and agent in-window overlay.</summary>
    internal static Grid CreateBannerSplashPanel()
    {
        var brandBg = new SolidColorBrush(System.Windows.Media.Color.FromRgb(16, 18, 36));
        UIElement centered;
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
                centered = new Border
                {
                    Background = brandBg,
                    Padding = new Thickness(28, 32, 28, 32),
                    HorizontalAlignment = System.Windows.HorizontalAlignment.Center,
                    VerticalAlignment = System.Windows.VerticalAlignment.Center,
                    Child = img
                };
            }
            else
                centered = CreateSplashFallbackCentered(brandBg);
        }
        catch
        {
            centered = CreateSplashFallbackCentered(brandBg);
        }

        var grid = new Grid { Background = brandBg };
        grid.Children.Add(centered);
        return grid;
    }

    /// <summary>Recovery: full-screen banner splash until main is ready.</summary>
    private static Window CreateBannerSplashWindow()
    {
        var brandBg = new SolidColorBrush(System.Windows.Media.Color.FromRgb(16, 18, 36));
        return new Window
        {
            Title = "BSAFE",
            WindowStyle = WindowStyle.None,
            WindowState = WindowState.Maximized,
            ResizeMode = ResizeMode.NoResize,
            ShowInTaskbar = false,
            Topmost = true,
            Background = brandBg,
            Content = CreateBannerSplashPanel()
        };
    }

    private static UIElement CreateSplashFallbackCentered(SolidColorBrush brandBg)
    {
        return new Border
        {
            Background = brandBg,
            Padding = new Thickness(40, 36, 40, 36),
            HorizontalAlignment = System.Windows.HorizontalAlignment.Center,
            VerticalAlignment = System.Windows.VerticalAlignment.Center,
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
