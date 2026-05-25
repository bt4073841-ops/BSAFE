using System.Diagnostics;
using System.IO;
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
    private bool _planWholeDisk = false;
    private int _planDiskIndex = 0;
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
        _planTypeBox.SelectionChanged += (_, _) => UpdateBackupWizardFooter();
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
        backupContentGrid.RowDefinitions.Add(new RowDefinition { Height = new GridLength(1, GridUnitType.Star), MinHeight = 0 });
        void AddBackupLayer(UIElement layer)
        {
            Grid.SetRow(layer, 0);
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

    private void ShowPlanFormView() => _backupFlow.EnterPlanForm();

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
            if (string.IsNullOrWhiteSpace(vol) || !vol.StartsWith("disk:", StringComparison.OrdinalIgnoreCase))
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
        if (_planWholeDisk)
            return $"disk:{_planDiskIndex}";
        var vols = _selectedVolumes.Where(v => !v.StartsWith("disk:")).ToList();
        return string.Join(",", vols);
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

    private static double? GetExactProgressPct(int progressPct, ulong bytesProcessed, ulong bytesTotal, int diskVolCount, int diskVolIndex)
    {
        if (bytesTotal > 0)
        {
            double volPct = Math.Clamp((double)bytesProcessed * 100.0 / bytesTotal, 0.0, 100.0);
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
            var diskVolLabel = GetField(resp, "diskVolLabel") ?? "";
            var phaseLabel = GetPhaseDisplayName(phase);
            if (diskVolCount > 1 && diskVolIndex > 0 && !string.IsNullOrEmpty(diskVolLabel))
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
                    double? exactPct = GetExactProgressPct(pct, bytesProcessed, bytesTotal, diskVolCount, diskVolIndex);
                    var detailForDisplay = FormatProgressDetail(displayPct, exactPct, bytesProcessed, bytesTotal, etaSec, elapsedSec);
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
                                p["last_result"] = status;
                            else
                                p["last_result"] = "-";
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
                    ShowFeedbackOnDispatcher("No plans were found for the current locations. If this is a UNC path, confirm credentials and access.", false, 8, infoStyle: true);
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
                _busyRing.IsIndeterminate = false;
                _operationRunning = false;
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
            AppendOutput($"[{DateTime.Now:T}] [plan_delete] {(ok ? "OK" : "ERROR")} {message}");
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

    private void ShowPlanListLoading(string message = "Loading backup plans...")
    {
        _planListHost.Children.Clear();
        var row = new StackPanel
        {
            Orientation = Orientation.Horizontal,
            Margin = new Thickness(8, 14, 8, 14),
            Children =
            {
                new ProgressBar
                {
                    Width = 18, Height = 18,
                    IsIndeterminate = true,
                    Margin = new Thickness(0, 0, 10, 0)
                },
                new TextBlock
                {
                    Text = message,
                    FontSize = 12,
                    VerticalAlignment = VerticalAlignment.Center,
                    Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 130, 140, 170))
                }
            }
        };
        _planListHost.Children.Add(row);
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
        var header = CreatePlanListRow(new[] { "Name", "Type", "Last Status", "Snapshots", "Retention", "Schedule" }, true);
        _planListHost.Children.Add(header);
        for (var i = 0; i < _planListData.Count; i++)
        {
            var p = _planListData[i];
            var name = p.GetValueOrDefault("name", "-");
            var type = p.GetValueOrDefault("type", "-");
            var schedLast = p.GetValueOrDefault("last_result", "-");
            var repo = p.GetValueOrDefault("repo", "");
            var snapshots = "-";
            var status = schedLast;
            if (!string.IsNullOrWhiteSpace(repo) && _repoStatusByPath.TryGetValue(repo, out var repoStatus))
            {
                snapshots = (type == "bare_metal")
                    ? repoStatus.GetValueOrDefault("DISK_MANIFEST_COUNT", repoStatus.GetValueOrDefault("MANIFEST_COUNT", "-"))
                    : repoStatus.GetValueOrDefault("MANIFEST_COUNT", "-");
                var lastFinished = repoStatus.GetValueOrDefault("LAST_FINISHED", "");
                var lastResult = repoStatus.GetValueOrDefault("LAST_RESULT", "");
                var schedKnown = !string.IsNullOrWhiteSpace(schedLast) && schedLast != "-" && schedLast != "never";
                if (schedKnown)
                {
                    status = schedLast;
                    if (!string.IsNullOrWhiteSpace(lastFinished))
                        status = status + " | " + FormatShortDate(lastFinished);
                }
                else if (!string.IsNullOrWhiteSpace(lastResult))
                {
                    // e.g. service restart after upgrade: in-memory scheduler history is empty; bsafe.bst still has last run.
                    status = lastResult;
                    if (!string.IsNullOrWhiteSpace(lastFinished))
                        status = status + " | " + FormatShortDate(lastFinished);
                }
                else if (string.IsNullOrWhiteSpace(schedLast) || schedLast == "-" || schedLast == "never")
                    status = "created";
            }
            else if (string.IsNullOrWhiteSpace(schedLast) || schedLast == "-" || schedLast == "never")
                status = "created";
            var keepDays = p.GetValueOrDefault("keepDays", p.GetValueOrDefault("keep_days", "")).Trim();
            var retention = string.IsNullOrWhiteSpace(keepDays) ? "-" : (int.TryParse(keepDays, out var d) ? $"{d} days" : keepDays);
            var scheduleStr = p.GetValueOrDefault("time", "");
            if (string.IsNullOrWhiteSpace(scheduleStr)) scheduleStr = p.GetValueOrDefault("scheduleTimeUtc", "");
            var schedule = FormatScheduleDisplay(scheduleStr);
            var row = CreatePlanListRow(new[] { name, type, status, snapshots, retention, schedule }, false, i, repo, name);
            _planListHost.Children.Add(row);
        }

    }

    private UIElement CreatePlanListRow(string[] cells, bool header, int planIndex = -1, string? planRepo = null, string? planName = null)
    {
        var grid = new Grid();
        for (var i = 0; i < PlanListColumnWidths.Length; i++)
        {
            var cd = new ColumnDefinition { Width = PlanListColumnWidths[i] };
            if (i == 5) cd.MinWidth = PlanListScheduleMinWidth;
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
                if (i == 5) cd.MinWidth = PlanListScheduleMinWidth;
                dataGrid.ColumnDefinitions.Add(cd);
            }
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
            Grid.SetColumn(btnPanel, 6);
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
                    ? "Add at least one location under Backup > Locations, then try again."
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
                if (string.IsNullOrWhiteSpace(vol) || !vol.StartsWith("disk:", StringComparison.OrdinalIgnoreCase))
                {
                    var msg = "bare_metal plan requires selecting a disk in Volume (not a volume letter).";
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
}
