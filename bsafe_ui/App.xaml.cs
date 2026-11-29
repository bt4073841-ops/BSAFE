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
    // BENDOC Task 6 phase 4: WinPE / minimal GPU drivers can crash
    // WPF's HW-accelerated composition with tiled ImageBrush + WIC
    // decode, so the recovery host disables HW acceleration before
    // any WPF type is touched. The env var must be set BEFORE the
    // first WPF call; we do it in a static initializer that runs
    // at class load. In the standard agent build the call is a
    // no-op (the env var is only read by WPF when present).
    static App()
    {
        if (BsafeUiMode.IsRecoveryMedia)
            Environment.SetEnvironmentVariable("WPF_DISABLE_HW_ACCELERATION", "1");
    }

    // BENDOC Task 6 phase 4: distinct per-host mutex name so a
    // developer can have both binaries running side by side without
    // them stomping on each other. Recovery + agent are functionally
    // distinct applications; they each enforce their own
    // single-instance guarantee.
    private static readonly System.Threading.Mutex SingleInstanceMutex = new(false,
        BsafeUiMode.IsRecoveryMedia
            ? @"Global\BSAFE_RecoveryUI_SingleInstance"
            : @"Global\BSAFE_Agent_SingleInstance");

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
        // Install global exception sinks BEFORE we touch anything else. If we
        // crash later in startup (e.g. BuildUi throws on a target machine that
        // is fine on the dev box), we want a durable log + visible message
        // instead of a silent dark window.
        try
        {
            AppDomain.CurrentDomain.UnhandledException += OnAppDomainUnhandledException;
            DispatcherUnhandledException += OnDispatcherUnhandledException;
            System.Threading.Tasks.TaskScheduler.UnobservedTaskException += OnUnobservedTaskException;
        }
        catch (Exception hookEx)
        {
            AppCrashLog.Write("OnStartup.hookExceptions", hookEx);
        }

        if (!SingleInstanceMutex.WaitOne(0, false))
        {
            // BENDOC Task 6 phase 4: window title differs per host
            // (set in MainWindow ctor, also gated by BsafeUiMode);
            // the already-running message follows the same naming.
            var windowTitle = BsafeUiMode.IsRecoveryMedia ? "BSAFE Recovery" : "BSAFE Agent";
            var hwnd = FindWindow(null, windowTitle);
            if (hwnd != IntPtr.Zero)
            {
                ShowWindow(hwnd, SW_RESTORE);
                SetForegroundWindow(hwnd);
            }
            System.Windows.MessageBox.Show(
                windowTitle + " is already running.\nIf you don't see it, check the taskbar or close the other instance from Task Manager.",
                "Already running",
                MessageBoxButton.OK,
                MessageBoxImage.Information);
            Shutdown(1);
            return;
        }

        base.OnStartup(e);

        // BENDOC Task 6 phase 4: splash strategy differs per host
        // (recovery uses a full-screen top-level Window because it
        // owns the whole desktop in WinPE; the standard agent
        // overlays a Grid inside its own client area to avoid
        // flashing a second taskbar entry). Both paths compute the
        // same RevealAndHide() semantics; the only differences are
        // the splash UI element and how it gets attached/dismissed.
        // Both code paths now compile in both builds; runtime
        // selects the right one.
        Window? recoverySplash = null;
        Grid? agentSplashPanel = null;
        long splashFirstPaintMs = 0;

        if (BsafeUiMode.IsRecoveryMedia)
        {
            try
            {
                recoverySplash = CreateBannerSplashWindow();
                recoverySplash.Show();
                recoverySplash.Activate();
                // Drain the queue through Render so the splash paints before MainWindow construction (BuildUi is heavy).
                Dispatcher.CurrentDispatcher.Invoke(() => { }, DispatcherPriority.Render);
                splashFirstPaintMs = Environment.TickCount64;
            }
            catch
            {
                try { recoverySplash?.Close(); } catch { /* ignore */ }
                recoverySplash = null;
            }
        }

        MainWindow main;
        try
        {
            main = new MainWindow();
        }
        catch (Exception ctorEx)
        {
            AppCrashLog.Write("MainWindow.ctor", ctorEx);
            // BENDOC Task 6 phase 4: the recovery host has no
            // operator to read a MessageBox in the same way (often
            // WinPE has no clipboard / no font / no keyboard yet);
            // the crash log on disk is the only diagnostic surface.
            if (!BsafeUiMode.IsRecoveryMedia)
            {
                try
                {
                    System.Windows.MessageBox.Show(
                        "BSAFE Agent failed to start.\n\n" +
                        ctorEx.GetType().Name + ": " + ctorEx.Message + "\n\n" +
                        "A diagnostic log has been written to:\n" +
                        AppCrashLog.FilePath + "\n\n" +
                        "Please send that file (and the contents of " +
                        "C:\\ProgramData\\BSAFE\\Agent\\agent_events.jsonl if it exists) " +
                        "to support so we can fix it.",
                        "BSAFE Agent - startup failed",
                        MessageBoxButton.OK,
                        MessageBoxImage.Error);
                }
                catch
                {
                    /* nothing more we can do */
                }
            }
            Shutdown(2);
            return;
        }

        MainWindow = main;

        if (BsafeUiMode.IsRecoveryMedia)
        {
            if (recoverySplash != null)
            {
                // Hide the main chrome until the first frame is ready, then hold the splash at least MinSplashVisibleSeconds.
                main.Opacity = 0;
                var splashRef = recoverySplash;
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
        }
        else
        {
            long agentSplashFirstPaintMs = 0;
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
        }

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

    private static void OnAppDomainUnhandledException(object sender, UnhandledExceptionEventArgs e)
    {
        AppCrashLog.Write(
            "AppDomain.UnhandledException isTerminating=" + e.IsTerminating,
            e.ExceptionObject as Exception,
            e.ExceptionObject is Exception ? null : (e.ExceptionObject?.ToString() ?? "(null)"));
    }

    private void OnDispatcherUnhandledException(object sender, System.Windows.Threading.DispatcherUnhandledExceptionEventArgs e)
    {
        AppCrashLog.Write("Dispatcher.UnhandledException", e.Exception);
        try
        {
            System.Windows.MessageBox.Show(
                "BSAFE Agent hit an unexpected error on the UI thread:\n\n" +
                e.Exception.GetType().Name + ": " + e.Exception.Message + "\n\n" +
                "A diagnostic log was written to:\n" + AppCrashLog.FilePath,
                "BSAFE Agent",
                MessageBoxButton.OK,
                MessageBoxImage.Error);
        }
        catch
        {
            /* nothing more we can do */
        }
        // Mark handled so a transient UI exception (e.g. layout glitch on a
        // weird DPI / theme combo) does not nuke the whole agent and leave
        // the user with no UI at all. The diagnostic log is what we need.
        e.Handled = true;
    }

    private static void OnUnobservedTaskException(object? sender, System.Threading.Tasks.UnobservedTaskExceptionEventArgs e)
    {
        AppCrashLog.Write("TaskScheduler.UnobservedTaskException", e.Exception);
        e.SetObserved();
    }
}
