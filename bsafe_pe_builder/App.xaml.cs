using System.Text;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Threading;

namespace Bsafe.PeBuilder;

public partial class App : Application
{
    /// <summary>Minimum time the in-window splash overlay stays visible after first paint (seconds).</summary>
    private const double MinSplashVisibleSeconds = 2.6;

    protected override void OnStartup(StartupEventArgs e)
    {
        DispatcherUnhandledException += OnDispatcherUnhandledException;
        AppDomain.CurrentDomain.UnhandledException += OnUnhandledException;

        base.OnStartup(e);

        var main = new MainWindow();
        MainWindow = main;

        Grid? splashPanel = null;
        long splashFirstPaintMs = 0;
        try
        {
            splashPanel = PeStartupSplash.CreateBannerSplashPanel();
            splashFirstPaintMs = main.AttachStartupSplashPanel(splashPanel);
        }
        catch
        {
            splashPanel = null;
        }

        if (splashPanel != null)
        {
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
                try { main.RemoveStartupSplash(); } catch { /* ignore */ }
            };

            void RevealMainAndRemoveSplash()
            {
                if (revealed) return;
                revealed = true;
                splashHoldTimer?.Stop();
                splashFailSafeTimer?.Stop();
                main.ContentRendered -= OnMainContentRendered;
                main.Loaded -= OnMainLoaded;
                try { main.RemoveStartupSplash(); } catch { /* ignore */ }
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
                    RevealMainAndRemoveSplash();
                    return;
                }

                splashHoldTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(waitMs) };
                splashHoldTimer.Tick += (_, _) =>
                {
                    splashHoldTimer!.Stop();
                    RevealMainAndRemoveSplash();
                };
                splashHoldTimer.Start();
            }

            void OnMainLoaded(object? _, RoutedEventArgs __)
            {
                // Some systems can delay ContentRendered under shell or GPU startup churn.
                // Loaded still indicates the visual tree is ready; schedule the normal hold.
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
                RevealMainAndRemoveSplash();
            };
            splashFailSafeTimer.Start();
        }

        main.Show();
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
            PeMessageBox.Show(
                Current?.MainWindow as Window,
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
            PeMessageBox.Show(
                null,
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
