using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.Json;
using System.Threading;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Data;
using System.Windows.Media;
using System.Windows.Threading;
using Button = System.Windows.Controls.Button;
using TextBox = System.Windows.Controls.TextBox;
using ComboBox = System.Windows.Controls.ComboBox;
using CheckBox = System.Windows.Controls.CheckBox;
using ProgressBar = System.Windows.Controls.ProgressBar;
using ListBox = System.Windows.Controls.ListBox;
using Orientation = System.Windows.Controls.Orientation;
using SelectionMode = System.Windows.Controls.SelectionMode;
using Run = System.Windows.Documents.Run;

namespace bsafe_ui;

public partial class MainWindow
{
    private readonly TextBox _planRepoBox = new(); // set from selected location in Add Plan
    private readonly ComboBox _addPlanDestinationCombo = new() { MinWidth = 220 };

    private readonly TextBox _planNameBox = new() { Text = "" };
    private readonly ComboBox _planTypeBox = new();
    private readonly TextBox _planDaysBox = new() { Text = "7" };
    private readonly CheckBox _planEncryptCheck = new()
    {
        Content = new TextBlock { Text = "Encrypt backup (AES-256-GCM at rest)", Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)) },
        ToolTip = "When cleared, new repositories are stored without encryption at rest. The plan stores that choice and each run honors it.",
    };
    private readonly CheckBox _planIncludeTransientCheck = new()
    {
        Content = new TextBlock
        {
            Text = "Include transient OS files (pagefile, hiberfil, temp, recycle bin)",
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)),
            TextWrapping = TextWrapping.Wrap
        }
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
    // Shown ONLY when the encrypt checkbox is checked. Tells the operator that
    // at-rest encryption has a measurable cost across backup / restore / gc /
    // repack and that placing the repo at a physically- or access-controlled
    // destination is usually a better trade-off when both options are
    // available. The encrypt option is still here for the cases that
    // genuinely need it (offsite NAS, compliance, shared bucket, etc.).
    private readonly TextBlock _planEncryptPerfWarning = new()
    {
        Text = "Heads up: encryption-at-rest adds CPU and I/O cost to every backup, restore, garbage-collect and repack run, and the password becomes a recovery dependency you must protect separately. Where practical, prefer storing the repo at a secure / access-controlled destination (locked NAS, restricted SMB share, BitLocker volume, etc.) rather than relying on encrypted chunk files. Keep this enabled when the destination cannot be trusted on its own.",
        FontSize = 11,
        Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 251, 191, 36)),
        TextWrapping = TextWrapping.Wrap,
        Margin = new Thickness(0, 4, 0, 0),
        Visibility = Visibility.Collapsed
    };
    private readonly ComboBox _planVolumeCombo = new() { MinWidth = 120 };
    private readonly ListBox _planVolumeList = new() { MinHeight = 50, MaxHeight = 80, SelectionMode = SelectionMode.Single };
    private readonly List<string> _selectedVolumes = new();
    private string? _lastPlanVolumeComboTag;
    private readonly CheckBox _scheduleDayMon = new() { Content = new TextBlock { Text = "Mon", Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)) } };
    private readonly CheckBox _scheduleDayTue = new() { Content = new TextBlock { Text = "Tue", Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)) } };
    private readonly CheckBox _scheduleDayWed = new() { Content = new TextBlock { Text = "Wed", Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)) } };
    private readonly CheckBox _scheduleDayThu = new() { Content = new TextBlock { Text = "Thu", Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)) } };
    private readonly CheckBox _scheduleDayFri = new() { Content = new TextBlock { Text = "Fri", Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)) } };
    private readonly CheckBox _scheduleDaySat = new() { Content = new TextBlock { Text = "Sat", Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)) } };
    private readonly CheckBox _scheduleDaySun = new() { Content = new TextBlock { Text = "Sun", Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)) } };
    private readonly CheckBox _scheduleDayEvery = new() { Content = new TextBlock { Text = "Every day", Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)) } };
    private bool _suppressEveryDaySync = false;
    private readonly ComboBox _scheduleIntervalBox = new();
    private readonly ComboBox _scheduleStartHourBox = new() { MinWidth = 50 };
    private readonly TextBox _scheduleStartMinBox = new() { Text = "00", MaxWidth = 36 };
    private readonly ComboBox _scheduleEndHourBox = new() { MinWidth = 50 };
    private readonly TextBox _scheduleEndMinBox = new() { Text = "00", MaxWidth = 36 };
    private readonly StackPanel _planListHost = new();
    private readonly List<Dictionary<string, string>> _planListData = new();
    private int _editingPlanIndex = -1;
    private string? _editingPlanOriginalName;
    private int _selectedPlanIndex = -1;
    private StackPanel? _backupLandingView;
    private Border? _backupPaneLoadingBar;
    private TextBlock? _backupPaneLoadingText;
    private TextBlock? _backupBreadcrumb;
    private UIElement? _planListView;
    private StackPanel? _planFormPage0;
    private StackPanel? _planFormPage1;
    private TextBlock? _planFormHeaderTitle;
    private TextBlock? _planFormHeaderDesc;
    private bool _planRunInProgress;
    private string _lastActivityState = "";
    /// <summary>Last licenseStateEpoch from the service; null until first activity_status in this session.</summary>
    private ulong? _lastSeenLicenseEpoch;

    /// <summary>Seconds to hold progress at 1% after entering data phase so the bar does not jump during engine startup.</summary>
    private const int ProgressSettlingSeconds = 25;
    private DateTime? _progressDataPhaseStartUtc;
    private UIElement? _planFormView;

    private readonly Dictionary<string, Dictionary<string, string>> _repoStatusByPath = new(StringComparer.OrdinalIgnoreCase);
    // Per-repo snapshot timestamps (best-effort) used to derive the
    // "Earliest" / "Latest" backup columns on the saved-plans list.
    private readonly Dictionary<string, List<PlanSnapshotInfo>> _repoSnapshotsByPath = new(StringComparer.OrdinalIgnoreCase);
    private readonly SemaphoreSlim _planListLoadGate = new(1, 1);
    private Button? _backupWizardBackBtn;
    private Button? _backupWizardNextBtn;

    private UIElement BuildBackupSection()
    {
        var grid = new Grid();
        grid.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        grid.RowDefinitions.Add(new RowDefinition { Height = new GridLength(1, GridUnitType.Star), MinHeight = 0 });
        grid.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });

        _backupBreadcrumb = new TextBlock
        {
            FontSize = 13,
            Margin = new Thickness(4, 0, 0, 0),
            VerticalAlignment = VerticalAlignment.Center
        };
        var breadcrumbBar = new Border
        {
            Padding = new Thickness(12, 10, 12, 10),
            Margin = new Thickness(0, 0, 0, 8),
            Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 22, 25, 48)),
            CornerRadius = new CornerRadius(8),
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(30, 70, 82, 150)),
            BorderThickness = new Thickness(1),
            Child = _backupBreadcrumb
        };
        Grid.SetRow(breadcrumbBar, 0);
        grid.Children.Add(breadcrumbBar);

        _backupLandingView = BuildBackupLandingView();

        var planListHeader = BuildBackupViewHeader(
            "Backup Plans",
            "Start or stop backups here. If you do not run one now, the agent runs at the next scheduled time.");
        var planListListBorder = new Border
        {
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(50, 70, 82, 150)),
            BorderThickness = new Thickness(1),
            CornerRadius = new CornerRadius(8),
            MinHeight = 140,
            Child = new ScrollViewer
            {
                VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
                Content = _planListHost
            }
        };
        var planListRoot = new Grid { MinHeight = 0 };
        planListRoot.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        planListRoot.RowDefinitions.Add(new RowDefinition { Height = new GridLength(1, GridUnitType.Star), MinHeight = 140 });
        Grid.SetRow(planListHeader, 0);
        Grid.SetRow(planListListBorder, 1);
        planListRoot.Children.Add(planListHeader);
        planListRoot.Children.Add(planListListBorder);
        _planListView = CreateBackupContentSurface(planListRoot);

        _planFormPage0 = new StackPanel
        {
            Children =
            {
                WithTopMargin(Labeled("Location", StyledInput(_addPlanDestinationCombo)), 6),
                WithTopMargin(Labeled("Plan Name", StyledInput(_planNameBox)), 6),
                WithTopMargin(Labeled("Plan Type", StyledInput(_planTypeBox)), 6),
                WithTopMargin(Labeled("Keep Days", StyledInput(_planDaysBox)), 6),
                WithTopMargin(Row(_planEncryptCheck), 6),
                WithTopMargin(_planEncryptPerfWarning, 4),
                WithTopMargin(Labeled("Encryption password (stored in Windows Credential Manager for scheduled runs)", PasswordWithReveal(_planEncryptPassword)), 4),
                WithTopMargin(_planEncryptValidationMessage, 2),
                WithTopMargin(BuildVolumeSelectionPanel(), 6),
                WithTopMargin(Row(_planIncludeTransientCheck), 6)
            }
        };
        _planFormPage1 = new StackPanel
        {
            Visibility = Visibility.Collapsed,
            Children =
            {
                WithTopMargin(BuildScheduleForm(), 4),
                WithTopMargin(Row(
                    BtnSub("Run Plan", async (_, _) =>
                    {
                        if (!RequireLicense("Backup")) return;
                        var runFields = new Dictionary<string, string> { ["repo"] = GetSelectedDestinationPath(_addPlanDestinationCombo) ?? _planRepoBox.Text.Trim(), ["name"] = string.IsNullOrWhiteSpace(_planNameBox.Text) ? "default" : _planNameBox.Text.Trim() };
                        if (!string.IsNullOrEmpty(_planEncryptPassword.Password)) runFields["password"] = _planEncryptPassword.Password;
                        await ExecuteIpcAsync("plan_run", runFields);
                    })
                ), 8)
            }
        };
        _planFormHeaderTitle = new TextBlock
        {
            FontSize = 16,
            FontWeight = FontWeights.SemiBold,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 240, 244, 248)),
            Margin = new Thickness(0, 0, 0, 4)
        };
        _planFormHeaderDesc = new TextBlock
        {
            FontSize = 12,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(170, 140, 150, 180)),
            TextWrapping = TextWrapping.Wrap
        };
        var planFormHeader = new StackPanel { Margin = new Thickness(0, 0, 0, 12) };
        planFormHeader.Children.Add(_planFormHeaderTitle);
        planFormHeader.Children.Add(_planFormHeaderDesc);
        var planPagesGrid = new Grid { MinHeight = 0 };
        Grid.SetRow(_planFormPage0, 0);
        Grid.SetRow(_planFormPage1, 0);
        planPagesGrid.Children.Add(_planFormPage0);
        planPagesGrid.Children.Add(_planFormPage1);
        var planFormRoot = new Grid { MinHeight = 0 };
        planFormRoot.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        planFormRoot.RowDefinitions.Add(new RowDefinition { Height = new GridLength(1, GridUnitType.Star), MinHeight = 0 });
        Grid.SetRow(planFormHeader, 0);
        var planPagesScroll = new ScrollViewer
        {
            VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
            HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled,
            Content = planPagesGrid
        };
        Grid.SetRow(planPagesScroll, 1);
        planFormRoot.Children.Add(planFormHeader);
        planFormRoot.Children.Add(planPagesScroll);
        _planFormView = CreateBackupContentSurface(planFormRoot);
        _planFormView.Visibility = Visibility.Collapsed;
        _addPlanDestinationCombo.SelectionChanged += (_, _) =>
        {
            SyncPlanRepoFromDestinationCombo();
            UpdateBackupWizardFooter();
        };
        _planEncryptPassword.PasswordChanged += (_, _) => UpdateEncryptPasswordValidationMessage();
        _planEncryptCheck.Checked += (_, _) => UpdateEncryptPasswordValidationMessage();
        _planEncryptCheck.Unchecked += (_, _) => UpdateEncryptPasswordValidationMessage();
        // Do NOT eager-init the validation message here: BuildBackupSection runs FIRST during
        // MainWindow ctor (before _backupFlow exists), and UpdateEncryptPasswordValidationMessage
        // calls into UpdateBackupWizardFooter -> _backupFlow.RefreshChrome which would NRE.
        // ClearPlanForm() already initializes the message when the user opens the plan form.
        _planNameBox.TextChanged += (_, _) => UpdateBackupWizardFooter();
        _planDaysBox.TextChanged += (_, _) => UpdateBackupWizardFooter();
        _planTypeBox.SelectionChanged += (_, _) =>
        {
            OnPlanTypeSelectionChanged();
            UpdateBackupWizardFooter();
        };
        _planVolumeCombo.SelectionChanged += (_, _) => _lastPlanVolumeComboTag = ResolveVolumeComboTag();
        _planIncludeTransientCheck.Checked += (_, _) => UpdateBackupWizardFooter();
        _planIncludeTransientCheck.Unchecked += (_, _) => UpdateBackupWizardFooter();
        _scheduleIntervalBox.SelectionChanged += (_, _) => UpdateBackupWizardFooter();
        _scheduleStartHourBox.SelectionChanged += (_, _) => UpdateBackupWizardFooter();
        _scheduleEndHourBox.SelectionChanged += (_, _) => UpdateBackupWizardFooter();
        _scheduleStartMinBox.TextChanged += (_, _) => UpdateBackupWizardFooter();
        _scheduleEndMinBox.TextChanged += (_, _) => UpdateBackupWizardFooter();
        PopulateVolumeCombo();

        var destHeader = BuildBackupViewHeader(
            "Manage Locations",
            "Add or edit local and UNC locations. For UNC paths, store credentials and test read/write access before saving plans.");
        var destListBorder = new Border
        {
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(50, 70, 82, 150)),
            BorderThickness = new Thickness(1),
            CornerRadius = new CornerRadius(8),
            MinHeight = 60,
            MaxHeight = 120,
            Child = new ScrollViewer { VerticalScrollBarVisibility = ScrollBarVisibility.Auto, Content = _destinationsListHost }
        };
        var destFormStack = new StackPanel
        {
            Children =
            {
                WithTopMargin(new TextBlock
                {
                    Text = "Add or Edit Location",
                    FontSize = 13,
                    FontWeight = FontWeights.SemiBold,
                    Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(220, 200, 210, 230))
                }, 12),
                WithTopMargin(Labeled("Name", StyledInput(_destNameBox)), 4),
                WithTopMargin(Labeled("Path", RepoPathWithBrowse(_destPathBox)), 4),
                WithTopMargin(Labeled("Username (for UNC, e.g. DOMAIN\\user)", StyledInput(_destUserBox)), 4),
                WithTopMargin(Labeled("Password", PasswordWithReveal(_destPasswordBox)), 4),
                WithTopMargin(Row(
                    BtnSub("Test read/write", async (_, _) => await TestDestinationAsync()),
                    BtnSub("Delete selected", async (_, _) => await DeleteDestinationAsync()),
                    BtnSub("Add new", (_, _) => { _editingDestIndex = -1; _editingDestName = null; _destNameBox.Text = ""; _destPathBox.Text = ""; _destUserBox.Text = ""; _destPasswordBox.Password = ""; UpdateBackupWizardFooter(); })
                ), 8)
            }
        };
        var destRoot = new StackPanel();
        destRoot.Children.Add(destHeader);
        destRoot.Children.Add(destListBorder);
        destRoot.Children.Add(destFormStack);
        var destScroll = new ScrollViewer
        {
            VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
            HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled,
            Content = destRoot
        };
        _destinationsView = CreateBackupContentSurface(destScroll);
        _destinationsView.Visibility = Visibility.Collapsed;
        _destNameBox.TextChanged += (_, _) => UpdateBackupWizardFooter();
        _destPathBox.TextChanged += (_, _) => UpdateBackupWizardFooter();

        var backupContentGrid = new Grid { MinHeight = 0 };
        backupContentGrid.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        backupContentGrid.RowDefinitions.Add(new RowDefinition { Height = new GridLength(1, GridUnitType.Star), MinHeight = 0 });
        _backupPaneLoadingText = new TextBlock
        {
            FontSize = 12,
            VerticalAlignment = VerticalAlignment.Center,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 148, 158, 188)),
            TextWrapping = TextWrapping.Wrap
        };
        _backupPaneLoadingBar = new Border
        {
            Visibility = Visibility.Collapsed,
            Margin = new Thickness(0, 0, 0, 8),
            Padding = new Thickness(10, 8, 10, 8),
            CornerRadius = new CornerRadius(6),
            Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(40, 70, 90, 160)),
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(50, 70, 82, 150)),
            BorderThickness = new Thickness(1),
            Child = new StackPanel
            {
                Orientation = Orientation.Horizontal,
                Children =
                {
                    new ProgressBar
                    {
                        Width = 16,
                        Height = 16,
                        IsIndeterminate = true,
                        Margin = new Thickness(0, 0, 10, 0)
                    },
                    _backupPaneLoadingText
                }
            }
        };
        Grid.SetRow(_backupPaneLoadingBar, 0);
        backupContentGrid.Children.Add(_backupPaneLoadingBar);
        void AddBackupLayer(UIElement layer)
        {
            Grid.SetRow(layer, 1);
            if (layer is FrameworkElement fe)
                fe.VerticalAlignment = VerticalAlignment.Stretch;
            backupContentGrid.Children.Add(layer);
        }

        if (_backupLandingView != null) AddBackupLayer(_backupLandingView);
        AddBackupLayer(_planListView!);
        AddBackupLayer(_planFormView!);
        AddBackupLayer(_destinationsView!);
        Grid.SetRow(backupContentGrid, 1);
        grid.Children.Add(backupContentGrid);

        _backupWizardBackBtn = BtnSub("\u2039 Back", (_, _) => BackupWizardBack());
        _backupWizardNextBtn = CreateBlueAccentButton("Next \u203A");
        _backupWizardNextBtn.Click += async (_, _) => await BackupWizardNextAsync();
        _backupWizardBackBtn.Margin = new Thickness(0, 0, 8, 0);
        var backupFooterButtons = new StackPanel
        {
            Orientation = Orientation.Horizontal,
            HorizontalAlignment = System.Windows.HorizontalAlignment.Right
        };
        backupFooterButtons.Children.Add(_backupWizardBackBtn);
        backupFooterButtons.Children.Add(_backupWizardNextBtn);
        var backupFooterBar = new Border
        {
            Padding = new Thickness(12, 10, 12, 10),
            Margin = new Thickness(0, 8, 0, 0),
            Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 22, 25, 48)),
            CornerRadius = new CornerRadius(8),
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(30, 70, 82, 150)),
            BorderThickness = new Thickness(1),
            Child = backupFooterButtons
        };
        Grid.SetRow(backupFooterBar, 2);
        grid.Children.Add(backupFooterBar);

        _backupFlow = new BackupWizardCoordinator(this, new BackupWizardOperations(this));
        ShowBackupHomeView();
        RefreshPlanFormHeaderTexts();
        return grid;
    }

    private StackPanel BuildBackupLandingView()
    {
        var sp = new StackPanel();
        sp.Children.Add(new TextBlock
        {
            Text = "Back up this machine",
            FontSize = 16,
            FontWeight = FontWeights.SemiBold,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 240, 244, 248)),
            Margin = new Thickness(2, 0, 0, 4)
        });
        sp.Children.Add(new TextBlock
        {
            Text = "Use Next to walk through where to store backups, what to include (and optional encryption), when to run, then finish on the plan list where you can start or stop a run.",
            FontSize = 12,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(170, 140, 150, 180)),
            Margin = new Thickness(2, 0, 0, 12),
            TextWrapping = TextWrapping.Wrap
        });

        // Quick-glance info card so the landing step is not just an
        // intro paragraph + one button (which previously left a tall
        // empty area under the breadcrumb). Surfaces machine name,
        // number of fixed volumes, and any existing plan count so the
        // operator can decide between "new plan" (Next) and "go to
        // existing plans" (Skip) without leaving this step.
        sp.Children.Add(BuildBackupLandingInfoCard());

        var actionRow = new StackPanel
        {
            Orientation = Orientation.Horizontal,
            Margin = new Thickness(2, 4, 0, 0)
        };
        actionRow.Children.Add(BtnSub("Skip to saved plans", async (_, _) =>
        {
            if (_backupConfigLoading)
                return;
            ShowPlanListView();
            await LoadDestinationsAsync();
            await ListPlansAsync();
        }));
        sp.Children.Add(actionRow);
        return sp;
    }

    // Lightweight one-row card placed under the landing intro. Reads
    // local hostname + drives synchronously (both are cheap Win32
    // calls) so it is safe to build during the wizard's BuildUi pass;
    // the plan count is refreshed asynchronously once the section is
    // shown via RefreshBackupLandingPlanCountAsync.
    private TextBlock? _backupLandingPlanCountText;
    private Border BuildBackupLandingInfoCard()
    {
        string machineName;
        try { machineName = System.Environment.MachineName; }
        catch { machineName = "(this machine)"; }

        int fixedDriveCount;
        try
        {
            fixedDriveCount = System.IO.DriveInfo.GetDrives()
                .Count(d => d.DriveType == System.IO.DriveType.Fixed);
        }
        catch { fixedDriveCount = 0; }

        var rowGrid = new Grid { Margin = new Thickness(0, 0, 0, 12) };
        rowGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        rowGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        rowGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });

        Border MakeChip(string label, string value)
        {
            var stack = new StackPanel();
            stack.Children.Add(new TextBlock
            {
                Text = label,
                FontSize = 10,
                Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 140, 150, 180))
            });
            stack.Children.Add(new TextBlock
            {
                Text = value,
                FontSize = 13,
                FontWeight = FontWeights.SemiBold,
                Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 220, 230, 245))
            });
            return new Border
            {
                Padding = new Thickness(12, 6, 16, 6),
                Margin = new Thickness(0, 0, 8, 0),
                CornerRadius = new CornerRadius(6),
                Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 22, 25, 48)),
                BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(60, 70, 82, 150)),
                BorderThickness = new Thickness(1),
                Child = stack
            };
        }

        var machineChip = MakeChip("THIS MACHINE", machineName);
        Grid.SetColumn(machineChip, 0);
        rowGrid.Children.Add(machineChip);

        var drivesChip = MakeChip("FIXED DRIVES",
            fixedDriveCount > 0 ? fixedDriveCount.ToString() : "n/a");
        Grid.SetColumn(drivesChip, 1);
        rowGrid.Children.Add(drivesChip);

        _backupLandingPlanCountText = new TextBlock
        {
            Text = "...",
            FontSize = 13,
            FontWeight = FontWeights.SemiBold,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 220, 230, 245))
        };
        var plansStack = new StackPanel();
        plansStack.Children.Add(new TextBlock
        {
            Text = "EXISTING PLANS",
            FontSize = 10,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 140, 150, 180))
        });
        plansStack.Children.Add(_backupLandingPlanCountText);
        var plansChip = new Border
        {
            Padding = new Thickness(12, 6, 16, 6),
            CornerRadius = new CornerRadius(6),
            Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 22, 25, 48)),
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(60, 70, 82, 150)),
            BorderThickness = new Thickness(1),
            Child = plansStack,
            HorizontalAlignment = System.Windows.HorizontalAlignment.Left
        };
        Grid.SetColumn(plansChip, 2);
        plansChip.HorizontalAlignment = System.Windows.HorizontalAlignment.Left;
        rowGrid.Children.Add(plansChip);

        return new Border
        {
            Margin = new Thickness(0, 0, 0, 4),
            Child = rowGrid
        };
    }

    private void RefreshPlanFormHeaderTexts()
    {
        if (_planFormHeaderTitle == null || _planFormHeaderDesc == null)
            return;
        var onPlan = string.Equals(_backupFlow.CurrentView, "plan", StringComparison.OrdinalIgnoreCase);
        if (!onPlan)
            return;
        var editing = _editingPlanIndex >= 0;
        if (_backupFlow.PlanWizardSubStep == 0)
        {
            _planFormHeaderTitle.Text = editing ? "Edit plan: what to back up" : "What to back up";
            _planFormHeaderDesc.Text = "Pick the repository for this plan, retention, volumes to include, and optional encryption.";
        }
        else
        {
            _planFormHeaderTitle.Text = editing ? "Edit plan: when to back up" : "When to back up";
            _planFormHeaderDesc.Text = "Set the schedule. After you save, you can run immediately from the list; otherwise the first run happens at the next scheduled time.";
        }
    }

    private static Border CreateBackupContentSurface(UIElement content)
    {
        return new Border
        {
            Padding = new Thickness(16, 14, 16, 16),
            Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(120, 18, 20, 40)),
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(45, 70, 82, 150)),
            BorderThickness = new Thickness(1),
            CornerRadius = new CornerRadius(10),
            Child = content
        };
    }

    private static UIElement BuildBackupViewHeader(string title, string description, UIElement? trailingAction = null)
    {
        var titleBlock = new TextBlock
        {
            Text = title,
            FontSize = 16,
            FontWeight = FontWeights.SemiBold,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 240, 244, 248)),
            Margin = new Thickness(0, 0, 0, 4)
        };
        var descBlock = new TextBlock
        {
            Text = description,
            FontSize = 12,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(170, 140, 150, 180)),
            TextWrapping = TextWrapping.Wrap
        };

        var textStack = new StackPanel();
        textStack.Children.Add(titleBlock);
        textStack.Children.Add(descBlock);

        if (trailingAction == null)
        {
            textStack.Margin = new Thickness(0, 0, 0, 12);
            return textStack;
        }

        var headerRow = new DockPanel { Margin = new Thickness(0, 0, 0, 12) };
        DockPanel.SetDock(trailingAction, Dock.Right);
        headerRow.Children.Add(trailingAction);
        headerRow.Children.Add(textStack);
        return headerRow;
    }

    private void ShowBackupHomeView() => _backupFlow.EnterHome();

    private void UpdatePlanFormPagesVisibility() => _backupFlow.UpdatePlanPagesVisibility();

    private void BackupWizardBack() => _backupFlow.GoBack();

    private async Task BackupWizardNextAsync() => await _backupFlow.GoPrimaryAsync();

    private void UpdateBackupWizardFooter() => _backupFlow.RefreshChrome();

    private void ShowPlanListView() => _backupFlow.EnterListView();

    private void ShowPlanFormView()
    {
        PopulateVolumeCombo();
        _backupFlow.EnterPlanForm();
    }

    private bool CanBackupDestinationWizardSave()
    {
        var name = _destNameBox.Text?.Trim() ?? "";
        var path = _destPathBox.Text?.Trim() ?? "";
        return !string.IsNullOrWhiteSpace(name) && !string.IsNullOrWhiteSpace(path) && !name.Contains('\\');
    }

    private bool CanBackupPlanWizardPage0()
    {
        var repo = _planRepoBox.Text?.Trim() ?? GetSelectedDestinationPath(_addPlanDestinationCombo);
        return !string.IsNullOrWhiteSpace(repo);
    }

    private bool CanBackupPlanWizardProceed()
    {
        var repo = _planRepoBox.Text?.Trim() ?? GetSelectedDestinationPath(_addPlanDestinationCombo);
        if (string.IsNullOrWhiteSpace(repo))
            return false;

        if (_planEncryptCheck.IsChecked == true)
        {
            var pw = _planEncryptPassword.Password ?? "";
            if (pw.Length > 0 && pw.Length < MinEncryptionPasswordLength)
                return false;
        }

        var fields = BuildPlanFields();
        if (string.Equals(fields.GetValueOrDefault("scheduleMode", ""), "custom", StringComparison.Ordinal))
        {
            var timeSpec = fields.GetValueOrDefault("scheduleTimeUtc", "");
            var at = timeSpec.Split('@');
            if (at.Length >= 3)
            {
                var range = at[2].Split('-');
                if (range.Length >= 2
                    && TryParseTimeToMinutes(range[0].Trim(), out var startMin)
                    && TryParseTimeToMinutes(range[1].Trim(), out var endMin)
                    && endMin <= startMin)
                    return false;
            }
        }

        var planType = fields.GetValueOrDefault("type", "incremental");
        if (string.Equals(planType, "bare_metal", StringComparison.OrdinalIgnoreCase))
        {
            var vol = fields.GetValueOrDefault("volume", "");
            var hasDisk = vol.Split(',', StringSplitOptions.RemoveEmptyEntries)
                .Any(p => p.Trim().StartsWith("disk:", StringComparison.OrdinalIgnoreCase));
            if (!hasDisk)
                return false;
        }

        return true;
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

    private void ApplyScheduleEveryDaySelectAllWeekdays()
    {
        _suppressEveryDaySync = true;
        try
        {
            foreach (var d in new[] { _scheduleDayMon, _scheduleDayTue, _scheduleDayWed, _scheduleDayThu, _scheduleDayFri, _scheduleDaySat, _scheduleDaySun })
                d.IsChecked = true;
        }
        finally
        {
            _suppressEveryDaySync = false;
        }
    }

    private StackPanel BuildScheduleForm()
    {
        var daysWrap = new WrapPanel { Orientation = Orientation.Horizontal };
        foreach (var chk in new[] { _scheduleDayMon, _scheduleDayTue, _scheduleDayWed, _scheduleDayThu, _scheduleDayFri, _scheduleDaySat, _scheduleDaySun })
            daysWrap.Children.Add(StyledInput(chk));
        var everyDayRow = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 6, 0, 0) };
        everyDayRow.Children.Add(StyledInput(_scheduleDayEvery));

        // "Every day" selects all seven weekdays. Checked and Click both run so we still sync if one path is skipped (custom template).
        _scheduleDayEvery.Checked += (_, _) =>
        {
            if (_suppressEveryDaySync) return;
            ApplyScheduleEveryDaySelectAllWeekdays();
            UpdateBackupWizardFooter();
        };
        _scheduleDayEvery.Click += (_, _) =>
        {
            if (_suppressEveryDaySync) return;
            if (_scheduleDayEvery.IsChecked == true)
                ApplyScheduleEveryDaySelectAllWeekdays();
            UpdateBackupWizardFooter();
        };
        _scheduleDayEvery.Unchecked += (_, _) =>
        {
            if (_suppressEveryDaySync) return;
            _suppressEveryDaySync = true;
            try
            {
                foreach (var d in new[] { _scheduleDayMon, _scheduleDayTue, _scheduleDayWed, _scheduleDayThu, _scheduleDayFri, _scheduleDaySat, _scheduleDaySun })
                    d.IsChecked = false;
            }
            finally
            {
                _suppressEveryDaySync = false;
                UpdateBackupWizardFooter();
            }
        };

        // When any individual day is toggled, keep "Every day" in sync (suppress avoids Every day's Unchecked clearing all days).
        void SyncEveryDay(object? s, RoutedEventArgs e)
        {
            if (_suppressEveryDaySync) return;
            _suppressEveryDaySync = true;
            try
            {
                _scheduleDayEvery.IsChecked = _scheduleDayMon.IsChecked == true && _scheduleDayTue.IsChecked == true &&
                                              _scheduleDayWed.IsChecked == true && _scheduleDayThu.IsChecked == true &&
                                              _scheduleDayFri.IsChecked == true && _scheduleDaySat.IsChecked == true &&
                                              _scheduleDaySun.IsChecked == true;
            }
            finally
            {
                _suppressEveryDaySync = false;
                UpdateBackupWizardFooter();
            }
        }
        foreach (var d in new[] { _scheduleDayMon, _scheduleDayTue, _scheduleDayWed, _scheduleDayThu, _scheduleDayFri, _scheduleDaySat, _scheduleDaySun })
        {
            d.Checked += SyncEveryDay;
            d.Unchecked += SyncEveryDay;
        }

        var inner = new StackPanel();
        inner.Children.Add(daysWrap);
        inner.Children.Add(everyDayRow);
        inner.Children.Add(new TextBlock
        {
            Text = "Pick the days and interval, then define the allowed backup window.",
            FontSize = 11,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(150, 130, 140, 170)),
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 8, 0, 0)
        });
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
        panel.Children.Add(new TextBlock { Text = "Volumes and Disks", FontSize = 12, Foreground = labelColor });
        panel.Children.Add(new TextBlock
        {
            Text = "Select a full disk for bare metal protection or add individual volumes.",
            FontSize = 11,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(150, 130, 140, 170)),
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 2, 0, 0)
        });

        var selectionRow = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 4, 0, 0) };
        _planVolumeCombo.IsEditable = false;
        selectionRow.Children.Add(StyledInput(_planVolumeCombo));
        var addBtn = BtnSub("Add", (_, _) => AddSelectedVolume());
        addBtn.PreviewMouseDown += (_, _) => _lastPlanVolumeComboTag = ResolveVolumeComboTag();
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
        _lastPlanVolumeComboTag = null;
        try
        {
            foreach (var row in PhysicalDiskNative.EnumerateBareMetalDisks())
            {
                _planVolumeCombo.Items.Add(new ComboBoxItem
                {
                    Content = $"Disk {row.DiskIndex}",
                    Tag = $"disk:{row.DiskIndex}"
                });
            }
        }
        catch
        {
            for (var i = 0; i < 4; i++)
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
                _planVolumeCombo.Items.Add(new ComboBoxItem { Content = label, Tag = $"vol:{name}" });
            }
        }

        if (_planVolumeCombo.Items.Count > 0)
            _planVolumeCombo.SelectedIndex = 0;
        _lastPlanVolumeComboTag = ResolveVolumeComboTag();
    }

    private string? ResolveVolumeComboTag()
    {
        if (_planVolumeCombo.SelectedItem is ComboBoxItem item && item.Tag is string tag && !string.IsNullOrWhiteSpace(tag))
            return tag;
        var idx = _planVolumeCombo.SelectedIndex;
        if (idx >= 0 && idx < _planVolumeCombo.Items.Count &&
            _planVolumeCombo.Items[idx] is ComboBoxItem byIdx && byIdx.Tag is string tagByIdx && !string.IsNullOrWhiteSpace(tagByIdx))
            return tagByIdx;
        var text = _planVolumeCombo.Text?.Trim();
        if (string.IsNullOrEmpty(text)) return null;
        foreach (var obj in _planVolumeCombo.Items)
        {
            if (obj is ComboBoxItem ci &&
                string.Equals(ci.Content?.ToString(), text, StringComparison.OrdinalIgnoreCase) &&
                ci.Tag is string matchTag)
                return matchTag;
        }
        if (text.StartsWith("Disk ", StringComparison.OrdinalIgnoreCase) &&
            int.TryParse(text.AsSpan(5), out var diskNum) && diskNum >= 0)
            return $"disk:{diskNum}";
        return null;
    }

    private void OnPlanTypeSelectionChanged()
    {
        if (_suppressPlanTypeVolumeSync) return;
        var isBareMetal = string.Equals(SelectedText(_planTypeBox, "incremental"), "bare_metal", StringComparison.OrdinalIgnoreCase);
        if (isBareMetal)
            _selectedVolumes.RemoveAll(v => !v.StartsWith("disk:", StringComparison.OrdinalIgnoreCase));
        else
            _selectedVolumes.RemoveAll(v => v.StartsWith("disk:", StringComparison.OrdinalIgnoreCase));
        RefreshVolumeList();
    }

    private void EnsureBareMetalPlanTypeForDiskAdd()
    {
        if (string.Equals(SelectedText(_planTypeBox, "incremental"), "bare_metal", StringComparison.OrdinalIgnoreCase))
            return;
        for (var i = 0; i < _planTypeBox.Items.Count; i++)
        {
            if (_planTypeBox.Items[i] is ComboBoxItem item &&
                string.Equals(item.Content?.ToString(), "bare_metal", StringComparison.OrdinalIgnoreCase))
            {
                _planTypeBox.SelectedIndex = i;
                break;
            }
        }
        ShowFeedback("Plan type set to bare metal for physical disk backup.", false, 6, infoStyle: true);
    }

    private void AddSelectedVolume()
    {
        var tag = ResolveVolumeComboTag() ?? _lastPlanVolumeComboTag;
        if (string.IsNullOrWhiteSpace(tag))
        {
            ShowFeedback("Select a volume or disk from the list, then click Add.", true);
            return;
        }

        var isBareMetal = string.Equals(SelectedText(_planTypeBox, "incremental"), "bare_metal", StringComparison.OrdinalIgnoreCase);

        if (tag.StartsWith("disk:", StringComparison.OrdinalIgnoreCase))
        {
            if (!isBareMetal)
                EnsureBareMetalPlanTypeForDiskAdd();
            if (_selectedVolumes.Contains(tag, StringComparer.OrdinalIgnoreCase))
            {
                ShowFeedback($"{tag} is already in the list.", false, 4, infoStyle: true);
                return;
            }
            _selectedVolumes.Add(tag);
        }
        else if (tag.StartsWith("vol:", StringComparison.OrdinalIgnoreCase))
        {
            if (isBareMetal)
            {
                ShowFeedback("Bare metal plans use physical disks only. Switch plan type to incremental to add drive letters.", true);
                return;
            }
            var vol = tag.Substring(4);
            if (_selectedVolumes.Contains(vol, StringComparer.OrdinalIgnoreCase))
            {
                ShowFeedback($"{vol} is already in the list.", false, 4, infoStyle: true);
                return;
            }
            _selectedVolumes.Add(vol);
        }
        else
        {
            ShowFeedback("Could not read the selected volume. Choose an item from the dropdown.", true);
            return;
        }

        RefreshVolumeList();
        ShowFeedback(null, false);
    }

    private void RemoveSelectedVolume()
    {
        if (_planVolumeList.SelectedItem is not string selected) return;
        if (selected.StartsWith("Disk ", StringComparison.Ordinal))
        {
            var diskIdx = selected.Substring("Disk ".Length);
            _selectedVolumes.RemoveAll(v => string.Equals(v, $"disk:{diskIdx}", StringComparison.OrdinalIgnoreCase));
        }
        else
        {
            _selectedVolumes.Remove(selected);
        }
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

        UpdateBackupWizardFooter();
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
            ["name"] = _planNameBox.Text?.Trim() ?? "",
            ["type"] = SelectedText(_planTypeBox, "incremental"),
            ["keepDays"] = _planDaysBox.Text.Trim(),
            ["volume"] = volumeValue,
            ["scheduleMode"] = scheduleMode,
            ["scheduleTimeUtc"] = scheduleTimeUtc
        };
        dict["encrypt"] = _planEncryptCheck.IsChecked == true ? "1" : "0";
        if (_planEncryptCheck.IsChecked == true && !string.IsNullOrEmpty(_planEncryptPassword.Password))
            dict["password"] = _planEncryptPassword.Password;
        dict["includeTransient"] = _planIncludeTransientCheck.IsChecked == true ? "1" : "0";
        return dict;
    }

    private string GetVolumeFieldValue()
    {
        var isBareMetal = string.Equals(SelectedText(_planTypeBox, "incremental"), "bare_metal", StringComparison.OrdinalIgnoreCase);
        if (isBareMetal)
        {
            var disks = _selectedVolumes.Where(v => v.StartsWith("disk:", StringComparison.OrdinalIgnoreCase)).ToList();
            return string.Join(",", disks);
        }
        var vols = _selectedVolumes.Where(v => !v.StartsWith("disk:", StringComparison.OrdinalIgnoreCase)).ToList();
        return string.Join(",", vols);
    }

    /// <summary>Progress value to show on the bar: 1 during pre-data or settling, then actual. Call once per poll with current phase and pct.
    /// Settling (hold at 1%) only applies when progress is low; if BSAFE reports significant progress we show it immediately (e.g. GUI reopened during backup).</summary>
    private int GetDisplayProgressPct(string? phase, int progressPct, bool isRunning)
    {
        if (!isRunning)
            return progressPct >= 0 && progressPct <= 100 ? progressPct : 0;
        if (IsCleanupPhase(phase))
            return 0; // 0 -> caller renders an indeterminate marquee for retention/repack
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

    private static double? GetExactProgressPct(int progressPct, ulong bytesProcessed, ulong bytesTotal,
        int diskVolCount, int diskVolIndex, int diskPhysCount, int diskPhysIndex)
    {
        if (bytesTotal > 0)
        {
            double volPct = Math.Clamp((double)bytesProcessed * 100.0 / bytesTotal, 0.0, 100.0);
            if (diskPhysCount > 1 && diskVolCount > 1 && diskVolIndex > 0)
            {
                double pctPerPhys = 100.0 / diskPhysCount;
                double pctPerVol = pctPerPhys / diskVolCount;
                int completedPhys = Math.Max(0, diskPhysIndex - 1);
                int completedVols = Math.Max(0, diskVolIndex - 1);
                return Math.Min(100.0, (completedPhys * pctPerPhys) + (completedVols * pctPerVol) + (volPct * pctPerVol / 100.0));
            }
            if (diskPhysCount > 1 && diskPhysIndex > 0)
            {
                double pctPerPhys = 100.0 / diskPhysCount;
                int completedPhys = Math.Max(0, diskPhysIndex - 1);
                return Math.Min(100.0, (completedPhys * pctPerPhys) + (volPct * pctPerPhys / 100.0));
            }
            if (diskVolCount > 1 && diskVolIndex > 0)
            {
                double pctPerVol = 100.0 / diskVolCount;
                int completedVols = Math.Max(0, diskVolIndex - 1);
                return Math.Min(100.0, (completedVols * pctPerVol) + (volPct * pctPerVol / 100.0));
            }

            return volPct;
        }

        if (progressPct >= 0 && progressPct <= 100)
            return progressPct;

        return null;
    }

    private bool HasPlanContext()
    {
        return !string.IsNullOrWhiteSpace(_planRepoBox.Text);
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
            int pct = int.TryParse(pctStr, out var v) && v >= 0 && v <= 100 ? v : -1;
            ulong bytesProcessed = ulong.TryParse(GetField(resp, "bytesProcessed"), out var bp) ? bp : 0;
            ulong bytesTotal = ulong.TryParse(GetField(resp, "bytesTotal"), out var bt) ? bt : 0;
            ulong etaSec = ulong.TryParse(GetField(resp, "etaSec"), out var es) ? es : 0;
            ulong elapsedSec = ulong.TryParse(GetField(resp, "elapsedSec"), out var els) ? els : 0;
            var lastError = GetField(resp, "lastError");
            var repoPathActivity = GetField(resp, "repoPath");
            var outputExcerpt = GetField(resp, "outputExcerpt");
            int diskVolCount = int.TryParse(GetField(resp, "diskVolCount"), out var dvc) ? dvc : 0;
            int diskVolIndex = int.TryParse(GetField(resp, "diskVolIndex"), out var dvi) ? dvi : 0;
            int diskPhysCount = int.TryParse(GetField(resp, "diskPhysCount"), out var dpc) ? dpc : 0;
            int diskPhysIndex = int.TryParse(GetField(resp, "diskPhysIndex"), out var dpi) ? dpi : 0;
            var diskVolLabel = GetField(resp, "diskVolLabel") ?? "";
            var phaseLabel = GetPhaseDisplayName(phase);
            if (diskPhysCount > 1 && diskPhysIndex > 0)
                phaseLabel = $"Disk {diskPhysIndex - 1} ({diskPhysIndex}/{diskPhysCount}) {phaseLabel}";
            else if (diskVolCount > 1 && diskVolIndex > 0 && !string.IsNullOrEmpty(diskVolLabel))
                phaseLabel = $"{diskVolLabel} ({diskVolIndex}/{diskVolCount}) {phaseLabel}";
            var phaseLabelPlan = string.IsNullOrWhiteSpace(planName) ? $"{op} {phaseLabel}" : $"{planName}: {phaseLabel}";

            if (!ulong.TryParse(GetField(resp, "licenseStateEpoch"), System.Globalization.NumberStyles.None, System.Globalization.CultureInfo.InvariantCulture, out var licenseEpoch))
                licenseEpoch = 0;
            if (!_lastSeenLicenseEpoch.HasValue || licenseEpoch != _lastSeenLicenseEpoch.Value)
            {
                _lastSeenLicenseEpoch = licenseEpoch;
                ExecuteIpcAsync("license_status", null, allowDuringBusy: true, silent: true)
                    .FireAndForget("license_status refresh after epoch change");
            }

            await Dispatcher.InvokeAsync(() =>
            {
                bool isBackupOp = string.IsNullOrEmpty(op) || op.Contains("backup", StringComparison.OrdinalIgnoreCase);
                bool isRestoreOp = !string.IsNullOrEmpty(op) && op.Contains("restore", StringComparison.OrdinalIgnoreCase);
                bool isTrackedOp = isBackupOp || isRestoreOp;
                bool isRunning = string.Equals(state, "running", StringComparison.OrdinalIgnoreCase) || string.Equals(state, "paused", StringComparison.OrdinalIgnoreCase);
                bool isTerminal = state is "success" or "cancelled" or "failure" or "failed";
                bool prevTerminal = _lastActivityState is "success" or "cancelled" or "failure" or "failed";

                _lastActivityState = state ?? "";

                if (isRunning && isTrackedOp)
                {
                    if (string.Equals(phase, "starting", StringComparison.OrdinalIgnoreCase))
                        _progressDataPhaseStartUtc = null;

                    int displayPct = GetDisplayProgressPct(phase, pct, true);
                    double? exactPct = GetExactProgressPct(pct, bytesProcessed, bytesTotal, diskVolCount, diskVolIndex, diskPhysCount, diskPhysIndex);
                    var detailForDisplay = FormatProgressDetail(displayPct, exactPct, bytesProcessed, bytesTotal, etaSec, elapsedSec, PhaseShowsEta(phase));
                    var activityText = string.IsNullOrEmpty(detailForDisplay) ? phaseLabelPlan : $"{phaseLabelPlan}  {detailForDisplay}";

                    if (isBackupOp)
                    {
                        _planRunInProgress = true;
                    }
                    else if (_planRunInProgress)
                    {
                        _planRunInProgress = false;
                    }

                    bool isPaused = string.Equals(state, "paused", StringComparison.OrdinalIgnoreCase);
                    bool inDataPhase = IsDataPhase(phase);
                    bool useIndeterminate = displayPct <= 0 && !inDataPhase;
                    double? barFromBytes = null;
                    if (inDataPhase && exactPct.HasValue)
                        barFromBytes = Math.Max(displayPct, exactPct.Value);
                    UpdateGlobalActivityBar(op ?? "", activityText, displayPct, useIndeterminate,
                        showCancel: isRestoreOp,
                        showBackupControls: isBackupOp,
                        backupPaused: isPaused,
                        progressBarExactPercent: barFromBytes);
                    return;
                }

                _progressDataPhaseStartUtc = null;
                if (_planRunInProgress)
                {
                    _planRunInProgress = false;
                }
                HideGlobalActivityBar();

                if (isTerminal && isBackupOp && !prevTerminal)
                {
                    var success = string.Equals(state, "success", StringComparison.OrdinalIgnoreCase);
                    var cancelled = string.Equals(state, "cancelled", StringComparison.OrdinalIgnoreCase);
                    if (!success && !cancelled && !string.IsNullOrWhiteSpace(lastError))
                        AppendOutput($"[{DateTime.Now:T}] [backup] Error: {lastError}");
                    var actEvt = EventTranslator.TranslateActivityEnd(op ?? "backup", state ?? "", lastError,
                        repoPathActivity, planName, outputExcerpt);
                    // Service already appends the same terminal event to ProgramData when backup finishes.
                    if (actEvt != null) AppendEvent(actEvt, persistToDisk: false);
                    _statusText.Text = success ? "Backup completed." : (cancelled ? "Backup cancelled." : "Backup failed. Check Logs.");
                    ShowFeedbackOnDispatcher(success ? "Backup completed." : (cancelled ? "Backup cancelled." : "Backup failed. Check the Logs tab for details."), !success && !cancelled);
                    ListPlansAsync().FireAndForget("refresh plans after backup terminal event");
                }
            });
        }
        catch (Exception ex)
        {
            Debug.WriteLine($"[bsafe_ui] RefreshActivityState: {ex.Message}");
            _ = Dispatcher.BeginInvoke(() => AppendOutput($"[{DateTime.Now:T}] [activity_status] ERROR " + ex.Message));
        }
    }

    /// <summary>
    /// Entry point when the Backup nav tab is opened. Loads plans, then jumps
    /// straight to the saved-plans list when at least one plan exists (so the
    /// user is not forced through the Start wizard every time). If the user has
    /// already navigated into the wizard while loading, we leave them be.
    /// </summary>
    private async Task ShowBackupSectionEntryAsync()
    {
        if (_backupConfigLoading)
            return;
        ShowBackupHomeView();
        await LoadDestinationsAsync();
        await ListPlansAsync();
        if (_planListData.Count > 0 &&
            string.Equals(_currentSection, "plans", StringComparison.OrdinalIgnoreCase) &&
            string.Equals(_backupFlow.CurrentView, "intro", StringComparison.OrdinalIgnoreCase))
        {
            ShowPlanListView();
        }
    }

    private async Task ListPlansAsync()
    {
        await _planListLoadGate.WaitAsync();
        try
        {
            if (_destinationsList.Count == 0)
                await LoadDestinationsAsync();
            if (_destinationsList.Count == 0)
            {
                _planListData.Clear();
                RenderPlanList();
                UpdateBackupWizardFooter();
                return;
            }

            if (!_backupConfigLoading)
            {
                _operationRunning = true;
                _busyRing.IsIndeterminate = true;
            }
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
                        if (plans.Count == 0 && !string.IsNullOrWhiteSpace(data))
                            plans = ParsePlanListOutput(data);
                        if (plans.Count == 0 && !string.IsNullOrWhiteSpace(output))
                            plans = ParsePlanListOutput(output);
                        if (plans.Count == 0)
                        {
                            // Final fallback: ask service to run CLI telemetry output and parse that.
                            try
                            {
                                var cliReq = new IpcMessage { Verb = "run_cli" };
                                cliReq.Fields["args"] = $"plan-list --repo \"{EscapeCliArg(path)}\" --telemetry";
                                var cliResp = await LocalIpcClient.RequestAsync(cliReq);
                                var cliOk = string.Equals(GetField(cliResp, "ok"), "1", StringComparison.Ordinal);
                                if (cliOk)
                                {
                                    var cliOut = GetField(cliResp, "output") ?? "";
                                    plans = ParsePlanListOutput(cliOut);
                                }
                                else
                                {
                                    var cliMsg = GetField(cliResp, "message") ?? "run_cli plan-list failed";
                                    AppendOutput($"[{DateTime.Now:T}] [plan_list] {path}: telemetry fallback failed: {cliMsg}");
                                }
                            }
                            catch (Exception ex)
                            {
                                AppendOutput($"[{DateTime.Now:T}] [plan_list] {path}: telemetry fallback exception: {ex.Message}");
                            }
                        }
                        if (plans.Count == 0 && !string.IsNullOrWhiteSpace(data))
                            AppendOutput($"[{DateTime.Now:T}] [plan_list] {path}: response had data but no plans parsed.");
                        foreach (var p in plans)
                        {
                            p["repo"] = path;
                            var key = $"{path}\t{p.GetValueOrDefault("name", "")}";
                            if (statusMap.TryGetValue(key, out var status))
                            {
                                p["last_result"] = status.Result;
                                p["last_error"] = status.Error;
                                p["last_run_utc"] = status.LastRunUtc;
                            }
                            else
                            {
                                p["last_result"] = "-";
                            }
                            allPlans.Add(p);
                        }
                    }
                }
                _statusText.Text = "Fetching repo status...";
                _planListData.Clear();
                _planListData.AddRange(allPlans);
                if (_planListData.Count == 0)
                {
                    _selectedPlanIndex = -1;
                    _editingPlanIndex = -1;
                    AppendOutput($"[{DateTime.Now:T}] [plan_list] No plans loaded from current locations.");
                    _statusText.Text = "No plans found for current locations.";
                    var noPlansMsg = _destinationsList.Any(d => d.Name.StartsWith("Recovered:", StringComparison.Ordinal))
                        ? "No plans were found at the recovered paths. Re-enter the repository path under Locations (must match the folder that contains bsafe.bst), set UNC credentials, then Save."
                        : "No plans were found for the current locations. If this is a UNC path, confirm credentials and access. Plans live in the repository (bsafe.bst), not on this PC alone.";
                    ShowFeedbackOnDispatcher(noPlansMsg, false, 10, infoStyle: true);
                }
                _repoStatusByPath.Clear();
                _repoSnapshotsByPath.Clear();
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
                    var snaps = await FetchRepoSnapshotsAsync(repo);
                    if (snaps != null && snaps.Count > 0)
                        _repoSnapshotsByPath[repo] = snaps;
                }
                if (_planListData.Count > 0)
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
                if (!_backupConfigLoading)
                {
                    _busyRing.IsIndeterminate = false;
                    _operationRunning = false;
                }
                UpdateBackupWizardFooter();
            }
        }
        finally
        {
            _planListLoadGate.Release();
        }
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

    /// <summary>A single snapshot's timestamp + scope, used to derive earliest/latest backup columns.</summary>
    internal sealed class PlanSnapshotInfo
    {
        public DateTime TimestampUtc;
        public string Volume = "";
        public bool IsDisk;
    }

    /// <summary>
    /// Best-effort enumeration of a repo's snapshots so the plan list can show the
    /// earliest and latest backup per plan. Failures (e.g. an encrypted repo with no
    /// stored key, or an unreachable UNC path) are swallowed - the columns just show "-".
    /// </summary>
    private async Task<List<PlanSnapshotInfo>?> FetchRepoSnapshotsAsync(string repoPath)
    {
        if (string.IsNullOrWhiteSpace(repoPath)) return null;
        try
        {
            var req = new IpcMessage { Verb = "list_snapshots" };
            req.Fields["repo"] = repoPath;
            var resp = await LocalIpcClient.RequestAsync(req);
            if (!string.Equals(GetField(resp, "ok"), "1", StringComparison.Ordinal))
                return null;
            var output = GetField(resp, "output") ?? "";
            if (string.IsNullOrEmpty(output) || output.StartsWith("LIST_ERROR\t", StringComparison.Ordinal))
                return null;
            var result = new List<PlanSnapshotInfo>();
            foreach (var line in output.Replace("\r", string.Empty).Split('\n', StringSplitOptions.RemoveEmptyEntries))
            {
                if (line.StartsWith("ENTRY\t", StringComparison.Ordinal))
                {
                    var parts = line.Split('\t');
                    if (parts.Length < 8) continue;
                    if (IsDiskBackupInternalBsm(parts[1])) continue;
                    var ts = ParseSnapshotTimestampUtc(parts[2]);
                    var volume = parts.Length > 4 ? parts[4] : "";
                    result.Add(new PlanSnapshotInfo { TimestampUtc = ts, Volume = volume, IsDisk = false });
                }
                else if (line.StartsWith("DISK\t", StringComparison.Ordinal))
                {
                    var parts = line.Split('\t');
                    if (parts.Length < 3) continue;
                    var ts = ParseSnapshotTimestampUtc(parts[2]);
                    result.Add(new PlanSnapshotInfo { TimestampUtc = ts, Volume = "", IsDisk = true });
                }
            }
            return result;
        }
        catch (Exception ex)
        {
            AppendOutput($"[{DateTime.Now:T}] [list_snapshots] {repoPath}: " + ex.Message);
            return null;
        }
    }

    /// <summary>Parse the tab-delimited snapshot timestamp (e.g. 2026-06-01T19-05-12Z) into UTC.</summary>
    private static DateTime ParseSnapshotTimestampUtc(string tsRaw)
    {
        if (string.IsNullOrWhiteSpace(tsRaw)) return DateTime.MinValue;
        var tIdx = tsRaw.IndexOf('T');
        if (tIdx >= 0)
        {
            var datePart = tsRaw[..tIdx];
            var timePart = tsRaw[(tIdx + 1)..];
            var segs = timePart.TrimEnd('Z', 'z').Split('-');
            if (segs.Length >= 3)
                tsRaw = datePart + "T" + string.Join(":", segs) + (timePart.EndsWith('Z') || timePart.EndsWith('z') ? "Z" : "");
        }
        DateTime.TryParse(tsRaw, System.Globalization.CultureInfo.InvariantCulture,
            System.Globalization.DateTimeStyles.AssumeUniversal | System.Globalization.DateTimeStyles.AdjustToUniversal, out var tsUtc);
        return tsUtc;
    }

    /// <summary>Per-plan scheduler status: last result, last error detail, and last run time.</summary>
    private sealed class SchedPlanStatus
    {
        public string Result = "";
        public string Error = "";
        public string LastRunUtc = "";
    }

    private async Task<Dictionary<string, SchedPlanStatus>> FetchSchedulerStatusMapAsync()
    {
        var map = new Dictionary<string, SchedPlanStatus>(StringComparer.Ordinal);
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
                string? repo = null, name = null, result = null, error = null, lastRun = null;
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
                    else if (k.Equals("last_error", StringComparison.OrdinalIgnoreCase)) error = v;
                    else if (k.Equals("last_run_utc", StringComparison.OrdinalIgnoreCase)) lastRun = v;
                }
                if (!string.IsNullOrEmpty(repo) && !string.IsNullOrEmpty(name) && result != null)
                    map[$"{repo}\t{name}"] = new SchedPlanStatus
                    {
                        Result = result,
                        Error = (error == null || error == "-") ? "" : error,
                        LastRunUtc = (lastRun == null || lastRun == "-") ? "" : lastRun
                    };
            }
        }
        catch (Exception ex)
        {
            _ = Dispatcher.BeginInvoke(() => AppendOutput($"[{DateTime.Now:T}] [scheduler_status] ERROR {ex.Message}"));
        }
        return map;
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
            await ExecuteIpcAsync("backup_cancel", null, allowDuringBusy: true);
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
            var ok = await ExecuteIpcAsync(verb, null, allowDuringBusy: true);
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
        await DeletePlanByIdentityAsync(repo, name);
    }

    private async Task DeletePlanByIdentityAsync(string repo, string name)
    {
        if (string.IsNullOrWhiteSpace(repo))
        {
            AppendOutput($"[{DateTime.Now:T}] [plan] Delete failed: no location (repo) for this plan.");
            _statusText.Text = "Delete failed: plan has no repo.";
            ShowFeedbackOnDispatcher("This plan has no location (repo). Cannot delete.", true);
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
            var output = GetField(resp, "output") ?? "";
            AppendOutput($"[{DateTime.Now:T}] [plan_delete] {(ok ? "OK" : "ERROR")} {message}");
            if (!ok && !string.IsNullOrWhiteSpace(output))
                AppendOutput($"[{DateTime.Now:T}] [plan_delete] {output.Trim()}");
            if (ok)
            {
                var removedIndex = -1;
                for (var i = 0; i < _planListData.Count; i++)
                {
                    var row = _planListData[i];
                    var rowRepo = row.GetValueOrDefault("repo", "");
                    var rowName = row.GetValueOrDefault("name", "default");
                    if (string.Equals(rowRepo, repo, StringComparison.OrdinalIgnoreCase) &&
                        string.Equals(rowName, name, StringComparison.OrdinalIgnoreCase))
                    {
                        removedIndex = i;
                        break;
                    }
                }
                if (removedIndex >= 0)
                {
                    _planListData.RemoveAt(removedIndex);
                    if (_selectedPlanIndex == removedIndex)
                        _selectedPlanIndex = _planListData.Count == 0 ? -1 : Math.Min(removedIndex, _planListData.Count - 1);
                    else if (_selectedPlanIndex > removedIndex)
                        _selectedPlanIndex--;
                    if (_editingPlanIndex == removedIndex)
                        _editingPlanIndex = -1;
                    else if (_editingPlanIndex > removedIndex)
                        _editingPlanIndex--;
                }
                RenderPlanList();
                _statusText.Text = "Plan deleted.";
                ShowFeedbackOnDispatcher("Plan deleted.", false);
            }
            else
            {
                _statusText.Text = "Delete failed. Check Logs.";
                var feedback = !string.IsNullOrWhiteSpace(message) && !string.Equals(message, "plan delete failed", StringComparison.OrdinalIgnoreCase)
                    ? message
                    : FirstNonEmptyLine(output) ?? "Plan delete failed. Check the Logs tab for details.";
                ShowFeedbackOnDispatcher(feedback, true);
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
        if (!RequireLicense("Backup")) return;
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
            ShowFeedbackOnDispatcher("This plan has no location (repo).", true);
            return;
        }
        _planRunInProgress = true;
        _progressDataPhaseStartUtc = null;
        UpdateGlobalActivityBar("backup", "Starting backup...", 1, indeterminate: false, showCancel: false, showBackupControls: true, backupPaused: false);

        var ok = false;
        try
        {
            var runFields = new Dictionary<string, string> { ["repo"] = repo, ["name"] = name };
            ok = await ExecuteIpcAsync("plan_run", runFields);
            if (!ok)
            {
                _statusText.Text = "Backup failed to start or timed out. Check Logs.";
                if (IsPlanEncryptedValue(p.GetValueOrDefault("encrypt", "")))
                    ShowFeedbackOnDispatcher("Encrypted plan failed to start. Open Add Plan/Edit Plan and save the backup encryption password in Credential Manager.", true);
                else
                    ShowFeedbackOnDispatcher("Backup failed to start or timed out. Check the Logs tab for details.", true);
            }
        }
        finally
        {
            if (!ok)
            {
                _planRunInProgress = false;
                HideGlobalActivityBar();
            }
        }
    }

    private void ShowBackupPaneLoading(string message)
    {
        if (_backupPaneLoadingBar == null || _backupPaneLoadingText == null) return;
        _backupPaneLoadingText.Text = message ?? "Getting configuration details...";
        _backupPaneLoadingBar.Visibility = Visibility.Visible;
    }

    private void HideBackupPaneLoading()
    {
        if (_backupPaneLoadingBar != null)
            _backupPaneLoadingBar.Visibility = Visibility.Collapsed;
    }

    private void RenderPlanList()
    {
        // Mirror the current plan count into the backup landing card
        // (the chip rendered by BuildBackupLandingInfoCard). Cheap and
        // keeps the at-a-glance number on the Start step truthful.
        if (_backupLandingPlanCountText != null)
        {
            _backupLandingPlanCountText.Text = _planListData.Count switch
            {
                0 => "0",
                1 => "1",
                _ => _planListData.Count.ToString()
            };
        }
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
            return;
        }
        var muted = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 130, 140, 170));
        // The durable agent event log records EVERY terminal backup outcome
        // (success/failure/cancel) and survives service restarts, so it is the
        // most authoritative source for "what did the last run actually do".
        // The scheduler's in-memory state is lost on restart and a watchdog-
        // killed run can leave the repo's bsafe.bst showing a stale success, so
        // we let a matching log event override the derived status below.
        List<BsafeEvent> recentBackupEvents;
        try
        {
            recentBackupEvents = AgentEventLog.ReadRecent(4000)
                .Where(e => e.Kind == BsafeEventKind.Backup &&
                            (e.Level == BsafeEventLevel.Error ||
                             e.Level == BsafeEventLevel.Success ||
                             e.Level == BsafeEventLevel.Warning))
                .ToList();
        }
        catch { recentBackupEvents = new List<BsafeEvent>(); }
        var header = CreatePlanListRow(new[]
        {
            new PlanCell("Name"), new PlanCell("Type"), new PlanCell("Status"),
            new PlanCell("Reason"), new PlanCell("Earliest") { Tooltip = "Earliest backup on file" },
            new PlanCell("Latest") { Tooltip = "Most recent backup on file" },
            new PlanCell("Snaps") { Tooltip = "Snapshots stored" }, new PlanCell("Keep") { Tooltip = "Retention" },
            new PlanCell("Schedule")
        }, true);
        _planListHost.Children.Add(header);
        for (var i = 0; i < _planListData.Count; i++)
        {
            var p = _planListData[i];
            var name = p.GetValueOrDefault("name", "-");
            var type = p.GetValueOrDefault("type", "-");
            var schedLast = p.GetValueOrDefault("last_result", "-");
            var repo = p.GetValueOrDefault("repo", "");
            var volume = p.GetValueOrDefault("volume", "");
            var snapshots = "-";

            // Reduce the raw status (success / failure / never / created / running)
            // to a single readable token; the timestamp lives in the Latest column now.
            var rawStatus = schedLast;
            if (!string.IsNullOrWhiteSpace(repo) && _repoStatusByPath.TryGetValue(repo, out var repoStatus))
            {
                snapshots = (type == "bare_metal")
                    ? repoStatus.GetValueOrDefault("DISK_MANIFEST_COUNT", repoStatus.GetValueOrDefault("MANIFEST_COUNT", "-"))
                    : repoStatus.GetValueOrDefault("MANIFEST_COUNT", "-");
                var lastResult = repoStatus.GetValueOrDefault("LAST_RESULT", "");
                var schedKnown = !string.IsNullOrWhiteSpace(schedLast) && schedLast != "-" && schedLast != "never";
                if (schedKnown)
                    rawStatus = schedLast;
                else if (!string.IsNullOrWhiteSpace(lastResult))
                    // e.g. service restart after upgrade: in-memory scheduler history is empty; bsafe.bst still has last run.
                    rawStatus = lastResult;
                else if (string.IsNullOrWhiteSpace(schedLast) || schedLast == "-" || schedLast == "never")
                    rawStatus = "created";
            }
            else if (string.IsNullOrWhiteSpace(schedLast) || schedLast == "-" || schedLast == "never")
                rawStatus = "created";

            var (statusLabel, statusBrush, isError) = NormalizePlanStatus(rawStatus);

            // Reason: clickable only when the last run failed and we have detail.
            var reasonText = p.GetValueOrDefault("last_error", "");

            // Authoritative override: if the durable event log has a terminal
            // backup outcome for this plan+repo, trust it over the scheduler/repo
            // signals (which can be stale after a restart or a watchdog kill).
            var latestEvent = FindLatestBackupEventForPlan(recentBackupEvents, name, repo);
            if (latestEvent != null)
            {
                switch (latestEvent.Level)
                {
                    case BsafeEventLevel.Error:
                        statusLabel = "Error";
                        statusBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 235, 110, 110));
                        isError = true;
                        if (!string.IsNullOrWhiteSpace(latestEvent.Detail)) reasonText = latestEvent.Detail!;
                        break;
                    case BsafeEventLevel.Warning:
                        statusLabel = "Cancelled";
                        statusBrush = muted;
                        isError = false;
                        break;
                    case BsafeEventLevel.Success:
                        statusLabel = "Success";
                        statusBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 80, 200, 140));
                        isError = false;
                        break;
                }
            }
            PlanCell reasonCell;
            if (isError && !string.IsNullOrWhiteSpace(reasonText))
            {
                var planName = name;
                var planRepo = repo;
                var reasonForDialog = reasonText;
                reasonCell = new PlanCell("View")
                {
                    Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 110, 170, 250)),
                    Tooltip = reasonText,
                    OnClick = () => ShowPlanReasonDialog(planName, planRepo, reasonForDialog)
                };
            }
            else if (isError)
            {
                var planName = name;
                var planRepo = repo;
                reasonCell = new PlanCell("View")
                {
                    Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 110, 170, 250)),
                    Tooltip = "Show the recorded failure detail",
                    OnClick = () => ShowPlanReasonDialog(planName, planRepo, "")
                };
            }
            else
            {
                reasonCell = new PlanCell("-") { Foreground = muted };
            }

            var (earliest, latest) = ComputePlanBackupSpan(repo, type, volume);
            // Fall back to the repo's recorded last-finished time when no snapshot scan is available.
            if (latest == null && !string.IsNullOrWhiteSpace(repo) && _repoStatusByPath.TryGetValue(repo, out var rs2))
            {
                var lf = rs2.GetValueOrDefault("LAST_FINISHED", "");
                if (!string.IsNullOrWhiteSpace(lf) && DateTime.TryParse(lf, null,
                        System.Globalization.DateTimeStyles.RoundtripKind, out var lfDt))
                    latest = lfDt.ToUniversalTime();
            }

            var keepDays = p.GetValueOrDefault("keepDays", p.GetValueOrDefault("keep_days", "")).Trim();
            var retention = string.IsNullOrWhiteSpace(keepDays) ? "-" : (int.TryParse(keepDays, out var d) ? $"{d}d" : keepDays);
            var scheduleStr = p.GetValueOrDefault("time", "");
            if (string.IsNullOrWhiteSpace(scheduleStr)) scheduleStr = p.GetValueOrDefault("scheduleTimeUtc", "");
            var schedule = FormatScheduleDisplay(scheduleStr);

            var row = CreatePlanListRow(new[]
            {
                new PlanCell(name),
                new PlanCell(type),
                new PlanCell(statusLabel) { Foreground = statusBrush },
                reasonCell,
                new PlanCell(FormatSpanDate(earliest)),
                new PlanCell(FormatSpanDate(latest)),
                new PlanCell(snapshots),
                new PlanCell(retention),
                new PlanCell(schedule)
            }, false, i, repo, name);
            _planListHost.Children.Add(row);
        }

    }

    /// <summary>
    /// Finds the newest terminal backup event for a plan in the durable agent log.
    /// Matches on plan name and (when both sides have one) repository path, so two
    /// plans named "default" in different repos do not cross-contaminate.
    /// </summary>
    private static BsafeEvent? FindLatestBackupEventForPlan(List<BsafeEvent> events, string planName, string repo)
    {
        if (events.Count == 0 || string.IsNullOrWhiteSpace(planName)) return null;
        static string NormRepo(string s) => (s ?? "").Trim().TrimEnd('\\', '/').ToUpperInvariant();
        var wantRepo = NormRepo(repo);
        BsafeEvent? best = null;
        foreach (var e in events)
        {
            if (!string.Equals(e.PlanName, planName, StringComparison.OrdinalIgnoreCase)) continue;
            // If both the event and the plan carry a repo path, require a match.
            if (wantRepo.Length > 0 && !string.IsNullOrWhiteSpace(e.RepoPath) &&
                NormRepo(e.RepoPath) != wantRepo)
                continue;
            if (best == null || e.Time > best.Time) best = e;
        }
        return best;
    }

    /// <summary>Maps a raw plan status token to a friendly label, colour, and whether it denotes a failure.</summary>
    private static (string label, System.Windows.Media.Brush brush, bool isError) NormalizePlanStatus(string raw)
    {
        var muted = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 130, 140, 170));
        var green = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 80, 200, 140));
        var red = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 235, 110, 110));
        var amber = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 230, 180, 90));
        var t = (raw ?? "").Trim().ToLowerInvariant();
        if (t.Length == 0 || t == "-" || t == "never")
            return ("Never", muted, false);
        if (t.Contains("success") || t == "ok" || t == "done" || t == "completed")
            return ("Success", green, false);
        if (t.Contains("fail") || t.Contains("error"))
            return ("Error", red, true);
        if (t.Contains("cancel"))
            return ("Cancelled", muted, false);
        if (t.Contains("running") || t.Contains("progress") || t.Contains("backing"))
            return ("Running", amber, false);
        if (t == "created")
            return ("Created", muted, false);
        // Unknown token: show capitalised, neutral colour.
        return (char.ToUpperInvariant(t[0]) + t[1..], muted, false);
    }

    /// <summary>Computes the earliest and latest stored backup (UTC) for a plan from the per-repo snapshot scan.</summary>
    private (DateTime? earliest, DateTime? latest) ComputePlanBackupSpan(string repo, string type, string volume)
    {
        if (string.IsNullOrWhiteSpace(repo) ||
            !_repoSnapshotsByPath.TryGetValue(repo, out var snaps) || snaps.Count == 0)
            return (null, null);
        var isBareMetal = string.Equals(type, "bare_metal", StringComparison.OrdinalIgnoreCase);
        IEnumerable<PlanSnapshotInfo> matches;
        if (isBareMetal)
            matches = snaps.Where(s => s.IsDisk);
        else if (!string.IsNullOrWhiteSpace(volume))
        {
            var byVol = snaps.Where(s => !s.IsDisk && VolumeMatches(s.Volume, volume)).ToList();
            matches = byVol.Count > 0 ? byVol : snaps.Where(s => !s.IsDisk);
        }
        else
            matches = snaps.Where(s => !s.IsDisk);
        var valid = matches.Where(s => s.TimestampUtc > DateTime.MinValue).ToList();
        if (valid.Count == 0) return (null, null);
        return (valid.Min(s => s.TimestampUtc), valid.Max(s => s.TimestampUtc));
    }

    private static bool VolumeMatches(string snapVolume, string planVolumeField)
    {
        static string Norm(string s) => (s ?? "").Trim().TrimEnd('\\').ToUpperInvariant();
        var sv = Norm(snapVolume);
        if (sv.Length == 0) return false;
        foreach (var pv in (planVolumeField ?? "").Split(new[] { ',', ';' }, StringSplitOptions.RemoveEmptyEntries))
            if (Norm(pv) == sv) return true;
        return false;
    }

    private static string FormatSpanDate(DateTime? utc)
    {
        if (utc == null || utc.Value == DateTime.MinValue) return "-";
        return utc.Value.ToLocalTime().ToString("d MMM HH:mm", System.Globalization.CultureInfo.CurrentUICulture);
    }

    /// <summary>Pops a read-only dialog with the full recorded failure detail for a plan.</summary>
    private void ShowPlanReasonDialog(string planName, string repo, string schedError)
    {
        var sb = new StringBuilder();
        if (!string.IsNullOrWhiteSpace(schedError))
            sb.AppendLine("Last error:").AppendLine(schedError.Trim()).AppendLine();
        if (!string.IsNullOrWhiteSpace(repo) && _repoStatusByPath.TryGetValue(repo, out var rs))
        {
            var repoErr = rs.GetValueOrDefault("LAST_ERROR", "");
            if (!string.IsNullOrWhiteSpace(repoErr) &&
                !string.Equals(repoErr.Trim(), schedError.Trim(), StringComparison.OrdinalIgnoreCase))
                sb.AppendLine("Repository last error:").AppendLine(repoErr.Trim()).AppendLine();
        }
        try
        {
            var match = AgentEventLog.ReadRecent(2000)
                .Where(e => e.Level == BsafeEventLevel.Error || e.Level == BsafeEventLevel.Warning)
                .Where(e => string.IsNullOrEmpty(planName) ||
                            string.Equals(e.PlanName, planName, StringComparison.OrdinalIgnoreCase))
                .OrderByDescending(e => e.Time)
                .FirstOrDefault();
            if (match != null)
            {
                sb.AppendLine("Most recent logged failure (" +
                              (match.Time == DateTime.MinValue ? "?" : match.Time.ToString("g")) + "):");
                if (!string.IsNullOrWhiteSpace(match.Title)) sb.AppendLine(match.Title);
                if (!string.IsNullOrWhiteSpace(match.Detail)) sb.AppendLine(match.Detail);
                if (!string.IsNullOrWhiteSpace(match.OutputExcerpt))
                    sb.AppendLine().AppendLine("Log excerpt:").AppendLine(match.OutputExcerpt);
                if (!string.IsNullOrWhiteSpace(match.Suggestion))
                    sb.AppendLine().AppendLine("Suggested fix: " + match.Suggestion);
            }
        }
        catch { }

        var text = sb.ToString().Trim();
        if (text.Length == 0) text = "No error detail was recorded for this plan.";

        var box = new TextBox
        {
            Text = text,
            IsReadOnly = true,
            TextWrapping = TextWrapping.Wrap,
            AcceptsReturn = true,
            VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
            BorderThickness = new Thickness(0),
            Margin = new Thickness(14),
            FontSize = 12,
            Background = new SolidColorBrush(System.Windows.Media.Color.FromRgb(24, 28, 48)),
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromRgb(220, 225, 240))
        };
        var win = new Window
        {
            Title = string.IsNullOrWhiteSpace(planName) ? "Backup failure detail" : $"Backup failure: {planName}",
            Width = 600,
            Height = 420,
            WindowStartupLocation = WindowStartupLocation.CenterOwner,
            Owner = this,
            ShowInTaskbar = false,
            Background = new SolidColorBrush(System.Windows.Media.Color.FromRgb(16, 18, 36)),
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromRgb(220, 225, 240)),
            Content = box
        };
        win.ShowDialog();
    }

    /// <summary>Describes a single plan-list cell: text plus optional colour, tooltip, and click action.</summary>
    private sealed class PlanCell
    {
        public PlanCell(string text) { Text = text; }
        public string Text;
        public System.Windows.Media.Brush? Foreground;
        public string? Tooltip;
        public Action? OnClick;
    }

    private UIElement CreatePlanListRow(PlanCell[] cells, bool header, int planIndex = -1, string? planRepo = null, string? planName = null)
    {
        var lastCol = PlanListColumnWidths.Length - 1;
        var actionCol = PlanListColumnWidths.Length;
        var grid = new Grid();
        for (var i = 0; i < PlanListColumnWidths.Length; i++)
        {
            var cd = new ColumnDefinition { Width = PlanListColumnWidths[i] };
            if (i == lastCol) cd.MinWidth = PlanListScheduleMinWidth;
            grid.ColumnDefinitions.Add(cd);
        }
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        var muted = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 130, 140, 170));
        var body = new SolidColorBrush(System.Windows.Media.Color.FromArgb(220, 200, 210, 230));
        var cellMargin = new Thickness(4, 4, 8, 4);

        if (planIndex >= 0)
        {
            var dataGrid = new Grid();
            for (var i = 0; i < PlanListColumnWidths.Length; i++)
            {
                var cd = new ColumnDefinition { Width = PlanListColumnWidths[i] };
                if (i == lastCol) cd.MinWidth = PlanListScheduleMinWidth;
                dataGrid.ColumnDefinitions.Add(cd);
            }
            for (var c = 0; c < cells.Length; c++)
            {
                var cell = cells[c];
                var tb = new TextBlock
                {
                    Text = cell.Text,
                    FontSize = 11,
                    Foreground = cell.Foreground ?? body,
                    TextTrimming = TextTrimming.CharacterEllipsis,
                    Margin = cellMargin,
                    HorizontalAlignment = System.Windows.HorizontalAlignment.Left,
                    VerticalAlignment = System.Windows.VerticalAlignment.Center
                };
                if (!string.IsNullOrWhiteSpace(cell.Tooltip)) tb.ToolTip = cell.Tooltip;
                if (cell.OnClick != null)
                {
                    // A clickable cell (e.g. the Reason link). Wrap it so the whole
                    // cell area is hit-testable, and stop the click from also toggling
                    // the row selection underneath.
                    tb.TextDecorations = TextDecorations.Underline;
                    var clickBorder = new Border
                    {
                        Child = tb,
                        Background = new SolidColorBrush(System.Windows.Media.Colors.Transparent),
                        Cursor = System.Windows.Input.Cursors.Hand
                    };
                    var action = cell.OnClick;
                    clickBorder.MouseLeftButtonDown += (_, e) => { e.Handled = true; action(); };
                    Grid.SetColumn(clickBorder, c);
                    dataGrid.Children.Add(clickBorder);
                }
                else
                {
                    Grid.SetColumn(tb, c);
                    dataGrid.Children.Add(tb);
                }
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
            Grid.SetColumnSpan(dataBorder, actionCol);
            grid.Children.Add(dataBorder);

            var btnPanel = new StackPanel { Orientation = Orientation.Horizontal };
            var runBtn = CreateIconButton("\uE768", "Run backup");
            runBtn.Click += (_, _) => { _selectedPlanIndex = planIndex; _ = RunSelectedPlanWithProgressAsync(); };
            var editBtn = CreateIconButton("\uE70F", "Edit plan");
            editBtn.Click += (_, _) =>
            {
                _editingPlanIndex = planIndex;
                _selectedPlanIndex = planIndex;
                PopulateFormFromPlanIndex(planIndex);
                _editingPlanOriginalName = _planNameBox.Text;
                _planNameBox.IsReadOnly = true;
                ShowPlanFormView();
            };
            var delBtn = CreateIconButton("\uE74D", "Delete plan");
            var repo = planRepo ?? "";
            var name = planName ?? "";
            delBtn.Click += (_, _) => { _ = DeletePlanByIdentityAsync(repo, name); };
            btnPanel.Children.Add(runBtn);
            btnPanel.Children.Add(editBtn);
            btnPanel.Children.Add(delBtn);
            Grid.SetColumn(btnPanel, actionCol);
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
            var cell = cells[c];
            var tb = new TextBlock
            {
                Text = cell.Text,
                FontSize = 11,
                Foreground = header ? muted : (cell.Foreground ?? body),
                FontWeight = header ? FontWeights.SemiBold : FontWeights.Normal,
                TextTrimming = TextTrimming.CharacterEllipsis,
                Margin = cellMargin,
                HorizontalAlignment = System.Windows.HorizontalAlignment.Left,
                VerticalAlignment = System.Windows.VerticalAlignment.Center
            };
            if (!string.IsNullOrWhiteSpace(cell.Tooltip)) tb.ToolTip = cell.Tooltip;
            Grid.SetColumn(tb, c);
            grid.Children.Add(tb);
        }
        return grid;
    }

    private void UpdateEncryptPasswordValidationMessage()
    {
        if (_planEncryptValidationMessage == null) return;
        // Defense-in-depth: events on _planEncryptCheck / _planEncryptPassword can theoretically
        // fire during MainWindow ctor (template-applied default values, attached-property
        // initializers, etc.) BEFORE _backupFlow is constructed in BuildBackupSection. Hitting
        // UpdateBackupWizardFooter() in that window NRE-s the whole app on startup. Bail out
        // cleanly until the wizard chrome is wired up; the next user-initiated event or the
        // ClearPlanForm() call from the section-show path will run this end-to-end.
        if (_backupFlow == null) return;
        if (_planEncryptCheck.IsChecked != true)
        {
            // Encryption off: advisory amber line (kept from the "do not fail when not encrypted" change),
            // and the dedicated perf-warning block is hidden because it is irrelevant.
            _planEncryptPerfWarning.Visibility = Visibility.Collapsed;
            _planEncryptValidationMessage.Visibility = Visibility.Visible;
            _planEncryptValidationMessage.Text =
                "Backups for this plan will be stored unencrypted at rest. Encryption is recommended for offsite destinations; you can change this later by editing the plan.";
            _planEncryptValidationMessage.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 230, 170, 90));
            UpdateBackupWizardFooter();
            return;
        }
        // Encryption on: surface the cost / trade-off warning above the password input
        // so the operator makes an informed choice (and is nudged toward securing the
        // destination instead, when that is an option).
        _planEncryptPerfWarning.Visibility = Visibility.Visible;
        _planEncryptValidationMessage.Visibility = Visibility.Visible;
        _planEncryptValidationMessage.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 180, 200, 220));
        var pw = _planEncryptPassword.Password ?? "";
        if (pw.Length == 0)
            _planEncryptValidationMessage.Text = "Enter a password to store for scheduled backups (optional; leave empty to use Credential Manager only).";
        else if (pw.Length < MinEncryptionPasswordLength)
            _planEncryptValidationMessage.Text = "Encryption password must be at least 8 characters. Save will not store the password until this is met.";
        else
            _planEncryptValidationMessage.Text = "Password meets requirements and can be saved.";
        UpdateBackupWizardFooter();
    }

    private void ClearPlanForm()
    {
        _backupFlow.SetPlanWizardSubStep(0);
        PopulateVolumeCombo();
        _planNameBox.Text = "";
        _planNameBox.IsReadOnly = false;
        _editingPlanOriginalName = null;
        _planTypeBox.SelectedIndex = 0;
        _planDaysBox.Text = "7";
        _planEncryptCheck.IsChecked = false;
        _planIncludeTransientCheck.IsChecked = false;
        _planEncryptPassword.Password = "";
        UpdateEncryptPasswordValidationMessage();
        ClearVolumeSelection();
        ParseScheduleIntoForm("");
        UpdatePlanFormPagesVisibility();
        UpdateBackupWizardFooter();
    }

    private void ClearVolumeSelection()
    {
        _selectedVolumes.Clear();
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
        _planDaysBox.Text = p.GetValueOrDefault("keepDays", "7");
        var enc = p.GetValueOrDefault("encrypt", "");
        _planEncryptCheck.IsChecked = IsPlanEncryptedValue(enc);
        var includeTransient = p.GetValueOrDefault("include_transient", p.GetValueOrDefault("includeTransient", ""));
        _planIncludeTransientCheck.IsChecked =
            string.Equals(includeTransient, "1", StringComparison.OrdinalIgnoreCase) ||
            string.Equals(includeTransient, "true", StringComparison.OrdinalIgnoreCase) ||
            string.Equals(includeTransient, "yes", StringComparison.OrdinalIgnoreCase);
        _planEncryptPassword.Password = "";
        UpdateEncryptPasswordValidationMessage();
        var scheduleTime = p.GetValueOrDefault("time", "");
        if (string.IsNullOrWhiteSpace(scheduleTime)) scheduleTime = p.GetValueOrDefault("scheduleTimeUtc", "");
        ParseScheduleIntoForm(scheduleTime);
        _suppressPlanTypeVolumeSync = true;
        try
        {
            var type = p.GetValueOrDefault("type", "incremental");
            for (var i = 0; i < _planTypeBox.Items.Count; i++)
            {
                if (_planTypeBox.Items[i] is ComboBoxItem item &&
                    string.Equals(item.Content?.ToString(), type, StringComparison.OrdinalIgnoreCase))
                {
                    _planTypeBox.SelectedIndex = i;
                    break;
                }
            }
            PopulateVolumeFromPlan(p.GetValueOrDefault("volume", ""));
        }
        finally
        {
            _suppressPlanTypeVolumeSync = false;
        }
    }

    private void PopulateVolumeFromPlan(string volumeValue)
    {
        ClearVolumeSelection();
        if (string.IsNullOrWhiteSpace(volumeValue)) return;
        foreach (var part in volumeValue.Split(',', StringSplitOptions.RemoveEmptyEntries))
        {
            var v = part.Trim();
            if (string.IsNullOrEmpty(v)) continue;
            if (v.StartsWith("disk:", StringComparison.OrdinalIgnoreCase))
            {
                if (!_selectedVolumes.Contains(v, StringComparer.OrdinalIgnoreCase))
                    _selectedVolumes.Add(v);
            }
            else if (!_selectedVolumes.Contains(v, StringComparer.OrdinalIgnoreCase))
            {
                _selectedVolumes.Add(v);
            }
        }
        RefreshVolumeList();
    }

    private void ParseScheduleIntoForm(string schedule)
    {
        _suppressEveryDaySync = true;
        try
        {
            _scheduleDayMon.IsChecked = false;
            _scheduleDayTue.IsChecked = false;
            _scheduleDayWed.IsChecked = false;
            _scheduleDayThu.IsChecked = false;
            _scheduleDayFri.IsChecked = false;
            _scheduleDaySat.IsChecked = false;
            _scheduleDaySun.IsChecked = false;
            _scheduleDayEvery.IsChecked = false;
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
                _scheduleDayEvery.IsChecked = _scheduleDayMon.IsChecked == true && _scheduleDayTue.IsChecked == true &&
                                              _scheduleDayWed.IsChecked == true && _scheduleDayThu.IsChecked == true &&
                                              _scheduleDayFri.IsChecked == true && _scheduleDaySat.IsChecked == true &&
                                              _scheduleDaySun.IsChecked == true;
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
        finally
        {
            _suppressEveryDaySync = false;
            UpdateBackupWizardFooter();
        }
    }

    private async Task SavePlanAsync()
    {
        if (!RequireLicense("Save plan")) return;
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
                    ? "Add at least one location under Backup > Locations (same UNC or folder as your existing backup repository), then try again."
                    : "Select a location from the list (or add one under Locations first).";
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
                var hasDisk = vol.Split(',', StringSplitOptions.RemoveEmptyEntries)
                    .Any(p => p.Trim().StartsWith("disk:", StringComparison.OrdinalIgnoreCase));
                if (!hasDisk)
                {
                    var msg = "bare_metal plan requires at least one physical disk in Volumes and Disks (not a drive letter).";
                    _statusText.Text = msg;
                    AppendOutput($"[{DateTime.Now:T}] [plan] {msg}");
                    ShowFeedbackOnDispatcher(msg, true);
                    return;
                }
            }
            if (_editingPlanIndex >= 0 && !string.IsNullOrWhiteSpace(_editingPlanOriginalName))
                fields["name"] = _editingPlanOriginalName;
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
                await LoadDestinationsAsync();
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
                    AppendOutput($"[{DateTime.Now:T}] [plan] For UNC: open Locations, select this location, enter username and password, click Save, then try saving the plan again.");
            }
        }
        catch (Exception ex)
        {
            AppendOutput($"[{DateTime.Now:T}] [plan] ERROR: {ex.Message}");
            _statusText.Text = "Save failed: " + ex.Message;
            ShowFeedbackOnDispatcher("Plan save failed: " + ex.Message, true);
        }
    }

    private static string? FirstNonEmptyLine(string text)
    {
        if (string.IsNullOrWhiteSpace(text)) return null;
        foreach (var line in text.Split(new[] { '\r', '\n' }, StringSplitOptions.RemoveEmptyEntries))
        {
            var trimmed = line.Trim();
            if (!string.IsNullOrWhiteSpace(trimmed)) return trimmed;
        }
        return null;
    }
}
