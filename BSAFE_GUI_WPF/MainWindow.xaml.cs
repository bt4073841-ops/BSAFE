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
using ListBox = System.Windows.Controls.ListBox;
using Image = System.Windows.Controls.Image;
using Orientation = System.Windows.Controls.Orientation;
using SelectionMode = System.Windows.Controls.SelectionMode;
using FontFamily = System.Windows.Media.FontFamily;
using Run = System.Windows.Documents.Run;

namespace BSAFE_GUI_WPF;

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
    private string _currentSection = "plans";
    private DispatcherTimer? _activityRefreshTimer;
    private readonly Dictionary<string, Border> _sections = new(StringComparer.OrdinalIgnoreCase);
    private readonly Dictionary<string, Button> _navButtons = new(StringComparer.OrdinalIgnoreCase);
    private readonly Grid _sectionHost = new();

    private readonly TextBox _licenseServerUrlBox = new();
    private readonly TextBox _apiKeyBox = new();
    private readonly CheckBox _dontVerifyCheck = new()
    {
        Content = new TextBlock
        {
            Text = "Do not verify cert (needed for self-signed or dev servers)",
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230))
        }
    };
    private readonly TextBlock _licenseStatusText = new()
    {
        Text = "Unlicensed",
        FontSize = 13,
        Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 160, 170, 195))
    };
    private readonly Border _licenseStatusBadge = new();
    private readonly Border _topBarLicenseBadge = new();
    private readonly TextBlock _topBarLicenseText = new()
    {
        Text = "Unlicensed",
        FontSize = 12,
        Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 160, 170, 195))
    };
    private readonly Border _managedStatusBadge = new();
    private readonly TextBlock _managedStatusText = new()
    {
        Text = "Managed",
        FontSize = 12,
        Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 160, 170, 195))
    };
    private bool _licenseActive;
    private bool _managed;
    private DispatcherTimer? _statusRefreshTimer;   // manager status only (slower interval)
    private DispatcherTimer? _licenseRefreshTimer;   // one-off: next token refresh from server renewal_date

    private readonly TextBox _planRepoBox = new(); // set from selected destination in Add Plan
    private readonly ComboBox _addPlanDestinationCombo = new() { MinWidth = 220 };
    private readonly List<(string Name, string Path)> _destinationsList = new();

    private sealed class RecoverDestinationInfo
    {
        public string Name { get; set; } = "";
        public string Path { get; set; } = "";
    }
    private readonly TextBox _planNameBox = new() { Text = "default" };
    private readonly ComboBox _planTypeBox = new();
    private readonly TextBox _planDaysBox = new() { Text = "7" };
    private readonly CheckBox _planEncryptCheck = new()
    {
        Content = new TextBlock { Text = "Encrypt backup (AES-256-GCM at rest)", Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)) }
    };
    private const int MinEncryptionPasswordLength = 8;
    private readonly PasswordBox _planEncryptPassword = new();
    private readonly TextBlock _planEncryptValidationMessage = new()
    {
        Text = "",
        FontSize = 11,
        Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 160, 180, 210)),
        TextWrapping = TextWrapping.Wrap,
        Margin = new Thickness(0, 2, 0, 0)
    };
    private readonly PasswordBox _planRunEncryptPassword = new() { MinWidth = 160 };
    private readonly ComboBox _planVolumeCombo = new() { MinWidth = 120 };
    private readonly ListBox _planVolumeList = new() { MinHeight = 50, MaxHeight = 80, SelectionMode = SelectionMode.Single };
    private readonly List<string> _selectedVolumes = new();
    private bool _planWholeDisk = false;
    private int _planDiskIndex = 0;
    private readonly CheckBox _scheduleDayMon = new() { Content = new TextBlock { Text = "Mon", Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)) } };
    private readonly CheckBox _scheduleDayTue = new() { Content = new TextBlock { Text = "Tue", Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)) } };
    private readonly CheckBox _scheduleDayWed = new() { Content = new TextBlock { Text = "Wed", Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)) } };
    private readonly CheckBox _scheduleDayThu = new() { Content = new TextBlock { Text = "Thu", Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)) } };
    private readonly CheckBox _scheduleDayFri = new() { Content = new TextBlock { Text = "Fri", Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)) } };
    private readonly CheckBox _scheduleDaySat = new() { Content = new TextBlock { Text = "Sat", Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)) } };
    private readonly CheckBox _scheduleDaySun = new() { Content = new TextBlock { Text = "Sun", Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)) } };
    private readonly ComboBox _scheduleIntervalBox = new();
    private readonly ComboBox _scheduleStartHourBox = new() { MinWidth = 50 };
    private readonly TextBox _scheduleStartMinBox = new() { Text = "00", MaxWidth = 36 };
    private readonly ComboBox _scheduleEndHourBox = new() { MinWidth = 50 };
    private readonly TextBox _scheduleEndMinBox = new() { Text = "00", MaxWidth = 36 };
    private readonly StackPanel _planListHost = new();
    private readonly List<Dictionary<string, string>> _planListData = new();
    private int _editingPlanIndex = -1;
    private int _selectedPlanIndex = -1;
    private UIElement? _planListView;
    private Border? _planListControlStrip;
    private Border? _planRunEncryptPanel;
    private ProgressBar? _planListProgressBar;
    private TextBlock? _planListProgressText;
    private Button? _planListPlayBtn;
    private Button? _planListStopBtn;
    private Button? _planListPauseBtn;
    private TextBlock? _planListPlayIcon;
    private TextBlock? _planListStopIcon;
    private TextBlock? _planListPauseIcon;
    private DispatcherTimer? _planProgressTimer;
    private bool _planRunInProgress;
    private string _lastActivityState = "";

    /// <summary>Seconds to hold progress at 1% after entering data phase so the bar does not jump during engine startup.</summary>
    private const int ProgressSettlingSeconds = 25;
    private DateTime? _progressDataPhaseStartUtc;
    private UIElement? _planFormView;
    private UIElement? _destinationsView;
    private readonly StackPanel _destinationsListHost = new();
    private readonly List<(string Name, string Path)> _destinationsData = new();
    private readonly TextBox _destNameBox = new();
    private readonly TextBox _destPathBox = new();
    private readonly TextBox _destUserBox = new();
    private readonly PasswordBox _destPasswordBox = new();
    private int _editingDestIndex = -1;
    private string? _editingDestName;
    private Button? _destinationsTabBtn;

    private readonly TextBox _reportEmailTo = new();
    private readonly TextBox _reportEmailFrom = new();
    private readonly TextBox _reportSmtpHost = new();
    private readonly TextBox _reportSmtpPort = new() { Text = "587" };
    private readonly CheckBox _reportSmtpUseTls = new() { Content = new TextBlock { Text = "Use TLS", Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)) }, IsChecked = true };
    private readonly TextBox _reportSmtpUser = new();
    private readonly PasswordBox _reportSmtpPassword = new();

    private readonly ProgressBar _progressBar = new() { Minimum = 0, Maximum = 100, Value = 0, Height = 6, Visibility = Visibility.Collapsed };
    private readonly TextBlock _progressText = new() { FontSize = 12, Visibility = Visibility.Collapsed, Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 170, 180, 210)) };

    private readonly TextBox _managerUrlBox = new() { Text = "https://localhost:8443" };
    private readonly TextBox _managerApiKeyBox = new();
    private readonly CheckBox _managerIgnoreCertCheck = new()
    {
        Content = new TextBlock
        {
            Text = "Do not verify cert",
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230))
        }
    };
    private readonly TextBlock _managerStatusText = new()
    {
        Text = "",
        FontSize = 12,
        Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 130, 140, 170)),
        TextWrapping = TextWrapping.Wrap
    };
    private readonly TextBlock _managerPlanNoteText = new()
    {
        Text = "",
        FontSize = 12,
        Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 251, 191, 36)),
        TextWrapping = TextWrapping.Wrap,
        Visibility = Visibility.Collapsed
    };

    private readonly TextBlock _updateStatusText = new() { FontSize = 12, Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 160, 170, 195)), Visibility = Visibility.Collapsed };
    private Button? _updateNowBtn;

    private readonly TextBox _recoverRepoBox = new();
    private readonly ComboBox _recoverDestCombo = new() { Width = 320 };
    private readonly ComboBox _recoverSnapshotCombo = new() { Width = 320 };
    private readonly TextBox _recoverSearchBox = new() { Text = "*" };
    private readonly ListBox _recoverFileList = new() { SelectionMode = SelectionMode.Multiple, Height = 220 };
    private readonly List<string> _recoverSnapshotManifests = new();
    private readonly List<string> _recoverBrowsedPaths = new();
    private readonly ComboBox _recoverFormatCombo = new() { Width = 160 };
    private readonly TextBox _recoverOutPathBox = new() { Width = 320 };
    private StackPanel? _recoverMountedPanel;

    private static readonly string BrandDomain = string.IsNullOrWhiteSpace(Environment.GetEnvironmentVariable("BSAFE_BRAND_DOMAIN"))
        ? "bsafesoft.com"
        : Environment.GetEnvironmentVariable("BSAFE_BRAND_DOMAIN")!.Trim().ToLowerInvariant();
    private static readonly string PortalWebsite = BuildPortalUrl();
    private static readonly string SupportDocsUrl = "https://www." + BrandDomain + "/docs";
    private static readonly string ManagedApiServerUrl = BuildManagedServerUrl();
    private readonly TextBlock _licensePlanText = new()
    {
        Text = "Activate a license to see your plan. See portal or manager for details.",
        FontSize = 12,
        Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 160, 170, 195)),
        TextWrapping = TextWrapping.Wrap
    };
    private bool _canRemoteCommand;
    private bool _canBareMetal;
    private bool _serviceUnreachableShown;
    private readonly Dictionary<string, Dictionary<string, string>> _repoStatusByPath = new(StringComparer.OrdinalIgnoreCase);

    public MainWindow()
    {
        InitializeComponent();
        Title = "BSAFE Configurator";
        _planEncryptCheck.Style = (Style)FindResource("EncryptCheckBoxStyle");
        var whiteOutlineCheckStyle = (Style)FindResource("EncryptCheckBoxStyle");
        foreach (var chk in new CheckBox[] { _dontVerifyCheck, _managerIgnoreCertCheck, _scheduleDayMon, _scheduleDayTue, _scheduleDayWed, _scheduleDayThu, _scheduleDayFri, _scheduleDaySat, _scheduleDaySun })
            chk.Style = whiteOutlineCheckStyle;
        Activated += OnActivated;
        BuildUi();
        _ = ProbeServiceOnStartupAsync();
        // Manager status only; license is checked on startup and when user activates/refreshes, then token refresh at server rate (renewal_date).
        _statusRefreshTimer = new DispatcherTimer
        {
            Interval = TimeSpan.FromMinutes(5)
        };
        _statusRefreshTimer.Tick += (_, _) =>
        {
            try { _ = RefreshManagerStatusAsync(); }
            catch (Exception ex)
            {
                Debug.WriteLine($"[BSAFE_GUI_WPF] Timer tick: {ex.Message}");
                AppendOutput($"[{DateTime.Now:T}] [status_refresh] ERROR " + ex.Message);
            }
        };
        _statusRefreshTimer.Start();

        _activityRefreshTimer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(2) };
        _activityRefreshTimer.Tick += (_, _) =>
        {
            try { _ = RefreshActivityStateAsync(); }
            catch (Exception ex)
            {
                Debug.WriteLine($"[BSAFE_GUI_WPF] Activity tick: {ex.Message}");
                if (IsServiceConnectionException(ex))
                    AppendOutput($"[{DateTime.Now:T}] [activity_refresh] ERROR " + ex.Message);
            }
        };
        _activityRefreshTimer.Start();
        _ = RefreshActivityStateAsync();

        Closed += (_, _) =>
        {
            _statusRefreshTimer?.Stop();
            _activityRefreshTimer?.Stop();
            _planProgressTimer?.Stop();
            _licenseRefreshTimer?.Stop();
            _feedbackHideTimer?.Stop();
            Environment.Exit(0);
        };
    }

    private void OnActivated(object? sender, EventArgs e)
    {
        // WPF: no title bar customization like WinUI
    }

    [DllImport("dwmapi.dll")]
    private static extern int DwmSetWindowAttribute(IntPtr hwnd, int attr, ref int value, int size);

    private const int DWMWA_USE_IMMERSIVE_DARK_MODE = 20;
    private const int DWMWA_CAPTION_COLOR = 35;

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
                var captionColor = unchecked((int)0xFF241210);
                _ = DwmSetWindowAttribute(hwnd, DWMWA_CAPTION_COLOR, ref captionColor, sizeof(int));
            }
        }
        catch { /* ignore if OS does not support */ }
    }

    private static string BuildPortalUrl()
    {
        var env = Environment.GetEnvironmentVariable("BSAFE_PORTAL_URL");
        var baseUrl = string.IsNullOrWhiteSpace(env) ? $"https://www.{BrandDomain}" : env.Trim();
        while (baseUrl.EndsWith("/", StringComparison.Ordinal) || baseUrl.EndsWith("\\", StringComparison.Ordinal)) baseUrl = baseUrl[..^1];
        return baseUrl;
    }

    private static string BuildManagedServerUrl()
    {
        var env = Environment.GetEnvironmentVariable("BSAFE_LICENSE_SERVER_URL");
        var baseUrl = string.IsNullOrWhiteSpace(env) ? $"https://www.{BrandDomain}" : env.Trim();
        if (baseUrl.Contains("bsafesfsoft.", StringComparison.OrdinalIgnoreCase))
            baseUrl = baseUrl.Replace("bsafesfsoft.", "bsafesoft.", StringComparison.OrdinalIgnoreCase);
        while (baseUrl.EndsWith("/", StringComparison.Ordinal) || baseUrl.EndsWith("\\", StringComparison.Ordinal)) baseUrl = baseUrl[..^1];
        return baseUrl;
    }

    /// <summary>
    /// Validates that a URL is safe to open (http/https only). Rejects file://, javascript:, cmd:, etc.
    /// </summary>
    private static bool IsSafeWebUrl(string? url)
    {
        if (string.IsNullOrWhiteSpace(url)) return false;
        if (!Uri.TryCreate(url, UriKind.Absolute, out var uri) || !uri.IsAbsoluteUri) return false;
        var scheme = uri.Scheme.ToLowerInvariant();
        return scheme is "http" or "https";
    }

    /// <summary>
    /// Opens a URL in the default browser only if it passes validation. Returns true if opened.
    /// </summary>
    private bool SafeOpenUrl(string? url, string contextForError = "link")
    {
        if (!IsSafeWebUrl(url))
        {
            AppendOutput($"[{DateTime.Now:T}] [{contextForError}] Blocked: invalid or unsafe URL");
            _statusText.Text = "Blocked: invalid URL";
            return false;
        }
        try
        {
            Process.Start(new ProcessStartInfo { FileName = url!, UseShellExecute = true });
            return true;
        }
        catch (Exception ex)
        {
            AppendOutput($"[{DateTime.Now:T}] [{contextForError}] ERROR {ex.Message}");
            _statusText.Text = $"Open failed: {ex.Message}";
            return false;
        }
    }

    /// <summary>Escapes a string for use inside double-quoted CLI arguments (backslash before inner quotes).</summary>
    // Escape for run_cli args: service parser collapses \\ to \ inside quotes, so double backslashes (e.g. UNC \\server\share).
    private static string EscapeCliArg(string? s) => (s ?? "").Replace("\\", "\\\\").Replace("\"", "\\\"");

    private async Task ProbeServiceOnStartupAsync()
    {
        _busyRing.IsIndeterminate = true;
        try
        {
            await Task.Delay(300);
            _ = await QueryServiceStateAsync();
            await ProbeLicenseOnStartupAsync();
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
            _busyRing.IsIndeterminate = false;
        }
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

        var root = new Grid
        {
            Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 16, 18, 36))
        };
        root.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        root.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        root.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        root.RowDefinitions.Add(new RowDefinition { Height = new GridLength(1, GridUnitType.Star) });

        var topBar = new Grid();
        topBar.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        topBar.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        topBar.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });

        var bannerPath = Path.Combine(AppContext.BaseDirectory, "Assets", "banner-main.png");
        var logoImage = new Image
        {
            Height = 36,
            Stretch = Stretch.Uniform,
            VerticalAlignment = VerticalAlignment.Center
        };
        RenderOptions.SetBitmapScalingMode(logoImage, BitmapScalingMode.Fant);
        if (File.Exists(bannerPath))
        {
            var bmp = new BitmapImage();
            bmp.BeginInit();
            bmp.CacheOption = BitmapCacheOption.OnLoad;
            bmp.UriSource = new Uri(bannerPath);
            bmp.EndInit();
            logoImage.Source = bmp;
        }
        Grid.SetColumn(logoImage, 0);
        topBar.Children.Add(logoImage);

        var navRow = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(28, 0, 0, 0), VerticalAlignment = VerticalAlignment.Center };
        navRow.Children.Add(NavBtn("plans", "Backup"));
        navRow.Children.Add(NavBtn("recover", "Recover"));
        navRow.Children.Add(NavBtn("reports", "Reports"));
        navRow.Children.Add(NavBtn("licensing", "Manage"));
        navRow.Children.Add(NavBtn("license", "License"));
        navRow.Children.Add(NavBtn("output", "Logs"));
        navRow.Children.Add(NavBtn("about", "About"));
        Grid.SetColumn(navRow, 1);
        topBar.Children.Add(navRow);

        var statusArea = new StackPanel { Orientation = Orientation.Horizontal, VerticalAlignment = VerticalAlignment.Center };
        _licenseStatusBadge.Padding = new Thickness(10, 5, 10, 5);
        _licenseStatusBadge.CornerRadius = new CornerRadius(6);
        _licenseStatusBadge.BorderThickness = new Thickness(1);
        _licenseStatusBadge.Child = _licenseStatusText;
        ApplyLicenseStatusVisual("unknown");
        _managedStatusBadge.Padding = new Thickness(8, 4, 8, 4);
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
        Grid.SetColumn(statusArea, 2);
        topBar.Children.Add(statusArea);

        var topBarBorder = new Border
        {
            Padding = new Thickness(24, 20, 140, 20),
            Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 22, 25, 48)),
            BorderThickness = new Thickness(0),
            Child = topBar
        };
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
        var progressInner = new StackPanel();
        progressInner.Children.Add(_progressBar);
        progressInner.Children.Add(_progressText);
        var progressPanel = new Border
        {
            Padding = new Thickness(24, 8, 24, 8),
            Visibility = Visibility.Collapsed,
            Child = progressInner
        };
        Grid.SetRow(progressPanel, 2);
        root.Children.Add(progressPanel);
        _progressBar.Tag = progressPanel;

        RegisterSection("licensing", BuildManageSection());
        RegisterSection("license", BuildLicenseSection());
        RegisterSection("plans", BuildBackupSection());
        RegisterSection("recover", BuildRecoverSection());
        RegisterSection("reports", BuildReportsSection());
        RegisterSection("output", BuildLogsSection());
        RegisterSection("about", BuildAboutSection(ver: Assembly.GetExecutingAssembly().GetName().Version?.ToString() ?? "0.0.0.1"));

        _sectionHost.Margin = new Thickness(20, 24, 20, 20);
        Grid.SetRow(_sectionHost, 3);
        root.Children.Add(_sectionHost);

        ShowSection("plans");
        Content = root;
    }

    private StackPanel BuildManageSection()
    {
        var sp = new StackPanel();
        sp.Children.Add(SectionTitle("Manage"));
        sp.Children.Add(GlassCard(new StackPanel
        {
            Children =
            {
                new TextBlock
                {
                    Text = "Connect this client to a BSAFE Manager for centralized monitoring, remote commands, and fleet management.",
                    FontSize = 12,
                    TextWrapping = TextWrapping.Wrap,
                    Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(170, 140, 150, 180))
                },
                _managerPlanNoteText,
                Labeled("Manager URL", StyledInput(_managerUrlBox)),
                Labeled("API Key", StyledInput(_managerApiKeyBox)),
                StyledInput(_managerIgnoreCertCheck),
                Row(
                    BtnSub("Save", async (_, _) => await SaveManagerSettingsAsync()),
                    BtnSub("Test Connection", async (_, _) => await TestManagerConnectionAsync()),
                    BtnSub("Clear", async (_, _) => await ClearManagerSettingsAsync())
                ),
                _managerStatusText
            }
        }, 16, 14));
        return sp;
    }

    private Button? _listPlansBtn;
    private Button? _addPlanBtn;

    private StackPanel BuildBackupSection()
    {
        var sp = new StackPanel();
        sp.Children.Add(SectionTitle("Backup"));
        _listPlansBtn = BtnSub("List Plans", async (_, _) => { ShowPlanListView(); await LoadDestinationsAsync(); await ListPlansAsync(); });
        _addPlanBtn = BtnSub("Add Plan", async (_, _) =>
        {
            ClearPlanForm();
            _editingPlanIndex = -1;
            _statusText.Text = "Loading destinations...";
            await LoadDestinationsAsync();
            SyncPlanRepoFromDestinationCombo();
            ShowPlanFormView();
            _statusText.Text = _addPlanDestinationCombo.Items.Count > 0 ? "Select destination and fill plan details, then Save." : "Add a destination in the Destinations tab first.";
        });
        _destinationsTabBtn = BtnSub("Destinations", (_, _) => { ShowDestinationsView(); _ = LoadDestinationsAsync(); });
        var cardContent = new StackPanel();

        var planListStack = new StackPanel();
        _planListView = planListStack;
        planListStack.Children.Add(Row(BtnSub("Refresh", (_, _) => { _ = ListPlansAsync(); })));
        _planListControlStrip = BuildPlanListControlStrip();
        planListStack.Children.Add(_planListControlStrip);
        StyledInput(_planRunEncryptPassword);
        _planRunEncryptPanel = new Border
        {
            Visibility = Visibility.Collapsed,
            Margin = new Thickness(0, 6, 0, 0),
            Child = new StackPanel
            {
                Orientation = Orientation.Horizontal,
                Children =
                {
                    new TextBlock
                    {
                        Text = "Encryption password (optional if stored in Credential Manager):",
                        FontSize = 12,
                        Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 170, 180, 210)),
                        VerticalAlignment = VerticalAlignment.Center,
                        Margin = new Thickness(0, 0, 8, 0)
                    },
                    new Border { Child = _planRunEncryptPassword, Padding = new Thickness(0), MinWidth = 160 }
                }
            }
        };
        planListStack.Children.Add(_planRunEncryptPanel);
        planListStack.Children.Add(new TextBlock { Text = "Backup Plans", FontSize = 12, Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 130, 140, 170)), Margin = new Thickness(0, 8, 0, 4) });
        planListStack.Children.Add(new Border
        {
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(50, 70, 82, 150)),
            BorderThickness = new Thickness(1),
            CornerRadius = new CornerRadius(4),
            MinHeight = 120,
            Child = new ScrollViewer
            {
                VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
                Content = _planListHost
            }
        });
        _planFormView = new StackPanel
        {
            Visibility = Visibility.Collapsed,
            Children =
            {
                new TextBlock { Text = "Add Plan / Edit Plan", FontSize = 12, Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 130, 140, 170)) },
                WithTopMargin(Labeled("Destination", StyledInput(_addPlanDestinationCombo)), 6),
                WithTopMargin(Labeled("Plan Name", StyledInput(_planNameBox)), 6),
                WithTopMargin(Labeled("Plan Type", StyledInput(_planTypeBox)), 6),
                WithTopMargin(Labeled("Keep Days", StyledInput(_planDaysBox)), 6),
                WithTopMargin(Row(_planEncryptCheck), 14),
                WithTopMargin(Labeled("Encryption password (stored in Windows Credential Manager for scheduled runs)", PasswordWithReveal(_planEncryptPassword)), 4),
                WithTopMargin(_planEncryptValidationMessage, 2),
                WithTopMargin(BuildVolumeSelectionPanel(), 6),
                WithTopMargin(new TextBlock { Text = "Schedule", FontSize = 12, Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 130, 140, 170)) }, 8),
                WithTopMargin(BuildScheduleForm(), 4),
                WithTopMargin(Row(
                    BtnSub("Run Plan", async (_, _) =>
                    {
                        var runFields = new Dictionary<string, string> { ["repo"] = GetSelectedDestinationPath(_addPlanDestinationCombo) ?? _planRepoBox.Text.Trim(), ["name"] = string.IsNullOrWhiteSpace(_planNameBox.Text) ? "default" : _planNameBox.Text.Trim() };
                        if (!string.IsNullOrEmpty(_planEncryptPassword.Password)) runFields["password"] = _planEncryptPassword.Password;
                        await ExecuteIpcAsync("plan_run", runFields);
                    }),
                    BtnSub("Save", async (_, _) => await SavePlanAsync())
                ), 8)
            }
        };
        _addPlanDestinationCombo.SelectionChanged += (_, _) => SyncPlanRepoFromDestinationCombo();
        _planEncryptPassword.PasswordChanged += (_, _) => UpdateEncryptPasswordValidationMessage();
        _planEncryptCheck.Checked += (_, _) => UpdateEncryptPasswordValidationMessage();
        _planEncryptCheck.Unchecked += (_, _) => UpdateEncryptPasswordValidationMessage();
        PopulateVolumeCombo();

        var destListPanel = new StackPanel
        {
            Children =
            {
                new TextBlock { Text = "Destinations (name and path). For UNC: enter username and password and click Save to store credentials (required for backup and BSAFE.exe --destination). Test read/write to verify.", FontSize = 12, Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 130, 140, 170)), TextWrapping = TextWrapping.Wrap, Margin = new Thickness(0, 0, 0, 6) },
                new Border
                {
                    BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(50, 70, 82, 150)),
                    BorderThickness = new Thickness(1),
                    CornerRadius = new CornerRadius(4),
                    MinHeight = 80,
                    Child = new ScrollViewer { VerticalScrollBarVisibility = ScrollBarVisibility.Auto, Content = _destinationsListHost }
                },
                WithTopMargin(new TextBlock { Text = "Add / Edit destination", FontSize = 12, Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 130, 140, 170)) }, 12),
                WithTopMargin(Labeled("Name", StyledInput(_destNameBox)), 4),
                WithTopMargin(Labeled("Path", RepoPathWithBrowse(_destPathBox)), 4),
                WithTopMargin(Labeled("Username (for UNC, e.g. DOMAIN\\user)", StyledInput(_destUserBox)), 4),
                WithTopMargin(Labeled("Password", PasswordWithReveal(_destPasswordBox)), 4),
                WithTopMargin(Row(
                    BtnSub("Test read/write", async (_, _) => await TestDestinationAsync()),
                    BtnSub("Save", async (_, _) => await SaveDestinationAsync()),
                    BtnSub("Delete selected", async (_, _) => await DeleteDestinationAsync()),
                    BtnSub("Add new", (_, _) => { _editingDestIndex = -1; _editingDestName = null; _destNameBox.Text = ""; _destPathBox.Text = ""; _destUserBox.Text = ""; _destPasswordBox.Password = ""; })
                ), 8)
            }
        };
        _destinationsView = new StackPanel { Visibility = Visibility.Collapsed, Children = { destListPanel } };

        cardContent.Children.Add(Row(_listPlansBtn, _addPlanBtn, _destinationsTabBtn));
        cardContent.Children.Add(_planListView);
        cardContent.Children.Add(_planFormView);
        cardContent.Children.Add(_destinationsView);
        sp.Children.Add(GlassCard(cardContent, 16, 14));
        SetPlanTabHighlight(listPlans: true);
        return sp;
    }

    private void SyncPlanRepoFromDestinationCombo()
    {
        var path = GetSelectedDestinationPath(_addPlanDestinationCombo);
        _planRepoBox.Text = path ?? "";
    }

    private string? GetSelectedDestinationPath(ComboBox combo)
    {
        if (combo.SelectedItem is not ComboBoxItem item || item.Tag is not string path) return null;
        return path;
    }

    private void ShowServiceUnreachableOnce()
    {
        if (_serviceUnreachableShown) return;
        _serviceUnreachableShown = true;
        ShowFeedbackOnDispatcher("BSAFE Service is not running. Start the service to use destinations, plans, and backups.", true, 0);
        if (_feedbackStripPanel != null && _startServiceBtn != null && !_feedbackStripPanel.Children.Contains(_startServiceBtn))
            _feedbackStripPanel.Children.Add(_startServiceBtn);
        AppendOutput($"[{DateTime.Now:T}] [IPC] BSAFE Service is not running. Start the service (e.g. sc start BSAFEService) or use Services to start BSAFE Service.");
    }

    private static bool IsServiceConnectionException(Exception ex)
    {
        var msg = (ex.Message ?? "").ToLowerInvariant();
        return msg.Contains("pipe") || msg.Contains("connect") || msg.Contains("could not connect") || ex is IOException;
    }

    private async Task LoadDestinationsAsync()
    {
        try
        {
            var resp = await LocalIpcClient.RequestAsync(new IpcMessage { Verb = "list_destinations" });
            _destinationsList.Clear();
            _destinationsData.Clear();
            var ok = string.Equals(GetField(resp, "ok"), "1", StringComparison.Ordinal);
            if (ok)
            {
                var data = GetField(resp, "data");
                var usedJson = !string.IsNullOrWhiteSpace(data) && TryParseDestinationsJson(data);
                if (!usedJson)
                {
                    ParseDestinationsOutput(GetField(resp, "output") ?? "");
                    if (_destinationsList.Count == 0 && !string.IsNullOrWhiteSpace(data))
                        AppendOutput($"[{DateTime.Now:T}] [list_destinations] Response had data but parsing failed; check service version.");
                }
            }
            else
            {
                var msg = GetField(resp, "message") ?? "List destinations failed.";
                _statusText.Text = "Error: destinations";
                ShowFeedbackOnDispatcher(msg, true);
                AppendOutput($"[{DateTime.Now:T}] [list_destinations] ERROR " + msg);
            }
            PopulateDestinationCombos();
            RenderDestinationsList();
        }
        catch (Exception ex)
        {
            Debug.WriteLine($"[BSAFE_GUI_WPF] LoadDestinations: {ex.Message}");
            AppendOutput($"[{DateTime.Now:T}] [list_destinations] ERROR " + ex.Message);
            _statusText.Text = "Error: destinations";
            ShowFeedbackOnDispatcher("Could not load destinations: " + ex.Message, true);
            if (IsServiceConnectionException(ex))
                _ = Dispatcher.BeginInvoke(() => ShowServiceUnreachableOnce());
        }
    }

    private bool TryParseDestinationsJson(string json)
    {
        try
        {
            using var doc = JsonDocument.Parse(json);
            var root = doc.RootElement;
            if (root.ValueKind != JsonValueKind.Array) return false;
            foreach (var el in root.EnumerateArray())
            {
                var name = el.TryGetProperty("name", out var n) ? n.GetString()?.Trim() : null;
                var path = el.TryGetProperty("path", out var p) ? p.GetString()?.Trim() : null;
                if (!string.IsNullOrEmpty(name) && !string.IsNullOrEmpty(path))
                {
                    _destinationsList.Add((name, path));
                    _destinationsData.Add((name, path));
                }
            }
            return true;
        }
        catch
        {
            return false;
        }
    }

    private void ParseDestinationsOutput(string output)
    {
        var lines = output.Replace("\r", "").Split('\n', StringSplitOptions.RemoveEmptyEntries);
        var isTelemetry = false;
        foreach (var l in lines)
        {
            if (l.StartsWith("DESTINATION\t", StringComparison.Ordinal)) { isTelemetry = true; break; }
        }
        if (isTelemetry)
        {
            foreach (var line in lines)
            {
                if (!line.StartsWith("DESTINATION\t", StringComparison.Ordinal)) continue;
                var rest = line.Length > 10 ? line[10..] : "";
                string? name = null, path = null;
                foreach (var kv in rest.Split('\t'))
                {
                    var eq = kv.IndexOf('=');
                    if (eq <= 0) continue;
                    var k = kv[..eq].Trim();
                    var v = eq + 1 < kv.Length ? kv[(eq + 1)..].Trim() : "";
                    if (k.Equals("name", StringComparison.OrdinalIgnoreCase)) name = v;
                    else if (k.Equals("path", StringComparison.OrdinalIgnoreCase)) path = v;
                }
                if (!string.IsNullOrEmpty(name) && !string.IsNullOrEmpty(path))
                { _destinationsList.Add((name, path)); _destinationsData.Add((name, path)); }
            }
            return;
        }
        foreach (var line in lines)
        {
            var parts = line.Split('\t');
            if (parts.Length >= 2)
            {
                var name = parts[0].Trim();
                var path = parts[1].Trim();
                if (!string.IsNullOrEmpty(name)) { _destinationsList.Add((name, path)); _destinationsData.Add((name, path)); }
            }
        }
    }

    private void PopulateDestinationCombos()
    {
        string? selectedAddPath = GetSelectedDestinationPath(_addPlanDestinationCombo);
        _addPlanDestinationCombo.Items.Clear();
        foreach (var (name, path) in _destinationsList)
        {
            var itemAdd = new ComboBoxItem { Content = name, Tag = path };
            _addPlanDestinationCombo.Items.Add(itemAdd);
        }
        if (_addPlanDestinationCombo.Items.Count > 0)
        {
            if (!string.IsNullOrEmpty(selectedAddPath))
            {
                for (var i = 0; i < _addPlanDestinationCombo.Items.Count; i++)
                    if (_addPlanDestinationCombo.Items[i] is ComboBoxItem c && c.Tag as string == selectedAddPath)
                        _addPlanDestinationCombo.SelectedIndex = i;
            }
            if (_addPlanDestinationCombo.SelectedIndex < 0) _addPlanDestinationCombo.SelectedIndex = 0;
            SyncPlanRepoFromDestinationCombo();
        }
        _recoverDestCombo.Items.Clear();
        _recoverDestCombo.Items.Add(new ComboBoxItem { Content = "(choose or type path below)", Tag = (RecoverDestinationInfo?)null });
        foreach (var (name, path) in _destinationsList)
            _recoverDestCombo.Items.Add(new ComboBoxItem { Content = $"{name} - {path}", Tag = new RecoverDestinationInfo { Name = name, Path = path } });
        if (_recoverDestCombo.Items.Count > 0 && _recoverDestCombo.SelectedIndex < 0)
            _recoverDestCombo.SelectedIndex = 0;
    }

    private void RenderDestinationsList()
    {
        _destinationsListHost.Children.Clear();
        if (_destinationsData.Count == 0)
        {
            _destinationsListHost.Children.Add(new TextBlock { Text = "No destinations. Add one below.", FontSize = 12, Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(140, 130, 140, 170)), Margin = new Thickness(8, 12, 8, 12) });
            return;
        }
        for (var i = 0; i < _destinationsData.Count; i++)
        {
            var (name, path) = _destinationsData[i];
            var row = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(4, 4, 4, 4) };
            row.Children.Add(new TextBlock { Text = name + " \u2192 ", FontSize = 12, Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(220, 200, 210, 230)), VerticalAlignment = VerticalAlignment.Center });
            var pathBlock = new TextBlock
            {
                Text = path,
                FontSize = 11,
                Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 130, 140, 170)),
                VerticalAlignment = VerticalAlignment.Center,
                TextTrimming = TextTrimming.CharacterEllipsis
            };
            row.Children.Add(pathBlock);
            var editBtn = CreateIconButton("\uE70F", "Edit");
            var destName = name;
            var destPath = path;
            editBtn.Click += (_, _) =>
            {
                _editingDestIndex = i;
                _editingDestName = destName;
                _destNameBox.Text = destName;
                _destPathBox.Text = destPath;
                _ = LoadDestinationCredentialsUserAsync(destName);
            };
            row.Children.Add(editBtn);
            var delBtn = CreateIconButton("\uE74D", "Delete this destination");
            delBtn.Click += async (_, _) => await DeleteDestinationByNameAsync(destName);
            row.Children.Add(delBtn);
            _destinationsListHost.Children.Add(row);
        }
    }

    private async Task DeleteDestinationByNameAsync(string name)
    {
        if (string.IsNullOrWhiteSpace(name)) return;
        var ok = await ExecuteIpcAsync("delete_destination", new Dictionary<string, string> { ["name"] = name });
        if (ok)
        {
            _statusText.Text = "Destination deleted.";
            ShowFeedbackOnDispatcher("Destination deleted.", false);
            if (string.Equals(_editingDestName, name, StringComparison.Ordinal))
            {
                _destNameBox.Text = "";
                _destPathBox.Text = "";
                _destUserBox.Text = "";
                _destPasswordBox.Password = "";
                _editingDestIndex = -1;
                _editingDestName = null;
            }
            await LoadDestinationsAsync();
        }
        else
        {
            _statusText.Text = "Delete failed. Check Logs.";
            ShowFeedbackOnDispatcher("Destination delete failed. Check the Logs tab for details.", true);
        }
    }

    private async Task LoadDestinationCredentialsUserAsync(string name)
    {
        try
        {
            var req = new IpcMessage { Verb = "get_destination_credentials_user" };
            req.Fields["name"] = name;
            var resp = await LocalIpcClient.RequestAsync(req);
            if (string.Equals(GetField(resp, "ok"), "1", StringComparison.Ordinal))
                _destUserBox.Text = GetField(resp, "user") ?? "";
        }
        catch { _destUserBox.Text = ""; }
    }

    private void ShowDestinationsView()
    {
        if (_planListView != null) _planListView.Visibility = Visibility.Collapsed;
        if (_planFormView != null) _planFormView.Visibility = Visibility.Collapsed;
        if (_destinationsView != null) _destinationsView.Visibility = Visibility.Visible;
        SetPlanTabHighlight(listPlans: false, destinations: true);
        ShowFeedback(null, false);
    }

    private async Task TestDestinationAsync()
    {
        var path = _destPathBox.Text?.Trim();
        if (string.IsNullOrWhiteSpace(path))
        {
            AppendOutput($"[{DateTime.Now:T}] [dest] Enter path first.");
            _statusText.Text = "Error: path required";
            ShowFeedbackOnDispatcher("Enter a path first.", true);
            return;
        }
        var name = _destNameBox.Text?.Trim();
        var user = _destUserBox.Text?.Trim();
        var password = _destPasswordBox.Password ?? "";
        if (IsUncPath(path) && !string.IsNullOrWhiteSpace(name) && !string.IsNullOrWhiteSpace(user))
        {
            await ExecuteIpcAsync("add_destination", new Dictionary<string, string> { ["name"] = name, ["repo"] = path });
            if (!string.IsNullOrEmpty(password))
                await ExecuteIpcAsync("set_destination_credentials", new Dictionary<string, string> { ["name"] = name, ["user"] = user, ["password"] = password });
        }
        AppendOutput($"[{DateTime.Now:T}] [dest] Testing read/write for: {path}");
        _statusText.Text = "Testing read/write...";
        var testFile = System.IO.Path.Combine(path, "bsafe.tmp");
        const string testContent = "bsafe-test";
        try
        {
            await Task.Run(() =>
            {
                if (!System.IO.Directory.Exists(path))
                    System.IO.Directory.CreateDirectory(path);
                System.IO.File.WriteAllText(testFile, testContent);
                var readBack = System.IO.File.ReadAllText(testFile);
                if (readBack != testContent)
                    throw new Exception("Content mismatch after read-back");
                System.IO.File.Delete(testFile);
            });
            _statusText.Text = "Destination is read/writable.";
            ShowFeedbackOnDispatcher("Destination is read/writable.", false);
            AppendOutput($"[{DateTime.Now:T}] [dest] Result: Read OK, Write OK.");
        }
        catch (Exception ex)
        {
            _statusText.Text = "Test failed.";
            ShowFeedbackOnDispatcher("Test failed: " + ex.Message, true);
            AppendOutput($"[{DateTime.Now:T}] [dest] Test failed: " + ex.Message);
            try { System.IO.File.Delete(testFile); } catch { }
        }
    }

    private async Task SaveDestinationAsync()
    {
        var name = _destNameBox.Text?.Trim();
        var path = _destPathBox.Text?.Trim();
        if (string.IsNullOrWhiteSpace(name) || string.IsNullOrWhiteSpace(path))
        {
            AppendOutput($"[{DateTime.Now:T}] [dest] Name and path required.");
            _statusText.Text = "Error: name and path required";
            ShowFeedbackOnDispatcher("Name and path are required.", true);
            return;
        }
        if (name.Contains('\\'))
        {
            AppendOutput($"[{DateTime.Now:T}] [dest] Name cannot contain backslash.");
            _statusText.Text = "Error: invalid name";
            ShowFeedbackOnDispatcher("Destination name cannot contain backslash.", true);
            return;
        }
        if (path.Contains('\t') || path.Contains('\n') || path.Contains('\r'))
        {
            AppendOutput($"[{DateTime.Now:T}] [dest] Path cannot contain tab or newline.");
            _statusText.Text = "Error: invalid path";
            ShowFeedbackOnDispatcher("Destination path cannot contain tab or newline characters.", true);
            return;
        }
        AppendOutput($"[{DateTime.Now:T}] [dest] Saving destination \"{name}\" -> {path}");
        _statusText.Text = "Saving destination...";
        if (!string.IsNullOrEmpty(_editingDestName) && !string.Equals(_editingDestName, name, StringComparison.Ordinal))
        {
            await ExecuteIpcAsync("delete_destination", new Dictionary<string, string> { ["name"] = _editingDestName });
        }
        var ok = await ExecuteIpcAsync("add_destination", new Dictionary<string, string> { ["name"] = name, ["repo"] = path });
        if (ok && IsUncPath(path))
        {
            var user = _destUserBox.Text?.Trim();
            var password = _destPasswordBox.Password ?? "";
            if (!string.IsNullOrWhiteSpace(user) && !string.IsNullOrEmpty(password))
                await ExecuteIpcAsync("set_destination_credentials", new Dictionary<string, string> { ["name"] = name, ["user"] = user, ["password"] = password });
            else if (!string.IsNullOrWhiteSpace(user) && string.IsNullOrEmpty(password))
                ShowFeedbackOnDispatcher("Credentials not saved: enter the password and click Save again so backup and BSAFE.exe --destination can use this destination.", true);
        }
        if (ok)
        {
            _statusText.Text = "Destination saved.";
            ShowFeedbackOnDispatcher("Destination saved successfully.", false);
            AppendOutput($"[{DateTime.Now:T}] [dest] Destination \"{name}\" saved successfully.");
            _editingDestIndex = -1;
            _editingDestName = null;
            await LoadDestinationsAsync();
        }
        else
        {
            _statusText.Text = "Save failed. Check Logs.";
            ShowFeedbackOnDispatcher("Destination save failed. Check the Logs tab for details.", true);
            AppendOutput($"[{DateTime.Now:T}] [dest] Save failed. See message above.");
        }
    }

    private async Task DeleteDestinationAsync()
    {
        var name = _destNameBox.Text?.Trim();
        if (string.IsNullOrWhiteSpace(name))
        {
            _statusText.Text = "Select a destination (click Edit on a row) or use the delete icon next to a destination.";
            return;
        }
        await DeleteDestinationByNameAsync(name);
    }

    private StackPanel BuildScheduleForm()
    {
        var daysRow1 = new StackPanel { Orientation = Orientation.Horizontal };
        foreach (var chk in new[] { _scheduleDayMon, _scheduleDayTue, _scheduleDayWed, _scheduleDayThu })
            daysRow1.Children.Add(StyledInput(chk));
        var daysRow2 = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 4, 0, 0) };
        foreach (var chk in new[] { _scheduleDayFri, _scheduleDaySat, _scheduleDaySun })
            daysRow2.Children.Add(StyledInput(chk));
        var inner = new StackPanel();
        inner.Children.Add(daysRow1);
        inner.Children.Add(daysRow2);
        var intervalLabel = Labeled("Interval", StyledInput(_scheduleIntervalBox));
        intervalLabel.Margin = new Thickness(0, 8, 0, 0);
        inner.Children.Add(intervalLabel);
        var startRow = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 4, 0, 0) };
        startRow.Children.Add(StyledInput(_scheduleStartHourBox));
        startRow.Children.Add(new TextBlock { Text = " : ", VerticalAlignment = VerticalAlignment.Center, Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 130, 140, 170)) });
        startRow.Children.Add(StyledInput(_scheduleStartMinBox));
        var startLabel = Labeled("Start", startRow);
        startLabel.Margin = new Thickness(0, 4, 0, 0);
        inner.Children.Add(startLabel);
        var endRow = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 4, 0, 0) };
        endRow.Children.Add(StyledInput(_scheduleEndHourBox));
        endRow.Children.Add(new TextBlock { Text = " : ", VerticalAlignment = VerticalAlignment.Center, Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 130, 140, 170)) });
        endRow.Children.Add(StyledInput(_scheduleEndMinBox));
        var endLabel = Labeled("End", endRow);
        endLabel.Margin = new Thickness(0, 4, 0, 0);
        inner.Children.Add(endLabel);
        return inner;
    }

    private StackPanel BuildVolumeSelectionPanel()
    {
        var labelColor = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 130, 140, 170));
        var panel = new StackPanel();
        panel.Children.Add(new TextBlock { Text = "Volume", FontSize = 12, Foreground = labelColor });

        var selectionRow = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 4, 0, 0) };
        selectionRow.Children.Add(StyledInput(_planVolumeCombo));
        var addBtn = BtnSub("Add", (_, _) => AddSelectedVolume());
        addBtn.Margin = new Thickness(6, 0, 0, 0);
        selectionRow.Children.Add(addBtn);
        var removeBtn = BtnSub("Remove", (_, _) => RemoveSelectedVolume());
        removeBtn.Margin = new Thickness(4, 0, 0, 0);
        selectionRow.Children.Add(removeBtn);
        panel.Children.Add(selectionRow);

        _planVolumeList.Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 20, 24, 46));
        _planVolumeList.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230));
        _planVolumeList.BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(80, 70, 82, 150));
        _planVolumeList.BorderThickness = new Thickness(1);
        _planVolumeList.Margin = new Thickness(0, 4, 0, 0);
        panel.Children.Add(_planVolumeList);

        return panel;
    }

    private void PopulateVolumeCombo()
    {
        _planVolumeCombo.Items.Clear();
        var physicalDisks = GetPhysicalDiskCount();
        for (var i = 0; i < physicalDisks; i++)
        {
            _planVolumeCombo.Items.Add(new ComboBoxItem { Content = $"Disk {i}", Tag = $"disk:{i}" });
        }

        foreach (var drive in DriveInfo.GetDrives())
        {
            if (drive.DriveType == DriveType.Fixed || drive.DriveType == DriveType.Removable)
            {
                var name = drive.Name.TrimEnd('\\');
                var label = drive.IsReady && !string.IsNullOrWhiteSpace(drive.VolumeLabel)
                    ? $"{name} ({drive.VolumeLabel})"
                    : name;
                _planVolumeCombo.Items.Add(new ComboBoxItem { Content = label, Tag = $"vol:{drive.Name.TrimEnd('\\')}" });
            }
        }
        _planVolumeCombo.SelectedIndex = 0;
    }

    private static int GetPhysicalDiskCount()
    {
        try
        {
            using var searcher = new System.Management.ManagementObjectSearcher("SELECT * FROM Win32_DiskDrive");
            using var collection = searcher.Get();
            return collection.Count;
        }
        catch
        {
            return 1;
        }
    }

    private void AddSelectedVolume()
    {
        if (_planVolumeCombo.SelectedItem is not ComboBoxItem item || item.Tag is not string tag) return;

        if (tag.StartsWith("disk:"))
        {
            _selectedVolumes.Clear();
            _selectedVolumes.Add(tag);
            _planWholeDisk = true;
            _planDiskIndex = int.TryParse(tag.Substring(5), out var d) ? d : 0;
        }
        else if (tag.StartsWith("vol:"))
        {
            if (_planWholeDisk)
            {
                _selectedVolumes.Clear();
                _planWholeDisk = false;
            }
            var vol = tag.Substring(4);
            if (!_selectedVolumes.Contains(vol))
                _selectedVolumes.Add(vol);
        }
        RefreshVolumeList();
    }

    private void RemoveSelectedVolume()
    {
        if (_planVolumeList.SelectedItem is not string selected) return;
        if (selected.StartsWith("Disk "))
        {
            var diskIdx = selected.Substring("Disk ".Length);
            _selectedVolumes.Remove($"disk:{diskIdx}");
            _planWholeDisk = false;
        }
        else
        {
            _selectedVolumes.Remove(selected);
        }
        if (_selectedVolumes.Count == 0)
            _planWholeDisk = false;
        RefreshVolumeList();
    }

    private void RefreshVolumeList()
    {
        _planVolumeList.Items.Clear();
        foreach (var v in _selectedVolumes)
        {
            if (v.StartsWith("disk:"))
                _planVolumeList.Items.Add($"Disk {v.Substring(5)}");
            else
                _planVolumeList.Items.Add(v);
        }
    }

    private StackPanel BuildRecoverSection()
    {
        var sp = new StackPanel();
        sp.Children.Add(SectionTitle("Recover: browse snapshots, mount as drive, or restore to image"));
        sp.Children.Add(new TextBlock
        {
            Text = "Select a destination or repo path, then Refresh to see snapshots. Mount as drive to browse in Explorer, or restore a snapshot to VHD/VHDX/IMG/ISO/WIM. File-level: search in snapshot and restore selected files. Bare-metal restore is done from WinPE.",
            FontSize = 12,
            TextWrapping = TextWrapping.Wrap,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(170, 140, 150, 180)),
            Margin = new Thickness(2, 0, 0, 4)
        });
        _recoverDestCombo.SelectionChanged += (_, _) =>
        {
            if (_recoverDestCombo.SelectedItem is ComboBoxItem c)
            {
                if (c.Tag is RecoverDestinationInfo d)
                    _recoverRepoBox.Text = NormalizeRepoPath(d.Path ?? "") ?? "";
                else
                    _recoverRepoBox.Text = "";
            }
        };
        _recoverFormatCombo.Items.Add(new ComboBoxItem { Content = "VHDX (dynamic)", Tag = "vhdx-dynamic" });
        _recoverFormatCombo.Items.Add(new ComboBoxItem { Content = "VHD (dynamic)", Tag = "vhd-dynamic" });
        _recoverFormatCombo.Items.Add(new ComboBoxItem { Content = "VHDX (fixed)", Tag = "vhdx" });
        _recoverFormatCombo.Items.Add(new ComboBoxItem { Content = "VHD (fixed)", Tag = "vhd" });
        _recoverFormatCombo.Items.Add(new ComboBoxItem { Content = "IMG / raw", Tag = "img" });
        _recoverFormatCombo.Items.Add(new ComboBoxItem { Content = "ISO", Tag = "iso" });
        _recoverFormatCombo.Items.Add(new ComboBoxItem { Content = "WIM (Windows Imaging)", Tag = "wim" });
        if (_recoverFormatCombo.Items.Count > 0) _recoverFormatCombo.SelectedIndex = 0;

        var cardContent = new StackPanel { Margin = new Thickness(0, 4, 0, 0) };
        cardContent.Children.Add(Labeled("Use destination", StyledInput(_recoverDestCombo)));
        cardContent.Children.Add(Labeled("Repo path", RepoPathWithBrowse(_recoverRepoBox)));
        cardContent.Children.Add(Row(
            BtnSub("Refresh snapshots", async (_, _) => await ListSnapshotsAsync())
        ));
        cardContent.Children.Add(Labeled("Snapshot (restore points)", StyledInput(_recoverSnapshotCombo)));

        cardContent.Children.Add(WithTopMargin(new TextBlock
        {
            Text = "Mount or restore to image",
            FontSize = 12,
            FontWeight = FontWeights.SemiBold,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 170, 180, 210)),
            Margin = new Thickness(0, 12, 0, 4)
        }, 8));
        cardContent.Children.Add(Row(
            BtnSub("Mount as drive", async (_, _) => await MountRecoveryAsync()),
            new TextBlock { Text = "  Runs in background; use Unmount below or right-click drive in Explorer.", FontSize = 11, Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(160, 140, 150, 180)), VerticalAlignment = VerticalAlignment.Center }
        ));
        _recoverMountedPanel = new StackPanel { Margin = new Thickness(0, 6, 0, 0) };
        cardContent.Children.Add(Labeled("Mounted BSAFE drives", _recoverMountedPanel));
        cardContent.Children.Add(Row(
            Labeled("Format", StyledInput(_recoverFormatCombo)),
            Labeled("Output path", StyledInput(_recoverOutPathBox)),
            BtnSub("Browse…", (_, _) => _ = PickFileOrFolderForRecoverOutAsync())
        ));
        cardContent.Children.Add(Row(BtnSub("Restore to image", async (_, _) => await RestoreToImageAsync())));

        cardContent.Children.Add(WithTopMargin(new TextBlock
        {
            Text = "Browse files in snapshot",
            FontSize = 12,
            FontWeight = FontWeights.SemiBold,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 170, 180, 210)),
            Margin = new Thickness(0, 12, 0, 4)
        }, 8));
        cardContent.Children.Add(Row(
            BtnSub("Search in snapshot", async (_, _) => await SearchInSnapshotAsync())
        ));
        cardContent.Children.Add(Labeled("Search path or pattern (e.g. * or C:\\Users\\*.doc)", StyledInput(_recoverSearchBox)));
        cardContent.Children.Add(new TextBlock
        {
            Text = "Files in snapshot (select one or more, then Restore selected)",
            FontSize = 12,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 130, 140, 170)),
            Margin = new Thickness(2, 4, 0, 2)
        });
        cardContent.Children.Add(new Border
        {
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(50, 70, 82, 150)),
            BorderThickness = new Thickness(1),
            CornerRadius = new CornerRadius(4),
            Padding = new Thickness(4),
            Child = StyledInput(_recoverFileList)
        });
        cardContent.Children.Add(Row(BtnSub("Restore selected files", async (_, _) => await RestoreSelectedAsync())));

        sp.Children.Add(GlassCard(cardContent, 16, 14));
        return sp;
    }

    private async Task PickFileOrFolderForRecoverOutAsync()
    {
        var formatTag = (_recoverFormatCombo.SelectedItem as ComboBoxItem)?.Tag as string ?? "vhdx-dynamic";
        var isWim = formatTag == "wim";
        string path;
        if (isWim)
        {
            var dlg = new Microsoft.Win32.SaveFileDialog
            {
                Filter = "WIM files|*.wim|All files|*.*",
                DefaultExt = "wim",
                FileName = "restore.wim"
            };
            if (dlg.ShowDialog() != true) return;
            path = dlg.FileName;
        }
        else
        {
            var picked = await PickFolderAsync();
            if (string.IsNullOrEmpty(picked)) return;
            path = picked!;
            var ext = formatTag switch { "img" or "raw" => ".img", "iso" => ".iso", "vhd" or "vhd-dynamic" => ".vhd", _ => ".vhdx" };
            path = System.IO.Path.Combine(path, "restore" + ext);
        }
        _recoverOutPathBox.Text = path;
    }

    private static string GetBsafeExePath()
    {
        var baseDir = AppContext.BaseDirectory;
        if (!string.IsNullOrEmpty(baseDir))
        {
            var exeInSameDir = Path.Combine(baseDir.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar), "BSAFE.exe");
            if (File.Exists(exeInSameDir))
                return exeInSameDir;
        }
        var installDir = Environment.GetEnvironmentVariable("BSAFE_INSTALL_DIR");
        if (!string.IsNullOrWhiteSpace(installDir))
        {
            var exeInInstall = Path.Combine(installDir.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar), "BSAFE.exe");
            if (File.Exists(exeInInstall))
                return exeInInstall;
        }
        return "BSAFE.exe";
    }

    private async Task MountRecoveryAsync()
    {
        var repo = _recoverRepoBox.Text?.Trim();
        if (string.IsNullOrWhiteSpace(repo))
        {
            ShowFeedbackOnDispatcher("Enter a repo path or select a destination first.", true);
            return;
        }
        string? manifest = null;
        if (_recoverSnapshotCombo.SelectedItem is ComboBoxItem item && item.Tag is string tag)
            manifest = tag;
        var destArg = "";
        if (_recoverDestCombo.SelectedItem is ComboBoxItem { Tag: RecoverDestinationInfo d })
            destArg = $" --destination \"{EscapeCliArg(d.Name)}\"";
        var repoArg = $" --repo \"{EscapeCliArg(repo)}\"";
        var manifestArg = string.IsNullOrEmpty(manifest) ? " --latest" : $" --manifest \"{EscapeCliArg(manifest)}\"";
        var args = "mount" + repoArg + destArg + manifestArg + " --no-console";
        var exePath = GetBsafeExePath();
        try
        {
            var psi = new ProcessStartInfo
            {
                FileName = exePath,
                Arguments = args,
                UseShellExecute = false,
                CreateNoWindow = true,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                WorkingDirectory = Path.GetDirectoryName(exePath) ?? Environment.CurrentDirectory
            };
            var p = Process.Start(psi);
            if (p == null)
            {
                ShowFeedbackOnDispatcher("Could not start mount process.", true);
                return;
            }
            AppendOutput($"[{DateTime.Now:T}] [recover] Launched: BSAFE.exe {args}");
            ShowFeedbackOnDispatcher("Mount started. Drive will appear shortly; use Unmount below or right-click the drive in Explorer to dismount.", false);
            _ = Task.Run(async () =>
            {
                var sb = new StringBuilder();
                void AppendFromReader(StreamReader r)
                {
                    try
                    {
                        while (r.ReadLine() is { } line)
                        {
                            lock (sb) sb.AppendLine(line);
                        }
                    }
                    catch { /* ignore */ }
                }
                var outTask = Task.Run(() => AppendFromReader(p.StandardOutput));
                var errTask = Task.Run(() => AppendFromReader(p.StandardError));
                await Task.WhenAny(outTask, errTask, Task.Delay(8000));
                string captured;
                lock (sb) captured = sb.ToString().Trim();
                if (!string.IsNullOrEmpty(captured))
                {
                    await Dispatcher.InvokeAsync(() =>
                    {
                        foreach (var line in captured.Split('\n'))
                        {
                            var t = line.Trim();
                            if (!string.IsNullOrEmpty(t))
                                AppendOutput($"[{DateTime.Now:T}] [mount] {t}");
                        }
                    });
                }
                p.WaitForExit(2000);
                if (p.HasExited && p.ExitCode != 0)
                {
                    await Dispatcher.InvokeAsync(() =>
                    {
                        AppendOutput($"[{DateTime.Now:T}] [recover] Mount process exited with code " + p.ExitCode);
                        ShowFeedbackOnDispatcher("Mount failed (exit code " + p.ExitCode + "). Check Logs tab for details.", true);
                    });
                }
                await Task.Delay(500);
                await Dispatcher.InvokeAsync(RefreshMountedDrives);
            });
        }
        catch (Exception ex)
        {
            AppendOutput($"[{DateTime.Now:T}] [recover] Mount launch failed: {ex.Message}");
            var hint = exePath == "BSAFE.exe"
                ? "Could not start BSAFE.exe (not found in app directory or PATH). Run from an elevated prompt: BSAFE.exe " + args
                : "Could not start BSAFE.exe: " + ex.Message + ". Try running from an elevated prompt: BSAFE.exe " + args;
            ShowFeedbackOnDispatcher(hint, true);
        }
        await Task.CompletedTask;
    }

    private static string GetMountsDir()
    {
        var path = Environment.GetFolderPath(Environment.SpecialFolder.CommonApplicationData);
        return Path.Combine(path, "BSAFE", "mounts");
    }

    private void RefreshMountedDrives()
    {
        if (_recoverMountedPanel == null) return;
        _recoverMountedPanel.Children.Clear();
        var dir = GetMountsDir();
        if (!Directory.Exists(dir)) return;
        foreach (var f in Directory.EnumerateFiles(dir, "*.txt"))
        {
            try
            {
                var line = File.ReadAllText(f).Trim();
                var parts = line.Split(',');
                if (parts.Length < 2) continue;
                if (!int.TryParse(parts[0].Trim(), out var pid) || pid <= 0) continue;
                var drive = parts[1].Trim().ToUpperInvariant();
                if (drive.Length != 1 || drive[0] < 'A' || drive[0] > 'Z') continue;
                if (!IsProcessRunning(pid))
                {
                    try { File.Delete(f); } catch { /* ignore */ }
                    continue;
                }
                var driveLabel = drive + ":\\";
                var unbind = BtnSub("Unmount", async (_, _) => await UnmountDriveAsync(driveLabel));
                _recoverMountedPanel.Children.Add(Row(
                    new TextBlock { Text = driveLabel, FontSize = 13, VerticalAlignment = VerticalAlignment.Center, Margin = new Thickness(0, 0, 12, 0) },
                    unbind
                ));
            }
            catch { /* ignore */ }
        }
        if (_recoverMountedPanel.Children.Count == 0)
            _recoverMountedPanel.Children.Add(new TextBlock { Text = "No BSAFE drives mounted.", FontSize = 12, Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 130, 140, 170)) });
    }

    private static bool IsProcessRunning(int pid)
    {
        try
        {
            using var p = Process.GetProcessById(pid);
            return !p.HasExited;
        }
        catch { return false; }
    }

    private async Task UnmountDriveAsync(string driveLabel)
    {
        var letter = driveLabel.Length >= 1 ? driveLabel[0].ToString() : "";
        if (string.IsNullOrEmpty(letter)) return;
        var exePath = GetBsafeExePath();
        try
        {
            var psi = new ProcessStartInfo
            {
                FileName = exePath,
                Arguments = $"mount --unmount {letter}",
                UseShellExecute = false,
                CreateNoWindow = true,
                WorkingDirectory = Path.GetDirectoryName(exePath) ?? Environment.CurrentDirectory
            };
            var p = Process.Start(psi);
            if (p != null) await Task.Run(() => p.WaitForExit(5000));
            RefreshMountedDrives();
            ShowFeedbackOnDispatcher($"Unmount {driveLabel} requested.", false);
        }
        catch (Exception ex)
        {
            AppendOutput($"[{DateTime.Now:T}] [recover] Unmount failed: {ex.Message}");
            ShowFeedbackOnDispatcher("Unmount failed: " + ex.Message, true);
        }
    }

    private async Task RestoreToImageAsync()
    {
        var repo = _recoverRepoBox.Text?.Trim();
        if (string.IsNullOrWhiteSpace(repo))
        {
            ShowFeedbackOnDispatcher("Enter a repo path or select a destination first.", true);
            return;
        }
        string? manifest = null;
        if (_recoverSnapshotCombo.SelectedItem is ComboBoxItem item && item.Tag is string tag)
            manifest = tag;
        if (string.IsNullOrWhiteSpace(manifest))
        {
            ShowFeedbackOnDispatcher("Select a snapshot first (Refresh snapshots, then pick one).", true);
            return;
        }
        var formatTag = (_recoverFormatCombo.SelectedItem as ComboBoxItem)?.Tag as string ?? "vhdx-dynamic";
        var outPath = _recoverOutPathBox.Text?.Trim();
        if (string.IsNullOrWhiteSpace(outPath))
        {
            ShowFeedbackOnDispatcher("Choose an output path for the image.", true);
            return;
        }
        var destArg = "";
        if (_recoverDestCombo.SelectedItem is ComboBoxItem { Tag: RecoverDestinationInfo d })
            destArg = $" --destination \"{EscapeCliArg(d.Name)}\"";
        var repoArg = $" --repo \"{EscapeCliArg(repo)}\"";
        var isDiskManifest = manifest.EndsWith(".bdm", StringComparison.OrdinalIgnoreCase);
        var manifestArg = isDiskManifest
            ? $" --disk-manifest \"{EscapeCliArg(manifest)}\""
            : $" --manifest \"{EscapeCliArg(manifest)}\"";
        var outArg = $" --out \"{EscapeCliArg(outPath)}\"";
        string args;
        if (formatTag == "wim" && !isDiskManifest)
        {
            args = "export-wim" + repoArg + destArg + manifestArg + outArg + " --telemetry";
        }
        else
        {
            args = "restore" + repoArg + destArg + manifestArg + outArg + $" --format {formatTag}" + " --telemetry";
        }
        _busyRing.IsIndeterminate = true;
        _statusText.Text = "Restoring to image...";
        var ok = false;
        try
        {
            var req = new IpcMessage { Verb = "run_cli" };
            req.Fields["args"] = args;
            var resp = await LocalIpcClient.RequestAsync(req);
            ok = string.Equals(GetField(resp, "ok"), "1", StringComparison.Ordinal);
            AppendOutput($"[{DateTime.Now:T}] [recover] {(ok ? "OK" : "ERROR")} {GetField(resp, "message")}");
            if (ok)
                ShowFeedbackOnDispatcher("Restore completed: " + outPath, false);
            else
                ShowFeedbackOnDispatcher("Restore failed. Check the Logs tab.", true);
        }
        catch (Exception ex)
        {
            AppendOutput($"[{DateTime.Now:T}] [recover] ERROR " + ex.Message);
            ShowFeedbackOnDispatcher("Restore failed: " + ex.Message, true);
        }
        finally
        {
            _busyRing.IsIndeterminate = false;
            _statusText.Text = ok ? "Done: restore" : "Error: restore";
        }
    }

    private StackPanel BuildReportsSection()
    {
        var sp = new StackPanel();
        sp.Children.Add(SectionTitle("Reports"));
        sp.Children.Add(new TextBlock
        {
            Text = "Email backup/restore reports to an address. Configure SMTP (or use Manager for central notification). Can be managed from the Manager GUI.",
            FontSize = 12,
            TextWrapping = TextWrapping.Wrap,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(170, 140, 150, 180)),
            Margin = new Thickness(2, 0, 0, 4)
        });
        var cardContent = new StackPanel
        {
            Children =
            {
                Labeled("Email To", StyledInput(_reportEmailTo)),
                Labeled("From (optional)", StyledInput(_reportEmailFrom)),
                WithTopMargin(new TextBlock
                {
                    Text = "SMTP server settings",
                    FontSize = 12,
                    FontWeight = FontWeights.SemiBold,
                    Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 170, 180, 210)),
                    Margin = new Thickness(0, 12, 0, 4)
                }, 0),
                Labeled("SMTP server (host)", StyledInput(_reportSmtpHost)),
                Row(
                    Labeled("SMTP port", StyledInput(_reportSmtpPort)),
                    StyledInput(_reportSmtpUseTls)
                ),
                Labeled("SMTP user (required for authenticated SMTP)", StyledInput(_reportSmtpUser)),
                Labeled("SMTP password (required for authenticated SMTP)", PasswordWithReveal(_reportSmtpPassword)),
                WithTopMargin(Row(
                    BtnSub("Save", async (_, _) => await SaveReportEmailConfigAsync()),
                    BtnSub("Clear", async (_, _) => await ClearReportEmailConfigAsync()),
                    BtnSub("Test", async (_, _) => await TestReportEmailAsync())
                ), 14)
            }
        };
        sp.Children.Add(GlassCard(cardContent, 16, 14));
        return sp;
    }

    private StackPanel BuildLogsSection()
    {
        var sp = new StackPanel();
        sp.Children.Add(SectionTitle("Logs"));
        sp.Children.Add(GlassCard(new StackPanel
        {
            Children =
            {
                Row(
                    BtnSub("Status", async (_, _) => await ExecuteIpcAsync("status")),
                    BtnSub("Clear", (_, _) => { _outputBox.Text = string.Empty; _statusText.Text = "Logs cleared"; })
                ),
                StyledInput(_outputBox)
            }
        }, 16, 14));
        return sp;
    }

    private StackPanel BuildLicenseSection()
    {
        var activateBtn = BtnSub("Activate", async (_, _) =>
        {
            var licKey = _apiKeyBox.Text.Trim();
            if (string.IsNullOrWhiteSpace(licKey))
            {
                AppendOutput($"[{DateTime.Now:T}] [license] License key is required.");
                _statusText.Text = "Error: license key required";
                ShowFeedbackOnDispatcher("License key is required.", true);
                return;
            }
            if (!Regex.IsMatch(licKey, "^BSAFE-[A-Z0-9]{4,8}-[A-Z0-9]{8}-[A-Z0-9]{8}-[A-Z0-9]{8}$", RegexOptions.IgnoreCase))
            {
                AppendOutput($"[{DateTime.Now:T}] [license] License key format is invalid.");
                _statusText.Text = "Error: invalid license key format";
                ShowFeedbackOnDispatcher("License key format is invalid (expected BSAFE-XXXX-XXXXXXXX-XXXXXXXX-XXXXXXXX).", true);
                return;
            }
            var server = _licenseServerUrlBox.Text?.Trim();
            if (string.IsNullOrWhiteSpace(server)) server = ManagedApiServerUrl;
            var licenseFields = new Dictionary<string, string>
            {
                ["server"] = server,
                ["licenseKey"] = licKey,
                ["dontVerify"] = _dontVerifyCheck.IsChecked == true ? "1" : "0"
            };
            await ExecuteIpcAsync("license_activate", licenseFields);
        });
        var sp = new StackPanel();
        sp.Children.Add(SectionTitle("License"));
        sp.Children.Add(GlassCard(new StackPanel
        {
            Children =
            {
                _licenseStatusBadge,
                _licensePlanText,
                new TextBlock
                {
                    Text = "Activate a license with or without a Manager. Set the license server URL below; enter your key and click Activate.",
                    FontSize = 12,
                    TextWrapping = TextWrapping.Wrap,
                    Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 130, 140, 170))
                },
                Labeled("License server URL", StyledInput(_licenseServerUrlBox)),
                Labeled("License Key", StyledInput(_apiKeyBox)),
                _dontVerifyCheck,
                Row(
                    activateBtn,
                    BtnSub("Refresh", async (_, _) =>
                    {
                        var srv = _licenseServerUrlBox.Text?.Trim();
                        if (string.IsNullOrWhiteSpace(srv)) srv = ManagedApiServerUrl;
                        var f = new Dictionary<string, string> { ["server"] = srv, ["dontVerify"] = _dontVerifyCheck.IsChecked == true ? "1" : "0" };
                        await ExecuteIpcAsync("license_refresh", f);
                    }),
                    BtnSub("Status", async (_, _) => await ExecuteIpcAsync("license_status", null)),
                    BtnSub("Clear Cache", async (_, _) => await ExecuteIpcAsync("license_clear", new Dictionary<string, string>()))
                )
            }
        }, 16, 14));
        return sp;
    }

    private StackPanel BuildAboutSection(string ver)
    {
        var mutedBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 160, 170, 195));
        var bodyBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(220, 200, 210, 230));
        var sp = new StackPanel();
        sp.Children.Add(SectionTitle("About"));
        sp.Children.Add(GlassCard(new StackPanel
        {
            Children =
            {
                new TextBlock { Text = "About", FontSize = 12, FontWeight = FontWeights.SemiBold, Foreground = new SolidColorBrush(System.Windows.Media.Colors.White) },
                Row(
                    new TextBlock { Text = $"Version {ver}", FontSize = 12, Foreground = mutedBrush, VerticalAlignment = VerticalAlignment.Center },
                    BtnSub("Check for updates", async (_, _) => await CheckForUpdatesAsync())
                ),
                _updateStatusText,
                CreateUpdateNowButton(),
                new TextBlock { Margin = new Thickness(0, 8, 0, 0) },
                new TextBlock
                {
                    Inlines =
                    {
                        new Run { Text = "BSAFE: ", FontSize = 12, Foreground = bodyBrush },
                        new Run { Text = "protect what matters", FontSize = 12, Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 96, 165, 250)) },
                        new Run { Text = ", without complexity. Backup, recovery, and management in one workspace.", FontSize = 12, Foreground = bodyBrush }
                    },
                    TextWrapping = TextWrapping.Wrap,
                    LineHeight = 18
                },
                new TextBlock { Margin = new Thickness(0, 12, 0, 0) },
                new TextBlock { Text = "Site Support", FontSize = 12, FontWeight = FontWeights.SemiBold, Foreground = new SolidColorBrush(System.Windows.Media.Colors.White) },
                LinkRow("Web", PortalWebsite, mutedBrush),
                LinkRow("Support", SupportDocsUrl, mutedBrush),
                new TextBlock { Margin = new Thickness(0, 12, 0, 0) },
                new TextBlock { Text = "© bsafesoft.com", FontSize = 12, Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 140, 150, 180)) },
                new TextBlock { Margin = new Thickness(0, 12, 0, 0) },
                BtnSub("Open Portal", (_, _) => SafeOpenUrl(PortalWebsite, "about"))
            }
        }, 16, 14));
        return sp;
    }

    private Button NavBtn(string key, string title)
    {
        var textBlock = new TextBlock
        {
            Text = title,
            FontSize = 13,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 110, 120, 150))
        };
        var indicator = new Border
        {
            Height = 2,
            Margin = new Thickness(2, 3, 2, 0),
            CornerRadius = new CornerRadius(1),
            Background = new SolidColorBrush(System.Windows.Media.Colors.Transparent)
        };
        var stack = new StackPanel();
        stack.Children.Add(textBlock);
        stack.Children.Add(indicator);

        var b = new Button
        {
            Content = stack,
            Padding = new Thickness(10, 6, 10, 4),
            Margin = new Thickness(0, 0, 1, 0),
            BorderThickness = new Thickness(0)
        };
        b.Background = new SolidColorBrush(System.Windows.Media.Colors.Transparent);
        b.BorderBrush = new SolidColorBrush(System.Windows.Media.Colors.Transparent);
        b.Click += (_, _) => ShowSection(key);
        _navButtons[key] = b;
        return b;
    }

    private UIElement LinkRow(string label, string url, System.Windows.Media.Brush foregroundBrush)
    {
        var grid = new Grid { Margin = new Thickness(0, 2, 0, 2) };
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(64, GridUnitType.Pixel) });
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        var labelBlock = new TextBlock
        {
            Text = label + ":",
            FontSize = 12,
            Foreground = foregroundBrush,
            VerticalAlignment = VerticalAlignment.Center
        };
        Grid.SetColumn(labelBlock, 0);
        grid.Children.Add(labelBlock);
        var copyBtn = new Button
        {
            Content = new TextBlock
            {
                Text = "\uE8C8",
                FontFamily = new FontFamily("Segoe MDL2 Assets"),
                FontSize = 12,
                Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 160, 170, 195))
            },
            Padding = new Thickness(4, 2, 4, 2),
            Margin = new Thickness(4, 0, 4, 0),
            VerticalAlignment = VerticalAlignment.Center
        };
        copyBtn.Background = new SolidColorBrush(System.Windows.Media.Colors.Transparent);
        copyBtn.BorderBrush = new SolidColorBrush(System.Windows.Media.Colors.Transparent);
        copyBtn.Click += (_, _) =>
        {
            if (!IsSafeWebUrl(url))
            {
                _statusText.Text = "Blocked: invalid URL";
                return;
            }
            try
            {
                System.Windows.Clipboard.SetText(url);
                _statusText.Text = "Link copied";
            }
            catch (Exception ex) { _statusText.Text = "Copy failed: " + ex.Message; }
        };
        Grid.SetColumn(copyBtn, 1);
        grid.Children.Add(copyBtn);
        copyBtn.ToolTip = "Copy link";
        var linkText = new TextBlock
        {
            Text = url,
            FontSize = 12,
            Foreground = foregroundBrush,
            VerticalAlignment = VerticalAlignment.Center
        };
        var linkBtn = new Button
        {
            Content = linkText,
            HorizontalAlignment = System.Windows.HorizontalAlignment.Left,
            HorizontalContentAlignment = System.Windows.HorizontalAlignment.Left,
            Padding = new Thickness(0, 2, 0, 2),
            MinWidth = 0,
            Background = new SolidColorBrush(System.Windows.Media.Colors.Transparent),
            BorderThickness = new Thickness(0)
        };
        linkBtn.Background = new SolidColorBrush(System.Windows.Media.Colors.Transparent);
        linkBtn.BorderBrush = new SolidColorBrush(System.Windows.Media.Colors.Transparent);
        linkBtn.MouseEnter += (_, _) =>
        {
            linkText.Foreground = new SolidColorBrush(System.Windows.Media.Colors.White);
            linkText.FontWeight = FontWeights.Bold;
        };
        linkBtn.MouseLeave += (_, _) =>
        {
            linkText.Foreground = foregroundBrush;
            linkText.FontWeight = FontWeights.Normal;
        };
        linkBtn.Click += (_, _) => SafeOpenUrl(url, "link");
        Grid.SetColumn(linkBtn, 2);
        grid.Children.Add(linkBtn);
        return grid;
    }

    private void RegisterSection(string key, UIElement content)
    {
        var scroll = new ScrollViewer
        {
            Content = content,
            VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
            HorizontalScrollBarVisibility = ScrollBarVisibility.Auto
        };
        var host = new Border
        {
            Child = scroll,
            Visibility = Visibility.Collapsed
        };
        _sections[key] = host;
        _sectionHost.Children.Add(host);
    }

    private void ShowSection(string key)
    {
        _currentSection = key ?? "service";
        foreach (var kv in _sections)
        {
            kv.Value.Visibility = string.Equals(kv.Key, key, StringComparison.OrdinalIgnoreCase)
                ? Visibility.Visible
                : Visibility.Collapsed;
        }
        if (string.Equals(key, "service", StringComparison.OrdinalIgnoreCase))
            _ = RefreshActivityStateAsync();
        if (string.Equals(key, "plans", StringComparison.OrdinalIgnoreCase))
            _ = RefreshActivityStateAsync();
        if (string.Equals(key, "licensing", StringComparison.OrdinalIgnoreCase))
            _ = RefreshManagerStatusAsync();
        if (string.Equals(key, "license", StringComparison.OrdinalIgnoreCase) || string.Equals(key, "about", StringComparison.OrdinalIgnoreCase))
        {
            if (string.IsNullOrWhiteSpace(_licenseServerUrlBox.Text))
                _licenseServerUrlBox.Text = ManagedApiServerUrl;
        }
        if (string.Equals(key, "about", StringComparison.OrdinalIgnoreCase))
            _ = RefreshAboutInfoAsync();
        if (string.Equals(key, "recover", StringComparison.OrdinalIgnoreCase))
        {
            if (string.IsNullOrWhiteSpace(_recoverRepoBox.Text) && !string.IsNullOrWhiteSpace(_planRepoBox.Text))
                _recoverRepoBox.Text = _planRepoBox.Text.Trim();
            RefreshMountedDrives();
        }
        if (string.Equals(key, "plans", StringComparison.OrdinalIgnoreCase))
        {
            _ = LoadDestinationsAsync();
            ShowPlanListView();
            _ = ListPlansAsync();
        }
        if (string.Equals(key, "reports", StringComparison.OrdinalIgnoreCase))
        {
            _ = LoadReportEmailConfigAsync();
        }
        foreach (var kv in _navButtons)
        {
            var active = string.Equals(kv.Key, key, StringComparison.OrdinalIgnoreCase);
            if (kv.Value.Content is StackPanel sp && sp.Children.Count >= 2)
            {
                if (sp.Children[0] is TextBlock tb)
                {
                    tb.Foreground = new SolidColorBrush(active ? System.Windows.Media.Colors.White : System.Windows.Media.Color.FromArgb(255, 110, 120, 150));
                    tb.FontWeight = active ? FontWeights.SemiBold : FontWeights.Normal;
                }
                if (sp.Children[1] is Border bar)
                {
                    bar.Background = new SolidColorBrush(active ? System.Windows.Media.Color.FromArgb(255, 59, 130, 246) : System.Windows.Media.Colors.Transparent);
                }
            }
        }
    }

    private static UIElement Row(params UIElement[] children)
    {
        var row = new StackPanel { Orientation = Orientation.Horizontal };
        foreach (var c in children) row.Children.Add(c);
        return new ScrollViewer
        {
            HorizontalScrollBarVisibility = ScrollBarVisibility.Auto,
            VerticalScrollBarVisibility = ScrollBarVisibility.Hidden,
            Content = row
        };
    }

    private Task<string?> PickFolderAsync()
    {
        return Dispatcher.InvokeAsync(() =>
        {
            var dialog = new WinForms.FolderBrowserDialog();
            var helper = new WindowInteropHelper(this);
            if (dialog.ShowDialog(new Win32Window(helper.Handle)) == WinForms.DialogResult.OK)
                return dialog.SelectedPath;
            return null;
        }).Task;
    }

    private UIElement PasswordWithReveal(PasswordBox passwordBox)
    {
        var revealTextBox = new TextBox { Visibility = Visibility.Collapsed };
        StyledInput(passwordBox);
        StyledInput(revealTextBox);
        var innerGrid = new Grid();
        innerGrid.Children.Add(passwordBox);
        innerGrid.Children.Add(revealTextBox);
        revealTextBox.TextChanged += (_, _) => passwordBox.Password = revealTextBox.Text ?? "";

        var eyeIcon = new TextBlock
        {
            Text = "\uE7B3",
            FontFamily = new FontFamily("Segoe MDL2 Assets"),
            FontSize = 14,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(220, 200, 210, 230))
        };
        var toggleBtn = new Button
        {
            Content = eyeIcon,
            Padding = new Thickness(10, 6, 10, 6),
            VerticalAlignment = VerticalAlignment.Stretch,
            Margin = new Thickness(6, 0, 0, 0),
            ToolTip = "Show password"
        };
        toggleBtn.Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 30, 34, 60));
        toggleBtn.BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(48, 75, 88, 155));
        toggleBtn.Click += (_, _) =>
        {
            if (revealTextBox.Visibility == Visibility.Visible)
            {
                passwordBox.Password = revealTextBox.Text ?? "";
                revealTextBox.Visibility = Visibility.Collapsed;
                passwordBox.Visibility = Visibility.Visible;
                eyeIcon.Text = "\uE7B3";
                toggleBtn.ToolTip = "Show password";
            }
            else
            {
                revealTextBox.Text = passwordBox.Password ?? "";
                passwordBox.Visibility = Visibility.Collapsed;
                revealTextBox.Visibility = Visibility.Visible;
                eyeIcon.Text = "\uE740";
                toggleBtn.ToolTip = "Hide password";
            }
        };

        var grid = new Grid();
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        if (innerGrid is FrameworkElement fe) fe.HorizontalAlignment = System.Windows.HorizontalAlignment.Stretch;
        Grid.SetColumn(innerGrid, 0);
        grid.Children.Add(innerGrid);
        Grid.SetColumn(toggleBtn, 1);
        grid.Children.Add(toggleBtn);
        return grid;
    }

    private UIElement RepoPathWithBrowse(TextBox textBox)
    {
        var grid = new Grid();
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        var input = StyledInput(textBox);
        if (input is FrameworkElement fe) fe.HorizontalAlignment = System.Windows.HorizontalAlignment.Stretch;
        Grid.SetColumn((FrameworkElement)input, 0);
        grid.Children.Add(input);
        var browseBtn = new Button
        {
            Content = new TextBlock
            {
                Text = "\uE8B7",
                FontFamily = new FontFamily("Segoe MDL2 Assets"),
                FontSize = 14,
                Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(220, 200, 210, 230))
            },
            Padding = new Thickness(10, 6, 10, 6),
            VerticalAlignment = VerticalAlignment.Stretch,
            Margin = new Thickness(6, 0, 0, 0)
        };
        browseBtn.Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 30, 34, 60));
        browseBtn.BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(48, 75, 88, 155));
        browseBtn.Click += async (_, _) =>
        {
            var path = await PickFolderAsync();
            if (!string.IsNullOrEmpty(path)) textBox.Text = path;
        };
        Grid.SetColumn(browseBtn, 1);
        grid.Children.Add(browseBtn);
        return grid;
    }

    private static UIElement StyledInput(UIElement control)
    {
        if (control is TextBox tb)
        {
            tb.Padding = new Thickness(10, 7, 10, 7);
            tb.Margin = new Thickness(0, 0, 8, 0);
            tb.FontSize = 13;
            tb.BorderThickness = new Thickness(1);
            tb.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 240, 244, 248));
            tb.Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 18, 20, 40));
            tb.BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(50, 70, 82, 150));
        }
        else if (control is ComboBox cb)
        {
            cb.Margin = new Thickness(0, 0, 8, 0);
            cb.FontSize = 13;
            cb.BorderThickness = new Thickness(1);
            cb.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 240, 244, 248));
            cb.Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 18, 20, 40));
            cb.BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(50, 70, 82, 150));
        }
        else if (control is CheckBox chk)
        {
            chk.Margin = new Thickness(0, 0, 8, 0);
        }
        else if (control is PasswordBox pb)
        {
            pb.Padding = new Thickness(10, 7, 10, 7);
            pb.Margin = new Thickness(0, 0, 8, 0);
            pb.FontSize = 13;
            pb.BorderThickness = new Thickness(1);
            pb.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 240, 244, 248));
            pb.Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 18, 20, 40));
            pb.BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(50, 70, 82, 150));
        }
        else if (control is ListBox lb)
        {
            lb.Margin = new Thickness(0, 0, 8, 0);
            lb.FontSize = 13;
            lb.BorderThickness = new Thickness(0);
            lb.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 240, 244, 248));
            lb.Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 18, 20, 40));
        }

        if (control is FrameworkElement fe && double.IsNaN(fe.Width))
        {
            fe.MinWidth = 230;
        }

        return control;
    }

    private static TextBlock SectionTitle(string title)
    {
        return new TextBlock
        {
            Text = title,
            FontSize = 14,
            FontWeight = FontWeights.SemiBold,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 110, 120, 150)),
            Margin = new Thickness(2, 0, 0, 2)
        };
    }

    private static Border GlassCard(UIElement content, double corner, double padding)
    {
        return new Border
        {
            CornerRadius = new CornerRadius(corner),
            Padding = new Thickness(padding),
            Margin = new Thickness(0, 0, 0, 8),
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(38, 80, 90, 165)),
            BorderThickness = new Thickness(1),
            Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 26, 30, 55)),
            Child = content
        };
    }

    private static UIElement WithTopMargin(UIElement el, double top)
    {
        if (el is FrameworkElement fe) { var m = fe.Margin; fe.Margin = new Thickness(m.Left, top, m.Right, m.Bottom); }
        return el;
    }

    private static StackPanel Labeled(string title, UIElement control)
    {
        var box = new StackPanel { Margin = new Thickness(0, 0, 8, 0) };
        box.Children.Add(new TextBlock
        {
            Text = title,
            FontSize = 12,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 130, 140, 170))
        });
        box.Children.Add(control);
        return box;
    }

    private static Button BtnSub(string title, RoutedEventHandler handler)
    {
        var b = new Button
        {
            Content = title,
            Padding = new Thickness(11, 5, 11, 5),
            MinWidth = 80,
            Margin = new Thickness(0, 0, 6, 0),
            FontSize = 12,
            BorderThickness = new Thickness(1)
        };
        b.Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 30, 34, 60));
        b.BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(48, 75, 88, 155));
        b.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(230, 195, 205, 225));
        b.Click += handler;
        return b;
    }

    private sealed class Win32Window : WinForms.IWin32Window
    {
        public IntPtr Handle { get; }
        public Win32Window(IntPtr handle) => Handle = handle;
    }

    private Dictionary<string, string> BuildPlanFields()
    {
        var days = new List<string>();
        if (_scheduleDayMon.IsChecked == true) days.Add("mon");
        if (_scheduleDayTue.IsChecked == true) days.Add("tue");
        if (_scheduleDayWed.IsChecked == true) days.Add("wed");
        if (_scheduleDayThu.IsChecked == true) days.Add("thu");
        if (_scheduleDayFri.IsChecked == true) days.Add("fri");
        if (_scheduleDaySat.IsChecked == true) days.Add("sat");
        if (_scheduleDaySun.IsChecked == true) days.Add("sun");
        var startH = SelectedText(_scheduleStartHourBox, "06");
        var startM = NormalizeMinutes((_scheduleStartMinBox.Text ?? "").Trim());
        var endH = SelectedText(_scheduleEndHourBox, "18");
        var endM = NormalizeMinutes((_scheduleEndMinBox.Text ?? "").Trim());
        var start = $"{startH.PadLeft(2, '0')}:{startM}";
        var end = $"{endH.PadLeft(2, '0')}:{endM}";
        var interval = SelectedText(_scheduleIntervalBox, "1h");
        var intervalStr = interval switch
        {
            "every 1 hour" => "1h",
            "every 2 hours" => "2h",
            "every 4 hours" => "4h",
            "every 6 hours" => "6h",
            "every 12 hours" => "12h",
            "daily (once)" => "24h",
            _ => "2h"
        };
        var scheduleMode = "none";
        var scheduleTimeUtc = "";
        if (days.Count > 0)
        {
            scheduleMode = "custom";
            scheduleTimeUtc = $"{string.Join(",", days)}@{intervalStr}@{start}-{end}";
        }
        var repo = _planRepoBox.Text?.Trim() ?? GetSelectedDestinationPath(_addPlanDestinationCombo) ?? "";
        var volumeValue = GetVolumeFieldValue();
        var dict = new Dictionary<string, string>
        {
            ["repo"] = repo,
            ["name"] = string.IsNullOrWhiteSpace(_planNameBox.Text) ? "default" : _planNameBox.Text.Trim(),
            ["type"] = SelectedText(_planTypeBox, "incremental"),
            ["keepDays"] = _planDaysBox.Text.Trim(),
            ["volume"] = volumeValue,
            ["scheduleMode"] = scheduleMode,
            ["scheduleTimeUtc"] = scheduleTimeUtc
        };
        dict["encrypt"] = _planEncryptCheck.IsChecked == true ? "1" : "0";
        return dict;
    }

    private string GetVolumeFieldValue()
    {
        if (_planWholeDisk)
            return $"disk:{_planDiskIndex}";
        var vols = _selectedVolumes.Where(v => !v.StartsWith("disk:")).ToList();
        return string.Join(",", vols);
    }

    private Button CreateUpdateNowButton()
    {
        _updateNowBtn = new Button
        {
            Content = "Update now",
            Padding = new Thickness(11, 5, 11, 5),
            MinWidth = 100,
            Margin = new Thickness(0, 4, 0, 0),
            FontSize = 12,
            BorderThickness = new Thickness(1),
            Visibility = Visibility.Collapsed
        };
        _updateNowBtn.Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 230, 140, 50));
        _updateNowBtn.BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 120, 40));
        _updateNowBtn.Foreground = new SolidColorBrush(System.Windows.Media.Colors.Black);
        _updateNowBtn.Click += async (_, _) => await ApplyUpdateAsync();
        return _updateNowBtn;
    }

    private Dictionary<string, string> BuildUpdateFields()
    {
        var server = _licenseServerUrlBox.Text?.Trim();
        if (string.IsNullOrWhiteSpace(server)) server = ManagedApiServerUrl;
        return new Dictionary<string, string>
        {
            ["server"] = server,
            ["licenseKey"] = _apiKeyBox.Text.Trim(),
            ["channel"] = "stable",
            ["machineId"] = "",
            ["currentVersion"] = typeof(MainWindow).Assembly.GetName().Version?.ToString(3) ?? "0.0.0.1",
            ["managed"] = _managed ? "1" : "0"
        };
    }

    private async Task CheckForUpdatesAsync()
    {
        _updateStatusText.Visibility = Visibility.Collapsed;
        _updateStatusText.Text = "";
        if (_updateNowBtn != null) _updateNowBtn.Visibility = Visibility.Collapsed;

        var fields = BuildUpdateFields();

        try
        {
            var req = new IpcMessage { Verb = "update_check" };
            foreach (var kv in fields) req.Fields[kv.Key] = kv.Value;
            var resp = await LocalIpcClient.RequestAsync(req);
            var ok = string.Equals(GetField(resp, "ok"), "1", StringComparison.Ordinal);
            var output = GetField(resp, "output") ?? "";

            AppendOutput($"[{DateTime.Now:T}] [update_check] {(ok ? "OK" : "ERROR")} {GetField(resp, "message")}");

            if (!ok)
            {
                _updateStatusText.Text = string.IsNullOrWhiteSpace(GetField(resp, "message")) ? "Update check failed." : GetField(resp, "message");
                _updateStatusText.Visibility = Visibility.Visible;
                return;
            }

            var updateAvailable = false;
            try
            {
                using var doc = JsonDocument.Parse(output);
                var root = doc.RootElement;
                if (root.TryGetProperty("updateAvailable", out var avail))
                    updateAvailable = avail.ValueKind == JsonValueKind.True || (avail.ValueKind == JsonValueKind.String && (avail.GetString() == "true" || avail.GetString() == "1"));
            }
            catch (Exception ex)
            {
                Debug.WriteLine($"[BSAFE_GUI_WPF] Update check JSON parse fallback: {ex.Message}");
                AppendOutput($"[{DateTime.Now:T}] [update_check] Parse fallback: " + ex.Message);
                updateAvailable = output.Contains("\"updateAvailable\":true", StringComparison.Ordinal) || output.Contains("\"updateAvailable\":1", StringComparison.Ordinal);
            }

            if (updateAvailable && _updateNowBtn != null)
            {
                _updateNowBtn.Visibility = Visibility.Visible;
            }
            else
            {
                _updateStatusText.Text = "No updates available.";
                _updateStatusText.Visibility = Visibility.Visible;
            }
        }
        catch (Exception ex)
        {
            AppendOutput($"[{DateTime.Now:T}] [update_check] ERROR {ex.Message}");
            _updateStatusText.Text = ex.Message.Contains("pipe") ? "Service not available." : ex.Message;
            _updateStatusText.Visibility = Visibility.Visible;
        }
    }

    private async Task ApplyUpdateAsync()
    {
        if (_updateNowBtn != null) _updateNowBtn.Visibility = Visibility.Collapsed;
        _updateStatusText.Text = "Applying update...";
        _updateStatusText.Visibility = Visibility.Visible;

        try
        {
            var req = new IpcMessage { Verb = "update_apply" };
            foreach (var kv in BuildUpdateFields()) req.Fields[kv.Key] = kv.Value;
            var resp = await LocalIpcClient.RequestAsync(req);
            var ok = string.Equals(GetField(resp, "ok"), "1", StringComparison.Ordinal);
            AppendOutput($"[{DateTime.Now:T}] [update_apply] {(ok ? "OK" : "ERROR")} {GetField(resp, "message")}");
            _updateStatusText.Text = ok ? "Update applied. Restart the application." : (GetField(resp, "message") ?? "Update failed.");
        }
        catch (Exception ex)
        {
            AppendOutput($"[{DateTime.Now:T}] [update_apply] ERROR {ex.Message}");
            _updateStatusText.Text = ex.Message.Contains("pipe") ? "Service not available." : ex.Message;
        }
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

    private static string GetPhaseDisplayName(string phase)
    {
        if (string.IsNullOrWhiteSpace(phase)) return "Running...";
        var p = phase.Trim().ToLowerInvariant();
        if (p == "repo_lock") return "Preparing...";
        if (p == "pack_store") return "Opening pack store...";
        if (p == "preflight") return "Preparing...";
        if (p == "snapshot") return "Creating snapshot...";
        if (p == "open_snapshot") return "Opening snapshot...";
        if (p == "enumerate_extents") return "Scanning...";
        if (p.StartsWith("backup_data")) return "Backing up...";
        if (p == "seal") return "Finalizing...";
        if (p == "commit" || p == "finalize") return "Committing...";
        if (p == "paused") return "Paused";
        if (p == "resumed") return "Resuming...";
        return phase;
    }

    /// <summary>True if the phase is a data phase where progress percent is meaningful (backup_data, seal, commit).</summary>
    private static bool IsDataPhase(string? phase)
    {
        if (string.IsNullOrWhiteSpace(phase)) return false;
        return phase.IndexOf("backup_data", StringComparison.OrdinalIgnoreCase) >= 0
               || string.Equals(phase, "seal", StringComparison.OrdinalIgnoreCase)
               || string.Equals(phase, "commit", StringComparison.OrdinalIgnoreCase);
    }

    /// <summary>Progress value to show on the bar: 1 during pre-data or settling, then actual. Call once per poll with current phase and pct.
    /// Settling (hold at 1%) only applies when progress is low; if BSAFE reports significant progress we show it immediately (e.g. GUI reopened during backup).</summary>
    private int GetDisplayProgressPct(string? phase, int progressPct, bool isRunning)
    {
        if (!isRunning)
            return progressPct >= 0 && progressPct <= 100 ? progressPct : 0;
        if (progressPct < 0)
            return 1;
        if (!IsDataPhase(phase))
            return 1;
        if (progressPct > 1)
            return progressPct <= 100 ? progressPct : 100;
        if (!_progressDataPhaseStartUtc.HasValue)
            _progressDataPhaseStartUtc = DateTime.UtcNow;
        var elapsed = (DateTime.UtcNow - _progressDataPhaseStartUtc.Value).TotalSeconds;
        if (elapsed < ProgressSettlingSeconds)
            return 1;
        return progressPct <= 100 ? progressPct : 100;
    }

    /// <summary>Format progress percentage, size, and ETA for display (e.g. "45% · 1.2 GB / 2.5 GB · ~8 min left").</summary>
    private static string FormatProgressDetail(int progressPct, ulong bytesProcessed, ulong bytesTotal, ulong etaSec, ulong elapsedSec)
    {
        var parts = new List<string>();
        if (progressPct >= 0 && progressPct <= 100)
            parts.Add($"{progressPct}%");
        if (bytesTotal > 0)
        {
            string cur = FormatByteCount(bytesProcessed);
            string tot = FormatByteCount(bytesTotal);
            parts.Add($"{cur} / {tot}");
        }
        if (etaSec > 0)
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
        return parts.Count == 0 ? "" : string.Join(" · ", parts);
    }

    private static string FormatByteCount(ulong bytes)
    {
        if (bytes >= 1UL << 30) return $"{bytes / (1UL << 30):F1} GB";
        if (bytes >= 1UL << 20) return $"{bytes / (1UL << 20):F1} MB";
        if (bytes >= 1024) return $"{bytes / 1024:F0} KB";
        return $"{bytes} B";
    }

    private bool _operationRunning;

    private async Task<bool> ExecuteIpcAsync(string verb, Dictionary<string, string>? fields = null)
    {
        if (_operationRunning)
        {
            AppendOutput($"[{DateTime.Now:T}] [{verb}] Busy - another operation is in progress.");
            ShowFeedbackOnDispatcher("Another operation is in progress. Wait for it to finish.", true);
            return false;
        }
        _operationRunning = true;
        _busyRing.IsIndeterminate = true;
        var result = false;
        if (!LicenseVerbs.Contains(verb))
            _statusText.Text = $"Running: {verb}";
        try
        {
            var req = new IpcMessage { Verb = verb };
            if (fields is not null)
            {
                foreach (var kv in fields) req.Fields[kv.Key] = kv.Value;
            }

            var resp = await LocalIpcClient.RequestAsync(req);
            result = string.Equals(GetField(resp, "ok"), "1", StringComparison.Ordinal);
            var errorCode = GetField(resp, "errorCode");
            var message = GetField(resp, "message");
            var output = GetField(resp, "output");
            AppendOutput($"[{DateTime.Now:T}] [{verb}] {(result ? "OK" : "ERROR")} {FormatFields(resp.Fields)}");
            if (verb is "report_email_set" or "report_email_clear" or "report_email_test" && !string.IsNullOrWhiteSpace(message))
            {
                _statusText.Text = message;
                ShowFeedbackOnDispatcher(message, !result);
            }
            else if (verb == "plan_run" && result)
                _statusText.Text = "Backup started.";
            else if (LicenseVerbs.Contains(verb))
                _statusText.Text = "Ready";
            else
            {
                _statusText.Text = result ? $"Done: {verb}" : (!string.IsNullOrWhiteSpace(message) ? message : $"Error: {verb}");
                if (!result)
                    ShowFeedbackOnDispatcher(!string.IsNullOrWhiteSpace(message) ? message : $"{verb} failed. Check the Logs tab for details.", true);
            }
            UpdateLicenseStatusFromResponse(verb, result, resp);
            if (!result && (verb == "license_activate" || verb == "license_refresh") && IsCertRelatedError(output))
            {
                AppendOutput($"[{DateTime.Now:T}] Tip: If using a self-signed or unavailable certificate, check 'Do not verify cert' and try again.");
            }
            if (!result && verb == "report_email_test")
            {
                AppendOutput($"[{DateTime.Now:T}] Tip: Check SMTP host, port (587 for TLS, 465 for SSL), username/password, and firewall. Many providers require app-specific passwords.");
            }
            if (!result && string.Equals(errorCode, "error.auth.untrusted_client", StringComparison.Ordinal))
            {
                AppendOutput($"[{DateTime.Now:T}] [IPC] Blocked by LocalIpcTrustMode policy. Install under Program Files or set LocalIpcTrustMode=permissive for testing.");
                AppendOutput($"[{DateTime.Now:T}] [IPC] To allow dev builds: run as Administrator: reg add HKLM\\SOFTWARE\\BSAFE\\Config /v LocalIpcTrustMode /t REG_SZ /d permissive");
                AppendOutput($"[{DateTime.Now:T}] [IPC] Then restart the BSAFE service.");
            }
        }
        catch (OperationCanceledException)
        {
            AppendOutput($"[{DateTime.Now:T}] [{verb}] Operation timed out. The BSAFE service may be busy or unresponsive.");
            _statusText.Text = LicenseVerbs.Contains(verb) ? "Ready" : $"Timeout: {verb}";
            if (!LicenseVerbs.Contains(verb))
                ShowFeedbackOnDispatcher("Operation timed out. The service may be busy or unresponsive.", true);
            return false;
        }
        catch (IOException ioEx) when (ioEx.Message.Contains("pipe"))
        {
            AppendOutput($"[{DateTime.Now:T}] [{verb}] Could not connect. The BSAFE Service may not be running.");
            _statusText.Text = LicenseVerbs.Contains(verb) ? "Ready" : "Error: service not available";
            if (!LicenseVerbs.Contains(verb))
                ShowFeedbackOnDispatcher("Could not connect. The BSAFE service may not be running.", true);
            return false;
        }
        catch (Exception ex)
        {
            AppendOutput($"[{DateTime.Now:T}] [{verb}] ERROR {ex.Message}");
            _statusText.Text = LicenseVerbs.Contains(verb) ? "Ready" : $"Error: {verb}";
            if (!LicenseVerbs.Contains(verb))
                ShowFeedbackOnDispatcher(string.IsNullOrWhiteSpace(ex.Message) ? $"{verb} failed." : ex.Message, true);
            return false;
        }
        finally
        {
            _busyRing.IsIndeterminate = false;
            _operationRunning = false;
        }
        return result;
    }

    private static bool IsCertRelatedError(string? output)
    {
        if (string.IsNullOrWhiteSpace(output)) return false;
        var low = output.ToLowerInvariant();
        return low.Contains("12175") || low.Contains("winhttpsendrequest") ||
               low.Contains("certificate") || low.Contains("cert_");
    }

    private async Task RefreshActivityStateAsync()
    {
        try
        {
            var req = new IpcMessage { Verb = "activity_status" };
            var resp = await LocalIpcClient.RequestAsync(req);
            var state = GetField(resp, "activityState");
            var planName = GetField(resp, "planName");
            var phase = GetField(resp, "phase");
            var op = GetField(resp, "operation");
            var pctStr = GetField(resp, "progressPct");
            int pct = int.TryParse(pctStr, out var v) && v >= 0 && v <= 100 ? v : 0;
            ulong bytesProcessed = ulong.TryParse(GetField(resp, "bytesProcessed"), out var bp) ? bp : 0;
            ulong bytesTotal = ulong.TryParse(GetField(resp, "bytesTotal"), out var bt) ? bt : 0;
            ulong etaSec = ulong.TryParse(GetField(resp, "etaSec"), out var es) ? es : 0;
            ulong elapsedSec = ulong.TryParse(GetField(resp, "elapsedSec"), out var els) ? els : 0;
            var phaseLabelPlan = string.IsNullOrWhiteSpace(planName) ? $"{op} {GetPhaseDisplayName(phase)}" : $"{planName}: {GetPhaseDisplayName(phase)}";
            var detail = FormatProgressDetail(pct, bytesProcessed, bytesTotal, etaSec, elapsedSec);

            await Dispatcher.InvokeAsync(() =>
            {
                if (string.Equals(state, "running", StringComparison.OrdinalIgnoreCase) || string.Equals(state, "paused", StringComparison.OrdinalIgnoreCase))
                {
                    if (string.Equals(phase, "starting", StringComparison.OrdinalIgnoreCase))
                        _progressDataPhaseStartUtc = null;
                    _lastActivityState = state ?? "";
                    int displayPct = GetDisplayProgressPct(phase, pct, true);
                    var detailForDisplay = FormatProgressDetail(displayPct, bytesProcessed, bytesTotal, etaSec, elapsedSec);
                    var planTextStable = string.IsNullOrEmpty(detailForDisplay) ? phaseLabelPlan : $"{phaseLabelPlan}  {detailForDisplay}";
                    if (string.Equals(_currentSection, "plans", StringComparison.OrdinalIgnoreCase))
                    {
                        _planRunInProgress = true;
                        UpdatePlanControlStripState(true, string.Equals(state, "paused", StringComparison.OrdinalIgnoreCase));
                        if (_planListPlayBtn != null) _planListPlayBtn.IsEnabled = false;
                        if (_planListProgressBar != null)
                        {
                            _planListProgressBar.Visibility = Visibility.Visible;
                            _planListProgressBar.Value = displayPct;
                            _planListProgressBar.IsIndeterminate = displayPct <= 0;
                        }
                        if (_planListProgressText != null)
                        {
                            _planListProgressText.Text = planTextStable;
                            _planListProgressText.Visibility = Visibility.Visible;
                        }
                        if (_planProgressTimer == null)
                        {
                            _planProgressTimer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(1) };
                            _planProgressTimer.Tick += PlanProgressTimer_Tick;
                        }
                        if (!_planProgressTimer.IsEnabled)
                            _planProgressTimer.Start();
                    }
                }
                else
                {
                    _progressDataPhaseStartUtc = null;
                    if (_planRunInProgress && _planProgressTimer == null)
                    {
                        _planRunInProgress = false;
                        UpdatePlanControlStripState(false);
                        if (_planListPlayBtn != null) _planListPlayBtn.IsEnabled = true;
                        if (_planListProgressBar != null) { _planListProgressBar.Visibility = Visibility.Collapsed; _planListProgressBar.IsIndeterminate = false; }
                        if (_planListProgressText != null) _planListProgressText.Visibility = Visibility.Collapsed;
                    }
                }
            });
        }
        catch (Exception ex)
        {
            Debug.WriteLine($"[BSAFE_GUI_WPF] RefreshActivityState: {ex.Message}");
            _ = Dispatcher.BeginInvoke(() => AppendOutput($"[{DateTime.Now:T}] [activity_status] ERROR " + ex.Message));
        }
    }

    private bool HasPlanContext()
    {
        return !string.IsNullOrWhiteSpace(_planRepoBox.Text);
    }

    private static readonly HashSet<string> LicenseVerbs = new(StringComparer.OrdinalIgnoreCase)
    {
        "license_status", "license_activate", "license_refresh", "license_clear"
    };

    private void UpdateLicenseStatusFromResponse(string verb, bool ok, IpcMessage resp)
    {
        if (!LicenseVerbs.Contains(verb)) return;

        var message = GetField(resp, "message");
        var output = GetField(resp, "output");
        var blob = $"{message} {output} {FormatFields(resp.Fields)}".ToLowerInvariant();

        if (verb == "license_clear")
        {
            _licenseRefreshTimer?.Stop();
            _licenseRefreshTimer = null;
            ApplyLicenseStatusVisual("not active");
            UpdateLicensePlanDisplay(null);
            return;
        }
        if (ok && (blob.Contains("activated: yes") || blob.Contains("license activated") || blob.Contains("license refreshed")))
            ApplyLicenseStatusVisual("active");
        else if (blob.Contains("expired"))
            ApplyLicenseStatusVisual("expired");
        else if (blob.Contains("revoked"))
            ApplyLicenseStatusVisual("revoked");
        else if (blob.Contains("activated: no") || blob.Contains("no license") || blob.Contains("not found") || blob.Contains("not activated"))
            ApplyLicenseStatusVisual("not active");
        else if (!ok)
            ApplyLicenseStatusVisual("not active");
        else if (ok)
            ApplyLicenseStatusVisual("active");

        UpdateLicensePlanDisplay(ok ? resp : null);

        // Schedule next token refresh at server-defined rate (renewal_date) when we have an active license and a renewal date.
        if (ok && GetField(resp, "license_activated") == "1")
            ScheduleLicenseRefreshFromRenewalDate(GetField(resp, "renewal_date"));
    }

    /// <summary>Schedule a one-off token refresh based on the licensing site's renewal/expiry. Refreshes before expiry so token stays valid.</summary>
    private void ScheduleLicenseRefreshFromRenewalDate(string? renewalDate)
    {
        _licenseRefreshTimer?.Stop();
        _licenseRefreshTimer = null;
        if (string.IsNullOrWhiteSpace(renewalDate)) return;

        if (!DateTime.TryParse(renewalDate.Trim(), System.Globalization.CultureInfo.InvariantCulture, System.Globalization.DateTimeStyles.AssumeUniversal | System.Globalization.DateTimeStyles.AdjustToUniversal, out var expiryUtc))
            return;
        var now = DateTime.UtcNow;
        if (expiryUtc <= now) return;

        // Refresh 1 hour before expiry, or in 24h if expiry is far (cap interval so we don't schedule years ahead).
        var timeUntilExpiry = expiryUtc - now;
        var refreshIn = timeUntilExpiry.TotalHours > 25
            ? TimeSpan.FromHours(24)
            : TimeSpan.FromHours(Math.Max(0.25, timeUntilExpiry.TotalHours - 1));

        _licenseRefreshTimer = new DispatcherTimer { Interval = refreshIn };
        _licenseRefreshTimer.Tick += async (_, _) =>
        {
            _licenseRefreshTimer?.Stop();
            _licenseRefreshTimer = null;
            try { await DoScheduledLicenseRefreshAsync(); }
            catch (Exception ex)
            {
                Debug.WriteLine($"[BSAFE_GUI_WPF] Scheduled license refresh: {ex.Message}");
                AppendOutput($"[{DateTime.Now:T}] [license_refresh] ERROR " + ex.Message);
            }
        };
        _licenseRefreshTimer.Start();
    }

    private async Task DoScheduledLicenseRefreshAsync()
    {
        var srv = _licenseServerUrlBox.Text?.Trim();
        if (string.IsNullOrWhiteSpace(srv)) srv = ManagedApiServerUrl;
        var f = new Dictionary<string, string> { ["server"] = srv, ["dontVerify"] = _dontVerifyCheck.IsChecked == true ? "1" : "0" };
        await ExecuteIpcAsync("license_refresh", f);
    }

    private void UpdateLicensePlanDisplay(IpcMessage? resp)
    {
        if (resp == null)
        {
            _licensePlanText.Text = "Activate a license to see your plan. See portal or manager for details.";
            _canRemoteCommand = false;
            _canBareMetal = false;
            _managerPlanNoteText.Visibility = Visibility.Collapsed;
            return;
        }
        var planName = GetField(resp, "license_plan");
        var planId = GetField(resp, "license_plan_id");
        var activated = GetField(resp, "license_activated") == "1";
        _canRemoteCommand = GetField(resp, "can_remote_command") == "1";
        _canBareMetal = GetField(resp, "can_bare_metal") == "1";
        var canDelta = GetField(resp, "can_delta") == "1";
        var canEncryption = GetField(resp, "can_encryption") == "1";
        var renewalDate = GetField(resp, "renewal_date");

        if (!activated || string.IsNullOrWhiteSpace(planName))
        {
            _licensePlanText.Text = "Activate a license to see your plan. See portal or manager for details.";
            _managerPlanNoteText.Visibility = Visibility.Collapsed;
            return;
        }
        var parts = new List<string> { $"{planName.Trim()} ({planId.Trim()})" };
        var features = new List<string>();
        if (_canRemoteCommand) features.Add("remote commands");
        if (_canBareMetal) features.Add("bare-metal restore");
        if (canDelta) features.Add("delta");
        if (canEncryption) features.Add("encryption");
        if (features.Count > 0) parts.Add("Features: " + string.Join(", ", features));
        if (!string.IsNullOrWhiteSpace(renewalDate)) parts.Add($"Renewal: {renewalDate.Trim()}");
        _licensePlanText.Text = string.Join(". ", parts);

        if (!_canRemoteCommand)
        {
            _managerPlanNoteText.Text = "Your plan does not support remote commands from Manager. Upgrade to Pro or Business for this feature.";
            _managerPlanNoteText.Visibility = Visibility.Visible;
        }
        else
        {
            _managerPlanNoteText.Visibility = Visibility.Collapsed;
        }
    }

    private async Task SaveManagerSettingsAsync()
    {
        var url = _managerUrlBox.Text?.Trim() ?? string.Empty;
        var apiKey = _managerApiKeyBox.Text?.Trim() ?? string.Empty;
        var ignoreCert = _managerIgnoreCertCheck.IsChecked == true;

        if (string.IsNullOrWhiteSpace(url))
        {
            AppendOutput($"[{DateTime.Now:T}] [manager] Manager URL is required.");
            _managerStatusText.Text = "Manager URL is required.";
            _managerStatusText.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(230, 248, 113, 113));
            ShowFeedbackOnDispatcher("Manager URL is required.", true);
            return;
        }

        AppendOutput($"[{DateTime.Now:T}] [manager] Saving manager settings: {url}");
        _statusText.Text = "Saving manager settings...";
        _managerStatusText.Text = "Saving...";
        _managerStatusText.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 130, 140, 170));

        var args = $"set-server --server-url \"{EscapeCliArg(url)}\"";
        if (!string.IsNullOrWhiteSpace(apiKey)) args += $" --api-key \"{EscapeCliArg(apiKey)}\"";
        if (ignoreCert) args += " --dont-verify-cert";

        var ok = await ExecuteIpcAsync("run_cli", new() { ["args"] = args });
        _managerStatusText.Text = ok ? "Manager settings saved." : "Failed to save manager settings.";
        _managerStatusText.Foreground = new SolidColorBrush(ok
            ? System.Windows.Media.Color.FromArgb(230, 110, 231, 183)
            : System.Windows.Media.Color.FromArgb(230, 248, 113, 113));
        AppendOutput(ok ? $"[{DateTime.Now:T}] [manager] Manager settings saved." : $"[{DateTime.Now:T}] [manager] Save failed. Check Logs for details.");
        ShowFeedbackOnDispatcher(ok ? "Manager settings saved." : "Manager settings save failed. Check the Logs tab for details.", !ok);
        if (ok) _ = RefreshManagerStatusAsync();
    }

    private async Task TestManagerConnectionAsync()
    {
        var url = _managerUrlBox.Text?.Trim() ?? string.Empty;
        if (string.IsNullOrWhiteSpace(url))
        {
            AppendOutput($"[{DateTime.Now:T}] [manager] Enter a Manager URL first.");
            _managerStatusText.Text = "Enter a Manager URL first.";
            _managerStatusText.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(230, 248, 113, 113));
            return;
        }

        var testUrl = url.TrimEnd('/', '\\') + "/api/health";
        AppendOutput($"[{DateTime.Now:T}] [manager] Testing connection to {testUrl}");
        _managerStatusText.Text = "Testing connection...";
        _managerStatusText.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 130, 140, 170));
        _statusText.Text = "Testing manager connection...";

        try
        {
            var ignoreCert = _managerIgnoreCertCheck.IsChecked == true;
            var handler = new System.Net.Http.HttpClientHandler();
            if (ignoreCert) handler.ServerCertificateCustomValidationCallback = (_, _, _, _) => true;

            using var client = new System.Net.Http.HttpClient(handler) { Timeout = TimeSpan.FromSeconds(10) };
            var apiKey = _managerApiKeyBox.Text?.Trim() ?? string.Empty;
            if (!string.IsNullOrWhiteSpace(apiKey)) client.DefaultRequestHeaders.Add("X-API-Key", apiKey);

            var resp = await client.GetAsync(testUrl);

            if (resp.IsSuccessStatusCode)
            {
                _managerStatusText.Text = $"Connected successfully (HTTP {(int)resp.StatusCode}).";
                _managerStatusText.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(230, 110, 231, 183));
                AppendOutput($"[{DateTime.Now:T}] [manager] Result: Connected (HTTP {(int)resp.StatusCode}).");
            }
            else
            {
                _managerStatusText.Text = $"Manager responded with HTTP {(int)resp.StatusCode}.";
                _managerStatusText.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(230, 251, 191, 36));
                AppendOutput($"[{DateTime.Now:T}] [manager] Result: HTTP {(int)resp.StatusCode}.");
            }
        }
        catch (Exception ex)
        {
            var msg = ex.InnerException?.Message ?? ex.Message;
            AppendOutput($"[{DateTime.Now:T}] [manager] Connection failed: " + msg);
            _managerStatusText.Text = $"Connection failed: {msg}";
            _managerStatusText.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(230, 248, 113, 113));
            AppendOutput($"[{DateTime.Now:T}] [manager] Connection failed: {msg}");
        }
        _statusText.Text = "Ready";
    }

    private async Task ClearManagerSettingsAsync()
    {
        AppendOutput($"[{DateTime.Now:T}] [manager] Clearing manager settings.");
        _statusText.Text = "Clearing manager settings...";
        await ExecuteIpcAsync("run_cli", new() { ["args"] = "unset-server" });
        _managerUrlBox.Text = string.Empty;
        _managerApiKeyBox.Text = string.Empty;
        _managerIgnoreCertCheck.IsChecked = false;
        _managerStatusText.Text = "Manager settings cleared.";
        _managerStatusText.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 160, 170, 195));
        AppendOutput($"[{DateTime.Now:T}] [manager] Manager settings cleared.");
        _statusText.Text = "Ready";
        ShowFeedbackOnDispatcher("Manager settings cleared.", false);
        _ = RefreshManagerStatusAsync();
    }

    private string _lastManagerUrl = string.Empty;

    private void ApplyLicenseStatusVisual(string state)
    {
        var s = (state ?? "unknown").Trim().ToLowerInvariant();
        _licenseActive = s.Contains("active") && !s.Contains("inactive") && !s.Contains("not active") && !s.Contains("expired") && !s.Contains("revoked");

        void SetBoth(string text, System.Windows.Media.Color fg, System.Windows.Media.Color bg, System.Windows.Media.Color border)
        {
            _licenseStatusText.Text = text;
            _licenseStatusText.Foreground = new SolidColorBrush(fg);
            _licenseStatusBadge.Background = new SolidColorBrush(bg);
            _licenseStatusBadge.BorderBrush = new SolidColorBrush(border);
            _topBarLicenseText.Text = text;
            _topBarLicenseText.Foreground = new SolidColorBrush(fg);
            _topBarLicenseBadge.Background = new SolidColorBrush(bg);
            _topBarLicenseBadge.BorderBrush = new SolidColorBrush(border);
        }

        if (_licenseActive)
            SetBoth("License: ACTIVE", System.Windows.Media.Color.FromArgb(245, 110, 231, 183), System.Windows.Media.Color.FromArgb(255, 20, 32, 38), System.Windows.Media.Color.FromArgb(180, 52, 211, 153));
        else if (s.Contains("expired"))
            SetBoth("License: EXPIRED", System.Windows.Media.Color.FromArgb(245, 251, 191, 36), System.Windows.Media.Color.FromArgb(255, 30, 28, 20), System.Windows.Media.Color.FromArgb(180, 234, 179, 8));
        else if (s.Contains("revoked"))
            SetBoth("License: REVOKED", System.Windows.Media.Color.FromArgb(245, 248, 113, 113), System.Windows.Media.Color.FromArgb(255, 30, 20, 20), System.Windows.Media.Color.FromArgb(180, 220, 38, 38));
        else if (s.Contains("inactive") || s.Contains("not active") || s.Contains("none") || s.Contains("no license"))
            SetBoth("License: NOT ACTIVE", System.Windows.Media.Color.FromArgb(200, 160, 170, 195), System.Windows.Media.Color.FromArgb(255, 22, 26, 46), System.Windows.Media.Color.FromArgb(80, 90, 105, 170));
        else if (s == "unknown" || string.IsNullOrWhiteSpace(s))
            SetBoth("Unlicensed", System.Windows.Media.Color.FromArgb(200, 160, 170, 195), System.Windows.Media.Color.FromArgb(255, 22, 26, 46), System.Windows.Media.Color.FromArgb(60, 90, 105, 170));
        else
            SetBoth($"License: {s.ToUpperInvariant()}", System.Windows.Media.Color.FromArgb(200, 160, 170, 195), System.Windows.Media.Color.FromArgb(255, 22, 26, 46), System.Windows.Media.Color.FromArgb(60, 90, 105, 170));
    }

    private async Task ProbeLicenseOnStartupAsync()
    {
        try
        {
            await RefreshLicenseStatusAsync();
            await RefreshManagerStatusAsync();
        }
        catch (Exception ex)
        {
            AppendOutput($"[{DateTime.Now:T}] [startup] License/manager probe failed: " + ex.Message);
            ApplyLicenseStatusVisual("unknown");
        }
    }

    private void ApplyManagedStatusVisual(bool managed)
    {
        _managed = managed;
        _managedStatusBadge.Visibility = managed ? Visibility.Visible : Visibility.Collapsed;
        if (managed)
        {
            _managedStatusText.Text = "Managed";
            _managedStatusText.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(245, 110, 231, 183));
            _managedStatusBadge.Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 20, 32, 38));
            _managedStatusBadge.BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 52, 211, 153));
        }
    }

    private async Task RefreshManagerStatusAsync()
    {
        try
        {
            var resp = await LocalIpcClient.RequestAsync(new IpcMessage { Verb = "manager_status" });
            var hasManager = string.Equals(GetField(resp, "hasManager"), "1", StringComparison.Ordinal);
            _lastManagerUrl = GetField(resp, "managerUrl") ?? string.Empty;
            ApplyManagedStatusVisual(hasManager);
            if (!string.IsNullOrWhiteSpace(_lastManagerUrl))
                _managerUrlBox.Text = _lastManagerUrl;
            else if (string.IsNullOrWhiteSpace(_managerUrlBox.Text))
                _managerUrlBox.Text = "https://localhost:8443";
        }
        catch (Exception ex)
        {
            AppendOutput($"[{DateTime.Now:T}] [manager_status] ERROR " + ex.Message);
            _lastManagerUrl = string.Empty;
            ApplyManagedStatusVisual(false);
        }
    }

    private async Task RefreshAboutInfoAsync()
    {
        await RefreshManagerStatusAsync();
        await RefreshLicenseStatusAsync();
        // License plan text is updated by UpdateLicensePlanDisplay when license status changes.
    }

    /// <summary>Refresh license status for the status bar (timer, startup, About). Does not pass repo so the destination folder is not recreated.</summary>
    private async Task RefreshLicenseStatusAsync()
    {
        await ExecuteIpcAsync("license_status", null);
    }

    private async Task ListPlansAsync()
    {
        if (_destinationsList.Count == 0)
        {
            await LoadDestinationsAsync();
        }
        if (_destinationsList.Count == 0)
        {
            _planListData.Clear();
            RenderPlanList();
            return;
        }
        _operationRunning = true;
        _busyRing.IsIndeterminate = true;
        _statusText.Text = "Running: plan_list";
        var allPlans = new List<Dictionary<string, string>>();
        try
        {
            var statusMap = await FetchSchedulerStatusMapAsync();
            var destinationsSnapshot = _destinationsList.ToList();
            foreach (var (_, path) in destinationsSnapshot)
            {
                if (string.IsNullOrWhiteSpace(path)) continue;
                var req = new IpcMessage { Verb = "plan_list" };
                req.Fields["repo"] = path;
                var resp = await LocalIpcClient.RequestAsync(req);
                var ok = string.Equals(GetField(resp, "ok"), "1", StringComparison.Ordinal);
                AppendOutput($"[{DateTime.Now:T}] [plan_list] {(ok ? "OK" : "ERROR")} {path}");
                if (!ok)
                {
                    var msg = GetField(resp, "message") ?? "plan list failed";
                    AppendOutput($"[{DateTime.Now:T}] [plan_list] {path}: {msg}");
                }
                if (ok)
                {
                    var data = GetField(resp, "data");
                    var output = GetField(resp, "output") ?? "";
                    var plans = !string.IsNullOrWhiteSpace(data)
                        ? ParsePlansJson(data)
                        : ParsePlanListOutput(output);
                    if (plans.Count == 0 && !string.IsNullOrWhiteSpace(output))
                        plans = ParsePlanListOutput(output);
                    if (plans.Count == 0 && !string.IsNullOrWhiteSpace(data))
                        AppendOutput($"[{DateTime.Now:T}] [plan_list] {path}: response had data but no plans parsed.");
                    foreach (var p in plans)
                    {
                        p["repo"] = path;
                        var key = $"{path}\t{p.GetValueOrDefault("name", "")}";
                        if (statusMap.TryGetValue(key, out var status))
                            p["last_result"] = status;
                        else
                            p["last_result"] = "-";
                        allPlans.Add(p);
                    }
                }
            }
            _statusText.Text = "Fetching repo status...";
            if (allPlans.Count > 0)
            {
                _planListData.Clear();
                _planListData.AddRange(allPlans);
            }
            else
            {
                AppendOutput($"[{DateTime.Now:T}] [plan_list] No plans could be loaded (UNC needs credentials). Showing last known list if any.");
                _statusText.Text = "No plans yet. Add a destination first.";
                ShowFeedbackOnDispatcher("Get started: Go to Manage > Destinations to add a backup destination, then Add Plan to create your first backup. For UNC paths, enter username and password and click Save.", false, 8, infoStyle: true);
            }
            _repoStatusByPath.Clear();
            var repos = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (var p in _planListData)
            {
                var r = p.GetValueOrDefault("repo", "");
                if (!string.IsNullOrWhiteSpace(r)) repos.Add(r);
            }
            foreach (var repo in repos)
            {
                var status = await FetchRepoStatusAsync(repo);
                if (status != null && status.Count > 0)
                    _repoStatusByPath[repo] = status;
            }
            if (allPlans.Count > 0)
                _statusText.Text = "Done: plan_list";
            RenderPlanList();
        }
        catch (Exception ex)
        {
            AppendOutput($"[{DateTime.Now:T}] [plan_list] ERROR {ex.Message}");
            _statusText.Text = "Error: plan_list";
            ShowFeedbackOnDispatcher("Could not list plans: " + ex.Message, true);
            if (IsServiceConnectionException(ex))
                ShowServiceUnreachableOnce();
        }
        finally
        {
            _busyRing.IsIndeterminate = false;
            _operationRunning = false;
        }
    }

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

    private async Task<Dictionary<string, string>?> FetchRepoStatusAsync(string repoPath)
    {
        if (string.IsNullOrWhiteSpace(repoPath)) return null;
        try
        {
            var req = new IpcMessage { Verb = "repo_status" };
            req.Fields["repo"] = repoPath;
            var resp = await LocalIpcClient.RequestAsync(req);
            if (!string.Equals(GetField(resp, "ok"), "1", StringComparison.Ordinal))
            {
                var msg = GetField(resp, "message") ?? "repo status failed";
                AppendOutput($"[{DateTime.Now:T}] [repo_status] {repoPath}: {msg}");
                return null;
            }
            var data = GetField(resp, "data");
            if (!string.IsNullOrWhiteSpace(data) && TryParseStatusJson(data, out var status))
                return status;
            var output = GetField(resp, "output") ?? "";
            return ParseStatusTelemetryOutput(output);
        }
        catch (Exception ex)
        {
            AppendOutput($"[{DateTime.Now:T}] [repo_status] {repoPath}: " + ex.Message);
            return null;
        }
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

    private async Task<Dictionary<string, string>> FetchSchedulerStatusMapAsync()
    {
        var map = new Dictionary<string, string>(StringComparer.Ordinal);
        try
        {
            var resp = await LocalIpcClient.RequestAsync(new IpcMessage { Verb = "scheduler_status" });
            if (!string.Equals(GetField(resp, "ok"), "1", StringComparison.Ordinal))
            {
                AppendOutput($"[{DateTime.Now:T}] [scheduler_status] ERROR " + (GetField(resp, "message") ?? "scheduler status failed"));
                return map;
            }
            var output = GetField(resp, "output") ?? "";
            foreach (var line in output.Replace("\r", "").Split('\n', StringSplitOptions.RemoveEmptyEntries))
            {
                if (!line.StartsWith("plan\t", StringComparison.OrdinalIgnoreCase)) continue;
                var parts = line.Split('\t');
                string? repo = null, name = null, result = null;
                for (var i = 1; i < parts.Length; i++)
                {
                    var kv = parts[i];
                    var eq = kv.IndexOf('=');
                    if (eq <= 0) continue;
                    var k = kv[..eq].Trim();
                    var v = eq + 1 < kv.Length ? kv[(eq + 1)..].Trim() : "";
                    if (k.Equals("repo", StringComparison.OrdinalIgnoreCase)) repo = v;
                    else if (k.Equals("name", StringComparison.OrdinalIgnoreCase)) name = v;
                    else if (k.Equals("last_result", StringComparison.OrdinalIgnoreCase)) result = v;
                }
                if (!string.IsNullOrEmpty(repo) && !string.IsNullOrEmpty(name) && result != null)
                    map[$"{repo}\t{name}"] = result;
            }
        }
        catch (Exception ex)
        {
            _ = Dispatcher.BeginInvoke(() => AppendOutput($"[{DateTime.Now:T}] [scheduler_status] ERROR {ex.Message}"));
        }
        return map;
    }

    private static readonly SolidColorBrush s_planBtnWhite = new(System.Windows.Media.Color.FromArgb(255, 255, 255, 255));
    private static readonly SolidColorBrush s_planBtnGreen = new(System.Windows.Media.Color.FromArgb(255, 80, 200, 120));
    private static readonly SolidColorBrush s_planBtnRed = new(System.Windows.Media.Color.FromArgb(255, 220, 90, 90));
    private static readonly SolidColorBrush s_planBtnOrange = new(System.Windows.Media.Color.FromArgb(255, 230, 150, 70));
    private static readonly SolidColorBrush s_planBtnBlack = new(System.Windows.Media.Color.FromArgb(255, 25, 25, 28));

    private void UpdatePlanControlStripState(bool running, bool paused = false)
    {
        // Default (not running): stop is "active" (red), play and pause white. When running: play=green, stop=red, pause=orange.
        if (_planListPlayIcon != null) _planListPlayIcon.Foreground = running ? s_planBtnGreen : s_planBtnWhite;
        if (_planListStopIcon != null) _planListStopIcon.Foreground = s_planBtnRed;
        if (_planListPauseIcon != null) _planListPauseIcon.Foreground = (running || paused) ? s_planBtnOrange : s_planBtnWhite;
        if (_planListPlayBtn != null) _planListPlayBtn.IsEnabled = !running;
        if (_planListStopBtn != null) _planListStopBtn.IsEnabled = running;
        if (_planListPauseBtn != null)
        {
            _planListPauseBtn.IsEnabled = running || paused;
            _planListPauseBtn.ToolTip = paused ? "Resume backup" : "Pause backup";
        }
    }

    private Border BuildPlanListControlStrip()
    {
        // Default: white icons; stop is "active" (red) since most of the time no backup is running
        _planListPlayIcon = new TextBlock { Text = "\uE768", FontFamily = new FontFamily("Segoe MDL2 Assets"), FontSize = 11, Foreground = s_planBtnWhite };
        _planListStopIcon = new TextBlock { Text = "\uE71A", FontFamily = new FontFamily("Segoe MDL2 Assets"), FontSize = 11, Foreground = s_planBtnRed };
        _planListPauseIcon = new TextBlock { Text = "\uE769", FontFamily = new FontFamily("Segoe MDL2 Assets"), FontSize = 11, Foreground = s_planBtnWhite };

        var planBtnBorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(120, 80, 85, 100));

        _planListPlayBtn = new Button
        {
            Content = _planListPlayIcon,
            Padding = new Thickness(4, 2, 4, 2),
            MinWidth = 24,
            MinHeight = 22,
            Background = s_planBtnBlack,
            BorderBrush = planBtnBorderBrush,
            BorderThickness = new Thickness(1),
            ToolTip = "Run backup (selected plan)"
        };
        _planListPlayBtn.Click += (_, _) => { _ = RunSelectedPlanWithProgressAsync(); };
        _planListStopBtn = new Button
        {
            Content = _planListStopIcon,
            Padding = new Thickness(4, 2, 4, 2),
            MinWidth = 24,
            MinHeight = 22,
            Background = s_planBtnBlack,
            BorderBrush = planBtnBorderBrush,
            BorderThickness = new Thickness(1),
            ToolTip = "Stop backup"
        };
        _planListStopBtn.IsEnabled = false;
        _planListStopBtn.Click += (_, _) => { _ = StopBackupAsync(); };
        _planListPauseBtn = new Button
        {
            Content = _planListPauseIcon,
            Padding = new Thickness(4, 2, 4, 2),
            MinWidth = 24,
            MinHeight = 22,
            Background = s_planBtnBlack,
            BorderBrush = planBtnBorderBrush,
            BorderThickness = new Thickness(1),
            ToolTip = "Pause backup"
        };
        _planListPauseBtn.IsEnabled = false;
        _planListPauseBtn.Click += (_, _) => { _ = PauseOrResumeBackupAsync(); };

        static void ApplyPlanButtonStyle(Button btn)
        {
            btn.Background = s_planBtnBlack;
            btn.BorderThickness = new Thickness(0);
            btn.Foreground = s_planBtnWhite;
            var borderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(120, 80, 85, 100));
            var template = new ControlTemplate(typeof(Button));
            var borderFactory = new FrameworkElementFactory(typeof(System.Windows.Controls.Border));
            borderFactory.SetBinding(System.Windows.Controls.Border.BackgroundProperty, new System.Windows.Data.Binding(nameof(Button.Background)) { RelativeSource = new RelativeSource(RelativeSourceMode.TemplatedParent) });
            borderFactory.SetValue(System.Windows.Controls.Border.BorderBrushProperty, borderBrush);
            borderFactory.SetValue(System.Windows.Controls.Border.BorderThicknessProperty, new Thickness(1));
            borderFactory.SetValue(System.Windows.Controls.Border.PaddingProperty, new Thickness(4, 2, 4, 2));
            var contentFactory = new FrameworkElementFactory(typeof(ContentPresenter));
            contentFactory.SetValue(ContentPresenter.HorizontalAlignmentProperty, System.Windows.HorizontalAlignment.Center);
            contentFactory.SetValue(ContentPresenter.VerticalAlignmentProperty, System.Windows.VerticalAlignment.Center);
            borderFactory.AppendChild(contentFactory);
            template.VisualTree = borderFactory;
            var disabledTrigger = new Trigger { Property = UIElement.IsEnabledProperty, Value = false };
            disabledTrigger.Setters.Add(new Setter(UIElement.OpacityProperty, 0.75));
            template.Triggers.Add(disabledTrigger);
            btn.Template = template;
        }

        static Border WrapPlanBtn(Button btn)
        {
            ApplyPlanButtonStyle(btn);
            var border = new Border
            {
                Background = s_planBtnBlack,
                BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(120, 80, 85, 100)),
                BorderThickness = new Thickness(1),
                Child = btn,
                Padding = new Thickness(0)
            };
            return border;
        }

        var btnRow = new StackPanel { Orientation = Orientation.Horizontal };
        btnRow.Children.Add(WrapPlanBtn(_planListPlayBtn));
        btnRow.Children.Add(new Border { Width = 4, Background = new SolidColorBrush(System.Windows.Media.Colors.Transparent) });
        btnRow.Children.Add(WrapPlanBtn(_planListStopBtn));
        btnRow.Children.Add(new Border { Width = 4, Background = new SolidColorBrush(System.Windows.Media.Colors.Transparent) });
        btnRow.Children.Add(WrapPlanBtn(_planListPauseBtn));
        UpdatePlanControlStripState(false);

        _planListProgressBar = new ProgressBar
        {
            Minimum = 0,
            Maximum = 100,
            Value = 0,
            Height = 8,
            Margin = new Thickness(0, 8, 0, 0),
            Visibility = Visibility.Collapsed,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 59, 130, 246)),
            Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(40, 50, 60, 120))
        };
        _planListProgressText = new TextBlock
        {
            FontSize = 11,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 130, 140, 170)),
            Margin = new Thickness(0, 4, 0, 0),
            Visibility = Visibility.Collapsed,
            Text = ""
        };

        var stack = new StackPanel { Margin = new Thickness(0, 8, 0, 0) };
        stack.Children.Add(btnRow);
        stack.Children.Add(_planListProgressBar);
        stack.Children.Add(_planListProgressText);

        return new Border
        {
            Padding = new Thickness(0),
            Child = stack
        };
    }

    private async Task StopBackupAsync()
    {
        if (!_planRunInProgress)
        {
            _statusText.Text = "No backup is running.";
            return;
        }
        _statusText.Text = "Stopping backup...";
        try
        {
            await ExecuteIpcAsync("backup_cancel", null);
            AppendOutput($"[{DateTime.Now:T}] [backup_cancel] Cancel requested. Backup will stop soon.");
        }
        catch (Exception ex)
        {
            AppendOutput($"[{DateTime.Now:T}] [backup_cancel] Error: {ex.Message}");
            _statusText.Text = "Failed to send stop request.";
            ShowFeedbackOnDispatcher("Failed to send stop request. " + ex.Message, true);
        }
    }

    private async Task PauseOrResumeBackupAsync()
    {
        bool isPaused = string.Equals(_lastActivityState, "paused", StringComparison.OrdinalIgnoreCase);
        string verb = isPaused ? "backup_resume" : "backup_pause";
        _statusText.Text = isPaused ? "Resuming backup..." : "Pausing backup...";
        try
        {
            var ok = await ExecuteIpcAsync(verb, null);
            if (ok)
                AppendOutput($"[{DateTime.Now:T}] [{verb}] {(isPaused ? "Resume" : "Pause")} requested.");
            else
            {
                _statusText.Text = isPaused ? "Resume request failed." : "Pause request failed.";
                ShowFeedbackOnDispatcher(isPaused ? "Resume request failed." : "Pause request failed.", true);
            }
        }
        catch (Exception ex)
        {
            AppendOutput($"[{DateTime.Now:T}] [{verb}] Error: {ex.Message}");
            _statusText.Text = (isPaused ? "Resume" : "Pause") + " request failed.";
            ShowFeedbackOnDispatcher((isPaused ? "Resume" : "Pause") + " request failed: " + ex.Message, true);
        }
    }

    private async void PlanProgressTimer_Tick(object? sender, EventArgs e)
    {
        try
        {
            var req = new IpcMessage { Verb = "activity_status" };
            var resp = await LocalIpcClient.RequestAsync(req);
            await Dispatcher.InvokeAsync(() =>
            {
                if (_planListProgressBar == null || _planListProgressText == null) return;
                var state = GetField(resp, "activityState");
                var pctStr = GetField(resp, "progressPct");
                var phase = GetField(resp, "phase");
                var op = GetField(resp, "operation");
                var pn = GetField(resp, "planName");
                _lastActivityState = state ?? "";
                var terminalState = state is "success" or "cancelled" or "failure" or "failed";
                if (terminalState)
                {
                    _progressDataPhaseStartUtc = null;
                    _planProgressTimer?.Stop();
                    _planProgressTimer = null;
                    _planRunInProgress = false;
                    UpdatePlanControlStripState(false);
                    if (_planListPlayBtn != null) _planListPlayBtn.IsEnabled = true;
                    if (_planListProgressBar != null) { _planListProgressBar.Visibility = Visibility.Collapsed; _planListProgressBar.IsIndeterminate = false; }
                    var success = string.Equals(state, "success", StringComparison.OrdinalIgnoreCase);
                    var cancelled = string.Equals(state, "cancelled", StringComparison.OrdinalIgnoreCase);
                    var lastError = GetField(resp, "lastError");
                    if (!success && !cancelled && !string.IsNullOrWhiteSpace(lastError))
                        AppendOutput($"[{DateTime.Now:T}] [backup] Error: {lastError}");
                    _statusText.Text = success ? "Backup completed." : (cancelled ? "Backup cancelled." : "Backup failed. Check Logs.");
                    ShowFeedbackOnDispatcher(success ? "Backup completed." : (cancelled ? "Backup cancelled." : "Backup failed. Check the Logs tab for details."), !success && !cancelled);
                    if (_planListProgressText != null)
                    {
                        if (success)
                            _planListProgressText.Visibility = Visibility.Collapsed;
                        else
                        {
                            _planListProgressText.Text = cancelled ? "Backup cancelled." : "Backup failed. See Logs tab for details.";
                            _planListProgressText.Visibility = Visibility.Visible;
                            var hideTimer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(8) };
                            hideTimer.Tick += (_, _) =>
                            {
                                hideTimer.Stop();
                                if (_planListProgressText != null) _planListProgressText.Visibility = Visibility.Collapsed;
                            };
                            hideTimer.Start();
                        }
                    }
                    _ = ListPlansAsync();
                    return;
                }
                var pct = int.TryParse(pctStr, out var pctVal) ? pctVal : -1;
                ulong bytesProcessed = ulong.TryParse(GetField(resp, "bytesProcessed"), out var bp) ? bp : 0;
                ulong bytesTotal = ulong.TryParse(GetField(resp, "bytesTotal"), out var bt) ? bt : 0;
                ulong etaSec = ulong.TryParse(GetField(resp, "etaSec"), out var es) ? es : 0;
                ulong elapsedSec = ulong.TryParse(GetField(resp, "elapsedSec"), out var els) ? els : 0;
                int displayPct = GetDisplayProgressPct(phase, pct, true);
                _planListProgressBar.IsIndeterminate = displayPct <= 0;
                _planListProgressBar.Value = displayPct;
                UpdatePlanControlStripState(true, string.Equals(state, "paused", StringComparison.OrdinalIgnoreCase));
                var phaseLabel = string.IsNullOrWhiteSpace(pn) ? $"{op} {GetPhaseDisplayName(phase)}" : $"{pn}: {GetPhaseDisplayName(phase)}";
                var detail = FormatProgressDetail(displayPct, bytesProcessed, bytesTotal, etaSec, elapsedSec);
                _planListProgressText.Text = string.IsNullOrEmpty(detail) ? phaseLabel : $"{phaseLabel}  {detail}";
            });
        }
        catch (Exception ex)
        {
            _ = Dispatcher.BeginInvoke(() => AppendOutput($"[{DateTime.Now:T}] [activity_status] ERROR " + ex.Message));
        }
    }

    private async Task DeletePlanAtIndexAsync(int planIndex)
    {
        if (planIndex < 0 || planIndex >= _planListData.Count)
        {
            AppendOutput($"[{DateTime.Now:T}] [plan] Delete failed: plan index out of range.");
            _statusText.Text = "Delete failed. Try refreshing the list.";
            ShowFeedbackOnDispatcher("Delete failed. Try refreshing the plan list.", true);
            return;
        }
        var p = _planListData[planIndex];
        var repo = p.GetValueOrDefault("repo", "");
        var name = p.GetValueOrDefault("name", "default");
        if (string.IsNullOrWhiteSpace(repo))
        {
            AppendOutput($"[{DateTime.Now:T}] [plan] Delete failed: no destination (repo) for this plan.");
            _statusText.Text = "Delete failed: plan has no repo.";
            ShowFeedbackOnDispatcher("This plan has no destination (repo). Cannot delete.", true);
            return;
        }
        _statusText.Text = "Deleting plan...";
        try
        {
            var req = new IpcMessage { Verb = "plan_delete" };
            req.Fields["repo"] = repo;
            req.Fields["name"] = name;
            var resp = await LocalIpcClient.RequestAsync(req);
            var ok = string.Equals(GetField(resp, "ok"), "1", StringComparison.Ordinal);
            var message = GetField(resp, "message") ?? "";
            AppendOutput($"[{DateTime.Now:T}] [plan_delete] {(ok ? "OK" : "ERROR")} {message}");
            if (ok)
            {
                _planListData.RemoveAt(planIndex);
                if (_selectedPlanIndex == planIndex)
                    _selectedPlanIndex = _planListData.Count == 0 ? -1 : Math.Min(planIndex, _planListData.Count - 1);
                else if (_selectedPlanIndex > planIndex)
                    _selectedPlanIndex--;
                if (_editingPlanIndex == planIndex)
                    _editingPlanIndex = -1;
                else if (_editingPlanIndex > planIndex)
                    _editingPlanIndex--;
                RenderPlanList();
                _statusText.Text = "Plan deleted.";
                ShowFeedbackOnDispatcher("Plan deleted.", false);
            }
            else
            {
                _statusText.Text = "Delete failed. Check Logs.";
                ShowFeedbackOnDispatcher(!string.IsNullOrWhiteSpace(message) ? message : "Plan delete failed. Check the Logs tab for details.", true);
            }
        }
        catch (Exception ex)
        {
            AppendOutput($"[{DateTime.Now:T}] [plan_delete] ERROR " + ex.Message);
            _statusText.Text = "Delete failed.";
            ShowFeedbackOnDispatcher("Plan delete failed: " + ex.Message, true);
        }
    }

    private async Task RunSelectedPlanWithProgressAsync()
    {
        if (_selectedPlanIndex < 0 || _selectedPlanIndex >= _planListData.Count)
        {
            if (_planListData.Count == 1)
                _selectedPlanIndex = 0;
            else
            {
                AppendOutput($"[{DateTime.Now:T}] [plan] Select a plan from the list (click a row), then click Play.");
                _statusText.Text = "Select a plan first.";
                ShowFeedbackOnDispatcher("Select a plan from the list (click a row), then click Play.", true);
                return;
            }
        }
        if (_planRunInProgress)
        {
            AppendOutput($"[{DateTime.Now:T}] [plan] A backup is already running.");
            ShowFeedbackOnDispatcher("A backup is already running.", true);
            return;
        }
        var p = _planListData[_selectedPlanIndex];
        var repo = p.GetValueOrDefault("repo", "");
        var name = p.GetValueOrDefault("name", "default");
        if (string.IsNullOrWhiteSpace(repo))
        {
            _statusText.Text = "Plan has no repo.";
            ShowFeedbackOnDispatcher("This plan has no destination (repo).", true);
            return;
        }
        _planRunInProgress = true;
        _progressDataPhaseStartUtc = null;
        UpdatePlanControlStripState(true);
        if (_planListPlayBtn != null) _planListPlayBtn.IsEnabled = false;
        if (_planListProgressBar != null) { _planListProgressBar.Value = 1; _planListProgressBar.Visibility = Visibility.Visible; _planListProgressBar.IsIndeterminate = false; }
        if (_planListProgressText != null) { _planListProgressText.Text = "Starting backup..."; _planListProgressText.Visibility = Visibility.Visible; }

        if (_planProgressTimer == null)
        {
            _planProgressTimer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(1) };
            _planProgressTimer.Tick += PlanProgressTimer_Tick;
        }
        _planProgressTimer.Start();

        var ok = false;
        try
        {
            var runFields = new Dictionary<string, string> { ["repo"] = repo, ["name"] = name };
            if (!string.IsNullOrEmpty(_planRunEncryptPassword.Password)) runFields["password"] = _planRunEncryptPassword.Password;
            ok = await ExecuteIpcAsync("plan_run", runFields);
            if (!ok)
            {
                _statusText.Text = "Backup failed to start or timed out. Check Logs.";
                ShowFeedbackOnDispatcher("Backup failed to start or timed out. Check the Logs tab for details.", true);
            }
        }
        finally
        {
            if (!ok)
            {
                _planProgressTimer?.Stop();
                _planProgressTimer = null;
                _planRunInProgress = false;
                UpdatePlanControlStripState(false);
                if (_planListPlayBtn != null) _planListPlayBtn.IsEnabled = true;
                if (_planListProgressBar != null) { _planListProgressBar.Visibility = Visibility.Collapsed; _planListProgressBar.IsIndeterminate = false; }
                if (_planListProgressText != null)
                {
                    _planListProgressText.Text = "Backup failed. See Logs tab for details.";
                    _planListProgressText.Visibility = Visibility.Visible;
                    var hideTimer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(8) };
                    hideTimer.Tick += (_, _) =>
                    {
                        hideTimer.Stop();
                        if (_planListProgressText != null) _planListProgressText.Visibility = Visibility.Collapsed;
                    };
                    hideTimer.Start();
                }
            }
        }
    }

    private void RenderPlanList()
    {
        _planListHost.Children.Clear();
        if (_planListData.Count == 0)
        {
            _planListHost.Children.Add(new TextBlock
            {
                Text = "No Backup Plans",
                FontSize = 12,
                Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(140, 130, 140, 170)),
                Margin = new Thickness(8, 12, 8, 12)
            });
            if (_planRunEncryptPanel != null)
            {
                _planRunEncryptPanel.Visibility = Visibility.Collapsed;
                _planRunEncryptPassword.Password = "";
            }
            return;
        }
        var header = CreatePlanListRow(new[] { "Name", "Type", "Last Status", "Snapshots", "Retention", "Schedule" }, true);
        _planListHost.Children.Add(header);
        for (var i = 0; i < _planListData.Count; i++)
        {
            var p = _planListData[i];
            var name = p.GetValueOrDefault("name", "-");
            var type = p.GetValueOrDefault("type", "-");
            var status = p.GetValueOrDefault("last_result", "-");
            var repo = p.GetValueOrDefault("repo", "");
            var snapshots = "-";
            if (!string.IsNullOrWhiteSpace(repo) && _repoStatusByPath.TryGetValue(repo, out var repoStatus))
            {
                snapshots = repoStatus.GetValueOrDefault("MANIFEST_COUNT", "-");
                var lastFinished = repoStatus.GetValueOrDefault("LAST_FINISHED", "");
                var lastResult = repoStatus.GetValueOrDefault("LAST_RESULT", "");
                if (!string.IsNullOrWhiteSpace(lastFinished) && !string.IsNullOrWhiteSpace(status) && status != "-" && status != "never")
                    status = status + " | " + FormatShortDate(lastFinished);
            }
            if (string.IsNullOrWhiteSpace(status) || status == "-" || status == "never")
                status = "created";
            var keepDays = p.GetValueOrDefault("keepDays", p.GetValueOrDefault("keep_days", "")).Trim();
            var retention = string.IsNullOrWhiteSpace(keepDays) ? "-" : (int.TryParse(keepDays, out var d) ? $"{d} days" : keepDays);
            var scheduleStr = p.GetValueOrDefault("time", "");
            if (string.IsNullOrWhiteSpace(scheduleStr)) scheduleStr = p.GetValueOrDefault("scheduleTimeUtc", "");
            var schedule = FormatScheduleDisplay(scheduleStr);
            var row = CreatePlanListRow(new[] { name, type, status, snapshots, retention, schedule }, false, i);
            _planListHost.Children.Add(row);
        }

        if (_planRunEncryptPanel != null)
        {
            var enc = _selectedPlanIndex >= 0 && _selectedPlanIndex < _planListData.Count
                ? _planListData[_selectedPlanIndex].GetValueOrDefault("encrypt", "")
                : "";
            var isEncrypted = IsPlanEncryptedValue(enc);
            _planRunEncryptPanel.Visibility = isEncrypted ? Visibility.Visible : Visibility.Collapsed;
            if (!isEncrypted) _planRunEncryptPassword.Password = "";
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
        new GridLength(90, GridUnitType.Pixel),
        new GridLength(70, GridUnitType.Pixel),
        new GridLength(85, GridUnitType.Pixel),
        new GridLength(50, GridUnitType.Pixel),
        new GridLength(55, GridUnitType.Pixel),
        new GridLength(1, GridUnitType.Star)
    };

    private UIElement CreatePlanListRow(string[] cells, bool header, int planIndex = -1)
    {
        var grid = new Grid();
        foreach (var w in PlanListColumnWidths) grid.ColumnDefinitions.Add(new ColumnDefinition { Width = w });
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        var muted = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 130, 140, 170));
        var body = new SolidColorBrush(System.Windows.Media.Color.FromArgb(220, 200, 210, 230));
        var cellMargin = new Thickness(4, 4, 8, 4);

        if (planIndex >= 0)
        {
            var dataGrid = new Grid();
            foreach (var w in PlanListColumnWidths) dataGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = w });
            for (var c = 0; c < cells.Length; c++)
            {
                var tb = new TextBlock
                {
                    Text = cells[c],
                    FontSize = 11,
                    Foreground = body,
                    TextTrimming = TextTrimming.CharacterEllipsis,
                    Margin = cellMargin,
                    HorizontalAlignment = System.Windows.HorizontalAlignment.Left,
                    VerticalAlignment = System.Windows.VerticalAlignment.Center
                };
                Grid.SetColumn(tb, c);
                dataGrid.Children.Add(tb);
            }
            var dataBorder = new Border
            {
                Child = dataGrid,
                Padding = new Thickness(0),
                Cursor = System.Windows.Input.Cursors.Hand,
                Background = planIndex == _selectedPlanIndex
                    ? new SolidColorBrush(System.Windows.Media.Color.FromArgb(40, 59, 130, 246))
                    : new SolidColorBrush(System.Windows.Media.Colors.Transparent)
            };
            dataBorder.MouseLeftButtonDown += (_, _) =>
            {
                _selectedPlanIndex = planIndex;
                RenderPlanList();
            };
            Grid.SetColumn(dataBorder, 0);
            Grid.SetColumnSpan(dataBorder, 6);
            grid.Children.Add(dataBorder);

            var btnPanel = new StackPanel { Orientation = Orientation.Horizontal };
            var runBtn = CreateIconButton("\uE768", "Run backup");
            runBtn.Click += (_, _) => { _selectedPlanIndex = planIndex; _ = RunSelectedPlanWithProgressAsync(); };
            var editBtn = CreateIconButton("\uE70F", "Edit plan");
            editBtn.Click += (_, _) => { _editingPlanIndex = planIndex; _selectedPlanIndex = planIndex; PopulateFormFromPlanIndex(planIndex); ShowPlanFormView(); };
            var delBtn = CreateIconButton("\uE74D", "Delete plan");
            var idx = planIndex;
            delBtn.Click += (_, _) => { _ = DeletePlanAtIndexAsync(idx); };
            btnPanel.Children.Add(runBtn);
            btnPanel.Children.Add(editBtn);
            btnPanel.Children.Add(delBtn);
            Grid.SetColumn(btnPanel, 5);
            grid.Children.Add(btnPanel);

            var rowBorder = new Border
            {
                Child = grid,
                Padding = new Thickness(0),
                Background = new SolidColorBrush(System.Windows.Media.Colors.Transparent)
            };
            return rowBorder;
        }

        for (var c = 0; c < cells.Length; c++)
        {
            var tb = new TextBlock
            {
                Text = cells[c],
                FontSize = 11,
                Foreground = header ? muted : body,
                FontWeight = header ? FontWeights.SemiBold : FontWeights.Normal,
                TextTrimming = TextTrimming.CharacterEllipsis,
                Margin = cellMargin,
                HorizontalAlignment = System.Windows.HorizontalAlignment.Left,
                VerticalAlignment = System.Windows.VerticalAlignment.Center
            };
            Grid.SetColumn(tb, c);
            grid.Children.Add(tb);
        }
        return grid;
    }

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

    private void ShowPlanListView()
    {
        RenderPlanList();
        if (_planListView != null) _planListView.Visibility = Visibility.Visible;
        if (_planFormView != null) _planFormView.Visibility = Visibility.Collapsed;
        if (_destinationsView != null) _destinationsView.Visibility = Visibility.Collapsed;
        SetPlanTabHighlight(listPlans: true, addPlan: false, destinations: false);
        ShowFeedback(null, false);
    }

    private void ShowPlanFormView()
    {
        if (_planListView != null) _planListView.Visibility = Visibility.Collapsed;
        if (_planFormView != null) _planFormView.Visibility = Visibility.Visible;
        if (_destinationsView != null) _destinationsView.Visibility = Visibility.Collapsed;
        SetPlanTabHighlight(listPlans: false, addPlan: true, destinations: false);
        ShowFeedback(null, false);
    }

    private void SetPlanTabHighlight(bool listPlans, bool addPlan = false, bool destinations = false)
    {
        var active = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 59, 130, 246));
        var inactive = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 30, 34, 60));
        if (_listPlansBtn != null) _listPlansBtn.Background = listPlans ? active : inactive;
        if (_addPlanBtn != null) _addPlanBtn.Background = addPlan ? active : inactive;
        if (_destinationsTabBtn != null) _destinationsTabBtn.Background = destinations ? active : inactive;
    }

    private void UpdateEncryptPasswordValidationMessage()
    {
        if (_planEncryptValidationMessage == null) return;
        if (_planEncryptCheck.IsChecked != true)
        {
            _planEncryptValidationMessage.Text = "";
            _planEncryptValidationMessage.Visibility = Visibility.Collapsed;
            return;
        }
        _planEncryptValidationMessage.Visibility = Visibility.Visible;
        var pw = _planEncryptPassword.Password ?? "";
        if (pw.Length == 0)
            _planEncryptValidationMessage.Text = "Enter a password to store for scheduled backups (optional; leave empty to use Credential Manager only).";
        else if (pw.Length < MinEncryptionPasswordLength)
            _planEncryptValidationMessage.Text = "Encryption password must be at least 8 characters. Save will not store the password until this is met.";
        else
            _planEncryptValidationMessage.Text = "Password meets requirements and can be saved.";
    }

    private void ClearPlanForm()
    {
        _planNameBox.Text = "default";
        _planTypeBox.SelectedIndex = 0;
        _planDaysBox.Text = "7";
        _planEncryptCheck.IsChecked = false;
        _planEncryptPassword.Password = "";
        UpdateEncryptPasswordValidationMessage();
        ClearVolumeSelection();
        ParseScheduleIntoForm("");
    }

    private void ClearVolumeSelection()
    {
        _selectedVolumes.Clear();
        _planWholeDisk = false;
        _planDiskIndex = 0;
        RefreshVolumeList();
    }

    private void PopulateFormFromPlanIndex(int index)
    {
        if (index < 0 || index >= _planListData.Count) return;
        var p = _planListData[index];
        var repo = p.GetValueOrDefault("repo", "");
        _planRepoBox.Text = repo;
        for (var i = 0; i < _addPlanDestinationCombo.Items.Count; i++)
        {
            if (_addPlanDestinationCombo.Items[i] is ComboBoxItem item && (item.Tag as string)?.Trim() == repo?.Trim())
                _addPlanDestinationCombo.SelectedIndex = i;
        }
        _planNameBox.Text = p.GetValueOrDefault("name", "default");
        var type = p.GetValueOrDefault("type", "incremental");
        for (var i = 0; i < _planTypeBox.Items.Count; i++)
        {
            if (_planTypeBox.Items[i] is ComboBoxItem item && string.Equals(item.Content?.ToString(), type, StringComparison.OrdinalIgnoreCase))
            {
                _planTypeBox.SelectedIndex = i;
                break;
            }
        }
        _planDaysBox.Text = p.GetValueOrDefault("keepDays", "7");
        var enc = p.GetValueOrDefault("encrypt", "");
        _planEncryptCheck.IsChecked = IsPlanEncryptedValue(enc);
        _planEncryptPassword.Password = "";
        UpdateEncryptPasswordValidationMessage();
        var scheduleTime = p.GetValueOrDefault("time", "");
        if (string.IsNullOrWhiteSpace(scheduleTime)) scheduleTime = p.GetValueOrDefault("scheduleTimeUtc", "");
        ParseScheduleIntoForm(scheduleTime);
        PopulateVolumeFromPlan(p.GetValueOrDefault("volume", ""));
    }

    private void PopulateVolumeFromPlan(string volumeValue)
    {
        ClearVolumeSelection();
        if (string.IsNullOrWhiteSpace(volumeValue)) return;
        if (volumeValue.StartsWith("disk:"))
        {
            _planWholeDisk = true;
            _planDiskIndex = int.TryParse(volumeValue.Substring(5), out var d) ? d : 0;
            _selectedVolumes.Add(volumeValue);
        }
        else
        {
            foreach (var vol in volumeValue.Split(',', StringSplitOptions.RemoveEmptyEntries))
            {
                var v = vol.Trim();
                if (!string.IsNullOrEmpty(v) && !_selectedVolumes.Contains(v))
                    _selectedVolumes.Add(v);
            }
        }
        RefreshVolumeList();
    }

    private static List<Dictionary<string, string>> ParsePlansJson(string json)
    {
        var result = new List<Dictionary<string, string>>();
        try
        {
            using var doc = JsonDocument.Parse(json);
            var root = doc.RootElement;
            if (root.ValueKind != JsonValueKind.Array) return result;
            foreach (var el in root.EnumerateArray())
            {
                var dict = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
                foreach (var prop in el.EnumerateObject())
                {
                    var v = prop.Value.ValueKind == JsonValueKind.String
                        ? prop.Value.GetString()
                        : prop.Value.ToString();
                    if (v != null) dict[prop.Name] = v;
                }
                if (dict.ContainsKey("name")) result.Add(dict);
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

    private void ParseScheduleIntoForm(string schedule)
    {
        _scheduleDayMon.IsChecked = false;
        _scheduleDayTue.IsChecked = false;
        _scheduleDayWed.IsChecked = false;
        _scheduleDayThu.IsChecked = false;
        _scheduleDayFri.IsChecked = false;
        _scheduleDaySat.IsChecked = false;
        _scheduleDaySun.IsChecked = false;
        _scheduleIntervalBox.SelectedIndex = 1;
        SetScheduleTime("06:00", _scheduleStartHourBox, _scheduleStartMinBox);
        SetScheduleTime("18:00", _scheduleEndHourBox, _scheduleEndMinBox);
        var s = schedule;
        if (string.IsNullOrWhiteSpace(s) || s.Equals("none", StringComparison.OrdinalIgnoreCase)) return;
        var at = s.Split('@');
        if (at.Length >= 1)
        {
            var days = at[0].ToLowerInvariant().Split(',', StringSplitOptions.RemoveEmptyEntries);
            foreach (var d in days)
            {
                var day = d.Trim();
                if (day == "mon") _scheduleDayMon.IsChecked = true;
                else if (day == "tue") _scheduleDayTue.IsChecked = true;
                else if (day == "wed") _scheduleDayWed.IsChecked = true;
                else if (day == "thu") _scheduleDayThu.IsChecked = true;
                else if (day == "fri") _scheduleDayFri.IsChecked = true;
                else if (day == "sat") _scheduleDaySat.IsChecked = true;
                else if (day == "sun") _scheduleDaySun.IsChecked = true;
            }
        }
        if (at.Length >= 2)
        {
            var interval = at[1].Trim().ToLowerInvariant();
            var idx = interval switch { "1h" => 0, "2h" => 1, "4h" => 2, "6h" => 3, "12h" => 4, "24h" => 5, _ => 1 };
            _scheduleIntervalBox.SelectedIndex = idx;
        }
        if (at.Length >= 3)
        {
            var range = at[2].Split('-');
            if (range.Length >= 2)
            {
                SetScheduleTime(range[0].Trim(), _scheduleStartHourBox, _scheduleStartMinBox);
                SetScheduleTime(range[1].Trim(), _scheduleEndHourBox, _scheduleEndMinBox);
            }
        }
    }

    private async Task SavePlanAsync()
    {
        try
        {
            var repo = _planRepoBox.Text?.Trim() ?? GetSelectedDestinationPath(_addPlanDestinationCombo);
            if (string.IsNullOrWhiteSpace(repo) && _destinationsList.Count == 0)
            {
                await LoadDestinationsAsync();
                repo = _planRepoBox.Text?.Trim() ?? GetSelectedDestinationPath(_addPlanDestinationCombo);
            }
            if (string.IsNullOrWhiteSpace(repo))
            {
                var msg = _destinationsList.Count == 0
                    ? "Add at least one destination in the Destinations tab, then try again."
                    : "Select a destination from the list (or add one in Destinations first).";
                AppendOutput($"[{DateTime.Now:T}] [plan] {msg}");
                _statusText.Text = msg;
                ShowFeedbackOnDispatcher(msg, true);
                return;
            }
            if (_planEncryptCheck.IsChecked == true)
            {
                var pw = _planEncryptPassword.Password ?? "";
                if (pw.Length > 0 && pw.Length < MinEncryptionPasswordLength)
                {
                    var msg = "Encryption password must be at least 8 characters. Save blocked until password meets requirements.";
                    _statusText.Text = msg;
                    UpdateEncryptPasswordValidationMessage();
                    AppendOutput($"[{DateTime.Now:T}] [plan] {msg}");
                    ShowFeedbackOnDispatcher(msg, true);
                    return;
                }
            }
            var fields = BuildPlanFields();
            if (string.IsNullOrWhiteSpace(fields.GetValueOrDefault("name", "")))
            {
                fields["name"] = "default";
            }
            if (fields.GetValueOrDefault("scheduleMode", "") == "custom")
            {
                var timeSpec = fields.GetValueOrDefault("scheduleTimeUtc", "");
                var at = timeSpec.Split('@');
                if (at.Length >= 3)
                {
                    var range = at[2].Split('-');
                    if (range.Length >= 2 && TryParseTimeToMinutes(range[0].Trim(), out var startMin) && TryParseTimeToMinutes(range[1].Trim(), out var endMin) && endMin <= startMin)
                    {
                        var msg = "Schedule end time must be after start time.";
                        _statusText.Text = msg;
                        AppendOutput($"[{DateTime.Now:T}] [plan] {msg}");
                        ShowFeedbackOnDispatcher(msg, true);
                        return;
                    }
                }
            }
            var planType = fields.GetValueOrDefault("type", "incremental");
            if (string.Equals(planType, "bare_metal", StringComparison.OrdinalIgnoreCase))
            {
                var vol = fields.GetValueOrDefault("volume", "");
                if (string.IsNullOrWhiteSpace(vol) || !vol.StartsWith("disk:", StringComparison.OrdinalIgnoreCase))
                {
                    var msg = "bare_metal plan requires selecting a disk in Volume (not a volume letter).";
                    _statusText.Text = msg;
                    AppendOutput($"[{DateTime.Now:T}] [plan] {msg}");
                    ShowFeedbackOnDispatcher(msg, true);
                    return;
                }
            }
            AppendOutput($"[{DateTime.Now:T}] [plan] Saving plan \"{fields["name"]}\" to {repo}");
            _statusText.Text = "Saving plan...";
            var verb = _editingPlanIndex >= 0 ? "plan_update" : "plan_add";
            var ok = await ExecuteIpcAsync(verb, fields);
            if (ok)
            {
                if (_planEncryptCheck.IsChecked == true && !string.IsNullOrEmpty(_planEncryptPassword.Password))
                {
                    var storeOk = await ExecuteIpcAsync("set_repo_encrypt_password", new Dictionary<string, string> { ["repo"] = repo, ["password"] = _planEncryptPassword.Password });
                    if (storeOk)
                        AppendOutput($"[{DateTime.Now:T}] [plan] Encryption password stored in Windows Credential Manager (used for scheduled runs).");
                    else
                        AppendOutput($"[{DateTime.Now:T}] [plan] Plan saved but failed to store encryption password in Credential Manager. Scheduled backups may prompt for password.");
                }
                _statusText.Text = "Plan saved. Refreshing list...";
                AppendOutput($"[{DateTime.Now:T}] [plan] Plan saved successfully.");
                ShowFeedbackOnDispatcher("Plan saved successfully.", false);
                ShowPlanListView();
                await ListPlansAsync();
                _statusText.Text = "Plan saved and list refreshed.";
                ClearPlanForm();
                _editingPlanIndex = -1;
            }
            else
            {
                // ExecuteIpcAsync already surfaces the service message on the feedback strip for plan_add/plan_update.
                AppendOutput($"[{DateTime.Now:T}] [plan] Save failed. See message above.");
                if (IsUncPath(repo ?? ""))
                    AppendOutput($"[{DateTime.Now:T}] [plan] For UNC: open Destinations, select this destination, enter username and password, click Save, then try saving the plan again.");
            }
        }
        catch (Exception ex)
        {
            AppendOutput($"[{DateTime.Now:T}] [plan] ERROR: {ex.Message}");
            _statusText.Text = "Save failed: " + ex.Message;
            ShowFeedbackOnDispatcher("Plan save failed: " + ex.Message, true);
        }
    }

    private static bool IsUncPath(string path)
    {
        var p = (path ?? string.Empty).Trim();
        return p.StartsWith("\\\\", StringComparison.Ordinal) && p.Length > 2;
    }

    private async Task ListSnapshotsAsync()
    {
        var repo = NormalizeRepoPath(_recoverRepoBox.Text?.Trim());
        if (string.IsNullOrWhiteSpace(repo))
        {
            AppendOutput($"[{DateTime.Now:T}] [recover] Repo path is required.");
            _statusText.Text = "Error: repo path required";
            ShowFeedbackOnDispatcher("Enter a repo path first.", true);
            return;
        }
        _busyRing.IsIndeterminate = true;
        _statusText.Text = "Listing snapshots...";
        try
        {
            string output;
            bool ok;
            string msg = "ok";
            var listReq = new IpcMessage { Verb = "list_snapshots" };
            listReq.Fields["repo"] = repo;
            try
            {
                var listResp = await LocalIpcClient.RequestAsync(listReq);
                ok = string.Equals(GetField(listResp, "ok"), "1", StringComparison.Ordinal);
                output = GetField(listResp, "output") ?? string.Empty;
                msg = GetField(listResp, "message") ?? msg;
            }
            catch
            {
                ok = false;
                output = string.Empty;
            }
            if (!ok)
            {
                var args = $"list --repo \"{EscapeCliArg(repo)}\" --list-disks";
                if (_recoverDestCombo.SelectedItem is ComboBoxItem { Tag: RecoverDestinationInfo dest })
                    args += $" --destination \"{EscapeCliArg(dest.Name)}\"";
                args += " --telemetry";
                var req = new IpcMessage { Verb = "run_cli" };
                req.Fields["args"] = args;
                var resp = await LocalIpcClient.RequestAsync(req);
                ok = string.Equals(GetField(resp, "ok"), "1", StringComparison.Ordinal);
                output = GetField(resp, "output") ?? string.Empty;
                msg = GetField(resp, "message") ?? msg;
            }
            AppendOutput($"[{DateTime.Now:T}] [list] {(ok ? "OK" : "ERROR")} {msg}");
            _statusText.Text = ok ? "Done: list snapshots" : "Error: list snapshots";
            if (!ok) ShowFeedbackOnDispatcher("Could not list snapshots. Check the Logs tab for details.", true);
            _recoverSnapshotCombo.Items.Clear();
            _recoverSnapshotManifests.Clear();
            if (!ok) return;
            var lines = output.Replace("\r", string.Empty).Split('\n', StringSplitOptions.RemoveEmptyEntries);
            foreach (var line in lines)
            {
                if (line.StartsWith("ENTRY\t", StringComparison.Ordinal))
                {
                    var parts = line.Split('\t');
                    if (parts.Length < 8) continue;
                    var file = parts[1];
                    var ts = parts.Length > 2 ? parts[2] : "";
                    var vol = parts.Length > 4 ? parts[4] : "";
                    var display = string.IsNullOrWhiteSpace(ts) ? file : $"{ts}  {vol}  {file}";
                    _recoverSnapshotManifests.Add(file);
                    _recoverSnapshotCombo.Items.Add(new ComboBoxItem { Content = display, Tag = file });
                }
                else if (line.StartsWith("DISK\t", StringComparison.Ordinal))
                {
                    var parts = line.Split('\t');
                    if (parts.Length < 2) continue;
                    var file = parts[1];
                    _recoverSnapshotManifests.Add(file);
                    _recoverSnapshotCombo.Items.Add(new ComboBoxItem { Content = $"(disk) {file}", Tag = file });
                }
            }
            if (_recoverSnapshotCombo.Items.Count > 0)
                _recoverSnapshotCombo.SelectedIndex = 0;
            else
            {
                var hint = $"No snapshots found. Repo: {repo}. Manifests at {repo.TrimEnd('\\')}\\repo\\manifests. Check the path and that backups have completed.";
                AppendOutput($"[{DateTime.Now:T}] [list] {hint}");
                ShowFeedbackOnDispatcher("No snapshots found. Verify the repo path and that backups have completed.", true);
            }
        }
        catch (Exception ex)
        {
            AppendOutput($"[{DateTime.Now:T}] [list] ERROR {ex.Message}");
            _statusText.Text = "Error: list snapshots";
            ShowFeedbackOnDispatcher("Could not list snapshots: " + ex.Message, true);
        }
        finally
        {
            _busyRing.IsIndeterminate = false;
        }
    }

    private static string NormalizeRepoPath(string? path)
    {
        if (string.IsNullOrWhiteSpace(path)) return string.Empty;
        path = path.Trim();
        while (path.Length > 1 && (path.EndsWith('\\') || path.EndsWith('/')))
            path = path[..^1];
        return path;
    }

    private async Task SearchInSnapshotAsync()
    {
        var repo = NormalizeRepoPath(_recoverRepoBox.Text?.Trim());
        if (string.IsNullOrWhiteSpace(repo))
        {
            AppendOutput($"[{DateTime.Now:T}] [recover] Repo path is required.");
            _statusText.Text = "Error: repo path required";
            ShowFeedbackOnDispatcher("Enter a repo path first.", true);
            return;
        }
        string? manifest = null;
        if (_recoverSnapshotCombo.SelectedItem is ComboBoxItem item && item.Tag is string tag)
            manifest = tag;
        if (string.IsNullOrWhiteSpace(manifest))
        {
            AppendOutput($"[{DateTime.Now:T}] [recover] Select a snapshot first (List snapshots).");
            _statusText.Text = "Error: select snapshot";
            ShowFeedbackOnDispatcher("List snapshots first, then select a snapshot.", true);
            return;
        }
        var pattern = _recoverSearchBox.Text?.Trim() ?? "*";
        _busyRing.IsIndeterminate = true;
        _statusText.Text = "Searching in snapshot...";
        _recoverFileList.Items.Clear();
        _recoverBrowsedPaths.Clear();
        try
        {
            var args = $"browse --repo \"{EscapeCliArg(repo)}\"";
            if (_recoverDestCombo.SelectedItem is ComboBoxItem { Tag: RecoverDestinationInfo dest })
                args += $" --destination \"{EscapeCliArg(dest.Name)}\"";
            args += $" --manifest \"{EscapeCliArg(manifest)}\" --path \"{EscapeCliArg(pattern)}\" --telemetry";
            var req = new IpcMessage { Verb = "run_cli" };
            req.Fields["args"] = args;
            var resp = await LocalIpcClient.RequestAsync(req);
            var ok = string.Equals(GetField(resp, "ok"), "1", StringComparison.Ordinal);
            var output = GetField(resp, "output") ?? string.Empty;
            AppendOutput($"[{DateTime.Now:T}] [browse] {(ok ? "OK" : "ERROR")} {GetField(resp, "message")}");
            _statusText.Text = ok ? "Done: search" : "Error: search";
            if (!ok) ShowFeedbackOnDispatcher("Search failed. Check the Logs tab for details.", true);
            if (!ok) return;
            var lines = output.Replace("\r", string.Empty).Split('\n', StringSplitOptions.RemoveEmptyEntries);
            foreach (var line in lines)
            {
                if (!line.StartsWith("FILE\t", StringComparison.Ordinal)) continue;
                var path = line.Length > 5 ? line[5..] : "";
                if (string.IsNullOrWhiteSpace(path)) continue;
                _recoverBrowsedPaths.Add(path);
                _recoverFileList.Items.Add(path);
            }
        }
        catch (Exception ex)
        {
            AppendOutput($"[{DateTime.Now:T}] [browse] ERROR {ex.Message}");
            _statusText.Text = "Error: search";
            ShowFeedbackOnDispatcher("Search failed: " + ex.Message, true);
        }
        finally
        {
            _busyRing.IsIndeterminate = false;
        }
    }

    private async Task RestoreSelectedAsync()
    {
        var repo = _recoverRepoBox.Text?.Trim();
        if (string.IsNullOrWhiteSpace(repo))
        {
            AppendOutput($"[{DateTime.Now:T}] [recover] Repo path is required.");
            _statusText.Text = "Error: repo path required";
            ShowFeedbackOnDispatcher("Enter a repo path first.", true);
            return;
        }
        string? manifest = null;
        if (_recoverSnapshotCombo.SelectedItem is ComboBoxItem item && item.Tag is string tag)
            manifest = tag;
        if (string.IsNullOrWhiteSpace(manifest))
        {
            AppendOutput($"[{DateTime.Now:T}] [recover] Select a snapshot first.");
            _statusText.Text = "Error: select snapshot";
            ShowFeedbackOnDispatcher("Select a snapshot first.", true);
            return;
        }
        var selected = new List<string>();
        foreach (var obj in _recoverFileList.SelectedItems)
        {
            if (obj is string path)
                selected.Add(path);
        }
        if (selected.Count == 0)
        {
            AppendOutput($"[{DateTime.Now:T}] [recover] Select one or more files to restore.");
            _statusText.Text = "Error: select files";
            ShowFeedbackOnDispatcher("Select one or more files to restore.", true);
            return;
        }
        var destDir = await PickFolderAsync();
        if (string.IsNullOrEmpty(destDir))
        {
            AppendOutput($"[{DateTime.Now:T}] [recover] No folder selected.");
            return;
        }
        _busyRing.IsIndeterminate = true;
        _statusText.Text = "Restoring...";
        var done = 0;
        var usedNames = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        try
        {
            foreach (var backupPath in selected)
            {
                var fileName = Path.GetFileName(backupPath);
                if (string.IsNullOrEmpty(fileName)) fileName = "restored";
                var baseName = Path.GetFileNameWithoutExtension(fileName);
                var ext = Path.GetExtension(fileName);
                var candidate = fileName;
                for (var n = 1; usedNames.Contains(candidate); n++)
                    candidate = $"{baseName} ({n}){ext}";
                usedNames.Add(candidate);
                var outPath = Path.Combine(destDir, candidate);
                var args = $"get --repo \"{EscapeCliArg(repo)}\"";
                if (_recoverDestCombo.SelectedItem is ComboBoxItem { Tag: RecoverDestinationInfo d })
                    args += $" --destination \"{EscapeCliArg(d.Name)}\"";
                args += $" --manifest \"{EscapeCliArg(manifest)}\" --path \"{EscapeCliArg(backupPath)}\" --out \"{EscapeCliArg(outPath)}\" --telemetry";
                var req = new IpcMessage { Verb = "run_cli" };
                req.Fields["args"] = args;
                var resp = await LocalIpcClient.RequestAsync(req);
                var ok = string.Equals(GetField(resp, "ok"), "1", StringComparison.Ordinal);
                if (ok) done++;
                AppendOutput($"[{DateTime.Now:T}] [get] {(ok ? "OK" : "ERROR")} {backupPath} -> {outPath}");
            }
            _statusText.Text = $"Done: restored {done}/{selected.Count}";
            ShowFeedbackOnDispatcher($"Restored {done} of {selected.Count} file(s).", false);
        }
        catch (Exception ex)
        {
            AppendOutput($"[{DateTime.Now:T}] [recover] ERROR {ex.Message}");
            _statusText.Text = "Error: restore";
            ShowFeedbackOnDispatcher("Restore failed: " + ex.Message, true);
        }
        finally
        {
            _busyRing.IsIndeterminate = false;
        }
    }

    private async Task LoadReportEmailConfigAsync()
    {
        try
        {
            var resp = await LocalIpcClient.RequestAsync(new IpcMessage { Verb = "report_email_get" });
            if (string.Equals(GetField(resp, "ok"), "1", StringComparison.Ordinal))
            {
                _reportEmailTo.Text = GetField(resp, "to") ?? "";
                _reportEmailFrom.Text = GetField(resp, "from") ?? "";
                _reportSmtpHost.Text = GetField(resp, "smtpHost") ?? "";
                _reportSmtpPort.Text = GetField(resp, "smtpPort") ?? "587";
                _reportSmtpUseTls.IsChecked = string.Equals(GetField(resp, "useTls"), "1", StringComparison.Ordinal) || string.Equals(GetField(resp, "useTls"), "true", StringComparison.OrdinalIgnoreCase);
                _reportSmtpUser.Text = GetField(resp, "smtpUser") ?? "";
                _reportSmtpPassword.Password = GetField(resp, "smtpPassword") ?? "";
            }
        }
        catch (Exception ex)
        {
            _ = Dispatcher.BeginInvoke(() => AppendOutput($"[{DateTime.Now:T}] [reports] ERROR {ex.Message}"));
        }
    }

    private async Task SaveReportEmailConfigAsync()
    {
        var to = _reportEmailTo.Text?.Trim() ?? "";
        var host = _reportSmtpHost.Text?.Trim() ?? "";
        if (string.IsNullOrWhiteSpace(to) || string.IsNullOrWhiteSpace(host))
        {
            AppendOutput($"[{DateTime.Now:T}] [Reports] Email To and SMTP server are required for reports. Save skipped.");
            _statusText.Text = "Save skipped: To and SMTP host required";
            ShowFeedbackOnDispatcher("Email To and SMTP server are required to save report settings.", true);
            return;
        }
        await ExecuteIpcAsync("report_email_set", new Dictionary<string, string>
        {
            ["to"] = to,
            ["from"] = _reportEmailFrom.Text?.Trim() ?? "",
            ["smtpHost"] = host,
            ["smtpPort"] = _reportSmtpPort.Text?.Trim() ?? "587",
            ["useTls"] = _reportSmtpUseTls.IsChecked == true ? "1" : "0",
            ["smtpUser"] = _reportSmtpUser.Text?.Trim() ?? "",
            ["smtpPassword"] = _reportSmtpPassword.Password?.Trim() ?? ""
        });
    }

    private async Task ClearReportEmailConfigAsync()
    {
        await ExecuteIpcAsync("report_email_clear");
        _reportEmailTo.Text = "";
        _reportEmailFrom.Text = "";
        _reportSmtpHost.Text = "";
        _reportSmtpPort.Text = "587";
        _reportSmtpUseTls.IsChecked = true;
        _reportSmtpUser.Text = "";
        _reportSmtpPassword.Password = "";
    }

    private async Task TestReportEmailAsync()
    {
        if (string.IsNullOrWhiteSpace(_reportEmailTo.Text) || string.IsNullOrWhiteSpace(_reportSmtpHost.Text))
        {
            AppendOutput($"[{DateTime.Now:T}] [Reports] Enter Email To and SMTP server, then Save, before testing.");
            _statusText.Text = "Error: configure To and SMTP first";
            ShowFeedbackOnDispatcher("Enter Email To and SMTP server, then Save, before testing.", true);
            return;
        }
        await SaveReportEmailConfigAsync();
        await ExecuteIpcAsync("report_email_test");
    }

    private async Task ExecuteScAsync(string action)
    {
        _busyRing.IsIndeterminate = true;
        _statusText.Text = $"Service {ToProgressVerb(action)}...";
        AppendOutput($"[{DateTime.Now:T}] [service] {ToProgressVerb(action)}...");
        try
        {
            if (action is "query" or "interrogate")
            {
                var psi = new ProcessStartInfo
                {
                    FileName = "sc.exe",
                    Arguments = $"{action} BSAFEService",
                    RedirectStandardOutput = true,
                    RedirectStandardError = true,
                    UseShellExecute = false,
                    CreateNoWindow = true
                };
                using var proc = Process.Start(psi);
                if (proc is null) { AppendOutput($"[{DateTime.Now:T}] [service] ERROR failed to launch sc.exe"); return; }
                var output = await proc.StandardOutput.ReadToEndAsync();
                await proc.WaitForExitAsync();
                AppendOutput($"[{DateTime.Now:T}] [service] {action} exit={proc.ExitCode} {output.Trim()}");
                _statusText.Text = $"Done: {action}";
                _ = await QueryServiceStateAsync();
            }
            else
            {
                var psi = new ProcessStartInfo
                {
                    FileName = "sc.exe",
                    Arguments = $"{action} BSAFEService",
                    UseShellExecute = true,
                    Verb = "runas",
                    WindowStyle = ProcessWindowStyle.Hidden
                };
                using var proc = Process.Start(psi);
                if (proc is null) { AppendOutput($"[{DateTime.Now:T}] [service] ERROR failed to launch sc.exe"); return; }
                await proc.WaitForExitAsync();
                var exitCode = proc.ExitCode;

                await Task.Delay(600);
                var state = await QueryServiceStateAsync();

                AppendOutput($"[{DateTime.Now:T}] [service] {action} exit={exitCode} state={state}");
                _statusText.Text = exitCode == 0 ? $"Done: {action}" : $"Service {action} exit={exitCode}";
            }
        }
        catch (System.ComponentModel.Win32Exception ex) when (ex.NativeErrorCode == 1223)
        {
            AppendOutput($"[{DateTime.Now:T}] [service] {action} cancelled (UAC declined)");
            _statusText.Text = $"Cancelled: {action}";
        }
        catch (Exception ex)
        {
            AppendOutput($"[{DateTime.Now:T}] [service] ERROR {ex.Message}");
            _statusText.Text = "Service command failed";
        }
        finally
        {
            _busyRing.IsIndeterminate = false;
        }
    }

    private async Task<string> QueryServiceStateAsync()
    {
        try
        {
            var psi = new ProcessStartInfo
            {
                FileName = "sc.exe",
                Arguments = "query BSAFEService",
                RedirectStandardOutput = true,
                UseShellExecute = false,
                CreateNoWindow = true
            };
            using var proc = Process.Start(psi);
            if (proc is null) return "unknown";
            var output = await proc.StandardOutput.ReadToEndAsync();
            await proc.WaitForExitAsync();

            if (output.Contains("RUNNING", StringComparison.OrdinalIgnoreCase)) return "running";
            if (output.Contains("STOPPED", StringComparison.OrdinalIgnoreCase)) return "stopped";
            if (output.Contains("STOP_PENDING", StringComparison.OrdinalIgnoreCase)) return "stopping";
            if (output.Contains("START_PENDING", StringComparison.OrdinalIgnoreCase)) return "starting";
            if (proc.ExitCode != 0) return "not installed";
            return "unknown";
        }
        catch (Exception ex)
        {
            _ = Dispatcher.BeginInvoke(() => AppendOutput($"[{DateTime.Now:T}] [service] sc query failed: " + ex.Message));
            return "unknown";
        }
    }

    private async Task RestartServiceAsync()
    {
        _statusText.Text = "Service restarting...";
        AppendOutput($"[{DateTime.Now:T}] [service] restarting...");
        await ExecuteScAsync("stop");
        await Task.Delay(1200);
        await ExecuteScAsync("start");
        await Task.Delay(400);
        _statusText.Text = "Service restart complete";
    }

    private static string ToProgressVerb(string action)
    {
        return action?.Trim().ToLowerInvariant() switch
        {
            "start" => "starting",
            "stop" => "stopping",
            "restart" => "restarting",
            _ => "running"
        };
    }

    private static string GetField(IpcMessage msg, string key)
    {
        return msg.Fields.TryGetValue(key, out var value) ? value : string.Empty;
    }

    private static string FormatFields(Dictionary<string, string> fields)
    {
        var sb = new StringBuilder();
        var first = true;
        foreach (var kv in fields)
        {
            if (!first) sb.Append(" | ");
            sb.Append(kv.Key).Append('=').Append(kv.Value);
            first = false;
        }
        return sb.ToString();
    }

    private void AppendOutput(string line)
    {
        _outputBox.Text = string.IsNullOrWhiteSpace(_outputBox.Text)
            ? line
            : _outputBox.Text + Environment.NewLine + line;
    }

    /// <summary>Show a feedback message in the strip below the nav bar. Visible across all sections. Use for success/error/info after actions.</summary>
    /// <param name="message">Message to show; null or empty hides the strip.</param>
    /// <param name="isError">True for error styling (red/amber), false for success (green).</param>
    /// <param name="autoHideSeconds">If &gt; 0, hide the message after this many seconds.</param>
    /// <param name="infoStyle">True for blue info/get-started styling instead of success green.</param>
    private void ShowFeedback(string? message, bool isError, int autoHideSeconds = 8, bool infoStyle = false)
    {
        _feedbackHideTimer?.Stop();
        _feedbackHideTimer = null;
        if (_feedbackStrip == null || _feedbackText == null) return;
        if (_feedbackStripPanel != null && _startServiceBtn != null && _feedbackStripPanel.Children.Contains(_startServiceBtn))
            _feedbackStripPanel.Children.Remove(_startServiceBtn);
        if (string.IsNullOrWhiteSpace(message))
        {
            _feedbackStrip.Visibility = Visibility.Collapsed;
            return;
        }
        _feedbackText.Text = message.Trim();
        System.Windows.Media.Color fg, bg, border;
        if (isError)
        {
            fg = System.Windows.Media.Color.FromArgb(255, 255, 220, 210);
            bg = System.Windows.Media.Color.FromArgb(255, 80, 45, 40);
            border = System.Windows.Media.Color.FromArgb(255, 180, 80, 70);
        }
        else if (infoStyle)
        {
            fg = System.Windows.Media.Color.FromArgb(255, 210, 225, 255);
            bg = System.Windows.Media.Color.FromArgb(255, 35, 55, 85);
            border = System.Windows.Media.Color.FromArgb(255, 70, 110, 170);
        }
        else
        {
            fg = System.Windows.Media.Color.FromArgb(255, 220, 255, 230);
            bg = System.Windows.Media.Color.FromArgb(255, 35, 65, 50);
            border = System.Windows.Media.Color.FromArgb(255, 70, 140, 90);
        }
        _feedbackText.Foreground = new SolidColorBrush(fg);
        _feedbackStrip.Background = new SolidColorBrush(bg);
        _feedbackStrip.BorderBrush = new SolidColorBrush(border);
        _feedbackStrip.BorderThickness = new Thickness(0, 0, 0, 1);
        _feedbackStrip.Visibility = Visibility.Visible;
        if (autoHideSeconds > 0)
        {
            _feedbackHideTimer = new DispatcherTimer
            {
                Interval = TimeSpan.FromSeconds(autoHideSeconds)
            };
            _feedbackHideTimer.Tick += (_, _) =>
            {
                _feedbackHideTimer?.Stop();
                _feedbackHideTimer = null;
                if (_feedbackStrip != null) _feedbackStrip.Visibility = Visibility.Collapsed;
            };
            _feedbackHideTimer.Start();
        }
    }

    private void ShowFeedbackOnDispatcher(string? message, bool isError, int autoHideSeconds = 8, bool infoStyle = false)
    {
        if (!Dispatcher.CheckAccess())
        {
            Dispatcher.BeginInvoke(() => ShowFeedback(message, isError, autoHideSeconds, infoStyle));
            return;
        }
        ShowFeedback(message, isError, autoHideSeconds, infoStyle);
    }
}
