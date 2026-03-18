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

public partial class MainWindow
{
    private readonly TextBox _planRepoBox = new(); // set from selected destination in Add Plan
    private readonly ComboBox _addPlanDestinationCombo = new() { MinWidth = 220 };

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

    private Button? _listPlansBtn;
    private Button? _addPlanBtn;

    private readonly Dictionary<string, Dictionary<string, string>> _repoStatusByPath = new(StringComparer.OrdinalIgnoreCase);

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
                        if (!RequireLicense("Backup")) return;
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
            int pct = int.TryParse(pctStr, out var v) && v >= 0 && v <= 100 ? v : 0;
            ulong bytesProcessed = ulong.TryParse(GetField(resp, "bytesProcessed"), out var bp) ? bp : 0;
            ulong bytesTotal = ulong.TryParse(GetField(resp, "bytesTotal"), out var bt) ? bt : 0;
            ulong etaSec = ulong.TryParse(GetField(resp, "etaSec"), out var es) ? es : 0;
            ulong elapsedSec = ulong.TryParse(GetField(resp, "elapsedSec"), out var els) ? els : 0;
            var phaseLabelPlan = string.IsNullOrWhiteSpace(planName) ? $"{op} {GetPhaseDisplayName(phase)}" : $"{planName}: {GetPhaseDisplayName(phase)}";
            var detail = FormatProgressDetail(pct, bytesProcessed, bytesTotal, etaSec, elapsedSec);

            await Dispatcher.InvokeAsync(() =>
            {
                var isBackupOp = string.IsNullOrEmpty(op) || op.Contains("backup", StringComparison.OrdinalIgnoreCase);
                if ((string.Equals(state, "running", StringComparison.OrdinalIgnoreCase) || string.Equals(state, "paused", StringComparison.OrdinalIgnoreCase)) && isBackupOp)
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
                var isBackupOp = string.IsNullOrEmpty(op) || op.Contains("backup", StringComparison.OrdinalIgnoreCase);
                if (!isBackupOp)
                {
                    _planProgressTimer?.Stop();
                    _planProgressTimer = null;
                    _planRunInProgress = false;
                    UpdatePlanControlStripState(false);
                    if (_planListPlayBtn != null) _planListPlayBtn.IsEnabled = true;
                    if (_planListProgressBar != null) { _planListProgressBar.Visibility = Visibility.Collapsed; _planListProgressBar.IsIndeterminate = false; }
                    if (_planListProgressText != null) _planListProgressText.Visibility = Visibility.Collapsed;
                    return;
                }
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

    private UIElement CreatePlanListRow(string[] cells, bool header, int planIndex = -1)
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
            editBtn.Click += (_, _) => { _editingPlanIndex = planIndex; _selectedPlanIndex = planIndex; PopulateFormFromPlanIndex(planIndex); ShowPlanFormView(); };
            var delBtn = CreateIconButton("\uE74D", "Delete plan");
            var idx = planIndex;
            delBtn.Click += (_, _) => { _ = DeletePlanAtIndexAsync(idx); };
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
}
