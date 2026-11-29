using System.Diagnostics;
using System.IO;
using System.Linq;
using Microsoft.Win32;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Interop;
using System.Windows.Media;
using System.Windows.Threading;

namespace Bsafe.PeBuilder;

public partial class MainWindow
{
    private static readonly SolidColorBrush AdkStatusCheckingBrush = CreateFrozenBrush(170, 180, 200);
    private static readonly SolidColorBrush AdkStatusOkBrush = CreateFrozenBrush(130, 200, 150);
    private static readonly SolidColorBrush AdkStatusWarnBrush = CreateFrozenBrush(251, 191, 36);

    private static SolidColorBrush CreateFrozenBrush(byte r, byte g, byte b)
    {
        var brush = new SolidColorBrush(Color.FromRgb(r, g, b));
        brush.Freeze();
        return brush;
    }
    private static readonly TimeSpan BuildStallStatusHintDelay = TimeSpan.FromSeconds(45);
    private static readonly TimeSpan BuildStallUacDialogDelay = TimeSpan.FromSeconds(120);

    private readonly PeBuildExclusiveGate _mediaBuildExclusive = new();
    private DispatcherTimer? _peBuildPollTimer;
    private DispatcherTimer? _usbAutoRefreshTimer;
    private bool _usbAutoRefreshHooked;
    private string? _peBuildLogPath;
    private string? _peBuildResultPath;
    private DateTime _peBuildPollDeadline;
    private DateTime _peBuildStartedUtc;
    private bool _buildStallStatusHintShown;
    private bool _buildStallUacDialogShown;
    private PeBuildDiagnosticsSnapshot? _buildDiagnosticsForArchive;
    // Audit W6.7: remember which target the user picked (Usb/Iso/PublishOnly +
    // optional drive letter / iso path) so the success dialog tells the truth
    // instead of always claiming both USB and ISO were written.
    private string? _lastBuildOutputMode;
    private string? _lastBuildUsbLetter;
    private string? _lastBuildIsoPath;
    private int _buildSpinFrame;
    private bool _buildLiveLogPhasePromoted;
    private UIElement? _startupSplash;
    private bool _usbComboProgrammatic;
    /// <summary>Last drive letter chosen in the USB list (ignored while <see cref="_usbComboProgrammatic"/>).</summary>
    private char? _usbUserPreferredLetter;
    private List<UsbDriveRow> _lastUsbRows = [];
    /// <summary>Set after the user confirms an untested ADK for this process; forwards -RequiredAdkVersion any.</summary>
    private bool _allowUntestedAdkThisSession;
    private int _usbRefreshRequestId;

    private static string SetupDocsUrl =>
        string.IsNullOrWhiteSpace(Environment.GetEnvironmentVariable("BSAFE_DOCS_PE_BUILDER"))
            ? "/docs/user/USER_RECOVERY_USB_WINPE_SETUP.html"
            : Environment.GetEnvironmentVariable("BSAFE_DOCS_PE_BUILDER")!.Trim();

    public MainWindow()
    {
        InitializeComponent();
        Background = new SolidColorBrush(Color.FromRgb(16, 18, 36));
        Background.Freeze();
        TrySetHeaderBannerImage();
        UsbCombo.SelectionChanged += OnUsbComboSelectionChanged;
        ManualUsbLetter.TextChanged += (_, _) =>
        {
            SyncUsbPreferredLetterFromManual();
            UpdateCreateMediaSummary();
        };
        Loaded += OnLoaded;
        ApplyElevationChrome();
        ShowPeHub();
        Activated += (_, _) =>
        {
            // Avoid resetting the USB combo while a build is running (would clear context mid-poll).
            if (StartButton is { IsEnabled: true } && RbUsb?.IsChecked == true)
                RequestUsbDriveListRefresh(showLoadingOverlay: false);
        };
        Closing += (_, _) =>
        {
            _usbAutoRefreshTimer?.Stop();
            StopPeBuildPollTimer();
            CollapseLiveBuildOutputUi();
            _buildDiagnosticsForArchive = null;
            _mediaBuildExclusive.Release();
        };

        _ = new WindowInteropHelper(this).EnsureHandle();
        PeWindowChrome.TryApplyDarkFrame(this);
    }

    /// <summary>Covers the window client area with the brand splash until <see cref="RemoveStartupSplash"/>.</summary>
    internal long AttachStartupSplashPanel(Grid panel)
    {
        if (Content is not Grid root)
            throw new InvalidOperationException("MainWindow content must be a Grid.");
        _startupSplash = panel;
        Panel.SetZIndex(panel, 100000);
        Grid.SetRow(panel, 0);
        Grid.SetColumn(panel, 0);
        if (root.RowDefinitions.Count > 0)
            Grid.SetRowSpan(panel, root.RowDefinitions.Count);
        if (root.ColumnDefinitions.Count > 0)
            Grid.SetColumnSpan(panel, root.ColumnDefinitions.Count);
        panel.HorizontalAlignment = HorizontalAlignment.Stretch;
        panel.VerticalAlignment = VerticalAlignment.Stretch;
        root.Children.Add(panel);
        Dispatcher.Invoke(() => { }, DispatcherPriority.Render);
        return Environment.TickCount64;
    }

    internal void RemoveStartupSplash()
    {
        if (_startupSplash is null || Content is not Grid root)
            return;
        root.Children.Remove(_startupSplash);
        _startupSplash = null;
    }

    /// <summary>BSAFE banner (embedded resource, same art as Agent splash).</summary>
    private void TrySetHeaderBannerImage()
    {
        try
        {
            var bmp = PeStartupSplash.TryLoadBannerMainBitmap();
            if (bmp == null)
            {
                HeaderBannerImage.Visibility = Visibility.Collapsed;
                HeaderTitleFallback.Visibility = Visibility.Visible;
                return;
            }

            HeaderBannerImage.Source = bmp;
            HeaderBannerImage.Visibility = Visibility.Visible;
            HeaderTitleFallback.Visibility = Visibility.Collapsed;
        }
        catch
        {
            HeaderBannerImage.Visibility = Visibility.Collapsed;
            HeaderTitleFallback.Visibility = Visibility.Visible;
        }
    }

    private void OnLoaded(object sender, RoutedEventArgs e)
    {
        var installDir = RepoPathHelper.AppInstallDirectory;
        if (RepoPathHelper.HasBundledBuildScript(installDir))
        {
            RepoPathBox.Text = "";
            BundledNotePanel.Visibility = Visibility.Visible;
        }
        else
        {
            var fromExe = RepoPathHelper.FindRepoRootFrom(installDir);
            var fromCwd = RepoPathHelper.FindRepoRootFrom(Environment.CurrentDirectory);
            RepoPathBox.Text = fromExe ?? fromCwd ?? "";
        }

        SyncOutputPanels();
        ApplyDefaultIsoOutputPathIfNeeded();
        AdkStatusText.Text = "Checking Windows ADK and WinPE…";
        AdkStatusText.Foreground = AdkStatusCheckingBrush;
        SetStatus("Checking USB drives and ADK (first open may take a few seconds)…");
        EnsureUsbAutoRefreshHook();

        Dispatcher.BeginInvoke(
            () =>
            {
                try
                {
                    RefreshAdkUi();
                    RequestUsbDriveListRefresh(showLoadingOverlay: false);
                    UpdateBundledIntegrityBanner(installDir);
                    SetStatus("Ready.");
                    UpdateUsbAutoRefreshTimerRunning();
                }
                catch (Exception ex)
                {
                    SetStatus("Could not refresh ADK or drives. Use Check ADK again or see error dialog.");
                    PeMessageBox.Show(this,
                        "BSAFE PE Builder could not finish startup checks:\n\n" + ex.Message,
                        "BSAFE PE Builder",
                        MessageBoxButton.OK,
                        MessageBoxImage.Warning);
                }
            },
            DispatcherPriority.Background);
    }

    private void RefreshAdkUi()
    {
        try
        {
            AdkWinPeProbe.DetectAdkWinPe(out var ok, out var msg);
            msg ??= "(No status message was returned.)";
            var pinWarn = false;
            if (ok && AdkWinPeProbe.TryGetAdkToolPaths(out var copype, out var mk))
            {
                var ver = AdkVersionPin.TryReadOscdimgProductVersion(copype, mk);
                if (!string.IsNullOrWhiteSpace(ver))
                {
                    if (AdkVersionPin.IsAllowed(ver))
                    {
                        msg += " Oscdimg version " + ver + " is on the BSAFE-tested ADK list.";
                    }
                    else
                    {
                        pinWarn = true;
                        msg += " Oscdimg version " + ver +
                               " is not on the BSAFE-tested ADK list (" + AdkVersionPin.AllowlistSummary +
                               "). You can continue from Create media after a confirmation.";
                    }
                }
            }

            if (ChkPublishOnly.IsChecked == true)
            {
                AdkStatusText.Text = ok
                    ? msg + "\n\nPublish only is selected: WinPE media is not used for this run."
                    : msg +
                      "\n\nPublish only is selected: you can still run MSBuild and dotnet publish without the WinPE add-on. Choose USB or ISO after installing the ADK and WinPE when you want recovery media.";
                AdkStatusText.Foreground = (ok && !pinWarn) ? AdkStatusOkBrush : AdkStatusWarnBrush;
                return;
            }

            AdkStatusText.Text = msg;
            AdkStatusText.Foreground = (ok && !pinWarn) ? AdkStatusOkBrush : AdkStatusWarnBrush;
        }
        catch (Exception ex)
        {
            AdkStatusText.Text =
                "ADK check failed unexpectedly (this has been reported so the app can stay open). Details: " + ex.Message;
            AdkStatusText.Foreground = AdkStatusWarnBrush;
        }
    }

    private void OnPublishOnlyChanged(object sender, RoutedEventArgs e)
    {
        RefreshAdkUi();
        UpdateCreateMediaSummary();
    }

    private void OnUsbComboSelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_usbComboProgrammatic) return;
        if (UsbCombo.SelectedItem is ComboBoxItem cbi && cbi.Tag is string t && t.Length == 1 && char.IsLetter(t[0]))
            _usbUserPreferredLetter = char.ToUpperInvariant(t[0]);
        UpdateCreateMediaSummary();
    }

    private void SyncUsbPreferredLetterFromManual()
    {
        var m = (ManualUsbLetter.Text ?? "").Trim();
        if (m.Length == 1 && char.IsLetter(m[0]))
            _usbUserPreferredLetter = char.ToUpperInvariant(m[0]);
        else if (m.Length == 0)
            _usbUserPreferredLetter = null;
    }

    private void SetUsbDriveListLoadingUi(bool busy)
    {
        if (UsbDriveListLoadingOverlay != null)
            UsbDriveListLoadingOverlay.Visibility = busy ? Visibility.Visible : Visibility.Collapsed;
        if (UsbCombo != null)
            UsbCombo.IsEnabled = !busy;
        if (RefreshUsbListButton != null)
            RefreshUsbListButton.IsEnabled = !busy;
    }

    /// <summary>Runs USB enumeration off the UI thread (PowerShell can take many seconds). Optionally shows a loading overlay.</summary>
    private void RequestUsbDriveListRefresh(bool showLoadingOverlay, Action? onAppliedOnUiThread = null)
    {
        var id = Interlocked.Increment(ref _usbRefreshRequestId);
        if (showLoadingOverlay)
            SetUsbDriveListLoadingUi(true);

        var ps = FindPowerShellExe();
        _ = Task.Run(() =>
        {
            List<UsbDriveRow> rows;
            string? enumError = null;
            try
            {
                rows = UsbDriveProbe.ListUsbBuildTargets(ps);
            }
            catch (Exception ex)
            {
                rows = [];
                enumError = ex.Message;
            }

            var capturedId = id;
            Dispatcher.BeginInvoke(() =>
            {
                if (capturedId != _usbRefreshRequestId)
                    return;
                if (!IsLoaded)
                    return;
                ApplyUsbRowsToCombo(rows);
                SetUsbDriveListLoadingUi(false);
                if (enumError != null)
                {
                    // Audit W6.7: previously the catch-all swallowed this and the
                    // user just saw "no removable drives" with no clue why.
                    SetStatus("Could not list USB drives: " + enumError
                              + ". Plug in a stick and click Refresh, or run as Administrator if PowerShell is blocked.");
                }
                onAppliedOnUiThread?.Invoke();
            }, DispatcherPriority.Background);
        });
    }

    /// <summary>
    /// Applies a USB drive list fetched on a worker thread. Honors a typed manual letter or the user's last combo pick;
    /// otherwise picks the drive with the most reported free space so empty-looking volumes are not left as the default.
    /// </summary>
    private void ApplyUsbRowsToCombo(IReadOnlyList<UsbDriveRow> rows)
    {
        if (UsbCombo is null)
            return;
        _lastUsbRows = rows.ToList();
        var manual = (ManualUsbLetter.Text ?? "").Trim();
        char? keepLetter = null;
        if (manual.Length == 1 && char.IsLetter(manual[0]))
            keepLetter = char.ToUpperInvariant(manual[0]);
        else if (_usbUserPreferredLetter is { } pref)
            keepLetter = pref;

        UsbCombo.Items.Clear();
        foreach (var row in rows)
            UsbCombo.Items.Add(new ComboBoxItem { Content = row.DisplayLabel, Tag = row.Letter.ToString() });
        if (UsbCombo.Items.Count == 0)
        {
            UsbCombo.Items.Add(new ComboBoxItem
            {
                Content = "(No USB target found — plug in your stick, then Refresh USB list)",
                IsEnabled = false
            });
            _usbComboProgrammatic = true;
            try
            {
                UsbCombo.SelectedIndex = 0;
            }
            finally
            {
                _usbComboProgrammatic = false;
            }

            UpdateCreateMediaSummary();
            return;
        }

        var pick = PickUsbListIndex(rows, keepLetter);
        _usbComboProgrammatic = true;
        try
        {
            UsbCombo.SelectedIndex = pick;
        }
        finally
        {
            _usbComboProgrammatic = false;
        }

        UpdateCreateMediaSummary();
    }

    private void UpdateCreateMediaSummary()
    {
        // Defensive: any of these can be null while XAML is still being parsed (event
        // handlers fire mid-init for elements with default IsChecked="True").
        if (CreateMediaSummaryText == null || ChkPublishOnly == null || RbUsb == null || UsbCombo == null)
            return;

        if (ChkPublishOnly.IsChecked == true)
        {
            CreateMediaSummaryText.Text =
                "Publish only: runs MSBuild and dotnet publish for the recovery layout. No WinPE USB or ISO for this run.";
            return;
        }

        if (RbUsb.IsChecked == true)
        {
            if (TryGetSelectedUsbLetter(out var letter))
            {
                var detail = "";
                if (UsbCombo.SelectedItem is ComboBoxItem cbi)
                    detail = (cbi.Content as string ?? cbi.Content?.ToString() ?? "").Trim();
                if (string.IsNullOrEmpty(detail))
                    detail = $"Drive {char.ToUpperInvariant(letter)}:";
                CreateMediaSummaryText.Text =
                    $"Bootable USB on drive {char.ToUpperInvariant(letter)}. List entry: {detail}. Starting the build will ERASE that volume.";
            }
            else
                CreateMediaSummaryText.Text =
                    "Bootable USB: pick a drive from the list (or type its letter) in step 2, then start the build here.";
            return;
        }

        var isoLine = string.IsNullOrWhiteSpace(IsoOutputPathBox?.Text)
            ? "(default path)"
            : IsoOutputPathBox.Text.Trim();
        CreateMediaSummaryText.Text =
            "ISO: " + isoLine + ". The build runs elevated for several minutes.";
    }

    private void ApplyDefaultIsoOutputPathIfNeeded()
    {
        if (IsoOutputPathBox == null || !string.IsNullOrWhiteSpace(IsoOutputPathBox.Text))
            return;
        var baseDir = ResolveRepoRoot();
        if (string.IsNullOrEmpty(baseDir))
        {
            var installDir = RepoPathHelper.AppInstallDirectory;
            baseDir = RepoPathHelper.HasBundledBuildScript(installDir)
                ? installDir
                : RepoPathHelper.FindRepoRootFrom(installDir) ?? installDir;
        }

        try
        {
            IsoOutputPathBox.Text = Path.GetFullPath(Path.Combine(baseDir, "dist", "BSAFE-Recovery.iso"));
        }
        catch
        {
            IsoOutputPathBox.Text = Path.Combine(baseDir, "dist", "BSAFE-Recovery.iso");
        }
    }

    private void OnIsoOutputPathTextChanged(object sender, TextChangedEventArgs e) => UpdateCreateMediaSummary();

    private void OnBrowseIsoOutputClick(object sender, RoutedEventArgs e)
    {
        var repo = ResolveRepoRoot();
        if (string.IsNullOrEmpty(repo))
        {
            PeMessageBox.Show(this,
                "Set or detect the BSAFE folder first (Advanced override, or bundled install next to this app) before choosing an ISO path.",
                "BSAFE PE Builder", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        var dlg = new SaveFileDialog
        {
            Title = "Save recovery ISO as",
            Filter = "ISO image (*.iso)|*.iso|All files (*.*)|*.*",
            DefaultExt = ".iso",
            FileName = string.IsNullOrWhiteSpace(IsoOutputPathBox?.Text)
                ? "BSAFE-Recovery.iso"
                : Path.GetFileName(IsoOutputPathBox.Text.Trim()),
            InitialDirectory = TryGetIsoBrowseInitialDirectory(repo)
        };
        if (dlg.ShowDialog(this) != true)
            return;
        IsoOutputPathBox!.Text = dlg.FileName;
        UpdateCreateMediaSummary();
    }

    private static string TryGetIsoBrowseInitialDirectory(string repoRoot)
    {
        try
        {
            var dist = Path.Combine(repoRoot, "dist");
            if (Directory.Exists(dist))
                return dist;
            if (Directory.Exists(repoRoot))
                return repoRoot;
        }
        catch
        {
            /* ignore */
        }

        return Environment.GetFolderPath(Environment.SpecialFolder.MyDocuments);
    }

    private static string ResolveRecoveryIsoPathForScript(string repoRoot, string? isoUiText)
    {
        var raw = (isoUiText ?? "").Trim();
        try
        {
            if (string.IsNullOrEmpty(raw))
                return Path.GetFullPath(Path.Combine(repoRoot, "dist", "BSAFE-Recovery.iso"));
            if (Path.IsPathFullyQualified(raw))
                return Path.GetFullPath(raw);
            return Path.GetFullPath(Path.Combine(repoRoot, raw));
        }
        catch
        {
            return Path.GetFullPath(Path.Combine(repoRoot, "dist", "BSAFE-Recovery.iso"));
        }
    }

    private static bool TryValidateRecoveryIsoOutputPath(string fullPath, out string error)
    {
        error = "";
        var name = Path.GetFileName(fullPath);
        if (string.IsNullOrWhiteSpace(name))
        {
            error = "Enter a file name for the ISO (for example BSAFE-Recovery.iso).";
            return false;
        }

        if (name.IndexOfAny(Path.GetInvalidFileNameChars()) >= 0)
        {
            error = "The ISO file name contains characters that are not allowed in file names.";
            return false;
        }

        try
        {
            var parent = Path.GetDirectoryName(fullPath);
            if (string.IsNullOrEmpty(parent))
            {
                error = "Could not determine the folder for that ISO path.";
                return false;
            }

            if (!Directory.Exists(parent))
                Directory.CreateDirectory(parent);
        }
        catch (Exception ex)
        {
            error = "Could not use that ISO path: " + ex.Message;
            return false;
        }

        return true;
    }

    private static int PickUsbListIndex(IReadOnlyList<UsbDriveRow> rows, char? keepLetter)
    {
        if (rows.Count == 0) return 0;

        static long Norm(long f) => f < 0 ? 0 : f;

        static int IndexOfLetter(IReadOnlyList<UsbDriveRow> r, char letter)
        {
            var u = char.ToUpperInvariant(letter);
            for (var i = 0; i < r.Count; i++)
            {
                if (char.ToUpperInvariant(r[i].Letter) == u)
                    return i;
            }

            return -1;
        }

        var maxFree = rows.Max(x => Norm(x.FreeBytes));
        var bestIdx = 0;
        var bestVal = long.MinValue;
        for (var i = 0; i < rows.Count; i++)
        {
            var f = Norm(rows[i].FreeBytes);
            if (f > bestVal)
            {
                bestVal = f;
                bestIdx = i;
            }
        }

        if (keepLetter is { } k)
        {
            var ix = IndexOfLetter(rows, k);
            if (ix >= 0) return ix;
        }

        return maxFree > 0 ? bestIdx : 0;
    }

    private void EnsureUsbAutoRefreshHook()
    {
        if (_usbAutoRefreshHooked) return;
        _usbAutoRefreshHooked = true;
        _usbAutoRefreshTimer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(3.5) };
        _usbAutoRefreshTimer.Tick += (_, _) =>
        {
            if (RbUsb.IsChecked != true) return;
            if (ChkAutoRefreshUsb.IsChecked != true) return;
            if (!StartButton.IsEnabled) return;
            RequestUsbDriveListRefresh(showLoadingOverlay: false);
        };

        ChkAutoRefreshUsb.Checked += (_, _) => UpdateUsbAutoRefreshTimerRunning();
        ChkAutoRefreshUsb.Unchecked += (_, _) => UpdateUsbAutoRefreshTimerRunning();
        RbUsb.Checked += (_, _) => UpdateUsbAutoRefreshTimerRunning();
        RbIso.Checked += (_, _) => UpdateUsbAutoRefreshTimerRunning();
    }

    private void UpdateUsbAutoRefreshTimerRunning()
    {
        if (_usbAutoRefreshTimer is null) return;
        if (RbUsb.IsChecked == true && ChkAutoRefreshUsb.IsChecked == true)
            _usbAutoRefreshTimer.Start();
        else
            _usbAutoRefreshTimer.Stop();
    }

    private void SyncOutputPanels()
    {
        // During InitializeComponent(), RadioButton.Checked can run before later siblings (UsbPanel / IsoPanel)
        // get field assignments, which would otherwise throw NullReferenceException.
        if (RbUsb == null || UsbPanel == null || IsoPanel == null)
            return;

        var usb = RbUsb.IsChecked == true;
        UsbPanel.Visibility = usb ? Visibility.Visible : Visibility.Collapsed;
        IsoPanel.Visibility = usb ? Visibility.Collapsed : Visibility.Visible;
        UpdateCreateMediaSummary();
    }

    private void OnOutputModeChanged(object sender, RoutedEventArgs e)
    {
        // RbUsb has IsChecked="True" in XAML, so this handler fires DURING InitializeComponent
        // before later x:Name fields (RbIso, UsbPanel, IsoPanel, IsoOutputPathBox, ...) get
        // assigned by the generated Connect callback. Bail out until the visual tree is fully
        // built. OnLoaded calls SyncOutputPanels / UpdateCreateMediaSummary again with everything
        // wired up. Without this guard the NRE on RbIso bubbles to App, the dispatcher catches
        // it, the fallback PeMessageBox cannot show because Owner has never been shown, and the
        // app is left running with no window (BSAFE PE "doesn't even open").
        if (!IsInitialized || RbUsb == null || RbIso == null || UsbPanel == null || IsoPanel == null)
            return;

        SyncOutputPanels();
        if (RbIso.IsChecked == true)
            ApplyDefaultIsoOutputPathIfNeeded();
        UpdateUsbAutoRefreshTimerRunning();
        UpdateCreateMediaSummary();
    }

    private void OnSetupDocsClick(object sender, RoutedEventArgs e)
    {
        OpenUrl(SetupDocsUrl);
        SetStatus("Open the setup guide, install the ADK and WinPE add-on, then click Check ADK again.");
    }

    private void ApplyElevationChrome()
    {
        if (HeaderHintText == null || StartButton == null)
            return;
        if (PeBuildProcessLauncher.IsProcessElevated())
        {
            HeaderHintText.Text =
                "Open a card below, then use All steps to return here. This window is already elevated, so builds run in the background without a second UAC prompt or a visible PowerShell window.";
            StartButton.Content = "Start build";
        }
        else
        {
            HeaderHintText.Text =
                "Open a card below, then use All steps to return here. When you start a build, approve User Account Control once; PowerShell stays hidden.";
            StartButton.Content = "Start build (UAC)";
        }
    }

    private void ShowPeHub()
    {
        if (PeHubPanel == null || PeDetailPanel == null)
            return;
        Interlocked.Increment(ref _usbRefreshRequestId);
        SetUsbDriveListLoadingUi(false);
        PeHubPanel.Visibility = Visibility.Visible;
        PeDetailPanel.Visibility = Visibility.Collapsed;
    }

    private void ShowPeDetail(string key)
    {
        if (PeHubPanel == null || PeDetailPanel == null || PanelSetup == null || PanelOutput == null || PanelCreate == null)
            return;
        var setup = string.Equals(key, "setup", StringComparison.OrdinalIgnoreCase);
        var output = string.Equals(key, "output", StringComparison.OrdinalIgnoreCase);
        var create = string.Equals(key, "create", StringComparison.OrdinalIgnoreCase);
        if (!output)
        {
            Interlocked.Increment(ref _usbRefreshRequestId);
            SetUsbDriveListLoadingUi(false);
        }

        PeHubPanel.Visibility = Visibility.Collapsed;
        PeDetailPanel.Visibility = Visibility.Visible;
        PanelSetup.Visibility = setup ? Visibility.Visible : Visibility.Collapsed;
        PanelOutput.Visibility = output ? Visibility.Visible : Visibility.Collapsed;
        PanelCreate.Visibility = create ? Visibility.Visible : Visibility.Collapsed;
        if (output)
            RequestUsbDriveListRefresh(showLoadingOverlay: true);
    }

    private void OnPeHubSetupClick(object sender, RoutedEventArgs e) => ShowPeDetail("setup");

    private void OnPeHubOutputClick(object sender, RoutedEventArgs e) => ShowPeDetail("output");

    private void OnPeHubCreateClick(object sender, RoutedEventArgs e) => ShowPeDetail("create");

    private void OnPeHubBackClick(object sender, RoutedEventArgs e) => ShowPeHub();

    private void OnMicrosoftAdkClick(object sender, RoutedEventArgs e)
    {
        OpenUrl(AdkWinPeProbe.MicrosoftAdkUrl);
        SetStatus("On the Microsoft page: download the ADK for your Windows version, run it, and select Deployment Tools plus Windows PE.");
    }

    private void OnRefreshAdkClick(object sender, RoutedEventArgs e)
    {
        RefreshAdkUi();
        SetStatus("Refreshed ADK status. Updating USB drives…");
        RequestUsbDriveListRefresh(showLoadingOverlay: false,
            () =>
            {
                SetStatus("Ready.");
                UpdateUsbAutoRefreshTimerRunning();
            });
    }

    private void OnRefreshUsbClick(object sender, RoutedEventArgs e)
    {
        RequestUsbDriveListRefresh(showLoadingOverlay: true,
            () =>
            {
                SetStatus("USB list refreshed.");
                UpdateUsbAutoRefreshTimerRunning();
            });
    }

    private void OpenUrl(string url)
    {
        try
        {
            Process.Start(new ProcessStartInfo { FileName = url, UseShellExecute = true });
        }
        catch (Exception ex)
        {
            PeMessageBox.Show(this, "Could not open browser: " + ex.Message, "BSAFE PE Builder", MessageBoxButton.OK,
                MessageBoxImage.Warning);
        }
    }

    private void SetStatus(string text) => StatusText.Text = text;

    private void UpdateBundledIntegrityBanner(string installDir)
    {
        if (BundledNotePanel.Visibility != Visibility.Visible || BundledIntegrityWarning == null)
            return;

        var issues = PeBundleLayoutGuard.CollectMissingLayoutIssues(installDir);
        if (issues.Count == 0)
        {
            BundledIntegrityWarning.Visibility = Visibility.Collapsed;
            return;
        }

        BundledIntegrityWarning.Text =
            "Some install files look missing or incomplete: " + string.Join("; ", issues) +
            ". Repair or reinstall BSAFE PE Builder.";
        BundledIntegrityWarning.Visibility = Visibility.Visible;
    }

    private static bool IsUsbVolumeRootPresent(char letter)
    {
        try
        {
            var root = char.ToUpperInvariant(letter) + ":\\";
            return Directory.Exists(root);
        }
        catch
        {
            return false;
        }
    }

    private bool TryConfirmDiskSpaceIfNeeded(string repo)
    {
        if (ChkPublishOnly.IsChecked == true) return true;

        var free = PeDiskSpace.TryGetAvailableFreeBytesForPath(repo);
        if (free is not long bytes) return true;
        if (bytes >= PeDiskSpace.WinPeBuildRecommendedFreeBytes) return true;

        var gb = bytes / (1024d * 1024 * 1024);
        var answer = PeMessageBox.Show(this,
            "The drive that holds this BSAFE folder reports about " + gb.ToString("F1") +
            " GB free. WinPE builds usually need at least about 10 GB free on that drive for staging and ISO output.\n\nContinue anyway?",
            "Low disk space",
            MessageBoxButton.YesNo,
            MessageBoxImage.Warning,
            MessageBoxResult.No);
        return answer == MessageBoxResult.Yes;
    }

    private void OnCopyDiagnosticsClick(object sender, RoutedEventArgs e)
    {
        try
        {
            Clipboard.SetText(BuildClipboardDiagnosticsReport());
            SetStatus("Diagnostics copied to the clipboard.");
        }
        catch (Exception ex)
        {
            PeMessageBox.Show(this, "Copy failed: " + ex.Message, "BSAFE PE Builder", MessageBoxButton.OK,
                MessageBoxImage.Warning);
        }
    }

    private string BuildClipboardDiagnosticsReport()
    {
        var ps = FindPowerShellExe();
        if (_buildDiagnosticsForArchive != null)
            return _buildDiagnosticsForArchive.ToSupportClipboardText();

        var repo = ResolveRepoRoot() ?? "";
        AdkWinPeProbe.TryGetAdkToolPaths(out var cp, out var mk);
        return PeBuildDiagnosticsSnapshot.CaptureIdle(repo, ps, cp, mk).ToSupportClipboardText();
    }

    /// <summary>Prefer the UI wrapper: hidden elevated run from the app, or full console when launched manually / via Copy command.</summary>
    private static string ResolveBuildScriptPath(string repo)
    {
        var ui = Path.Combine(repo, "tools", "Run-BuildRecoveryIso-Ui.ps1");
        if (File.Exists(ui)) return ui;
        return Path.Combine(repo, "tools", "Build-RecoveryIso.ps1");
    }

    private string? ResolveRepoRoot()
    {
        var typed = RepoPathHelper.NormalizeRepoPath(RepoPathBox.Text);
        if (!string.IsNullOrEmpty(typed))
        {
            var script = Path.Combine(typed, "tools", "Build-RecoveryIso.ps1");
            if (!File.Exists(script)) return null;
            try
            {
                return Path.GetFullPath(typed);
            }
            catch
            {
                return typed;
            }
        }

        return RepoPathHelper.FindRepoRootFrom(RepoPathHelper.AppInstallDirectory)
               ?? RepoPathHelper.FindRepoRootFrom(Environment.CurrentDirectory);
    }

    private void OnCopyLastBuildLogPathClick(object sender, RoutedEventArgs e)
    {
        var path = PeBuilderSupportPaths.LastBuildLogPath;
        if (!File.Exists(path))
        {
            PeMessageBox.Show(this,
                "No archived log file yet. After you run a build, the full transcript is copied to last-build.log under:\n\n" +
                PeBuilderSupportPaths.DataDirectory,
                "BSAFE PE Builder",
                MessageBoxButton.OK,
                MessageBoxImage.Information);
            return;
        }

        try
        {
            Clipboard.SetText(path);
            SetStatus("Copied last build log path to the clipboard.");
        }
        catch (Exception ex)
        {
            PeMessageBox.Show(this, "Copy failed: " + ex.Message, "BSAFE PE Builder", MessageBoxButton.OK,
                MessageBoxImage.Warning);
        }
    }

    private void OnCopyCliClick(object sender, RoutedEventArgs e)
    {
        var repo = ResolveRepoRoot();
        if (string.IsNullOrEmpty(repo) || !File.Exists(Path.Combine(repo, "tools", "Build-RecoveryIso.ps1")))
        {
            PeMessageBox.Show(this,
                "Could not find tools\\Build-RecoveryIso.ps1. Use Advanced and set an optional folder override, or reinstall BSAFE PE Builder so tools and dist sit next to BSAFE.PeBuilder.exe.",
                "BSAFE PE Builder", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        if (ChkPublishOnly.IsChecked != true && RbUsb.IsChecked == true &&
            !TryGetSelectedUsbLetter(out _))
        {
            PeMessageBox.Show(this,
                "USB mode needs a drive: pick one from the list, or type its drive letter next to the list.",
                "BSAFE PE Builder",
                MessageBoxButton.OK,
                MessageBoxImage.Warning);
            return;
        }

        if (ChkPublishOnly.IsChecked != true && RbUsb.IsChecked == true &&
            TryGetSelectedUsbLetter(out var copyUsb) &&
            UsbTargetSafety.TryGetBlockReason(copyUsb, FindUsbRow(copyUsb),
                UsbTargetSafety.GetWindowsSystemDriveLetter(), TryGetDriveType(copyUsb)) is { } copyBlock)
        {
            PeMessageBox.Show(this, copyBlock, "Cannot erase that drive", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        if (ChkPublishOnly.IsChecked != true && RbIso.IsChecked == true)
        {
            var isoCopy = ResolveRecoveryIsoPathForScript(repo, IsoOutputPathBox?.Text);
            if (!TryValidateRecoveryIsoOutputPath(isoCopy, out var isoCopyErr))
            {
                PeMessageBox.Show(this, isoCopyErr, "BSAFE PE Builder", MessageBoxButton.OK, MessageBoxImage.Warning);
                return;
            }
        }

        if (ChkPublishOnly.IsChecked != true && !TryConfirmUntestedAdkIfNeeded())
            return;

        var script = ResolveBuildScriptPath(repo);
        var ps = FindPowerShellExe();
        var sb = new StringBuilder();
        sb.Append('"').Append(ps).Append("\" -NoProfile -ExecutionPolicy Bypass -File \"");
        sb.Append(script.Replace("\"", "\\\"")).Append('"');
        AppendScriptParams(sb, out _, out _, repo);
        try
        {
            Clipboard.SetText(sb.ToString());
            SetStatus("Command copied. Run in an elevated PowerShell (Admin). Or use Start → Deployment and Imaging Tools Environment, then paste there.");
        }
        catch (Exception ex)
        {
            PeMessageBox.Show(this, "Copy failed: " + ex.Message, "BSAFE PE Builder", MessageBoxButton.OK,
                MessageBoxImage.Warning);
        }
    }

    private static void AppendQuotedPsArg(StringBuilder sb, string switchName, string value)
    {
        sb.Append(' ').Append(switchName).Append(" \"");
        sb.Append(value.Replace("\"", "\\\""));
        sb.Append('"');
    }

    /// <summary>Forwards resolved ADK tool paths from the same probe as the green status line (no PATH guessing in the elevated script).</summary>
    private static void AppendAdkToolForwardArgs(StringBuilder sb)
    {
        if (!AdkWinPeProbe.TryGetAdkToolPaths(out var copype, out var mk))
            return;
        AppendQuotedPsArg(sb, "-BsafeAdkCopypeCmd", copype);
        AppendQuotedPsArg(sb, "-BsafeAdkMakeWinPeMediaCmd", mk);
    }

    /// <summary>Appends space-prefixed script parameters (PowerShell switch style).</summary>
    private void AppendScriptParams(StringBuilder sb, out bool usbMode, out char? usbLetter, string? repoForBundledCheck = null)
    {
        usbMode = false;
        usbLetter = null;
        if (!string.IsNullOrEmpty(repoForBundledCheck))
        {
            var marker = Path.Combine(repoForBundledCheck, "dist", "recovery-publish", ".pe-builder-bundled");
            if (File.Exists(marker)) sb.Append(" -SkipSourceBuild");
        }

        if (ChkPublishOnly.IsChecked == true)
        {
            sb.Append(" -SkipIso");
            return;
        }

        AppendAdkToolForwardArgs(sb);
        if (_allowUntestedAdkThisSession)
            sb.Append(" -RequiredAdkVersion any");

        if (RbUsb.IsChecked == true)
        {
            usbMode = true;
            if (TryGetSelectedUsbLetter(out var ul))
            {
                usbLetter = ul;
                sb.Append(" -UsbDrive ").Append(ul);
            }

            if (ChkForceUsb.IsChecked == true) sb.Append(" -ForceMedia");
        }
        else
        {
            if (!string.IsNullOrEmpty(repoForBundledCheck))
            {
                var isoDest = ResolveRecoveryIsoPathForScript(repoForBundledCheck, IsoOutputPathBox?.Text);
                AppendQuotedPsArg(sb, "-RecoveryIsoPath", isoDest);
            }

            if (ChkForceIso.IsChecked == true) sb.Append(" -ForceMedia");
        }
    }

    private void OnStartBuildClick(object sender, RoutedEventArgs e)
    {
        // SkipIso returns before the script touches copype; do not require WinPE on the machine for that path.
        if (ChkPublishOnly.IsChecked != true)
        {
            AdkWinPeProbe.DetectAdkWinPe(out var adkOk, out _);
            if (!adkOk)
            {
                var open = PeMessageBox.Show(this,
                    "BSAFE PE Builder could not find the Windows ADK with WinPE on this PC.\n\nOpen the setup guide?",
                    "Install ADK and WinPE", MessageBoxButton.YesNo, MessageBoxImage.Information, MessageBoxResult.Yes);
                if (open == MessageBoxResult.Yes) OpenUrl(SetupDocsUrl);
                return;
            }

            if (!AdkWinPeProbe.TryGetAdkToolPaths(out _, out _))
            {
                PeMessageBox.Show(this,
                    "BSAFE PE Builder could not resolve Oscdimg copype.cmd together with MakeWinPEMedia.cmd " +
                    "(same Oscdimg folder, or Oscdimg copype plus MakeWinPEMedia under Windows Preinstallation Environment). " +
                    "Repair the Windows ADK (Deployment Tools) and WinPE add-on, then click Check ADK again.",
                    "ADK tooling incomplete",
                    MessageBoxButton.OK,
                    MessageBoxImage.Warning);
                return;
            }

            if (!TryConfirmUntestedAdkIfNeeded())
                return;
        }

        var repo = ResolveRepoRoot();
        if (string.IsNullOrEmpty(repo))
        {
            PeMessageBox.Show(this,
                "Could not find tools\\Build-RecoveryIso.ps1 next to this app or via Advanced override.\n\n" +
                "Repair or reinstall BSAFE PE Builder (the installer should place tools, dist, and bsafe_ui next to BSAFE.PeBuilder.exe). " +
                "Developers can set Optional BSAFE folder override in Advanced if the script lives elsewhere.",
                "BSAFE PE Builder", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        if (ChkPublishOnly.IsChecked != true && RbIso.IsChecked == true)
        {
            var isoCheck = ResolveRecoveryIsoPathForScript(repo, IsoOutputPathBox?.Text);
            if (!TryValidateRecoveryIsoOutputPath(isoCheck, out var isoErr))
            {
                PeMessageBox.Show(this, isoErr, "BSAFE PE Builder", MessageBoxButton.OK, MessageBoxImage.Warning);
                return;
            }
        }

        var coreBuild = Path.Combine(repo, "tools", "Build-RecoveryIso.ps1");
        if (!File.Exists(coreBuild))
        {
            PeMessageBox.Show(this, "That folder does not contain tools\\Build-RecoveryIso.ps1.", "BSAFE PE Builder",
                MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        var script = ResolveBuildScriptPath(repo);
        if (!File.Exists(script))
        {
            PeMessageBox.Show(this, "Missing build launcher script under tools\\.", "BSAFE PE Builder",
                MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        if (!TryConfirmDiskSpaceIfNeeded(repo))
            return;

        if (ChkPublishOnly.IsChecked == true)
        {
            var publishConfirm = PeMessageBox.Show(this,
                "Publish only runs MSBuild and dotnet publish into dist\\recovery-publish (no WinPE ISO or USB). " +
                (PeBuildProcessLauncher.IsProcessElevated()
                    ? "This still runs the build script in the background.\n\nContinue?"
                    : "This still runs in an elevated session (one UAC consent).\n\nContinue?"),
                "Publish only",
                MessageBoxButton.YesNo,
                MessageBoxImage.Information,
                MessageBoxResult.Yes);
            if (publishConfirm != MessageBoxResult.Yes)
                return;
        }
        else if (RbUsb.IsChecked == true)
        {
            if (!TryGetSelectedUsbLetter(out var letter))
            {
                PeMessageBox.Show(this, "Select a USB drive from the list, or type its drive letter next to the list.", "BSAFE PE Builder",
                    MessageBoxButton.OK, MessageBoxImage.Warning);
                return;
            }

            if (!IsUsbVolumeRootPresent(letter))
            {
                PeMessageBox.Show(this,
                    "That drive letter is not available (no volume at " + letter +
                    ":). Plug in the USB device, click Refresh USB list, and pick the drive again.",
                    "BSAFE PE Builder",
                    MessageBoxButton.OK,
                    MessageBoxImage.Warning);
                return;
            }

            if (!TryConfirmUsbErase(letter))
                return;
        }
        else if (RbIso.IsChecked == true)
        {
            var isoPath = ResolveRecoveryIsoPathForScript(repo, IsoOutputPathBox?.Text);
            var r = PeMessageBox.Show(this,
                "This starts an elevated build (several minutes).\n\nISO file:\n" + isoPath + "\n\nContinue?",
                "Build recovery ISO", MessageBoxButton.YesNo, MessageBoxImage.Information, MessageBoxResult.Yes);
            if (r != MessageBoxResult.Yes) return;
        }

        try
        {
            StopPeBuildPollTimer();

            var ps = FindPowerShellExe();
            var session = Guid.NewGuid().ToString("N");
            _peBuildLogPath = Path.Combine(Path.GetTempPath(), $"BSAFE-PeBuilder-{session}.log");
            _peBuildResultPath = Path.Combine(Path.GetTempPath(), $"BSAFE-PeBuilder-{session}.exit");

            string? forwardedCopype = null;
            string? forwardedMk = null;
            if (ChkPublishOnly.IsChecked != true)
                AdkWinPeProbe.TryGetAdkToolPaths(out forwardedCopype, out forwardedMk);

            var outputMode = ChkPublishOnly.IsChecked == true
                ? "PublishOnly"
                : (RbUsb.IsChecked == true ? "Usb" : "Iso");
            string? usbLetterForMeta = null;
            if (RbUsb.IsChecked == true && TryGetSelectedUsbLetter(out var ulMeta))
                usbLetterForMeta = ulMeta.ToString();
            _lastBuildOutputMode = outputMode;
            _lastBuildUsbLetter = usbLetterForMeta;
            _lastBuildIsoPath = outputMode == "Iso"
                ? ResolveRecoveryIsoPathForScript(repo, IsoOutputPathBox?.Text)
                : null;

            var pendingDiag = PeBuildDiagnosticsSnapshot.CaptureForBuildStart(
                repo,
                ps,
                outputMode,
                usbLetterForMeta,
                forwardedCopype,
                forwardedMk,
                PeDiskSpace.TryGetAvailableFreeBytesForPath(repo));

            if (!_mediaBuildExclusive.TryAcquire())
            {
                PeMessageBox.Show(this,
                    "Another elevated BSAFE media build appears to be running (this session or a second PE Builder window). Wait for it to finish, then try again.",
                    "BSAFE PE Builder",
                    MessageBoxButton.OK,
                    MessageBoxImage.Warning);
                return;
            }

            _buildDiagnosticsForArchive = pendingDiag;
            _peBuildStartedUtc = DateTime.UtcNow;
            _buildStallStatusHintShown = false;
            _buildStallUacDialogShown = false;

            var args = new StringBuilder();
            args.Append("-WindowStyle Hidden -NoProfile -NonInteractive -ExecutionPolicy Bypass -File \"");
            args.Append(script.Replace("\"", "\\\"")).Append('"');
            args.Append(" -PeBuilderUiMode -PeBuilderLogPath \"");
            args.Append(_peBuildLogPath.Replace("\"", "\\\"")).Append("\" -PeBuilderResultPath \"");
            args.Append(_peBuildResultPath.Replace("\"", "\\\"")).Append('"');
            AppendScriptParams(args, out _, out _, repo);

            PeBuildProcessLauncher.Start(ps, args.ToString(), repo);

            StartButton.IsEnabled = false;
            BuildProgressBar.Visibility = Visibility.Visible;
            _usbAutoRefreshTimer?.Stop();
            ShowLiveBuildOutputShell();
            SetStatus(
                PeBuildProcessLauncher.IsProcessElevated()
                    ? "Build is starting in the background. The thin bar is activity only (not percent complete). WinPE can take many minutes."
                    : "Approve User Account Control first. The live log fills in once the elevated script starts. " +
                      "The thin bar is activity only (not percent complete). WinPE can take many minutes.");

            _peBuildPollDeadline = DateTime.UtcNow.AddHours(6);
            var poll = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(500) };
            poll.Tick += OnPeBuildPollTick;
            _peBuildPollTimer = poll;
            poll.Start();
        }
        catch (Exception ex)
        {
            _buildDiagnosticsForArchive = null;
            _mediaBuildExclusive.Release();
            PeMessageBox.Show(this, "Could not start build: " + ex.Message, "BSAFE PE Builder", MessageBoxButton.OK,
                MessageBoxImage.Error);
        }
    }

    private void NotifyBuildStallHintsIfNeeded()
    {
        var elapsed = DateTime.UtcNow - _peBuildStartedUtc;
        if (!_buildStallStatusHintShown && elapsed >= BuildStallStatusHintDelay)
        {
            _buildStallStatusHintShown = true;
            if (_buildLiveLogPhasePromoted)
            {
                SetStatus(
                    "Build is still running. DISM, WinPE optional packages, or USB or ISO creation can take a long time. The live log above shows what it is doing.");
            }
            else
            {
                SetStatus(
                    "Still waiting for the elevated process. If you do not see User Account Control, check the taskbar for a shield or flashing icon. " +
                    "The live log stays empty until you approve UAC.");
            }
        }

        if (!_buildStallUacDialogShown && elapsed >= BuildStallUacDialogDelay)
        {
            _buildStallUacDialogShown = true;
            if (_buildLiveLogPhasePromoted)
            {
                // Do not pop a modal dialog in the middle of DISM or MakeWinPEMedia; the live log and footer are enough.
                SetStatus(
                    "Still no finished signal from the script. That can be normal for a long WinPE step. Watch the live log above; use Copy diagnostics under Advanced if you need to contact support.");
            }
            else
            {
                PeMessageBox.Show(this,
                    "No completion file from the build yet.\n\n" +
                    "If you never approved the User Account Control prompt, the build is not running. Check Task Manager for powershell.exe, or click Start build again after accepting UAC.\n\n" +
                    PeBuilderSupportPaths.SupportDataDirectoryHint(),
                    "Waiting for elevated build",
                    MessageBoxButton.OK,
                    MessageBoxImage.Information);
            }
        }
    }

    private void OnPeBuildPollTick(object? sender, EventArgs e)
    {
        RefreshLiveBuildLogDisplay();

        if (DateTime.UtcNow > _peBuildPollDeadline)
        {
            StopPeBuildPollTimer();
            BuildProgressBar.Visibility = Visibility.Collapsed;
            StartButton.IsEnabled = true;
            UpdateUsbAutoRefreshTimerRunning();
            var logHint = string.IsNullOrEmpty(_peBuildLogPath) ? "" : _peBuildLogPath;
            var diag = _buildDiagnosticsForArchive;
            PeBuilderSupportPaths.TryArchiveBuildLog(_peBuildLogPath, -1, "timeout", diag);
            _buildDiagnosticsForArchive = null;
            _mediaBuildExclusive.Release();
            TryDeleteQuiet(_peBuildResultPath);
            TryDeleteQuiet(_peBuildLogPath);
            _peBuildResultPath = null;
            _peBuildLogPath = null;
            FinishLiveBuildOutputUi("Timed out waiting for the build to finish.", keepSpinner: false);
            SetStatus("Build wait timed out. If the build is still running, check Task Manager for PowerShell.");
            PeMessageBox.Show(this,
                "No result file appeared within six hours. If PowerShell is still running, wait for it to finish; otherwise check ADK installation and try again.\n\n" +
                (string.IsNullOrEmpty(logHint) ? "" : "Temporary log (if created): " + logHint + "\n\n") +
                PeBuilderSupportPaths.SupportDataDirectoryHint(),
                "BSAFE PE Builder",
                MessageBoxButton.OK,
                MessageBoxImage.Warning);
            return;
        }

        if (string.IsNullOrEmpty(_peBuildResultPath))
            return;

        if (!File.Exists(_peBuildResultPath))
        {
            NotifyBuildStallHintsIfNeeded();
            return;
        }

        StopPeBuildPollTimer();
        BuildProgressBar.Visibility = Visibility.Collapsed;
        StartButton.IsEnabled = true;
        UpdateUsbAutoRefreshTimerRunning();
        RefreshLiveBuildLogDisplay();

        var code = 1;
        try
        {
            var text = File.ReadAllText(_peBuildResultPath).Trim();
            int.TryParse(text, out code);
        }
        catch
        {
            /* keep 1 */
        }

        var logPath = _peBuildLogPath;

        var diagSnapshot = _buildDiagnosticsForArchive;
        var archivedPath = PeBuilderSupportPaths.TryArchiveBuildLog(logPath, code, code == 0 ? "success" : "failed",
            diagSnapshot);
        _buildDiagnosticsForArchive = null;
        _mediaBuildExclusive.Release();

        TryDeleteQuiet(_peBuildResultPath);
        TryDeleteQuiet(logPath);
        _peBuildResultPath = null;
        _peBuildLogPath = null;

        var supportNote = string.IsNullOrEmpty(archivedPath)
            ? PeBuilderSupportPaths.SupportDataDirectoryHint()
            : "Full build transcript (last run): " + archivedPath;

        if (code == 0)
        {
            FinishLiveBuildOutputUi(
                "Build finished successfully. Full transcript was saved under AppData (see dialog).",
                keepSpinner: false);
            SetStatus("Build finished successfully.");
            // Audit W6.7: previously this dialog was a generic blurb that
            // claimed BOTH USB and ISO were written every time, which lied
            // when the user only built one of them. Tailor the body to the
            // mode the user actually picked.
            string body = (_lastBuildOutputMode ?? "") switch
            {
                "Usb" => string.IsNullOrEmpty(_lastBuildUsbLetter)
                    ? "USB recovery media was written to the drive you selected."
                    : $"USB recovery media was written to drive {_lastBuildUsbLetter}:.",
                "Iso" => string.IsNullOrEmpty(_lastBuildIsoPath)
                    ? "Recovery ISO was written to the path you set in Choose output."
                    : $"Recovery ISO was written to:\n{_lastBuildIsoPath}",
                "PublishOnly" => "BSAFE artifacts were published into the WinPE staging tree. No USB was written and no ISO was generated.",
                _ => "Recovery media build completed successfully."
            };
            PeMessageBox.ShowSuccess(this,
                "Recovery media build completed successfully.",
                body + "\n\n" + supportNote);
        }
        else
        {
            FinishLiveBuildOutputUi(
                $"Build stopped with exit code {code}. Details are in the live log above.\n\n{supportNote}",
                keepSpinner: false);
            SetStatus($"Build failed (exit code {code}). Review the live log above; use Copy last build log path if you need the file.");
            // Audit W6.7: failure path used to update only the inline status
            // line; if the user had clicked away from the live log they could
            // miss it entirely. Mirror the success dialog so failures are at
            // least as visible as successes.
            string failBody = $"The recovery media build did not complete (exit code {code}).\n\n"
                              + "Open the live log shown above for the failing step. "
                              + "If you need to send it to support, use \"Copy last build log path\" to grab the file path.\n\n"
                              + supportNote;
            PeMessageBox.Show(this, failBody, "BSAFE PE Builder", MessageBoxButton.OK, MessageBoxImage.Error);
        }
    }

    private static void TryDeleteQuiet(string? path)
    {
        if (string.IsNullOrEmpty(path)) return;
        try
        {
            File.Delete(path);
        }
        catch
        {
            /* ignore */
        }
    }

    private static string FindPowerShellExe()
    {
        var pw7 = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles), "PowerShell", "7",
            "pwsh.exe");
        if (File.Exists(pw7)) return pw7;
        var ps5 = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.System), "WindowsPowerShell", "v1.0",
            "powershell.exe");
        if (File.Exists(ps5)) return ps5;
        return "powershell.exe";
    }

    private bool TryConfirmUntestedAdkIfNeeded()
    {
        if (_allowUntestedAdkThisSession)
            return true;
        if (!AdkWinPeProbe.TryGetAdkToolPaths(out var copype, out var mk))
            return true;
        var ver = AdkVersionPin.TryReadOscdimgProductVersion(copype, mk);
        if (string.IsNullOrWhiteSpace(ver) || AdkVersionPin.IsAllowed(ver))
            return true;

        var r = PeMessageBox.Show(this,
            "This PC's Windows ADK Oscdimg reports version " + ver +
            ", which is not on the BSAFE-tested list (" + AdkVersionPin.AllowlistSummary + ").\n\n" +
            "Continuing will pass -RequiredAdkVersion any so the build can proceed. " +
            "The resulting WinPE may boot on this PC and fail on other hardware.\n\n" +
            "Continue with this untested ADK?",
            "Untested Windows ADK",
            MessageBoxButton.YesNo,
            MessageBoxImage.Warning,
            MessageBoxResult.No);
        if (r != MessageBoxResult.Yes)
            return false;
        _allowUntestedAdkThisSession = true;
        return true;
    }

    private UsbDriveRow? FindUsbRow(char letter)
    {
        var u = char.ToUpperInvariant(letter);
        foreach (var row in _lastUsbRows)
        {
            if (row.Letter == u)
                return row;
        }

        return null;
    }

    private static DriveType? TryGetDriveType(char letter)
    {
        try
        {
            var di = new DriveInfo(char.ToUpperInvariant(letter) + ":\\");
            if (di.IsReady)
                return di.DriveType;
        }
        catch
        {
            /* ignore */
        }

        return null;
    }

    private bool TryConfirmUsbErase(char letter)
    {
        letter = char.ToUpperInvariant(letter);
        var row = FindUsbRow(letter);
        DriveType? typedType = null;
        string typedLabel = "";
        long typedSize = -1;
        long typedFree = -1;
        if (row is null)
        {
            typedType = TryGetDriveType(letter);
            try
            {
                var di = new DriveInfo(letter + ":\\");
                if (di.IsReady)
                {
                    typedLabel = string.IsNullOrWhiteSpace(di.VolumeLabel) ? "" : di.VolumeLabel.Trim();
                    typedFree = di.AvailableFreeSpace;
                    try { typedSize = di.TotalSize; }
                    catch { typedSize = -1; }
                }
            }
            catch
            {
                /* ignore */
            }
        }

        var block = UsbTargetSafety.TryGetBlockReason(letter, row, UsbTargetSafety.GetWindowsSystemDriveLetter(), typedType);
        if (block != null)
        {
            PeMessageBox.Show(this, block, "Cannot erase that drive", MessageBoxButton.OK, MessageBoxImage.Warning);
            return false;
        }

        var vol = row?.VolumeName ?? typedLabel;
        var size = row?.SizeBytes ?? typedSize;
        var free = row?.FreeBytes ?? typedFree;
        var bus = row?.BusType ?? "";
        var inList = row != null;
        var skipMs = ChkForceUsb.IsChecked == true;
        var r = PeMessageBox.ShowHeadline(this,
            UsbTargetSafety.BuildEraseConfirmHeadline(letter),
            UsbTargetSafety.BuildEraseConfirmBody(letter, vol, size, free, bus, inList, skipMs),
            "Erase USB drive?",
            MessageBoxButton.YesNo,
            MessageBoxImage.Warning,
            MessageBoxResult.No);
        return r == MessageBoxResult.Yes;
    }

    /// <summary>Manual letter wins; else combo item with a drive-letter Tag.</summary>
    private bool TryGetSelectedUsbLetter(out char letter)
    {
        letter = default;
        var manual = (ManualUsbLetter.Text ?? "").Trim();
        if (manual.Length == 1 && char.IsLetter(manual[0]))
        {
            letter = char.ToUpperInvariant(manual[0]);
            return true;
        }

        if (UsbCombo.SelectedItem is ComboBoxItem sel && sel.Tag is string tag && tag.Length == 1 &&
            char.IsLetter(tag[0]))
        {
            letter = char.ToUpperInvariant(tag[0]);
            return true;
        }

        return false;
    }

    private void StopPeBuildPollTimer()
    {
        if (_peBuildPollTimer is null) return;
        _peBuildPollTimer.Stop();
        _peBuildPollTimer.Tick -= OnPeBuildPollTick;
        _peBuildPollTimer = null;
    }

    private void ShowLiveBuildOutputShell()
    {
        if (BuildOutputHost == null || BuildLogTextBox == null || BuildLivePhaseText == null || BuildSpinnerText == null)
            return;

        _buildSpinFrame = 0;
        _buildLiveLogPhasePromoted = false;
        BuildLogTextBox.Clear();
        BuildLivePhaseText.Text = PeBuildProcessLauncher.IsProcessElevated()
            ? "Starting the build script. Latest output will appear below as soon as the transcript begins."
            : "Approve User Account Control when Windows asks. The transcript appears here as soon as the elevated script starts.";
        BuildSpinnerText.Visibility = Visibility.Visible;
        BuildSpinnerText.Text = "|";
        BuildOutputHost.Visibility = Visibility.Visible;
    }

    private void FinishLiveBuildOutputUi(string phaseLine, bool keepSpinner)
    {
        if (BuildLivePhaseText != null)
            BuildLivePhaseText.Text = phaseLine;
        if (BuildSpinnerText != null)
            BuildSpinnerText.Visibility = keepSpinner ? Visibility.Visible : Visibility.Collapsed;
    }

    private void CollapseLiveBuildOutputUi()
    {
        if (BuildOutputHost != null)
            BuildOutputHost.Visibility = Visibility.Collapsed;
        if (BuildSpinnerText != null)
            BuildSpinnerText.Visibility = Visibility.Collapsed;
    }

    private void RefreshLiveBuildLogDisplay()
    {
        if (BuildLogTextBox == null || BuildLivePhaseText == null || BuildSpinnerText == null)
            return;
        if (string.IsNullOrEmpty(_peBuildLogPath))
            return;
        if (BuildOutputHost is not { Visibility: Visibility.Visible })
            return;

        if (BuildSpinnerText.Visibility == Visibility.Visible)
        {
            _buildSpinFrame = (_buildSpinFrame + 1) % 4;
            BuildSpinnerText.Text = _buildSpinFrame switch
            {
                0 => "|",
                1 => "/",
                2 => "\u2014",
                _ => "\\"
            };
        }

        if (!File.Exists(_peBuildLogPath))
            return;

        if (!_buildLiveLogPhasePromoted && new FileInfo(_peBuildLogPath).Length > 0)
        {
            _buildLiveLogPhasePromoted = true;
            BuildLivePhaseText.Text =
                "Script is running. Latest output below (WinPE / DISM can take a long time). Scroll inside the box for earlier lines.";
            SetStatus(
                "WinPE build in progress. Follow the live log above. DISM, optional packages, and MakeWinPEMedia often take many minutes; this is not stuck waiting for UAC.");
        }

        try
        {
            const int maxBytes = 96 * 1024;
            string text;
            var len = new FileInfo(_peBuildLogPath).Length;
            if (len <= maxBytes)
            {
                using var fs = new FileStream(_peBuildLogPath, FileMode.Open, FileAccess.Read, FileShare.ReadWrite);
                using var sr = new StreamReader(fs, Encoding.UTF8, detectEncodingFromByteOrderMarks: true);
                text = sr.ReadToEnd();
            }
            else
            {
                using var fs = new FileStream(_peBuildLogPath, FileMode.Open, FileAccess.Read, FileShare.ReadWrite);
                fs.Seek(-maxBytes, SeekOrigin.End);
                using var sr = new StreamReader(fs, Encoding.UTF8, detectEncodingFromByteOrderMarks: true);
                _ = sr.ReadLine();
                text = "… (earlier log omitted; showing last ~96 KB)\r\n\r\n" + sr.ReadToEnd();
            }

            text = StripTranscriptBannerForDisplay(text);
            if (text == BuildLogTextBox.Text)
                return;

            BuildLogTextBox.Text = text;
            BuildLogTextBox.CaretIndex = BuildLogTextBox.Text.Length;
            BuildLogTextBox.ScrollToEnd();
        }
        catch
        {
            /* transcript may be briefly locked */
        }
    }

    /// <summary>Start-Transcript adds a header/footer; trim for a cleaner live view.</summary>
    private static string StripTranscriptBannerForDisplay(string raw)
    {
        if (string.IsNullOrEmpty(raw)) return raw;
        var t = raw;
        t = Regex.Replace(t,
            @"^\*{10,}\s*\r?\nWindows PowerShell transcript start\s*\r?\n.*?\r?\n\*{10,}\s*\r?\n",
            "", RegexOptions.IgnoreCase | RegexOptions.Singleline);
        t = Regex.Replace(t,
            @"\r?\n\*{10,}\s*\r?\nWindows PowerShell transcript end\s*\r?\n.*$",
            "", RegexOptions.IgnoreCase | RegexOptions.Singleline);
        return t.Trim();
    }
}
