using System.Diagnostics;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;
using System.Text.RegularExpressions;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Data;
using System.Windows.Interop;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using WinForms = System.Windows.Forms;
using Button = System.Windows.Controls.Button;
using TextBox = System.Windows.Controls.TextBox;
using ComboBox = System.Windows.Controls.ComboBox;
using CheckBox = System.Windows.Controls.CheckBox;
using ProgressBar = System.Windows.Controls.ProgressBar;
using Image = System.Windows.Controls.Image;
using Orientation = System.Windows.Controls.Orientation;
using FontFamily = System.Windows.Media.FontFamily;
using Run = System.Windows.Documents.Run;

namespace bsafe_ui;

public partial class MainWindow : Window
{
    private readonly ProgressBar _busyRing = new() { Width = 18, Height = 18, IsIndeterminate = false };
    private readonly TextBlock _statusText = new() { Text = "Ready", VerticalAlignment = VerticalAlignment.Center, FontSize = 12, Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 130, 140, 170)) };

    private Border? _feedbackStrip;
    private StackPanel? _feedbackStripPanel;
    private TextBlock? _feedbackText;
    private Button? _startServiceBtn;
    private DispatcherTimer? _feedbackHideTimer;
    private readonly TextBox _outputBox = new() { AcceptsReturn = true, TextWrapping = TextWrapping.Wrap, IsReadOnly = true, Height = 260 };
    private readonly StackPanel _eventsStack = new() { Margin = new Thickness(0) };
    private UIElement? _eventsView;
    private UIElement? _rawView;
    private string _currentSection = "plans";
    private DispatcherTimer? _activityRefreshTimer;
    private CancellationTokenSource? _ipcNotifyCts;
    private readonly Dictionary<string, Border> _sections = new(StringComparer.OrdinalIgnoreCase);
    private readonly Dictionary<string, Button> _navButtons = new(StringComparer.OrdinalIgnoreCase);
    private StackPanel? _topBarNavRow;
    private StackPanel? _topBarStatusArea;
    private UIElement? _topBarLogo;
    private Border? _topBarHost;
    private readonly Grid _sectionHost = new();
    // BENDOC Task 2 scaffolding. The view model mirrors _sections in
    // declarative form so future XAML-based chrome can bind to it. Today
    // it is written through by RegisterSection / ShowSection and not
    // bound to anything; the imperative chrome remains the source of
    // truth until subsequent sub-phases of Task 2 swap the XAML.
    private readonly ViewModels.MainWindowViewModel _mainViewModel = new();

    private readonly ProgressBar _progressBar = new() { Minimum = 0, Maximum = 100, Value = 0, Height = 6, Visibility = Visibility.Collapsed };
    private readonly TextBlock _progressText = new() { FontSize = 12, Visibility = Visibility.Collapsed, Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 170, 180, 210)) };
    private readonly Button _progressBackupPauseBtn = new()
    {
        Content = "Pause",
        FontSize = 11,
        Padding = new Thickness(12, 3, 12, 3),
        Margin = new Thickness(10, 0, 0, 0),
        Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 100, 70, 20)),
        Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 255, 220, 150)),
        BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(80, 230, 150, 70)),
        BorderThickness = new Thickness(1),
        Cursor = System.Windows.Input.Cursors.Hand,
        VerticalAlignment = VerticalAlignment.Center,
        Visibility = Visibility.Collapsed
    };
    private readonly Button _progressBackupStopBtn = new()
    {
        Content = "Stop",
        FontSize = 11,
        Padding = new Thickness(12, 3, 12, 3),
        Margin = new Thickness(8, 0, 0, 0),
        Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 127, 29, 29)),
        Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 252, 165, 165)),
        BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(80, 239, 68, 68)),
        BorderThickness = new Thickness(1),
        Cursor = System.Windows.Input.Cursors.Hand,
        VerticalAlignment = VerticalAlignment.Center,
        Visibility = Visibility.Collapsed
    };
    private readonly Button _progressCancelBtn = new()
    {
        Content = "Cancel",
        FontSize = 11,
        Padding = new Thickness(12, 3, 12, 3),
        Margin = new Thickness(10, 0, 0, 0),
        Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 127, 29, 29)),
        Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 252, 165, 165)),
        BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(80, 239, 68, 68)),
        BorderThickness = new Thickness(1),
        Cursor = System.Windows.Input.Cursors.Hand,
        VerticalAlignment = VerticalAlignment.Center,
        Visibility = Visibility.Collapsed
    };

    private static readonly string BrandDomain = string.IsNullOrWhiteSpace(Environment.GetEnvironmentVariable("BSAFE_BRAND_DOMAIN"))
        ? ""
        : Environment.GetEnvironmentVariable("BSAFE_BRAND_DOMAIN")!.Trim().ToLowerInvariant();
    // BENDOC Task 6 phase 2: these are pure URL strings that are
    // never reachable from the recovery host's UI (the About card
    // there has no portal links) but they have no recovery-only
    // dependencies. Keeping them unconditional lets the About
    // section migrate from #if BSAFE_RECOVERY_MEDIA to a runtime
    // BsafeUiMode gate without dragging the conditional surface
    // back across MainWindow.Manage.cs.
    private static readonly string PortalWebsite = BuildPortalUrl();
    private static readonly string SupportDocsUrl = "https://github.com/bt4073841-ops/bsafe-backup";
    private static readonly string ManagedApiServerUrl = BuildManagedServerUrl();
    private bool _serviceUnreachableShown;

    public MainWindow()
    {
        InitializeComponent();
        // BENDOC Task 2 scaffolding. Exposed via DataContext so future
        // declarative XAML can bind without code-behind changes. Today
        // no element binds to it; the imperative chrome remains
        // authoritative, and RegisterSection/ShowSection write through.
        DataContext = _mainViewModel;
        if (BsafeUiMode.IsRecoveryMedia)
        {
            // BENDOC Task 6 phase 4: recovery host renders full-screen
            // in WinPE so we keep manual startup location (App.xaml.cs
            // re-centers after layout) and a forced dark background to
            // avoid a brief white flash before the splash takes over.
            Title = "BSAFE Recovery";
            WindowStartupLocation = WindowStartupLocation.Manual;
            Background = new SolidColorBrush(System.Windows.Media.Color.FromRgb(16, 18, 36));
        }
        else
        {
            Title = "BSAFE Agent";
        }
        _planEncryptCheck.Style = (Style)FindResource("EncryptCheckBoxStyle");
        var whiteOutlineCheckStyle = (Style)FindResource("EncryptCheckBoxStyle");
        foreach (var chk in new CheckBox[] { _dontVerifyCheck, _managerIgnoreCertCheck, _scheduleDayMon, _scheduleDayTue, _scheduleDayWed, _scheduleDayThu, _scheduleDayFri, _scheduleDaySat, _scheduleDaySun, _scheduleDayEvery })
            chk.Style = whiteOutlineCheckStyle;
        try
        {
            BuildUi();
        }
        catch (Exception buildEx)
        {
            // BuildUi failed partway through. Without this guard the user
            // gets the empty XAML grid (no tabs, no error) and there is no
            // way to diagnose remotely. Log + paint a visible fallback panel
            // so the failure is obvious and operators have something to send
            // back to support.
            AppCrashLog.Write("MainWindow.BuildUi", buildEx);
            try
            {
                Content = BuildStartupErrorPanel(buildEx);
            }
            catch (Exception paintEx)
            {
                AppCrashLog.Write("MainWindow.BuildStartupErrorPanel", paintEx);
                throw;
            }
            return;
        }

        if (BsafeUiMode.IsRecoveryMedia)
            RunRecoveryStartupSequenceAsync().FireAndForget("MainWindow recovery startup");
        else
            RunAgentStartupSequenceAsync().FireAndForget("MainWindow agent startup");

        _statusRefreshTimer = new DispatcherTimer { Interval = TimeSpan.FromMinutes(5) };
        _statusRefreshTimer.Tick += (_, _) =>
        {
            try { _ = RefreshManagerStatusAsync(); }
            catch (Exception ex)
            {
                Debug.WriteLine($"[bsafe_ui] Timer tick: {ex.Message}");
                AppendOutput($"[{DateTime.Now:T}] [status_refresh] ERROR " + ex.Message);
            }
        };

        _activityRefreshTimer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(2) };
        _activityRefreshTimer.Tick += (_, _) =>
        {
            try { _ = RefreshActivityStateAsync(); }
            catch (Exception ex)
            {
                Debug.WriteLine($"[bsafe_ui] Activity tick: {ex.Message}");
                if (IsServiceConnectionException(ex))
                    AppendOutput($"[{DateTime.Now:T}] [activity_refresh] ERROR " + ex.Message);
            }
        };

        if (!BsafeUiMode.IsRecoveryMedia)
        {
            Loaded += (_, _) =>
            {
                LoadPersistedEventsFromDisk();
                UpdateTopBarNavBudget();
            };
        }

        Closed += (_, _) =>
        {
            _statusRefreshTimer?.Stop();
            _activityRefreshTimer?.Stop();
            _licenseRefreshTimer?.Stop();
            _feedbackHideTimer?.Stop();
            _ipcNotifyCts?.Cancel();
            _ipcNotifyCts?.Dispose();
            _ipcNotifyCts = null;
            System.Windows.Application.Current.Shutdown();
        };
    }

    // BENDOC Task 6 phase 4: in-window splash panel used by the
    // standard agent host. The recovery host uses a separate
    // top-level splash Window (see App.xaml.cs::CreateBannerSplashWindow)
    // and never invokes these helpers, but the methods now compile
    // unconditionally so App.xaml.cs can be a single body that
    // branches on BsafeUiMode.IsRecoveryMedia at runtime.
    private UIElement? _agentStartupSplash;

    /// <summary>Covers the agent window client area with the brand splash until <see cref="RemoveAgentStartupSplash"/>.</summary>
    internal long AttachAgentStartupSplashPanel(Grid panel)
    {
        if (Content is not Grid root)
            throw new InvalidOperationException("MainWindow content must be a Grid.");
        _agentStartupSplash = panel;
        System.Windows.Controls.Panel.SetZIndex(panel, 100000);
        Grid.SetRow(panel, 0);
        Grid.SetRowSpan(panel, 4);
        root.Children.Add(panel);
        Dispatcher.Invoke(() => { }, DispatcherPriority.Render);
        return Environment.TickCount64;
    }

    internal void RemoveAgentStartupSplash()
    {
        if (_agentStartupSplash is null || Content is not Grid root)
            return;
        root.Children.Remove(_agentStartupSplash);
        _agentStartupSplash = null;
    }

    [DllImport("dwmapi.dll")]
    private static extern int DwmSetWindowAttribute(IntPtr hwnd, int attr, ref int value, int size);

    private const int DWMWA_USE_IMMERSIVE_DARK_MODE = 20;
    private const int DWMWA_BORDER_COLOR = 34;
    private const int DWMWA_CAPTION_COLOR = 35;

    /// <summary>COLORREF 0x00bbggrr for brand chrome #101224 (RGB 16,18,36).</summary>
    private const int DwmBrandChromeColorRef = unchecked((int)0xFF241210);

    protected override void OnSourceInitialized(EventArgs e)
    {
        base.OnSourceInitialized(e);
        try
        {
            // DWM caption/dark mode requires Windows 10 1809+ (build 17763). Server 2016 is 14393.
            var build = Environment.OSVersion.Version.Build;
            if (build >= 17763)
            {
                var hwnd = new WindowInteropHelper(this).EnsureHandle();
                var useDark = 1;
                _ = DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, ref useDark, sizeof(int));
                var chrome = DwmBrandChromeColorRef;
                _ = DwmSetWindowAttribute(hwnd, DWMWA_CAPTION_COLOR, ref chrome, sizeof(int));
                if (build >= 22000)
                    _ = DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, ref chrome, sizeof(int));
            }
        }
        catch { /* ignore if OS does not support */ }
        if (BsafeUiMode.IsRecoveryMedia)
        {
            // BENDOC Task 6 phase 4: recovery host uses
            // WindowStartupLocation.Manual (see ctor) so we have to
            // re-center after the work-area is known. Standard agent
            // uses CenterScreen and skips this.
            try
            {
                var wa = SystemParameters.WorkArea;
                var winW = ActualWidth > 0 ? ActualWidth : (Width > 0 ? Width : 1040);
                var winH = ActualHeight > 0 ? ActualHeight : (Height > 0 ? Height : 620);
                Left = wa.Left + Math.Max(0, (wa.Width - winW) / 2);
                Top = wa.Top + Math.Max(0, (wa.Height - winH) / 2);
            }
            catch
            {
                /* ignore */
            }
        }
    }

    private static bool TryCreateFileUri(string fullPath, out Uri uri)
    {
        if (string.IsNullOrWhiteSpace(fullPath))
        {
            uri = null!;
            return false;
        }

        try
        {
            fullPath = Path.GetFullPath(fullPath);
        }
        catch
        {
            uri = null!;
            return false;
        }

        if (Uri.TryCreate(fullPath, UriKind.Absolute, out var absUri))
        {
            uri = absUri;
            return true;
        }
        try
        {
            uri = new Uri("file:///" + fullPath.Replace("\\", "/", StringComparison.Ordinal), UriKind.Absolute);
            return true;
        }
        catch
        {
            uri = null!;
            return false;
        }
    }

    private Image BuildTopBarBannerImage()
    {
        var bannerPath = Path.Combine(AppContext.BaseDirectory, "Assets", "banner-main.png");
        var logoImage = new Image
        {
            Height = 36,
            Stretch = Stretch.Uniform,
            VerticalAlignment = VerticalAlignment.Center
        };
        RenderOptions.SetBitmapScalingMode(logoImage, BitmapScalingMode.Fant);
        if (!File.Exists(bannerPath))
            return logoImage;
        try
        {
            var bannerFull = Path.GetFullPath(bannerPath);
            if (!TryCreateFileUri(bannerFull, out var bannerUri))
                return logoImage;
            var bmp = new BitmapImage();
            bmp.BeginInit();
            bmp.CacheOption = BitmapCacheOption.OnLoad;
            bmp.UriSource = bannerUri;
            bmp.EndInit();
            logoImage.Source = bmp;
        }
        catch (Exception ex)
        {
            Debug.WriteLine($"[bsafe_ui] banner-main: {ex.Message}");
        }

        return logoImage;
    }

    /// <summary>
    /// Caps nav tab width so license/manager pills on the right stay fully visible.
    /// </summary>
    private void UpdateTopBarNavBudget()
    {
        if (_topBarHost == null || _topBarNavRow == null || _topBarStatusArea == null || _topBarLogo == null)
            return;
        if (_topBarHost.ActualWidth <= 0)
            return;

        var pad = _topBarHost.Padding;
        var inner = _topBarHost.ActualWidth - pad.Left - pad.Right;

        _topBarStatusArea.Measure(new System.Windows.Size(double.PositiveInfinity, double.PositiveInfinity));
        _topBarLogo.Measure(new System.Windows.Size(double.PositiveInfinity, double.PositiveInfinity));

        var statusW = _topBarStatusArea.Visibility == Visibility.Visible
            ? _topBarStatusArea.DesiredSize.Width + _topBarStatusArea.Margin.Left + _topBarStatusArea.Margin.Right
            : 0;
        var logoW = _topBarLogo.DesiredSize.Width;
        if (_topBarLogo is FrameworkElement logoFe)
            logoW += logoFe.Margin.Left + logoFe.Margin.Right;

        var navMargin = _topBarNavRow.Margin;
        var navBudget = inner - statusW - logoW - navMargin.Left - navMargin.Right;
        _topBarNavRow.MaxWidth = Math.Max(0, navBudget);
    }

    // BENDOC Task 6 phase 2: see PortalWebsite block above. This
    // helper now compiles in both builds; the recovery host never
    // calls it because its About card omits the portal link row.
    private static string BuildPortalUrl()
    {
        var env = Environment.GetEnvironmentVariable("BSAFE_PORTAL_URL");
        // Community / standalone: no brand domain and no portal env → empty (do not invent https://www.).
        string baseUrl;
        if (!string.IsNullOrWhiteSpace(env))
            baseUrl = env.Trim();
        else if (!string.IsNullOrWhiteSpace(BrandDomain))
            baseUrl = $"https://www.{BrandDomain}";
        else
            return "";
        while (baseUrl.EndsWith("/", StringComparison.Ordinal) || baseUrl.EndsWith("\\", StringComparison.Ordinal)) baseUrl = baseUrl[..^1];
        return baseUrl;
    }

    private static string BuildManagedServerUrl()
    {
        var env = Environment.GetEnvironmentVariable("BSAFE_LICENSE_SERVER_URL");
        // Community / standalone: no license server URL when unset (do not invent https://www.).
        string baseUrl;
        if (!string.IsNullOrWhiteSpace(env))
            baseUrl = env.Trim();
        else if (!string.IsNullOrWhiteSpace(BrandDomain))
            baseUrl = $"https://www.{BrandDomain}";
        else
            return "";
        while (baseUrl.EndsWith("/", StringComparison.Ordinal) || baseUrl.EndsWith("\\", StringComparison.Ordinal)) baseUrl = baseUrl[..^1];
        return baseUrl;
    }

    private Task RunRecoveryStartupSequenceAsync()
    {
        try
        {
            _statusText.Text = "Ready";
            ShowSection("recover");
        }
        catch (Exception ex)
        {
            Debug.WriteLine($"[bsafe_ui] Recovery startup: {ex}");
            try
            {
                AppendOutput($"[{DateTime.Now:T}] [startup] ERROR " + ex.Message);
            }
            catch
            {
                /* ignore */
            }
        }
        finally
        {
            _startupComplete = true;
        }

        return Task.CompletedTask;
    }

    private async Task RunAgentStartupSequenceAsync()
    {
        _backupConfigLoading = true;
        try
        {
            await Dispatcher.InvokeAsync(() => ShowBackupPaneLoading("Getting configuration details..."));
            await ProbeServiceOnStartupAsync(showBusyRing: false);
            await ProbeLicenseOnStartupAsync();
            await Dispatcher.InvokeAsync(MarkStartupShellReady);

            await Dispatcher.InvokeAsync(() => ShowBackupPaneLoading("Loading locations..."));
            await LoadDestinationsAsync();
            await Dispatcher.InvokeAsync(() => ShowBackupPaneLoading("Loading backup plans..."));
            await ListPlansAsync();
            await Dispatcher.InvokeAsync(() => ShowBackupPaneLoading("Checking for active tasks..."));

            var active = await QueryActiveOperationStateAsync();
            await Dispatcher.InvokeAsync(() => ApplyStartupNavigation(active));
        }
        catch (Exception ex)
        {
            Debug.WriteLine($"[bsafe_ui] Startup: {ex.Message}");
            AppendOutput($"[{DateTime.Now:T}] [startup] ERROR " + ex.Message);
        }
        finally
        {
            _backupConfigLoading = false;
            await Dispatcher.InvokeAsync(HideBackupPaneLoading);
            await Dispatcher.InvokeAsync(MarkStartupShellReady);
            RefreshActivityStateAsync()
                .FireAndForget("startup: initial activity state refresh");
            UpdateLicenseGateVisuals();
        }
    }

    private void MarkStartupShellReady()
    {
        if (_startupComplete) return;
        _startupComplete = true;
        _statusRefreshTimer?.Start();
        _activityRefreshTimer?.Start();
        StartIpcNotifyListener();
    }

    private readonly record struct ActiveOperationState(bool IsRunning, bool IsBackup, bool IsRestore);

    private static async Task<ActiveOperationState> QueryActiveOperationStateAsync()
    {
        try
        {
            var resp = await LocalIpcClient.RequestAsync(new IpcMessage { Verb = "activity_status" });
            var state = GetField(resp, "activityState");
            var op = GetField(resp, "operation");
            bool isRunning = string.Equals(state, "running", StringComparison.OrdinalIgnoreCase)
                          || string.Equals(state, "paused", StringComparison.OrdinalIgnoreCase);
            if (!isRunning) return new ActiveOperationState(false, false, false);
            bool isRestore = !string.IsNullOrEmpty(op) && op.Contains("restore", StringComparison.OrdinalIgnoreCase);
            bool isBackup = !string.IsNullOrEmpty(op) && op.Contains("backup", StringComparison.OrdinalIgnoreCase);
            return new ActiveOperationState(true, isBackup, isRestore);
        }
        catch
        {
            return new ActiveOperationState(false, false, false);
        }
    }

    private void ApplyStartupNavigation(ActiveOperationState active)
    {
        if (active.IsRestore)
        {
            ShowSection("recover");
            return;
        }

        if (!string.Equals(_currentSection, "plans", StringComparison.OrdinalIgnoreCase))
            return;

        if (active.IsRunning && active.IsBackup)
        {
            ShowPlanListView();
            return;
        }

        if (!string.Equals(_backupFlow.CurrentView, "intro", StringComparison.OrdinalIgnoreCase))
            return;

        if (_planListData.Count > 0)
            ShowPlanListView();
    }

    private async Task ProbeServiceOnStartupAsync(bool showBusyRing = true)
    {
        if (showBusyRing) _busyRing.IsIndeterminate = true;
        try
        {
            await Task.Delay(300);
            _ = await QueryServiceStateAsync();
            _statusText.Text = "Ready";
        }
        catch (Exception ex)
        {
            _statusText.Text = "Ready";
            if (IsServiceConnectionException(ex))
                _ = Dispatcher.BeginInvoke(() => ShowServiceUnreachableOnce());
        }
        finally
        {
            if (showBusyRing) _busyRing.IsIndeterminate = false;
        }
    }

    /// <summary>Visible fallback rendered when <see cref="BuildUi"/> throws.
    /// Shows the failure source + a pointer to the crash log so support can
    /// triage instead of staring at an empty dark window.</summary>
    private static UIElement BuildStartupErrorPanel(Exception ex)
    {
        var brandBg = new SolidColorBrush(System.Windows.Media.Color.FromRgb(16, 18, 36));
        var headText = new TextBlock
        {
            Text = "BSAFE Agent could not finish loading the main window.",
            FontSize = 18,
            FontWeight = FontWeights.SemiBold,
            Foreground = System.Windows.Media.Brushes.White,
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 0, 0, 12)
        };
        var subText = new TextBlock
        {
            Text = ex.GetType().FullName + ":  " + ex.Message,
            FontSize = 13,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 252, 165, 165)),
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 0, 0, 12)
        };
        var hintText = new TextBlock
        {
            Text = "A diagnostic log has been written to:\n" +
                   AppCrashLog.FilePath + "\n\n" +
                   "Please send that file (and " +
                   "C:\\ProgramData\\BSAFE\\Agent\\agent_events.jsonl if it exists) " +
                   "to support along with what you were doing when this happened.",
            FontSize = 12,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(220, 200, 210, 230)),
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 0, 0, 12)
        };
        var stackText = new TextBlock
        {
            Text = ex.StackTrace ?? "(no stack trace available)",
            FontFamily = new FontFamily("Consolas"),
            FontSize = 11,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 160, 170, 195)),
            TextWrapping = TextWrapping.NoWrap
        };
        var stackScroll = new ScrollViewer
        {
            HorizontalScrollBarVisibility = ScrollBarVisibility.Auto,
            VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
            MaxHeight = 280,
            Content = stackText
        };
        var inner = new StackPanel { Margin = new Thickness(36) };
        inner.Children.Add(headText);
        inner.Children.Add(subText);
        inner.Children.Add(hintText);
        inner.Children.Add(stackScroll);
        return new Grid { Background = brandBg, Children = { inner } };
    }

    private void BuildUi()
    {
        _scheduleDayMon.IsChecked = true;
        _scheduleDayTue.IsChecked = true;
        _scheduleDayWed.IsChecked = true;
        _scheduleDayThu.IsChecked = true;
        _scheduleDayFri.IsChecked = true;
        _scheduleDaySat.IsChecked = false;
        _scheduleDaySun.IsChecked = false;

        _scheduleIntervalBox.Items.Clear();
        _scheduleIntervalBox.Items.Add(new ComboBoxItem { Content = "Every 1 hour" });
        _scheduleIntervalBox.Items.Add(new ComboBoxItem { Content = "Every 2 hours" });
        _scheduleIntervalBox.Items.Add(new ComboBoxItem { Content = "Every 4 hours" });
        _scheduleIntervalBox.Items.Add(new ComboBoxItem { Content = "Every 6 hours" });
        _scheduleIntervalBox.Items.Add(new ComboBoxItem { Content = "Every 12 hours" });
        _scheduleIntervalBox.Items.Add(new ComboBoxItem { Content = "Daily (once)" });
        _scheduleIntervalBox.SelectedIndex = 1;

        _scheduleStartHourBox.Items.Clear();
        _scheduleEndHourBox.Items.Clear();
        for (var h = 0; h < 24; h++)
        {
            _scheduleStartHourBox.Items.Add(new ComboBoxItem { Content = $"{h:D2}" });
            _scheduleEndHourBox.Items.Add(new ComboBoxItem { Content = $"{h:D2}" });
        }
        _scheduleStartHourBox.SelectedIndex = 6;
        _scheduleEndHourBox.SelectedIndex = 18;
        _scheduleStartMinBox.Text = "00";
        _scheduleEndMinBox.Text = "00";

        _planTypeBox.Items.Clear();
        _planTypeBox.Items.Add(new ComboBoxItem { Content = "incremental" });
        _planTypeBox.Items.Add(new ComboBoxItem { Content = "bare_metal" });
        _planTypeBox.SelectedIndex = 0;

        var root = new Grid();
        root.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        root.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        root.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        root.RowDefinitions.Add(new RowDefinition { Height = new GridLength(1, GridUnitType.Star) });
        if (BsafeUiMode.IsRecoveryMedia)
        {
            // BENDOC Task 6 phase 4: recovery host paints the
            // backdrop as a sibling element so the splash window can
            // fade away revealing it cleanly; the standard agent
            // simply paints the root grid background.
            var bgBackdrop = new Grid
            {
                HorizontalAlignment = System.Windows.HorizontalAlignment.Stretch,
                VerticalAlignment = VerticalAlignment.Stretch,
                Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 16, 18, 36))
            };
            Grid.SetRow(bgBackdrop, 0);
            Grid.SetRowSpan(bgBackdrop, 4);
            root.Children.Add(bgBackdrop);
        }
        else
        {
            root.Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 16, 18, 36));
        }

        // Top-bar layout: DockPanel keeps license/manager pills pinned to
        // the right with symmetric padding; nav tabs fill the middle and
        // are width-capped in UpdateTopBarNavBudget so status never clips.
        var topBar = new DockPanel { LastChildFill = true };

        var topBarLogo = BuildTopBarBannerImage();
        _topBarLogo = topBarLogo;
        DockPanel.SetDock(topBarLogo, Dock.Left);
        topBar.Children.Add(topBarLogo);
        if (BsafeUiMode.IsRecoveryMedia)
        {
            // BENDOC Task 6 phase 4: recovery top bar carries the
            // shutdown / reboot power buttons (WinPE has no shell
            // taskbar to reach them from). Standard agent omits this
            // row entirely.
            var powerRow = BuildRecoveryPowerButtons();
            if (powerRow is FrameworkElement powerFe)
                powerFe.HorizontalAlignment = System.Windows.HorizontalAlignment.Right;
            DockPanel.SetDock(powerRow, Dock.Right);
            topBar.Children.Add(powerRow);
        }

        var navRow = new StackPanel
        {
            Orientation = Orientation.Horizontal,
            Margin = new Thickness(20, 0, 8, 0),
            VerticalAlignment = VerticalAlignment.Center,
            ClipToBounds = true
        };
        _topBarNavRow = navRow;
        if (BsafeUiMode.IsRecoveryMedia)
        {
            // BENDOC Task 6 phase 4: nav layout differs per host.
            // Recovery exposes recover/cli/drivers/network/logs/about;
            // standard agent exposes plans/recover/reports/manage/
            // license/logs/about.
            navRow.Children.Add(NavBtn("recover", "Recover"));
            navRow.Children.Add(NavBtn("cli", "Command line"));
            navRow.Children.Add(NavBtn("drivers", "Drivers"));
            navRow.Children.Add(NavBtn("network", "Network"));
            navRow.Children.Add(NavBtn("output", "Logs"));
            navRow.Children.Add(NavBtn("about", "About"));
        }
        else
        {
            navRow.Children.Add(NavBtn("plans", "Backup"));
            navRow.Children.Add(NavBtn("destinations", "Destinations"));
            navRow.Children.Add(NavBtn("recover", "Recover"));
            navRow.Children.Add(NavBtn("reports", "Reports"));
            navRow.Children.Add(NavBtn("licensing", "Manage"));
            navRow.Children.Add(NavBtn("output", "Logs"));
            navRow.Children.Add(NavBtn("about", "About"));
        }
        if (!BsafeUiMode.IsRecoveryMedia)
        {
            var statusArea = new StackPanel
            {
                Orientation = Orientation.Horizontal,
                VerticalAlignment = VerticalAlignment.Center,
                Margin = new Thickness(12, 0, 0, 0)
            };
            _topBarStatusArea = statusArea;
            // Clamp badge text; full strings stay in tooltips.
            _topBarLicenseText.MaxWidth = 168;
            _topBarLicenseText.TextTrimming = TextTrimming.CharacterEllipsis;
            _topBarLicenseText.TextWrapping = TextWrapping.NoWrap;
            _managedStatusText.MaxWidth = 220;
            _managedStatusText.TextTrimming = TextTrimming.CharacterEllipsis;
            _managedStatusText.TextWrapping = TextWrapping.NoWrap;
            _licenseStatusBadge.Padding = new Thickness(10, 5, 10, 5);
            _licenseStatusBadge.CornerRadius = new CornerRadius(6);
            _licenseStatusBadge.BorderThickness = new Thickness(1);
            _licenseStatusBadge.Child = _licenseStatusText;
            ApplyLicenseStatusVisual("active");
            _managedStatusBadge.Padding = new Thickness(8, 4, 8, 4);
            _managedStatusBadge.Margin = new Thickness(8, 0, 0, 0);
            _managedStatusBadge.CornerRadius = new CornerRadius(6);
            _managedStatusBadge.BorderThickness = new Thickness(1);
            _managedStatusBadge.Child = _managedStatusText;
            _managedStatusBadge.Visibility = Visibility.Collapsed;
            _topBarLicenseBadge.Padding = new Thickness(8, 4, 8, 4);
            _topBarLicenseBadge.CornerRadius = new CornerRadius(6);
            _topBarLicenseBadge.BorderThickness = new Thickness(1);
            _topBarLicenseBadge.Child = _topBarLicenseText;
            statusArea.Children.Add(_topBarLicenseBadge);
            statusArea.Children.Add(_managedStatusBadge);
            DockPanel.SetDock(statusArea, Dock.Right);
            topBar.Children.Add(statusArea);
        }

        topBar.Children.Add(navRow);

        // BENDOC Task 6 phase 4: top bar padding/background differ
        // because the recovery host uses a semi-transparent background
        // that lets the splash fade away cleanly.
        var topBarBorder = new Border
        {
            Padding = new Thickness(24, 20, 24, 20),
            Background = BsafeUiMode.IsRecoveryMedia
                ? new SolidColorBrush(System.Windows.Media.Color.FromArgb(236, 22, 25, 48))
                : new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 22, 25, 48)),
            BorderThickness = new Thickness(0),
            Child = topBar
        };
        _topBarHost = topBarBorder;
        if (!BsafeUiMode.IsRecoveryMedia)
            topBarBorder.SizeChanged += (_, _) => UpdateTopBarNavBudget();
        Grid.SetRow(topBarBorder, 0);
        root.Children.Add(topBarBorder);

        _feedbackText = new TextBlock
        {
            Text = "",
            FontSize = 13,
            TextWrapping = TextWrapping.Wrap,
            VerticalAlignment = VerticalAlignment.Center,
            Margin = new Thickness(12, 10, 12, 10)
        };
        _feedbackStripPanel = new StackPanel
        {
            Orientation = Orientation.Horizontal,
            Children = { _feedbackText }
        };
        _startServiceBtn = new Button
        {
            Content = "Start service",
            Margin = new Thickness(12, 6, 12, 6),
            Padding = new Thickness(10, 4, 10, 4),
            VerticalAlignment = VerticalAlignment.Center
        };
        _startServiceBtn.Click += (_, _) =>
        {
            try
            {
                var startInfo = new ProcessStartInfo
                {
                    FileName = "sc",
                    ArgumentList = { "start", "BSAFEService" },
                    UseShellExecute = true,
                    Verb = "runas"
                };
                Process.Start(startInfo);
            }
            catch (Exception ex)
            {
                AppendOutput($"[{DateTime.Now:T}] [service] Start failed: {ex.Message}");
                ShowFeedbackOnDispatcher("Could not start service (elevation may be required).", true);
            }
        };
        _feedbackStrip = new Border
        {
            Visibility = Visibility.Collapsed,
            Padding = new Thickness(0),
            Child = _feedbackStripPanel
        };
        Grid.SetRow(_feedbackStrip, 1);
        root.Children.Add(_feedbackStrip);

        _progressBar.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 59, 130, 246));
        _progressBar.Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(40, 50, 60, 120));
        _progressBackupPauseBtn.Click += ProgressBackupPauseBtn_Click;
        _progressBackupStopBtn.Click += ProgressBackupStopBtn_Click;
        _progressCancelBtn.Click += ProgressCancelBtn_Click;
        var progressTopRow = new DockPanel { Margin = new Thickness(0, 0, 0, 2) };
        var progressActions = new StackPanel { Orientation = Orientation.Horizontal };
        progressActions.Children.Add(_progressBackupPauseBtn);
        progressActions.Children.Add(_progressBackupStopBtn);
        progressActions.Children.Add(_progressCancelBtn);
        DockPanel.SetDock(progressActions, Dock.Right);
        progressTopRow.Children.Add(progressActions);
        progressTopRow.Children.Add(_progressText);
        var progressInner = new StackPanel();
        progressInner.Children.Add(progressTopRow);
        progressInner.Children.Add(_progressBar);
        var progressPanel = new Border
        {
            Padding = new Thickness(24, 8, 24, 8),
            Visibility = Visibility.Collapsed,
            Child = progressInner
        };
        Grid.SetRow(progressPanel, 2);
        root.Children.Add(progressPanel);
        _progressBar.Tag = progressPanel;

        // BENDOC Task 6 phase 4: each host registers a different
        // set of sections. The standard agent owns plans/license/
        // reports/manage; the recovery host owns cli/drivers/
        // network. Both share recover/output/about.
        if (!BsafeUiMode.IsRecoveryMedia)
        {
            RegisterSection("licensing", BuildManageSection());
            RegisterSection("plans", BuildBackupSection(), SectionOuterScrollMode.None);
            RegisterSection("destinations", BuildDestinationsSection());
            RegisterSection("reports", BuildReportsSection());
        }
        RegisterSection("recover", BuildRecoverSection(), SectionOuterScrollMode.None);
        RegisterSection("output", BuildLogsSection());
        RegisterSection("about", BuildAboutSection(ver: Assembly.GetExecutingAssembly().GetName().Version?.ToString() ?? "0.1.0.0"));
        if (BsafeUiMode.IsRecoveryMedia)
        {
            RegisterSection("cli", BuildRecoveryCliSection());
            RegisterSection("drivers", BuildRecoveryDriversSection(), SectionOuterScrollMode.None);
            RegisterSection("network", BuildRecoveryNetworkSection(), SectionOuterScrollMode.None);
        }

        var licBannerText = new TextBlock
        {
            Text = "No active license. Go to the License tab to activate before using backup or recovery features.",
            FontSize = 12,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(240, 251, 191, 36)),
            VerticalAlignment = VerticalAlignment.Center,
            TextWrapping = TextWrapping.Wrap
        };
        var licBannerLink = new Button
        {
            Content = "Go to License",
            FontSize = 11,
            Padding = new Thickness(10, 3, 10, 3),
            Margin = new Thickness(12, 0, 0, 0),
            VerticalAlignment = VerticalAlignment.Center,
            Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 59, 130, 246)),
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 240, 244, 252)),
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(0, 255, 255, 255)),
            BorderThickness = new Thickness(1),
            Cursor = System.Windows.Input.Cursors.Hand
        };
        licBannerLink.Click += (_, _) => ShowSection("license");
        var licBannerInner = new DockPanel();
        DockPanel.SetDock(licBannerLink, Dock.Right);
        licBannerInner.Children.Add(licBannerLink);
        licBannerInner.Children.Add(licBannerText);
        _licenseBanner = new Border
        {
            Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(220, 40, 35, 15)),
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(150, 234, 179, 8)),
            BorderThickness = new Thickness(1),
            CornerRadius = new CornerRadius(6),
            Padding = new Thickness(14, 8, 14, 8),
            Margin = new Thickness(20, 12, 20, 0),
            Visibility = Visibility.Collapsed,
            Child = licBannerInner
        };

        var outerPanel = new DockPanel();
        DockPanel.SetDock(_licenseBanner, Dock.Top);
        outerPanel.Children.Add(_licenseBanner);
        _sectionHost.Margin = new Thickness(20, 24, 20, 20);
        outerPanel.Children.Add(_sectionHost);
        Grid.SetRow(outerPanel, 3);
        root.Children.Add(outerPanel);

        // BENDOC Task 6 phase 4: landing section differs per host.
        ShowSection(BsafeUiMode.IsRecoveryMedia ? "recover" : "plans");
        Content = root;
    }

    private StackPanel BuildLogsSection()
    {
        var sp = new StackPanel();
        sp.Children.Add(SectionTitle("Logs"));

        // Events view: human-readable translated event cards, newest first.
        var eventsScroller = new ScrollViewer
        {
            MaxHeight = 380,
            VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
            HorizontalScrollBarVisibility = ScrollBarVisibility.Hidden,
            Content = _eventsStack
        };
        _eventsView = eventsScroller;

        // Ensure a friendly empty-state message inside the events panel.
        _eventsStack.Children.Add(new TextBlock
        {
            // BENDOC Task 6 phase 4: recovery never persists events
            // to disk (read-only WinPE FS); omit the "longer history
            // on disk" hint there.
            Text = BsafeUiMode.IsRecoveryMedia
                ? "Events will appear here as actions are performed."
                : "Events will appear here as actions are performed. A longer history is kept on disk under ProgramData\\BSAFE\\Agent (open Log folder).",
            FontSize = 12,
            TextWrapping = TextWrapping.Wrap,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(100, 140, 150, 180)),
            Margin = new Thickness(4, 8, 4, 8),
            Tag = "events-placeholder"
        });

        // Raw / debug view: the original verbose output box.
        StyledInput(_outputBox);
        _rawView = new Border { Child = _outputBox, Visibility = Visibility.Collapsed };

        Button evtBtn = null!, rawBtn = null!;
        evtBtn = BtnSub("Events", (_, _) =>
        {
            _eventsView!.Visibility = Visibility.Visible;
            _rawView!.Visibility = Visibility.Collapsed;
            SetToggleActive(evtBtn, true);
            SetToggleActive(rawBtn, false);
        });
        rawBtn = BtnSub("Raw", (_, _) =>
        {
            _eventsView!.Visibility = Visibility.Collapsed;
            _rawView!.Visibility = Visibility.Visible;
            SetToggleActive(evtBtn, false);
            SetToggleActive(rawBtn, true);
        });
        SetToggleActive(evtBtn, true);

        // BENDOC Task 6 phase 4: logs card actions differ per host.
        // Recovery exposes Version (via RecoveryEnvironment.RunAsync)
        // + Clear, because there is no live service IPC and no log
        // folder on disk. Standard agent exposes Status (IPC),
        // Backup successes / Errors history, and Log folder.
        if (BsafeUiMode.IsRecoveryMedia)
        {
            sp.Children.Add(GlassCard(new StackPanel
            {
                Children =
                {
                    Row(
                        evtBtn, rawBtn,
                        BtnSub("Version", async (_, _) =>
                        {
                            try
                            {
                                var (code, stdout, stderr) =
                                    await RecoveryEnvironment.RunAsync("version", TimeSpan.FromSeconds(30));
                                AppendOutput($"[{DateTime.Now:T}] [version] exit {code}\n{stdout}{stderr}");
                            }
                            catch (Exception ex)
                            {
                                AppendOutput($"[{DateTime.Now:T}] [version] ERROR {ex.Message}");
                            }
                        }),
                        BtnSub("Clear", (_, _) => { ClearEvents(); _outputBox.Text = string.Empty; _statusText.Text = "Logs cleared"; })
                    ),
                    _eventsView,
                    _rawView
                }
            }, 16, 14));
        }
        else
        {
            sp.Children.Add(GlassCard(new StackPanel
            {
                Children =
                {
                    Row(
                        evtBtn, rawBtn,
                        BtnSub("Status", async (_, _) => await ExecuteIpcAsync("status"))),
                    Row(
                        BtnSub("Backup successes", (_, _) => ShowBackupSuccessHistory()),
                        BtnSub("Errors", (_, _) => ShowErrorHistory()),
                        BtnSub("Log folder", (_, _) => AgentEventLog.OpenLogFolder())),
                    _eventsView,
                    _rawView
                }
            }, 16, 14));
        }
        return sp;
    }

    // BENDOC Task 6 phase 4: these helpers read the on-disk event
    // log used by the standard agent. The recovery host does not
    // persist events to disk (read-only WinPE FS) and never wires
    // these into UI buttons, but the methods compile unconditionally
    // so the surrounding code does not need preprocessor branching.
    private void LoadPersistedEventsFromDisk()
    {
        try
        {
            var events = AgentEventLog.ReadRecent(1200);
            if (events.Count == 0) return;
            var recent = events.OrderByDescending(e => e.Time).Take(150).ToList();
            foreach (var evt in recent.OrderBy(e => e.Time))
                AppendEvent(evt, persistToDisk: false);
        }
        catch (Exception ex)
        {
            Debug.WriteLine($"[bsafe_ui] LoadPersistedEvents: {ex.Message}");
        }
    }

    private void ShowBackupSuccessHistory()
    {
        var all = AgentEventLog.ReadRecent(8000);
        var filtered = all.Where(e => e.Kind == BsafeEventKind.Backup && e.Level == BsafeEventLevel.Success).ToList();
        EventHistoryDialog.Show(this, "Successful backups (saved log)", filtered);
    }

    private void ShowErrorHistory()
    {
        var all = AgentEventLog.ReadRecent(8000);
        var filtered = all.Where(e => e.Level == BsafeEventLevel.Error)
            .Where(e =>
            {
                var t = ((e.Title ?? "") + " " + (e.Detail ?? "")).ToLowerInvariant();
                if (t.Contains("license") || t.Contains("licence")) return false;
                if (t.Contains("untrusted local client") && t.Contains("license_")) return false;
                return true;
            })
            .ToList();
        EventHistoryDialog.Show(this, "Errors (saved log)", filtered);
    }

    private void ClearEvents()
    {
        _eventsStack.Children.Clear();
        _eventsStack.Children.Add(new TextBlock
        {
            Text = BsafeUiMode.IsRecoveryMedia
                ? "Events will appear here as actions are performed."
                : "Events will appear here as actions are performed. A longer history is kept on disk under ProgramData\\BSAFE\\Agent (open Log folder).",
            FontSize = 12,
            TextWrapping = TextWrapping.Wrap,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(100, 140, 150, 180)),
            Margin = new Thickness(4, 8, 4, 8),
            Tag = "events-placeholder"
        });
    }

    private static void SetToggleActive(Button btn, bool active)
    {
        btn.Background = new SolidColorBrush(active
            ? System.Windows.Media.Color.FromArgb(255, 40, 50, 95)
            : System.Windows.Media.Color.FromArgb(255, 30, 34, 60));
        btn.BorderBrush = new SolidColorBrush(active
            ? System.Windows.Media.Color.FromArgb(180, 75, 100, 175)
            : System.Windows.Media.Color.FromArgb(48, 75, 88, 155));
    }

    private sealed class Win32Window : WinForms.IWin32Window
    {
        public IntPtr Handle { get; }
        public Win32Window(IntPtr handle) => Handle = handle;
    }

    private static string SelectedText(ComboBox combo, string fallback)
    {
        var text = (combo.SelectedItem as ComboBoxItem)?.Content?.ToString()?.Trim().ToLowerInvariant();
        return string.IsNullOrWhiteSpace(text) ? fallback : text;
    }

    private static string NormalizeMinutes(string min)
    {
        if (string.IsNullOrEmpty(min)) return "00";
        if (!int.TryParse(min, out var m)) return "00";
        m = Math.Clamp(m, 0, 59);
        return $"{m:D2}";
    }

    private static bool TryParseTimeToMinutes(string time, out int totalMinutes)
    {
        totalMinutes = 0;
        if (string.IsNullOrWhiteSpace(time)) return false;
        var parts = time.Trim().Split(':');
        if (parts.Length != 2) return false;
        if (!int.TryParse(parts[0].Trim(), out var h) || !int.TryParse(parts[1].Trim(), out var m)) return false;
        if (h < 0 || h > 23 || m < 0 || m > 59) return false;
        totalMinutes = h * 60 + m;
        return true;
    }

    private static void SetScheduleTime(string time, ComboBox hourBox, TextBox minBox)
    {
        var t = (time ?? "").Trim();
        var parts = t.Split(':');
        if (parts.Length >= 2 && int.TryParse(parts[0], out var h) && int.TryParse(parts[1], out var m))
        {
            h = Math.Clamp(h, 0, 23);
            m = Math.Clamp(m, 0, 59);
            if (hourBox.Items.Count > 0)
                hourBox.SelectedIndex = Math.Min(h, hourBox.Items.Count - 1);
            minBox.Text = $"{m:D2}";
        }
        else if (parts.Length == 1 && int.TryParse(parts[0], out var hOnly) && hourBox.Items.Count > 0)
        {
            hOnly = Math.Clamp(hOnly, 0, 23);
            hourBox.SelectedIndex = Math.Min(hOnly, hourBox.Items.Count - 1);
            minBox.Text = "00";
        }
        else
        {
            if (hourBox.Items.Count > 0)
                hourBox.SelectedIndex = Math.Min(6, hourBox.Items.Count - 1);
            minBox.Text = "00";
        }
    }

    private void UpdateGlobalActivityBar(string operation, string text, int progressPct, bool indeterminate, bool showCancel, bool showBackupControls = false, bool backupPaused = false, double? progressBarExactPercent = null)
    {
        if (_progressBar.Tag is Border panel)
            panel.Visibility = Visibility.Visible;

        _progressText.Text = text;
        _progressText.Visibility = Visibility.Visible;
        _progressBar.Visibility = Visibility.Visible;
        _progressBar.IsIndeterminate = indeterminate;
        double bar = indeterminate ? 0 : (progressBarExactPercent ?? progressPct);
        _progressBar.Value = Math.Clamp(bar, 0, 100);

        _progressBackupPauseBtn.Visibility = showBackupControls ? Visibility.Visible : Visibility.Collapsed;
        _progressBackupPauseBtn.IsEnabled = showBackupControls;
        _progressBackupPauseBtn.Content = backupPaused ? "Resume" : "Pause";
        _progressBackupPauseBtn.ToolTip = backupPaused ? "Resume backup" : "Pause backup";
        _progressBackupStopBtn.Visibility = showBackupControls ? Visibility.Visible : Visibility.Collapsed;
        _progressBackupStopBtn.IsEnabled = showBackupControls;

        _progressCancelBtn.Tag = operation ?? "";
        _progressCancelBtn.Visibility = showCancel ? Visibility.Visible : Visibility.Collapsed;
        _progressCancelBtn.IsEnabled = true;
        _progressCancelBtn.Content = "Cancel";
        _progressCancelBtn.ToolTip = !string.IsNullOrEmpty(operation) && operation.Contains("backup", StringComparison.OrdinalIgnoreCase)
            ? "Stop backup"
            : "Stop restore";
    }

    private void HideGlobalActivityBar()
    {
        if (_progressBar.Tag is Border panel)
            panel.Visibility = Visibility.Collapsed;
        _progressBar.IsIndeterminate = false;
        _progressBar.Visibility = Visibility.Collapsed;
        _progressText.Visibility = Visibility.Collapsed;
        _progressBackupPauseBtn.Visibility = Visibility.Collapsed;
        _progressBackupPauseBtn.IsEnabled = true;
        _progressBackupPauseBtn.Content = "Pause";
        _progressBackupStopBtn.Visibility = Visibility.Collapsed;
        _progressBackupStopBtn.IsEnabled = true;
        _progressCancelBtn.Visibility = Visibility.Collapsed;
        _progressCancelBtn.IsEnabled = true;
        _progressCancelBtn.Content = "Cancel";
        _progressCancelBtn.Tag = "";
    }

    private async void ProgressBackupPauseBtn_Click(object? sender, RoutedEventArgs e)
    {
        _progressBackupPauseBtn.IsEnabled = false;
        try { await PauseOrResumeBackupAsync(); }
        finally { _progressBackupPauseBtn.IsEnabled = true; }
    }

    private async void ProgressBackupStopBtn_Click(object? sender, RoutedEventArgs e)
    {
        _progressBackupStopBtn.IsEnabled = false;
        try { await StopBackupAsync(); }
        finally { _progressBackupStopBtn.IsEnabled = true; }
    }

    // WinPE: cancel via RestoreCancelSession; agent: backup_cancel / cli_cancel over IPC.
    private async void ProgressCancelBtn_Click(object? sender, RoutedEventArgs e)
    {
        try
        {
            _progressCancelBtn.IsEnabled = false;
            _progressCancelBtn.Content = "Cancelling...";
            var op = (_progressCancelBtn.Tag as string) ?? "";
            if (BsafeUiMode.IsRecoveryMedia && op.Contains("restore", StringComparison.OrdinalIgnoreCase))
            {
                RequestActiveRestoreCancel();
                AppendOutput($"[{DateTime.Now:T}] [cancel] Restore cancel requested.");
                return;
            }
            var verb = op.Contains("backup", StringComparison.OrdinalIgnoreCase) ? "backup_cancel" : "cli_cancel";
            await LocalIpcClient.RequestAsync(new IpcMessage { Verb = verb });
        }
        catch (Exception ex)
        {
            AppendOutput($"[{DateTime.Now:T}] [cancel] ERROR " + ex.Message);
        }
    }

    private static string GetPhaseDisplayName(string phase)
    {
        if (string.IsNullOrWhiteSpace(phase)) return "Running...";
        var p = phase.Trim().ToLowerInvariant();
        if (p == "repo_lock") return "Preparing...";
        if (p == "pack_store") return "Opening pack store...";
        if (p == "preflight") return "Preparing...";
        if (p == "disk_meta") return "Backing up disk metadata...";
        if (p == "disk_meta_read") return "Reading disk layout (metadata)...";
        if (p == "disk_raw") return "Backing up raw partition...";
        if (p == "disk_raw_volume") return "Backing up raw volume extent...";
        if (p == "open_volume") return "Opening volume...";
        if (p == "snapshot") return "Creating snapshot...";
        if (p == "open_snapshot") return "Opening snapshot...";
        if (p == "enumerate_extents") return "Scanning...";
        if (p.StartsWith("backup_data")) return "Backing up...";
        if (p == "seal") return "Finalizing...";
        if (p == "commit" || p == "finalize" || p == "index_checksum") return "Committing...";
        if (p == "gc" || p == "retention") return "Applying retention...";
        if (p == "restore") return "Restoring...";
        if (p == "paused") return "Paused";
        if (p == "resumed") return "Resuming...";
        // Retention (gc) and repack phases. These have no byte total, so the bar
        // is indeterminate and no ETA is shown; the label is what tells the
        // operator the run is cleaning up rather than hung.
        if (p == "gc_lock") return "Preparing cleanup...";
        if (p == "gc_scan") return "Cleaning up: scanning snapshots...";
        if (p == "gc_liveset") return "Cleaning up: computing live data...";
        if (p == "gc_index") return "Cleaning up: rewriting index...";
        if (p == "gc_packs") return "Cleaning up: removing old data...";
        if (p == "gc_manifests") return "Cleaning up: removing old snapshots...";
        if (p == "gc_finalize") return "Cleaning up: finalizing...";
        if (p.StartsWith("gc_")) return "Cleaning up (retention)...";
        if (p.StartsWith("repack_")) return "Repacking...";
        return phase;
    }

    /// <summary>True if the phase is a data phase where progress percent is meaningful (volume backup, whole-disk raw reads, seal, commit).</summary>
    private static bool IsDataPhase(string? phase)
    {
        if (string.IsNullOrWhiteSpace(phase)) return false;
        return phase.IndexOf("backup_data", StringComparison.OrdinalIgnoreCase) >= 0
               || string.Equals(phase, "disk_raw", StringComparison.OrdinalIgnoreCase)
               || string.Equals(phase, "disk_raw_volume", StringComparison.OrdinalIgnoreCase)
               || string.Equals(phase, "disk_meta_read", StringComparison.OrdinalIgnoreCase)
               || string.Equals(phase, "seal", StringComparison.OrdinalIgnoreCase)
               || string.Equals(phase, "commit", StringComparison.OrdinalIgnoreCase)
               || string.Equals(phase, "finalize", StringComparison.OrdinalIgnoreCase)
               || string.Equals(phase, "index_checksum", StringComparison.OrdinalIgnoreCase)
               || string.Equals(phase, "gc", StringComparison.OrdinalIgnoreCase)
               || string.Equals(phase, "retention", StringComparison.OrdinalIgnoreCase)
               || (phase != null && phase.StartsWith("gc_", StringComparison.OrdinalIgnoreCase))
               || string.Equals(phase, "restore", StringComparison.OrdinalIgnoreCase);
    }

    /// <summary>
    /// True only for phases that are actively streaming bytes, where a
    /// throughput-derived ETA is meaningful. Flush/finalize phases (seal, commit)
    /// and retention/repack phases hold the byte counter flat while doing slow
    /// (often network) metadata work, so the last-computed ETA there is stale and
    /// balloons to tens of hours. Those phases must NOT show an ETA countdown -
    /// this is the "stuck at ~60 h" symptom.
    /// </summary>
    private static bool PhaseShowsEta(string? phase)
    {
        if (string.IsNullOrWhiteSpace(phase)) return false;
        var p = phase.Trim().ToLowerInvariant();
        return p.StartsWith("backup_data")
               || p == "disk_raw"
               || p == "disk_raw_volume"
               || p == "restore";
    }

    /// <summary>Retention (gc) / repack phases: no byte total, so the bar should be an
    /// indeterminate marquee that visibly moves rather than a determinate bar frozen at 1%.</summary>
    private static bool IsCleanupPhase(string? phase)
    {
        if (string.IsNullOrWhiteSpace(phase)) return false;
        var p = phase.Trim().ToLowerInvariant();
        return p.StartsWith("gc_") || p.StartsWith("repack_");
    }

    /// <summary>Format progress percentage, size, and ETA for display (e.g. "45% | 1.2 GB / 2.5 GB | ~8 min left").</summary>
    /// <param name="allowEta">When false, the ETA segment is suppressed (flush/finalize/retention phases where a byte-rate ETA is meaningless).</param>
    private static string FormatProgressDetail(int progressPct, double? exactProgressPct, ulong bytesProcessed, ulong bytesTotal, ulong etaSec, ulong elapsedSec, bool allowEta = true)
    {
        var parts = new List<string>();
        if (exactProgressPct.HasValue)
        {
            double exactPct = Math.Clamp(exactProgressPct.Value, 0.0, 100.0);
            if (bytesProcessed == 0)
                parts.Add("0%");
            else if (exactPct >= 99.995)
                parts.Add("100%");
            else if (exactPct < 1.0)
                parts.Add($"{exactPct:F1}%");
            else
                parts.Add($"{Math.Min(100, (int)exactPct)}%");
        }
        else if (progressPct >= 0 && progressPct <= 100)
            parts.Add($"{progressPct}%");
        if (bytesTotal > 0)
        {
            string cur = FormatByteCount(bytesProcessed);
            string tot = FormatByteCount(bytesTotal);
            parts.Add($"{cur} / {tot}");
        }
        // Only show an ETA when the current phase is actively streaming bytes and
        // the estimate is sane. A stale ETA during a flat-byte flush/cleanup phase
        // is what produced the misleading "~60 h left" that sat frozen for days.
        const ulong kMaxSaneEtaSec = 14UL * 24UL * 3600UL; // 14 days
        if (allowEta && etaSec > 0 && etaSec <= kMaxSaneEtaSec)
        {
            if (etaSec >= 3600)
                parts.Add($"~{etaSec / 3600} h left");
            else if (etaSec >= 60)
                parts.Add($"~{etaSec / 60} min left");
            else
                parts.Add($"~{etaSec} sec left");
        }
        if (elapsedSec > 0 && parts.Count <= 1)
        {
            if (elapsedSec >= 3600)
                parts.Add($"{elapsedSec / 3600} h elapsed");
            else if (elapsedSec >= 60)
                parts.Add($"{elapsedSec / 60} min elapsed");
            else
                parts.Add($"{elapsedSec} sec elapsed");
        }
        return parts.Count == 0 ? "" : string.Join(" | ", parts);
    }

    private static string FormatByteCount(ulong bytes)
    {
        if (bytes >= 1UL << 30) return $"{bytes / (1UL << 30):F1} GB";
        if (bytes >= 1UL << 20) return $"{bytes / (1UL << 20):F1} MB";
        if (bytes >= 1024) return $"{bytes / 1024:F0} KB";
        return $"{bytes} B";
    }

    private static bool IsCertRelatedError(string? output)
    {
        if (string.IsNullOrWhiteSpace(output)) return false;
        var low = output.ToLowerInvariant();
        return low.Contains("12175") || low.Contains("winhttpsendrequest") ||
               low.Contains("certificate") || low.Contains("cert_");
    }

    private static readonly HashSet<string> LicenseVerbs = new(StringComparer.OrdinalIgnoreCase)
    {
        "license_status", "license_activate", "license_refresh", "license_clear"
    };

    private static Dictionary<string, string> ParseStatusTelemetryOutput(string output)
    {
        var dict = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        foreach (var line in output.Replace("\r", "").Split('\n', StringSplitOptions.RemoveEmptyEntries))
        {
            var idx = line.IndexOf('\t');
            if (idx <= 0) continue;
            var key = line[..idx].Trim();
            var value = idx + 1 < line.Length ? line[(idx + 1)..].Trim() : "";
            if (!string.IsNullOrEmpty(key)) dict[key] = value;
        }
        return dict;
    }

    private static bool TryParseStatusJson(string json, out Dictionary<string, string>? dict)
    {
        dict = null;
        try
        {
            using var doc = JsonDocument.Parse(json);
            var root = doc.RootElement;
            if (root.ValueKind != JsonValueKind.Object) return false;
            var d = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            foreach (var prop in root.EnumerateObject())
            {
                var v = prop.Value.ValueKind == JsonValueKind.String
                    ? prop.Value.GetString()
                    : prop.Value.ToString();
                if (v != null) d[prop.Name] = v;
            }
            dict = d;
            return true;
        }
        catch
        {
            return false;
        }
    }


    private static bool IsPlanEncryptedValue(string? enc)
    {
        return string.Equals(enc, "yes", StringComparison.OrdinalIgnoreCase)
               || enc == "1"
               || string.Equals(enc, "true", StringComparison.OrdinalIgnoreCase);
    }

    private static string FormatShortDate(string utcOrIso)
    {
        if (string.IsNullOrWhiteSpace(utcOrIso)) return "";
        try
        {
            if (DateTime.TryParse(utcOrIso, null, System.Globalization.DateTimeStyles.RoundtripKind, out var dt))
                return dt.ToLocalTime().ToString("d MMM HH:mm", System.Globalization.CultureInfo.CurrentUICulture);
        }
        catch { }
        return utcOrIso;
    }

    private static string FormatScheduleDisplay(string time)
    {
        if (string.IsNullOrWhiteSpace(time) || time.Equals("none", StringComparison.OrdinalIgnoreCase)) return "none";
        var at = time.Split('@');
        if (at.Length >= 3)
        {
            var days = at[0];
            var interval = at[1];
            var range = at[2];
            return $"{days} {interval} {range}";
        }
        return time;
    }

    private static readonly GridLength[] PlanListColumnWidths = {
        new GridLength(84, GridUnitType.Pixel),   // Name
        new GridLength(58, GridUnitType.Pixel),   // Type
        new GridLength(58, GridUnitType.Pixel),   // Status
        new GridLength(52, GridUnitType.Pixel),   // Reason
        new GridLength(82, GridUnitType.Pixel),   // Earliest
        new GridLength(82, GridUnitType.Pixel),   // Latest
        new GridLength(46, GridUnitType.Pixel),   // Snaps
        new GridLength(50, GridUnitType.Pixel),   // Keep
        new GridLength(1, GridUnitType.Star)      // Schedule
    };
    private const double PlanListScheduleMinWidth = 110;

    private static Button CreateIconButton(string glyph, string tooltip)
    {
        var iconBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230));
        var btn = new Button
        {
            Content = new TextBlock
            {
                Text = glyph,
                FontFamily = new FontFamily("Segoe MDL2 Assets"),
                FontSize = 14,
                Foreground = iconBrush
            },
            Padding = new Thickness(6, 4, 6, 4),
            MinWidth = 32,
            MinHeight = 28
        };
        btn.Background = new SolidColorBrush(System.Windows.Media.Colors.Transparent);
        btn.BorderBrush = new SolidColorBrush(System.Windows.Media.Colors.Transparent);
        btn.ToolTip = tooltip;
        btn.Foreground = iconBrush;
        return btn;
    }

    private static List<Dictionary<string, string>> ParsePlansJson(string json)
    {
        var result = new List<Dictionary<string, string>>();
        try
        {
            using var doc = JsonDocument.Parse(json);
            var root = doc.RootElement;
            JsonElement arrayEl = root;
            if (root.ValueKind == JsonValueKind.Object)
            {
                if (root.TryGetProperty("plans", out var plans) && plans.ValueKind == JsonValueKind.Array)
                    arrayEl = plans;
                else if (root.TryGetProperty("items", out var items) && items.ValueKind == JsonValueKind.Array)
                    arrayEl = items;
                else
                    return result;
            }
            if (arrayEl.ValueKind != JsonValueKind.Array) return result;
            foreach (var el in arrayEl.EnumerateArray())
            {
                if (el.ValueKind != JsonValueKind.Object) continue;
                var dict = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
                foreach (var prop in el.EnumerateObject())
                {
                    var v = prop.Value.ValueKind == JsonValueKind.String
                        ? prop.Value.GetString()
                        : prop.Value.ToString();
                    if (v != null) dict[prop.Name] = v;
                }
                if (!dict.ContainsKey("name"))
                {
                    if (dict.TryGetValue("plan_name", out var pn) && !string.IsNullOrWhiteSpace(pn))
                        dict["name"] = pn;
                    else if (dict.TryGetValue("planName", out var pnc) && !string.IsNullOrWhiteSpace(pnc))
                        dict["name"] = pnc;
                }
                if (!dict.ContainsKey("keepDays") && dict.TryGetValue("keep_days", out var kd))
                    dict["keepDays"] = kd;
                if (!dict.ContainsKey("schedule") && dict.TryGetValue("schedule_mode", out var sm))
                    dict["schedule"] = sm;
                if (!dict.ContainsKey("time") && dict.TryGetValue("schedule_time_utc", out var st))
                {
                    dict["time"] = st;
                    dict["scheduleTimeUtc"] = st;
                }
                if (dict.TryGetValue("name", out var name) && !string.IsNullOrWhiteSpace(name))
                    result.Add(dict);
            }
        }
        catch { /* fallback to text parsing is done by caller */ }
        return result;
    }

    private static List<Dictionary<string, string>> ParsePlanListOutput(string output)
    {
        var result = new List<Dictionary<string, string>>();
        var lines = output.Replace("\r", "").Split('\n', StringSplitOptions.RemoveEmptyEntries);
        var isTelemetry = false;
        foreach (var l in lines)
        {
            if (l.StartsWith("PLAN\t", StringComparison.Ordinal))
            {
                isTelemetry = true;
                break;
            }
        }
        if (isTelemetry)
        {
            foreach (var line in lines)
            {
                if (!line.StartsWith("PLAN\t", StringComparison.Ordinal)) continue;
                var rest = line.Length > 5 ? line[5..] : "";
                var dict = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
                foreach (var kv in rest.Split('\t'))
                {
                    var eq = kv.IndexOf('=');
                    if (eq <= 0) continue;
                    var k = kv[..eq].Trim();
                    var v = eq + 1 < kv.Length ? kv[(eq + 1)..].Trim() : "";
                    if (string.IsNullOrEmpty(k)) continue;
                    if (k.Equals("schedule_time_utc", StringComparison.OrdinalIgnoreCase)) { dict["time"] = v; dict["scheduleTimeUtc"] = v; }
                    else if (k.Equals("schedule_mode", StringComparison.OrdinalIgnoreCase)) dict["schedule"] = v;
                    else if (k.Equals("keep_days", StringComparison.OrdinalIgnoreCase)) dict["keepDays"] = v;
                    else dict[k] = v;
                }
                if (dict.ContainsKey("name")) result.Add(dict);
            }
            return result;
        }
        foreach (var line in lines)
        {
            var parts = line.Split('\t');
            if (parts.Length < 2) continue;
            var dict = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase) { ["name"] = parts[0].Trim() };
            for (var i = 1; i < parts.Length; i++)
            {
                var kv = parts[i];
                var eq = kv.IndexOf('=');
                if (eq > 0)
                    dict[kv[..eq].Trim()] = kv[(eq + 1)..].Trim();
            }
            result.Add(dict);
        }
        return result;
    }

    private static bool IsUncPath(string path)
    {
        var p = (path ?? string.Empty).Trim();
        return p.StartsWith("\\\\", StringComparison.Ordinal) && p.Length > 2;
    }

}
