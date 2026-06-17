using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.Threading;
using System.IO;
using System.Text;
using System.Text.Json;
using System.Text.RegularExpressions;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Data;
using System.Windows.Input;
using System.Windows.Interop;
using System.Windows.Media;
using System.Windows.Media.Animation;
using System.Windows.Threading;
using WinForms = System.Windows.Forms;
using Button = System.Windows.Controls.Button;
using TextBox = System.Windows.Controls.TextBox;
using ComboBox = System.Windows.Controls.ComboBox;
using CheckBox = System.Windows.Controls.CheckBox;
using ListView = System.Windows.Controls.ListView;
using ListViewItem = System.Windows.Controls.ListViewItem;
using Binding = System.Windows.Data.Binding;
using Control = System.Windows.Controls.Control;
using Cursors = System.Windows.Input.Cursors;
using Orientation = System.Windows.Controls.Orientation;
using FontFamily = System.Windows.Media.FontFamily;
using Run = System.Windows.Documents.Run;

namespace bsafe_ui;

public partial class MainWindow
{
    // ── Recover data model ────────────────────────────────────────────

    private record SnapshotEntry(string Filename, DateTime Timestamp, string Machine,
        string Volume, string Mode, string FileSystem, ulong SizeBytes, ulong BackupSizeBytes, bool IsDisk,
        int VolumeCount = 0, string VolumesCsv = "");

    private sealed class SnapshotDisplayItem
    {
        public string DateTimeText { get; init; } = "";
        public string Volume { get; init; } = "";
        public string Type { get; init; } = "";
        public string SourceSize { get; init; } = "";
        public string BackupSize { get; init; } = "";
        public string Machine { get; init; } = "";
        public SnapshotEntry? Entry { get; init; }
    }

    private sealed class DiskDisplayItem
    {
        public string DiskId { get; init; } = "";
        public string Model { get; init; } = "";
        public string SizeText { get; init; } = "";
        public string Partitions { get; init; } = "";
        public string Status { get; init; } = "";
        public int DiskIndex { get; init; } = -1;
    }

    // ── Recover fields ────────────────────────────────────────────────

    private StackPanel? _recoverStep1;
    private Grid? _recoverStep1b;
    private Grid? _recoverStep2;
    private StackPanel? _recoverStep3;
    private StackPanel? _recoverStep3a;
    private TextBlock? _recoverBreadcrumb;
    private Button? _recoverSnapshotSecondaryBtn;
    private Button? _recoverWizardBackBtn;
    private Button? _recoverWizardNextBtn;

    private const string RecoverActionBrowse = "browse";
    private const string RecoverActionImage = "image";
    private const string RecoverActionBareMetal = "bare_metal";
    private string _recoverChosenAction = "";
    private RestoreCancelSession? _restoreCancelSession;

    // Step 2: open backup (browse bsafe.bst / snapshot)
    private TextBox? _recoverRepoPathBox;
    /// <summary>When set, after listing snapshots we select the row with this manifest filename (.bsm/.bdm).</summary>
    private string? _recoverManifestToSelect;

    private Border? _recoverBackupSummaryPanel;
    private TextBlock? _recoverBackupSummaryText;

    /// <summary>Optional UNC credentials sent with each recover IPC / run_cli request (not stored as a backup destination).</summary>
    private readonly TextBox _recoverUncUser = new() { MinWidth = 260 };
    private readonly PasswordBox _recoverUncPassword = new();

    private PasswordBox _recoverEncryptPassword = new();
    private Border? _recoverEncryptPanel;
    private TextBlock? _recoverEncryptMessage;
    private TextBlock? _recoverStoredKeyNote;

    // Offline-escrow inputs for PE recovery.
    //
    // The agent can publish a recovery_kit.txt + .bsescrow pair so an operator
    // can unlock an encrypted repo without ever knowing the repo passphrase.
    // The same triple (file, recovery password, optional binding-path override)
    // is forwarded to every CLI call that touches encrypted repo data
    // (repo-preview, list-disk-volumes, list, restore, get, etc.) via
    // AppendRecoverEscrowArgv / BuildRecoverEscrowCliSuffix.
    //
    // Binding-path override exists because the .bsescrow hash mixes in the
    // repo path the agent used at create time; when the operator restores
    // from a copy at a different mount point (USB vs original UNC) the wrap
    // key still decrypts the keymat but the binding check refuses. The
    // operator pastes the "Credential-normalized repo key" line from
    // recovery_kit.txt into this box. See repo_recovery_escrow.cpp.
    private readonly TextBox _recoverEscrowFilePath = new() { MinWidth = 320 };
    private PasswordBox _recoverEscrowPassword = new();
    private readonly TextBox _recoverEscrowBindingPathOverride = new() { MinWidth = 320 };
    private string _recoverSelectedRepo = "";
    private string? _recoverSelectedDest;

    /// <summary>Incremented on each new preview request and on summary clear; stale async completions must not touch the UI.</summary>
    private long _recoverSummarySeq;
    private long _recoverListSnapshotsSeq;

    // Step 3: snapshots
    private ListView? _recoverSnapshotList;
    private readonly List<SnapshotEntry> _recoverSnapshots = new();
    private SnapshotEntry? _recoverSelectedSnapshot;
    private TextBlock? _recoverStep2Desc;
    private Border? _recoverReviewSnapshotLoadingOverlay;
    private RotateTransform? _recoverReviewSpinnerRotate;

    // Step 3a - Image restore
    private ComboBox _recoverImgFormat = new() { Width = 200 };
    private TextBox _recoverImgOutPath = new() { Width = 320 };
    private CheckBox _recoverImgBootable = new();
    private CheckBox _recoverImgWrapDisk = new();
    private TextBox _recoverImgOutSize = new() { Width = 100 };
    private ComboBox _recoverImgSizeUnit = new() { Width = 60 };
    private TextBox _recoverImgExtraFree = new() { Width = 100 };
    private ComboBox _recoverImgFreeUnit = new() { Width = 60 };
    private CheckBox _recoverImgDhr = new();
    private TextBox _recoverImgDriverPath = new() { Width = 260 };
    private CheckBox _recoverImgBestEffort = new();
    private TextBox _recoverImgWorkers = new() { Width = 60 };
    private CheckBox _recoverImgPackOrder = new();
    private CheckBox _recoverImgRebootAfter = new();
    private TextBlock? _recoverStep3aDesc;

    // Step 3b - Bare metal recovery
    private Grid? _recoverStep3b;
    private ListView? _recoverBmDiskList;
    private TextBlock? _recoverStep3bDesc;
    private CheckBox _recoverBmDhr = new();
    private TextBox _recoverBmDriverPath = new() { Width = 260 };
    private CheckBox _recoverBmBestEffort = new();
    private TextBox _recoverBmWorkers = new() { Width = 60 };
    private CheckBox _recoverBmPackOrder = new();
    private TextBox _recoverBmExtraFree = new() { Width = 100 };
    private ComboBox _recoverBmFreeUnit = new() { Width = 60 };
    private CheckBox _recoverBmBoot = new();
    private CheckBox _recoverBmRebootAfter = new();
    private int _recoverBmSelectedDisk = -1;

    /// <summary>WinPE restore: parse <c>bsafe --telemetry</c> lines and drive the global progress bar (stdout is otherwise buffered until exit).</summary>
    private ulong _winPeRestoreTelemetryEtaSec;
    private ulong _winPeRestoreTelemetryElapsedSec;
    private DateTime _winPeRestoreLastProgressUiUtc;

    // Step 6 - Disk volume picker (individual volume from disk snapshot)
    private Grid? _recoverStep6;
    private ListView? _recoverDiskVolList;
    private SnapshotEntry? _recoverOriginalDiskSnapshot;

    // ═══════════════════════════════════════════════════════════════════
    //  Recover section UI
    // ═══════════════════════════════════════════════════════════════════

    private UIElement BuildRecoverSection()
    {
        var grid = new Grid();
        grid.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        grid.RowDefinitions.Add(new RowDefinition { Height = new GridLength(1, GridUnitType.Star), MinHeight = 0 });
        grid.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });

        _recoverBreadcrumb = new TextBlock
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
            Child = _recoverBreadcrumb
        };
        Grid.SetRow(breadcrumbBar, 0);
        grid.Children.Add(breadcrumbBar);

        _recoverStep3 = BuildRecoverStep3();
        _recoverStep1 = BuildRecoverStep1();
        _recoverStep1b = BuildRecoverReviewBackupStep();
        _recoverStep2 = BuildRecoverStep2();
        _recoverStep3a = BuildRecoverStep3a();
        _recoverStep3b = BuildRecoverStep3b();
        _recoverStep6 = BuildRecoverStep6();

        var stepHost = new Grid { MinHeight = 0 };
        void AddRecoverStep(UIElement step)
        {
            Grid.SetRow(step, 0);
            Grid.SetColumn(step, 0);
            if (step is FrameworkElement fe)
                fe.VerticalAlignment = VerticalAlignment.Stretch;
            stepHost.Children.Add(step);
        }

        AddRecoverStep(_recoverStep3);
        AddRecoverStep(_recoverStep1);
        AddRecoverStep(_recoverStep1b);
        AddRecoverStep(_recoverStep2);
        AddRecoverStep(_recoverStep3a);
        AddRecoverStep(_recoverStep3b);
        AddRecoverStep(_recoverStep6);

        Grid.SetRow(stepHost, 1);
        grid.Children.Add(stepHost);

        _recoverWizardBackBtn = BtnSub("\u2039 Back", (_, _) => RecoverWizardBack());
        _recoverWizardNextBtn = CreateBlueAccentButton("Next \u203A");
        _recoverWizardNextBtn.Click += async (_, _) => await RecoverWizardNextAsync();
        _recoverWizardBackBtn.Margin = new Thickness(0, 0, 8, 0);

        var footerButtons = new StackPanel
        {
            Orientation = Orientation.Horizontal,
            HorizontalAlignment = System.Windows.HorizontalAlignment.Right
        };
        footerButtons.Children.Add(_recoverWizardBackBtn);
        footerButtons.Children.Add(_recoverWizardNextBtn);

        var footerBar = new Border
        {
            Padding = new Thickness(12, 10, 12, 10),
            Margin = new Thickness(0, 8, 0, 0),
            Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 22, 25, 48)),
            CornerRadius = new CornerRadius(8),
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(30, 70, 82, 150)),
            BorderThickness = new Thickness(1),
            Child = footerButtons
        };
        Grid.SetRow(footerBar, 2);
        grid.Children.Add(footerBar);

        try
        {
            var chkStyle = (Style)FindResource("EncryptCheckBoxStyle");
            foreach (var chk in new[] { _recoverImgBootable, _recoverImgWrapDisk, _recoverImgDhr, _recoverImgBestEffort, _recoverImgPackOrder, _recoverImgRebootAfter, _recoverBmDhr, _recoverBmBestEffort, _recoverBmPackOrder, _recoverBmBoot, _recoverBmRebootAfter })
                chk.Style = chkStyle;
        }
        catch { /* style may not be available in all configurations */ }

        _recoverImgFormat.Items.Add(new ComboBoxItem { Content = "VHDX (dynamic)", Tag = "vhdx-dynamic" });
        _recoverImgFormat.Items.Add(new ComboBoxItem { Content = "VHD (dynamic)", Tag = "vhd-dynamic" });
        _recoverImgFormat.Items.Add(new ComboBoxItem { Content = "VHDX (fixed)", Tag = "vhdx" });
        _recoverImgFormat.Items.Add(new ComboBoxItem { Content = "VHD (fixed)", Tag = "vhd" });
        _recoverImgFormat.Items.Add(new ComboBoxItem { Content = "IMG / raw", Tag = "img" });
        _recoverImgFormat.Items.Add(new ComboBoxItem { Content = "WIM", Tag = "wim" });
        if (_recoverImgFormat.Items.Count > 0) _recoverImgFormat.SelectedIndex = 0;

        foreach (var combo in new[] { _recoverImgSizeUnit, _recoverImgFreeUnit, _recoverBmFreeUnit })
        {
            combo.Items.Add(new ComboBoxItem { Content = "GB" });
            combo.Items.Add(new ComboBoxItem { Content = "TB" });
            combo.Items.Add(new ComboBoxItem { Content = "MB" });
            combo.SelectedIndex = 0;
        }

        _recoverFlow = new RecoverWizardCoordinator(this, new RecoverWizardOperations(this));
        _recoverFlow.ShowStep(1);
        return grid;
    }

    private void ShowRecoverStep(int step) => _recoverFlow.ShowStep(step);

    private void RecoverWizardBack() => _recoverFlow.GoBack();

    private async Task RecoverWizardNextAsync() => await _recoverFlow.GoPrimaryAsync();

    private void UpdateRecoverWizardFooter() => _recoverFlow.RefreshChrome();

    private void RecoverWizardCompleteVolumePick()
    {
        if (_recoverDiskVolList?.SelectedItem is not DiskVolumeDisplayItem item || item.Entry == null)
        {
            ShowFeedbackOnDispatcher("Select a volume to continue.", true);
            return;
        }

        var vol = item.Entry;
        _recoverSelectedSnapshot = new SnapshotEntry(
            vol.BsmFilename,
            _recoverOriginalDiskSnapshot?.Timestamp ?? DateTime.MinValue,
            _recoverOriginalDiskSnapshot?.Machine ?? "",
            vol.Volume, "", vol.FileSystem, vol.SizeBytes, vol.BackupSizeBytes, false);
        ContinueRecoverAfterVolumeSelection();
    }

    // ── Step 1: Action Selection ──────────────────────────────────────

    private StackPanel BuildRecoverStep3()
    {
        var sp = new StackPanel();

        sp.Children.Add(new TextBlock
        {
            Text = "Choose Recovery Action",
            FontSize = 16,
            FontWeight = FontWeights.SemiBold,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 240, 244, 248)),
            Margin = new Thickness(2, 0, 0, 4)
        });
        sp.Children.Add(new TextBlock
        {
            Text =
                "Start by choosing what you want to do. For browse, image restore, or bare metal, you will pick a backup location and snapshot. To create bootable WinPE recovery media, install BSAFE PE Builder on a PC with the Windows ADK (see product documentation).",
            FontSize = 12,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(170, 140, 150, 180)),
            Margin = new Thickness(2, 0, 0, 16),
            TextWrapping = TextWrapping.Wrap
        });

        var cardRow = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 0, 0, 16) };
        cardRow.Children.Add(CreateRecoverActionCard(
            "\uE8B7", "Browse Files",
            "Open a snapshot in the Repo Browser so you can explore folders and extract files.",
            true, () =>
            {
                _recoverChosenAction = RecoverActionBrowse;
                ShowRecoverStep(2);
            }));
        cardRow.Children.Add(CreateRecoverActionCard(
            "\uEDA2", "Restore to Image",
            "Recover a snapshot into a virtual disk image such as VHDX, VHD, IMG, or WIM.",
            true, () =>
            {
                _recoverChosenAction = RecoverActionImage;
                ShowRecoverStep(2);
            }));
        cardRow.Children.Add(CreateRecoverActionCard(
            "\uE977", "Bare Metal Recovery",
            "Restore a snapshot directly to a physical disk after you choose a target drive.",
            true, () =>
            {
                _recoverChosenAction = RecoverActionBareMetal;
                ShowRecoverStep(2);
            }));
        sp.Children.Add(cardRow);

        return sp;
    }

    // ── Step 2: Open backup (browse bsafe.bst / snapshot) ─

    private StackPanel BuildRecoverStep1()
    {
        var sp = new StackPanel();

        sp.Children.Add(new TextBlock
        {
            Text = "Open backup",
            FontSize = 16,
            FontWeight = FontWeights.SemiBold,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 240, 244, 248)),
            Margin = new Thickness(2, 0, 0, 4)
        });
        sp.Children.Add(new TextBlock
        {
            // BENDOC Task 6 phase 4: recovery hint mentions WinPE's
            // lack of Explorer + the Connect-to-share workflow;
            // standard agent assumes the service holds SMB creds.
            Text = BsafeUiMode.IsRecoveryMedia
                ? "WinPE does not include Windows Explorer. Type a UNC path (for example \\\\NAS\\Backups\\pc\\bsafe.bst, or \\\\192.168.1.10\\Backups\\... if the name does not resolve). Click Connect to SMB share: enter SMB user and password below, or leave both blank to try Windows' sign-in dialog (often missing in minimal PE; if nothing pops up, type credentials here). Then use Browse (classic picker) or Apply typed path. Mapped shares are reused by list and restore commands."
                : "Browse for bsafe.bst or a snapshot file; the repo path is filled in for you. For UNC shares, add SMB user and password below when the service needs explicit credentials.",
            FontSize = 12,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(170, 140, 150, 180)),
            Margin = new Thickness(2, 0, 0, 10),
            TextWrapping = TextWrapping.Wrap
        });

        // BENDOC Task 6 phase 4: SMB credentials + path entry +
        // action row differ between hosts. Recovery puts the
        // typed-path entry first (no Browse on bare WinPE), exposes
        // Connect-to-share + Apply-typed-path actions, and makes
        // the path box editable. Standard agent puts a Browse-based
        // action row first, treats the path field as read-only, and
        // pushes UNC credentials to the bottom because the service
        // usually owns them.
        if (BsafeUiMode.IsRecoveryMedia)
        {
            sp.Children.Add(WithTopMargin(Labeled("SMB user (optional; leave blank to use Windows sign-in prompt)", StyledInput(_recoverUncUser)), 2));
            sp.Children.Add(WithTopMargin(Labeled("SMB password (optional)", PasswordWithReveal(_recoverUncPassword)), 4));
            _recoverUncUser.LostFocus += RecoverUncFields_LostFocus;
            _recoverUncPassword.LostFocus += RecoverUncFields_LostFocus;

            _recoverRepoPathBox = new TextBox
            {
                IsReadOnly = false,
                ToolTip = "Examples: \\\\SERVER\\Share\\bsafe.bst, or \\\\SERVER\\Share\\repo\\manifests\\snap.bsm on the share.",
                MinHeight = 40,
                TextWrapping = TextWrapping.Wrap,
                VerticalContentAlignment = VerticalAlignment.Center
            };
            sp.Children.Add(WithTopMargin(Labeled("Backup path (UNC or local)", StyledInput(_recoverRepoPathBox)), 10));

            var peBrowseRow = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 0, 0, 0) };
            peBrowseRow.Children.Add(BtnSub("Connect to SMB share", (_, _) => OnRecoverPeConnectShareClick()));
            peBrowseRow.Children.Add(BtnSub("Browse for bsafe.bst...", (_, _) => OnBrowseRecoverBackupFile()));
            peBrowseRow.Children.Add(BtnSub("Apply typed path", (_, _) => OnApplyRecoverTypedPath()));
            peBrowseRow.Children.Add(BtnSub("Clear", (_, _) => ClearRecoverPickedRepo()));
            sp.Children.Add(WithTopMargin(peBrowseRow, 8));
        }
        else
        {
            var browseRow = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 0, 0, 0) };
            browseRow.Children.Add(BtnSub("Browse for bsafe.bst...", (_, _) => OnBrowseRecoverBackupFile()));
            browseRow.Children.Add(BtnSub("Clear", (_, _) => ClearRecoverPickedRepo()));
            sp.Children.Add(browseRow);

            _recoverRepoPathBox = new TextBox
            {
                IsReadOnly = true,
                ToolTip = "Set by Browse; shows the backup repo root.",
                MinHeight = 40,
                TextWrapping = TextWrapping.Wrap,
                VerticalContentAlignment = VerticalAlignment.Center
            };
            sp.Children.Add(WithTopMargin(Labeled("Selected path", StyledInput(_recoverRepoPathBox)), 8));

            sp.Children.Add(WithTopMargin(new TextBlock
            {
                Text = "UNC (optional): SMB credentials included with each recover request.",
                FontSize = 11,
                Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(150, 130, 140, 170)),
                Margin = new Thickness(2, 2, 0, 0),
                TextWrapping = TextWrapping.Wrap
            }, 6));
            sp.Children.Add(WithTopMargin(Labeled("SMB user (optional)", StyledInput(_recoverUncUser)), 4));
            sp.Children.Add(WithTopMargin(Labeled("SMB password (optional)", PasswordWithReveal(_recoverUncPassword)), 4));
            _recoverUncUser.LostFocus += RecoverUncFields_LostFocus;
            _recoverUncPassword.LostFocus += RecoverUncFields_LostFocus;
        }

        return sp;
    }

    private void RecoverUncFields_LostFocus(object? sender, RoutedEventArgs e)
    {
        if (_recoverFlow.CurrentStep != 2 || string.IsNullOrWhiteSpace(_recoverSelectedRepo))
            return;
        RefreshRecoverBackupSummaryAsync(_recoverSelectedRepo)
            .FireAndForget("recover: refresh backup summary on UNC lost focus");
    }

    // ── Step 3: Review backup summary (then Next loads snapshots) ───

    private Grid BuildRecoverReviewBackupStep()
    {
        var root = new Grid { Visibility = Visibility.Collapsed };
        var sp = new StackPanel();

        sp.Children.Add(new TextBlock
        {
            Text = "Review backup",
            FontSize = 16,
            FontWeight = FontWeights.SemiBold,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 240, 244, 248)),
            Margin = new Thickness(2, 0, 0, 4)
        });
        sp.Children.Add(new TextBlock
        {
            Text =
                "Confirm the path and summary below. Use Back to change the backup file or UNC credentials. When you are ready, click Next to load restore points.",
            FontSize = 12,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(170, 140, 150, 180)),
            Margin = new Thickness(2, 0, 0, 10),
            TextWrapping = TextWrapping.Wrap
        });

        _recoverBackupSummaryText = new TextBlock
        {
            Text = "",
            FontSize = 12,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(220, 200, 210, 230)),
            TextWrapping = TextWrapping.Wrap
        };
        _recoverBackupSummaryPanel = new Border
        {
            Visibility = Visibility.Collapsed,
            Padding = new Thickness(12),
            Margin = new Thickness(0, 6, 0, 0),
            CornerRadius = new CornerRadius(8),
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(60, 70, 82, 150)),
            BorderThickness = new Thickness(1),
            Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 26, 28, 52)),
            Child = _recoverBackupSummaryText
        };
        sp.Children.Add(_recoverBackupSummaryPanel);

        var encryptContent = new StackPanel();
        _recoverEncryptMessage = new TextBlock
        {
            Text = "Decryption password (for encrypted backup locations):",
            FontSize = 12,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 170, 180, 210)),
            Margin = new Thickness(0, 0, 0, 6),
            TextWrapping = TextWrapping.Wrap
        };
        encryptContent.Children.Add(_recoverEncryptMessage);
        encryptContent.Children.Add(PasswordWithReveal(_recoverEncryptPassword));
        _recoverStoredKeyNote = new TextBlock
        {
            Text = "",
            FontSize = 11,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 74, 222, 128)),
            Margin = new Thickness(0, 6, 0, 0),
            TextWrapping = TextWrapping.Wrap,
            Visibility = Visibility.Collapsed
        };
        encryptContent.Children.Add(_recoverStoredKeyNote);
        encryptContent.Children.Add(BuildRecoverEscrowSection());
        _recoverEncryptPanel = new Border
        {
            Visibility = Visibility.Visible,
            Padding = new Thickness(12),
            Margin = new Thickness(0, 0, 0, 0),
            CornerRadius = new CornerRadius(8),
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(60, 70, 82, 150)),
            BorderThickness = new Thickness(1),
            Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 22, 25, 48)),
            Child = encryptContent
        };
        var encExpander = new Expander
        {
            IsExpanded = false,
            Margin = new Thickness(0, 10, 0, 0),
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)),
            Header = new TextBlock
            {
                Text = "Decryption password (encrypted backups only)",
                FontSize = 12,
                FontWeight = FontWeights.SemiBold,
                Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230))
            },
            Content = _recoverEncryptPanel
        };
        sp.Children.Add(encExpander);

        root.Children.Add(sp);

        var loadingRow = new StackPanel
        {
            Orientation = Orientation.Horizontal,
            HorizontalAlignment = System.Windows.HorizontalAlignment.Center,
            VerticalAlignment = System.Windows.VerticalAlignment.Center
        };
        var spinnerIcon = new TextBlock
        {
            FontFamily = new FontFamily("Segoe MDL2 Assets"),
            FontSize = 22,
            Text = "\uE72C",
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 96, 165, 250)),
            VerticalAlignment = System.Windows.VerticalAlignment.Center,
            RenderTransformOrigin = new System.Windows.Point(0.5, 0.5)
        };
        _recoverReviewSpinnerRotate = new RotateTransform();
        spinnerIcon.RenderTransform = _recoverReviewSpinnerRotate;
        loadingRow.Children.Add(spinnerIcon);
        loadingRow.Children.Add(new TextBlock
        {
            Text = "Collecting snapshot list from the repository...",
            FontSize = 13,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(230, 200, 210, 230)),
            TextWrapping = TextWrapping.Wrap,
            VerticalAlignment = System.Windows.VerticalAlignment.Center,
            Margin = new Thickness(14, 0, 16, 0)
        });
        var loadingCenter = new Grid();
        loadingCenter.Children.Add(loadingRow);
        _recoverReviewSnapshotLoadingOverlay = new Border
        {
            Visibility = Visibility.Collapsed,
            Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(250, 14, 16, 28)),
            Padding = new Thickness(24, 28, 24, 28),
            Child = loadingCenter
        };
        root.Children.Add(_recoverReviewSnapshotLoadingOverlay);

        return root;
    }

    private void SetRecoverReviewSnapshotLoading(bool loading)
    {
        if (_recoverReviewSnapshotLoadingOverlay == null)
            return;
        _recoverReviewSnapshotLoadingOverlay.Visibility = loading ? Visibility.Visible : Visibility.Collapsed;
        if (_recoverReviewSpinnerRotate != null)
        {
            if (loading)
            {
                var anim = new DoubleAnimation(0, 360, TimeSpan.FromSeconds(0.85)) { RepeatBehavior = RepeatBehavior.Forever };
                _recoverReviewSpinnerRotate.BeginAnimation(RotateTransform.AngleProperty, anim);
            }
            else
                _recoverReviewSpinnerRotate.BeginAnimation(RotateTransform.AngleProperty, null);
        }
    }

    private Grid BuildRecoverStep2()
    {
        var root = new Grid { Visibility = Visibility.Collapsed, MinHeight = 0 };
        root.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        root.RowDefinitions.Add(new RowDefinition { Height = new GridLength(1, GridUnitType.Star), MinHeight = 96 });
        root.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });

        var header = new StackPanel();
        header.Children.Add(new TextBlock
        {
            Text = "Select Snapshot",
            FontSize = 16,
            FontWeight = FontWeights.SemiBold,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 240, 244, 248)),
            Margin = new Thickness(2, 0, 0, 4)
        });
        _recoverStep2Desc = new TextBlock
        {
            Text = "",
            FontSize = 12,
            TextWrapping = TextWrapping.Wrap,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(170, 140, 150, 180)),
            Margin = new Thickness(2, 0, 0, 8)
        };
        header.Children.Add(_recoverStep2Desc);
        Grid.SetRow(header, 0);
        root.Children.Add(header);

        var gridView = new GridView();
        gridView.Columns.Add(new GridViewColumn { Header = "Date/Time", Width = 180, DisplayMemberBinding = new Binding("DateTimeText") });
        gridView.Columns.Add(new GridViewColumn { Header = "Volume", Width = 220, DisplayMemberBinding = new Binding("Volume") });
        gridView.Columns.Add(new GridViewColumn { Header = "Type", Width = 70, DisplayMemberBinding = new Binding("Type") });
        gridView.Columns.Add(new GridViewColumn { Header = "Source size", Width = 100, DisplayMemberBinding = new Binding("SourceSize") });
        gridView.Columns.Add(new GridViewColumn { Header = "Backup size", Width = 100, DisplayMemberBinding = new Binding("BackupSize") });
        gridView.Columns.Add(new GridViewColumn { Header = "Machine", Width = 120, DisplayMemberBinding = new Binding("Machine") });

        var headerStyle = new Style(typeof(GridViewColumnHeader));
        headerStyle.Setters.Add(new Setter(Control.BackgroundProperty, new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 22, 25, 48))));
        headerStyle.Setters.Add(new Setter(Control.ForegroundProperty, new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 130, 140, 170))));
        headerStyle.Setters.Add(new Setter(Control.FontSizeProperty, 12.0));
        headerStyle.Setters.Add(new Setter(Control.PaddingProperty, new Thickness(8, 4, 8, 4)));
        headerStyle.Setters.Add(new Setter(Control.BorderBrushProperty, new SolidColorBrush(System.Windows.Media.Color.FromArgb(40, 70, 82, 150))));
        headerStyle.Setters.Add(new Setter(Control.BorderThicknessProperty, new Thickness(0, 0, 0, 1)));
        gridView.ColumnHeaderContainerStyle = headerStyle;

        _recoverSnapshotList = new ListView
        {
            View = gridView,
            MinHeight = 120,
            VerticalAlignment = VerticalAlignment.Stretch,
            Margin = new Thickness(0),
            Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 18, 20, 40)),
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(220, 200, 210, 230)),
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(50, 70, 82, 150)),
            BorderThickness = new Thickness(1)
        };
        ApplyDarkListViewColors(_recoverSnapshotList, constrainRowHighlightToColumns: true);
        _recoverSnapshotList.SelectionChanged += (_, _) =>
        {
            if (_recoverSnapshotList.SelectedItem is SnapshotDisplayItem item)
                _recoverSelectedSnapshot = item.Entry;
            UpdateRecoverSnapshotActionButtons();
        };
        var listCard = GlassCard(_recoverSnapshotList, 10, 0);
        listCard.VerticalAlignment = VerticalAlignment.Stretch;
        listCard.Margin = new Thickness(0, 0, 0, 0);
        Grid.SetRow(listCard, 1);
        root.Children.Add(listCard);

        _recoverSnapshotSecondaryBtn = BtnSub("Select Volume Instead", (_, _) => ContinueRecoverWithSelectedVolume());
        _recoverSnapshotSecondaryBtn.Margin = new Thickness(0, 12, 0, 0);
        _recoverSnapshotSecondaryBtn.HorizontalAlignment = System.Windows.HorizontalAlignment.Left;
        _recoverSnapshotSecondaryBtn.Visibility = Visibility.Collapsed;
        Grid.SetRow(_recoverSnapshotSecondaryBtn, 2);
        root.Children.Add(_recoverSnapshotSecondaryBtn);

        return root;
    }

    private Border CreateRecoverActionCard(string iconGlyph, string title, string description, bool enabled, Action? onClick)
    {
        var stack = new StackPanel();
        stack.Children.Add(new TextBlock
        {
            Text = iconGlyph,
            FontFamily = new FontFamily("Segoe MDL2 Assets"),
            FontSize = 28,
            Foreground = new SolidColorBrush(enabled
                ? System.Windows.Media.Color.FromArgb(255, 59, 130, 246)
                : System.Windows.Media.Color.FromArgb(80, 130, 140, 170)),
            Margin = new Thickness(0, 0, 0, 10)
        });
        stack.Children.Add(new TextBlock
        {
            Text = title,
            FontSize = 14,
            FontWeight = FontWeights.SemiBold,
            Foreground = new SolidColorBrush(enabled
                ? System.Windows.Media.Color.FromArgb(255, 240, 244, 248)
                : System.Windows.Media.Color.FromArgb(80, 130, 140, 170)),
            Margin = new Thickness(0, 0, 0, 6)
        });
        stack.Children.Add(new TextBlock
        {
            Text = description,
            FontSize = 12,
            TextWrapping = TextWrapping.Wrap,
            Foreground = new SolidColorBrush(enabled
                ? System.Windows.Media.Color.FromArgb(170, 140, 150, 180)
                : System.Windows.Media.Color.FromArgb(60, 130, 140, 170))
        });

        if (!enabled)
        {
            stack.Children.Add(new Border
            {
                Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 50, 50, 70)),
                CornerRadius = new CornerRadius(4),
                Padding = new Thickness(8, 3, 8, 3),
                Margin = new Thickness(0, 10, 0, 0),
                HorizontalAlignment = System.Windows.HorizontalAlignment.Left,
                Child = new TextBlock
                {
                    Text = "Coming Soon",
                    FontSize = 11,
                    Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 160, 170, 195))
                }
            });
        }

        var normalBg = System.Windows.Media.Color.FromArgb(255, 26, 30, 55);
        var hoverBg = System.Windows.Media.Color.FromArgb(255, 34, 40, 70);

        var card = new Border
        {
            Width = 220,
            Padding = new Thickness(18),
            Margin = new Thickness(0, 0, 12, 0),
            CornerRadius = new CornerRadius(12),
            Background = new SolidColorBrush(normalBg),
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(50, 70, 82, 150)),
            BorderThickness = new Thickness(1),
            Cursor = enabled ? Cursors.Hand : Cursors.Arrow,
            Child = stack
        };

        if (enabled && onClick != null)
        {
            card.MouseEnter += (_, _) => card.Background = new SolidColorBrush(hoverBg);
            card.MouseLeave += (_, _) => card.Background = new SolidColorBrush(normalBg);
            card.MouseLeftButtonUp += (_, _) => onClick();
        }

        return card;
    }

    // ── Step 6: Disk Volume Picker ──────────────────────────────────────

    private record DiskVolumeEntry(string BsmFilename, string Volume, string Role, string FileSystem, ulong SizeBytes, ulong BackupSizeBytes);

    private sealed class DiskVolumeDisplayItem
    {
        public string Volume { get; init; } = "";
        public string Role { get; init; } = "";
        public string FileSystem { get; init; } = "";
        public string SourceSize { get; init; } = "";
        public string BackupSize { get; init; } = "";
        public DiskVolumeEntry? Entry { get; init; }
    }

    private Grid BuildRecoverStep6()
    {
        var root = new Grid { Visibility = Visibility.Collapsed, MinHeight = 0 };
        root.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        root.RowDefinitions.Add(new RowDefinition { Height = new GridLength(1, GridUnitType.Star), MinHeight = 96 });
        var header6 = new StackPanel();
        header6.Children.Add(new TextBlock
        {
            Text = "Select Volume to Restore",
            FontSize = 16,
            FontWeight = FontWeights.SemiBold,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 240, 244, 248)),
            Margin = new Thickness(2, 0, 0, 4)
        });
        header6.Children.Add(new TextBlock
        {
            Text = "Choose an individual volume from the disk snapshot.",
            FontSize = 12,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(170, 140, 150, 180)),
            Margin = new Thickness(2, 0, 0, 12)
        });
        Grid.SetRow(header6, 0);
        root.Children.Add(header6);

        var gridView = new GridView();
        gridView.Columns.Add(new GridViewColumn { Header = "Volume", DisplayMemberBinding = new System.Windows.Data.Binding("Volume"), Width = 200 });
        gridView.Columns.Add(new GridViewColumn { Header = "Role", DisplayMemberBinding = new System.Windows.Data.Binding("Role"), Width = 110 });
        gridView.Columns.Add(new GridViewColumn { Header = "File System", DisplayMemberBinding = new System.Windows.Data.Binding("FileSystem"), Width = 100 });
        gridView.Columns.Add(new GridViewColumn { Header = "Source size", DisplayMemberBinding = new System.Windows.Data.Binding("SourceSize"), Width = 100 });
        gridView.Columns.Add(new GridViewColumn { Header = "Backup size", DisplayMemberBinding = new System.Windows.Data.Binding("BackupSize"), Width = 100 });

        var headerStyle = new Style(typeof(GridViewColumnHeader));
        headerStyle.Setters.Add(new Setter(Control.BackgroundProperty, new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 18, 21, 42))));
        headerStyle.Setters.Add(new Setter(Control.ForegroundProperty, new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 130, 140, 170))));
        headerStyle.Setters.Add(new Setter(Control.FontSizeProperty, 11.0));
        headerStyle.Setters.Add(new Setter(Control.PaddingProperty, new Thickness(8, 6, 8, 6)));
        headerStyle.Setters.Add(new Setter(Control.BorderThicknessProperty, new Thickness(0, 0, 0, 1)));
        gridView.ColumnHeaderContainerStyle = headerStyle;

        _recoverDiskVolList = new ListView
        {
            View = gridView,
            MinHeight = 120,
            VerticalAlignment = VerticalAlignment.Stretch,
            Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 18, 21, 42)),
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)),
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(50, 70, 82, 150)),
            BorderThickness = new Thickness(1)
        };
        ApplyDarkListViewColors(_recoverDiskVolList);
        _recoverDiskVolList.SelectionChanged += (_, _) => UpdateRecoverWizardFooter();
        var volListCard = GlassCard(_recoverDiskVolList, 10, 0);
        volListCard.VerticalAlignment = VerticalAlignment.Stretch;
        volListCard.Margin = new Thickness(0, 0, 0, 0);
        Grid.SetRow(volListCard, 1);
        root.Children.Add(volListCard);

        return root;
    }

    private async Task LoadDiskVolumesAsync()
    {
        if (_recoverDiskVolList == null) return;
        _recoverDiskVolList.Items.Clear();

        var snap = _recoverOriginalDiskSnapshot ?? _recoverSelectedSnapshot;
        if (snap == null || !snap.IsDisk) return;

        var repo = _recoverSelectedRepo;
        if (string.IsNullOrWhiteSpace(repo)) return;

        _busyRing.IsIndeterminate = true;
        _statusText.Text = "Loading disk volumes...";
        try
        {
            bool ok;
            string output;
            // BENDOC Task 6 phase 4: recovery shells out to the
            // engine via RecoveryEnvironment (no service is
            // running in WinPE); standard agent dispatches over
            // IPC to the background service.
            if (BsafeUiMode.IsRecoveryMedia)
            {
                var lvArgv = new List<string> { "list-disk-volumes", "--repo", repo, "--disk-manifest", snap.Filename };
                AppendRecoverUncArgv(lvArgv, repo);
                AppendRecoverEscrowArgv(lvArgv);
                // Encrypted repos: list-disk-volumes reads the disk manifest, which
                // can require the repo key; pass the typed password (not escrow-only).
                var lvPwd = _recoverEncryptPassword.Password;
                if (!string.IsNullOrEmpty(lvPwd))
                {
                    lvArgv.Add("--password");
                    lvArgv.Add(lvPwd);
                }
                var (lvCode, lvOut, _) = await RecoveryEnvironment.RunArgvAsync(lvArgv, TimeSpan.FromMinutes(2));
                ok = lvCode == 0;
                output = lvOut ?? "";
            }
            else
            {
                var req = new IpcMessage { Verb = "list_disk_volumes" };
                req.Fields["repo"] = repo;
                if (!string.IsNullOrEmpty(_recoverSelectedDest))
                    req.Fields["destination"] = _recoverSelectedDest;
                ApplyRecoverUncToRequest(req, repo);
                ApplyRecoverCryptoToRequest(req);
                req.Fields["bdm"] = snap.Filename;

                var resp = await LocalIpcClient.RequestAsync(req);
                ok = string.Equals(GetField(resp, "ok"), "1", StringComparison.Ordinal);
                output = GetField(resp, "output") ?? "";
            }

            if (!ok || string.IsNullOrWhiteSpace(output))
            {
                ShowFeedbackOnDispatcher("Could not read disk volumes.", true);
                return;
            }

            var lines = output.Replace("\r", "").Split('\n', StringSplitOptions.RemoveEmptyEntries);
            foreach (var line in lines)
            {
                if (!line.StartsWith("VOL\t", StringComparison.Ordinal)) continue;
                var parts = line.Split('\t');
                if (parts.Length < 6) continue;
                var bsm = parts[1];
                var volName = parts[2];
                var fsType = parts[3];
                var role = "";
                var sizeIndex = 5;
                var backupIndex = 6;
                if (parts.Length >= 8)
                {
                    role = parts[4];
                    sizeIndex = 6;
                    backupIndex = 7;
                }
                ulong.TryParse(parts.Length > sizeIndex ? parts[sizeIndex] : "0", out var size);
                ulong backupVol = 0;
                if (parts.Length > backupIndex)
                    ulong.TryParse(parts[backupIndex], out backupVol);
                var entry = new DiskVolumeEntry(bsm, volName, role, fsType, size, backupVol);
                _recoverDiskVolList.Items.Add(new DiskVolumeDisplayItem
                {
                    Volume = volName,
                    Role = role,
                    FileSystem = fsType,
                    SourceSize = FormatSizeHuman(size),
                    BackupSize = backupVol > 0 ? FormatSizeHuman(backupVol) : "-",
                    Entry = entry
                });
            }

            if (_recoverDiskVolList.Items.Count > 0)
                _recoverDiskVolList.SelectedIndex = 0;
            else
                ShowFeedbackOnDispatcher("No volumes found in disk snapshot.", true);
            UpdateRecoverWizardFooter();
        }
        catch (Exception ex)
        {
            ShowFeedbackOnDispatcher("Error loading volumes: " + ex.Message, true);
        }
        finally
        {
            _busyRing.IsIndeterminate = false;
            _statusText.Text = "";
        }
    }

    // ── Step 3a: Image Restore Options ────────────────────────────────

    private StackPanel BuildRecoverStep3a()
    {
        var labelColor = System.Windows.Media.Color.FromArgb(180, 130, 140, 170);
        var textColor = System.Windows.Media.Color.FromArgb(255, 200, 210, 230);
        var hintColor = System.Windows.Media.Color.FromArgb(150, 130, 140, 170);

        var sp = new StackPanel { Visibility = Visibility.Collapsed };

        sp.Children.Add(new TextBlock
        {
            Text = "Restore to Image",
            FontSize = 16,
            FontWeight = FontWeights.SemiBold,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 240, 244, 248)),
            Margin = new Thickness(2, 0, 0, 4)
        });

        _recoverStep3aDesc = new TextBlock
        {
            Text = "",
            FontSize = 12,
            TextWrapping = TextWrapping.Wrap,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(170, 140, 150, 180)),
            Margin = new Thickness(2, 0, 0, 12)
        };
        sp.Children.Add(_recoverStep3aDesc);

        var basics = new StackPanel();

        _recoverImgFormat.Width = double.NaN;
        _recoverImgFormat.MaxWidth = 300;
        _recoverImgFormat.HorizontalAlignment = System.Windows.HorizontalAlignment.Left;
        basics.Children.Add(Labeled("Format", StyledInput(_recoverImgFormat)));

        _recoverImgOutPath.Width = double.NaN;
        var outPathGrid = new Grid { Margin = new Thickness(0, 8, 0, 0) };
        outPathGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        outPathGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        var outPathLabel = new StackPanel();
        outPathLabel.Children.Add(new TextBlock { Text = "Output path", FontSize = 12, Foreground = new SolidColorBrush(labelColor) });
        StyledInput(_recoverImgOutPath);
        _recoverImgOutPath.Margin = new Thickness(0);
        outPathLabel.Children.Add(_recoverImgOutPath);
        Grid.SetColumn(outPathLabel, 0);
        outPathGrid.Children.Add(outPathLabel);
        var browseOutBtn = BtnSub("Browse...", async (_, _) => await PickImageOutputPathAsync());
        browseOutBtn.VerticalAlignment = VerticalAlignment.Bottom;
        browseOutBtn.Margin = new Thickness(8, 0, 0, 0);
        Grid.SetColumn(browseOutBtn, 1);
        outPathGrid.Children.Add(browseOutBtn);
        basics.Children.Add(outPathGrid);
        _recoverImgOutPath.TextChanged += (_, _) => UpdateRecoverWizardFooter();

        var advStack = new StackPanel();

        _recoverImgBootable.Content = new TextBlock { Text = "Create bootable GPT disk with EFI System Partition (volume snapshots only)", Foreground = new SolidColorBrush(textColor), TextWrapping = TextWrapping.Wrap };
        advStack.Children.Add(_recoverImgBootable);

        _recoverImgWrapDisk.Content = new TextBlock { Text = "Wrap volume in a mountable GPT disk (volume snapshots only)", Foreground = new SolidColorBrush(textColor), TextWrapping = TextWrapping.Wrap };
        _recoverImgWrapDisk.Margin = new Thickness(0, 6, 0, 0);
        advStack.Children.Add(_recoverImgWrapDisk);

        var sizeGrid = new Grid { Margin = new Thickness(0, 12, 0, 0) };
        sizeGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        sizeGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        sizeGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(30) });
        sizeGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        sizeGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });

        _recoverImgOutSize.Width = double.NaN;
        StyledInput(_recoverImgOutSize);
        _recoverImgOutSize.Margin = new Thickness(0);
        var outSizeLabel = new StackPanel();
        outSizeLabel.Children.Add(new TextBlock { Text = "Output size (blank = auto)", FontSize = 12, Foreground = new SolidColorBrush(labelColor) });
        outSizeLabel.Children.Add(_recoverImgOutSize);
        Grid.SetColumn(outSizeLabel, 0);
        sizeGrid.Children.Add(outSizeLabel);
        _recoverImgSizeUnit.Width = 65;
        _recoverImgSizeUnit.VerticalAlignment = VerticalAlignment.Bottom;
        Grid.SetColumn(_recoverImgSizeUnit, 1);
        sizeGrid.Children.Add(StyledInput(_recoverImgSizeUnit));

        _recoverImgExtraFree.Width = double.NaN;
        StyledInput(_recoverImgExtraFree);
        _recoverImgExtraFree.Margin = new Thickness(0);
        var freeLabel = new StackPanel();
        freeLabel.Children.Add(new TextBlock { Text = "Extra free space", FontSize = 12, Foreground = new SolidColorBrush(labelColor) });
        freeLabel.Children.Add(_recoverImgExtraFree);
        Grid.SetColumn(freeLabel, 3);
        sizeGrid.Children.Add(freeLabel);
        _recoverImgFreeUnit.Width = 65;
        _recoverImgFreeUnit.VerticalAlignment = VerticalAlignment.Bottom;
        Grid.SetColumn(_recoverImgFreeUnit, 4);
        sizeGrid.Children.Add(StyledInput(_recoverImgFreeUnit));

        advStack.Children.Add(sizeGrid);

        _recoverImgDhr.Content = new TextBlock { Text = "Inject storage drivers for different hardware (DISM)", Foreground = new SolidColorBrush(textColor), TextWrapping = TextWrapping.Wrap };
        _recoverImgDhr.Margin = new Thickness(0, 12, 0, 0);
        advStack.Children.Add(_recoverImgDhr);

        _recoverImgDriverPath.Width = double.NaN;
        var driverGrid = new Grid { Margin = new Thickness(20, 4, 0, 0) };
        driverGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        driverGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        var driverLabel = new StackPanel();
        driverLabel.Children.Add(new TextBlock { Text = "Driver path", FontSize = 12, Foreground = new SolidColorBrush(labelColor) });
        StyledInput(_recoverImgDriverPath);
        _recoverImgDriverPath.Margin = new Thickness(0);
        driverLabel.Children.Add(_recoverImgDriverPath);
        Grid.SetColumn(driverLabel, 0);
        driverGrid.Children.Add(driverLabel);
        var browseDriverBtn = BtnSub("Browse...", async (_, _) =>
        {
            var path = await PickFolderAsync();
            if (!string.IsNullOrEmpty(path)) _recoverImgDriverPath.Text = path;
        });
        browseDriverBtn.VerticalAlignment = VerticalAlignment.Bottom;
        browseDriverBtn.Margin = new Thickness(8, 0, 0, 0);
        Grid.SetColumn(browseDriverBtn, 1);
        driverGrid.Children.Add(browseDriverBtn);
        advStack.Children.Add(driverGrid);

        _recoverImgBestEffort.Content = new TextBlock { Text = "Continue if chunks are missing (zero-fill gaps)", Foreground = new SolidColorBrush(textColor), TextWrapping = TextWrapping.Wrap };
        _recoverImgBestEffort.Margin = new Thickness(0, 12, 0, 0);
        advStack.Children.Add(_recoverImgBestEffort);

        var workersGrid = new Grid { Margin = new Thickness(0, 12, 0, 0) };
        workersGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(100) });
        workersGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        _recoverImgWorkers.Width = double.NaN;
        StyledInput(_recoverImgWorkers);
        _recoverImgWorkers.Margin = new Thickness(0);
        var workersLabel = new StackPanel();
        workersLabel.Children.Add(new TextBlock { Text = "Workers", FontSize = 12, Foreground = new SolidColorBrush(labelColor) });
        workersLabel.Children.Add(_recoverImgWorkers);
        Grid.SetColumn(workersLabel, 0);
        workersGrid.Children.Add(workersLabel);
        var workersHint = new TextBlock
        {
            Text = "Parallel threads (0 = auto)",
            FontSize = 12,
            Foreground = new SolidColorBrush(hintColor),
            VerticalAlignment = VerticalAlignment.Bottom,
            Margin = new Thickness(8, 0, 0, 6)
        };
        Grid.SetColumn(workersHint, 1);
        workersGrid.Children.Add(workersHint);
        advStack.Children.Add(workersGrid);

        _recoverImgPackOrder.Content = new TextBlock { Text = "Restore in pack order (faster on network)", Foreground = new SolidColorBrush(textColor), TextWrapping = TextWrapping.Wrap };
        _recoverImgPackOrder.Margin = new Thickness(0, 12, 0, 0);
        advStack.Children.Add(_recoverImgPackOrder);

        _recoverImgRebootAfter.Content = new TextBlock
        {
            Text = "Reboot after successful restore",
            Foreground = new SolidColorBrush(textColor),
            TextWrapping = TextWrapping.Wrap
        };
        _recoverImgRebootAfter.Margin = new Thickness(0, 14, 0, 0);
        _recoverImgRebootAfter.IsChecked = false;
        advStack.Children.Add(_recoverImgRebootAfter);

        var advBorder = new Border
        {
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(50, 70, 82, 150)),
            BorderThickness = new Thickness(1),
            CornerRadius = new CornerRadius(8),
            Padding = new Thickness(14),
            Margin = new Thickness(0, 0, 0, 0),
            Child = advStack
        };
        var imgAdvExpander = new Expander
        {
            IsExpanded = false,
            Margin = new Thickness(0, 10, 0, 0),
            Foreground = new SolidColorBrush(textColor),
            Header = new TextBlock
            {
                Text = "Advanced image options",
                FontSize = 12,
                FontWeight = FontWeights.SemiBold,
                Foreground = new SolidColorBrush(textColor)
            },
            Content = advBorder
        };
        var mainColumn = new StackPanel();
        mainColumn.Children.Add(basics);
        mainColumn.Children.Add(imgAdvExpander);

        sp.Children.Add(GlassCard(mainColumn, 16, 14));

        return sp;
    }

    // ── Step 3b: Bare Metal Recovery ─────────────────────────────────

    private Grid BuildRecoverStep3b()
    {
        var textColor = System.Windows.Media.Color.FromArgb(255, 200, 210, 230);
        var root = new Grid { Visibility = Visibility.Collapsed, MinHeight = 0 };
        root.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        root.RowDefinitions.Add(new RowDefinition { Height = new GridLength(1, GridUnitType.Star), MinHeight = 96 });
        root.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        root.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });

        var topBm = new StackPanel();
        topBm.Children.Add(new TextBlock
        {
            Text = "Bare Metal Recovery",
            FontSize = 16,
            FontWeight = FontWeights.SemiBold,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 240, 244, 248)),
            Margin = new Thickness(2, 0, 0, 4)
        });

        _recoverStep3bDesc = new TextBlock
        {
            Text = "",
            FontSize = 12,
            TextWrapping = TextWrapping.Wrap,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(170, 140, 150, 180)),
            Margin = new Thickness(2, 0, 0, 12)
        };
        topBm.Children.Add(_recoverStep3bDesc);

        var warningBorder = new Border
        {
            Padding = new Thickness(12),
            Margin = new Thickness(0, 0, 0, 12),
            CornerRadius = new CornerRadius(8),
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 234, 179, 8)),
            BorderThickness = new Thickness(1),
            Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 50, 44, 20)),
            Child = new TextBlock
            {
                Text = "WARNING: This will OVERWRITE the selected disk. All existing data on the target disk will be destroyed. Double-check your selection.",
                FontSize = 12,
                FontWeight = FontWeights.SemiBold,
                Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 251, 191, 36)),
                TextWrapping = TextWrapping.Wrap
            }
        };
        topBm.Children.Add(warningBorder);
        Grid.SetRow(topBm, 0);
        root.Children.Add(topBm);

        var gridView = new GridView();
        gridView.Columns.Add(new GridViewColumn { Header = "Disk", Width = 60, DisplayMemberBinding = new Binding("DiskId") });
        gridView.Columns.Add(new GridViewColumn { Header = "Model", Width = 200, DisplayMemberBinding = new Binding("Model") });
        gridView.Columns.Add(new GridViewColumn { Header = "Size", Width = 100, DisplayMemberBinding = new Binding("SizeText") });
        gridView.Columns.Add(new GridViewColumn { Header = "Partitions", Width = 80, DisplayMemberBinding = new Binding("Partitions") });
        gridView.Columns.Add(new GridViewColumn { Header = "Status", Width = 100, DisplayMemberBinding = new Binding("Status") });

        var headerStyle = new Style(typeof(GridViewColumnHeader));
        headerStyle.Setters.Add(new Setter(Control.BackgroundProperty, new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 22, 25, 48))));
        headerStyle.Setters.Add(new Setter(Control.ForegroundProperty, new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 130, 140, 170))));
        headerStyle.Setters.Add(new Setter(Control.FontSizeProperty, 12.0));
        headerStyle.Setters.Add(new Setter(Control.PaddingProperty, new Thickness(8, 4, 8, 4)));
        headerStyle.Setters.Add(new Setter(Control.BorderBrushProperty, new SolidColorBrush(System.Windows.Media.Color.FromArgb(40, 70, 82, 150))));
        headerStyle.Setters.Add(new Setter(Control.BorderThicknessProperty, new Thickness(0, 0, 0, 1)));
        gridView.ColumnHeaderContainerStyle = headerStyle;

        _recoverBmDiskList = new ListView
        {
            View = gridView,
            MinHeight = 100,
            VerticalAlignment = VerticalAlignment.Stretch,
            Margin = new Thickness(0),
            Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 18, 20, 40)),
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(220, 200, 210, 230)),
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(50, 70, 82, 150)),
            BorderThickness = new Thickness(1)
        };
        ApplyDarkListViewColors(_recoverBmDiskList);
        _recoverBmDiskList.SelectionChanged += (_, _) =>
        {
            if (_recoverBmDiskList.SelectedItem is DiskDisplayItem item)
                _recoverBmSelectedDisk = item.DiskIndex;
            else
                _recoverBmSelectedDisk = -1;
            UpdateRecoverWizardFooter();
        };
        var bmDiskCard = GlassCard(_recoverBmDiskList, 10, 0);
        bmDiskCard.VerticalAlignment = VerticalAlignment.Stretch;
        bmDiskCard.Margin = new Thickness(0, 0, 0, 0);
        Grid.SetRow(bmDiskCard, 1);
        root.Children.Add(bmDiskCard);

        var refreshBtn = BtnSub("Refresh Disks", async (_, _) => await RefreshBareMetalDiskListAsync());
        refreshBtn.Margin = new Thickness(0, 4, 0, 8);
        Grid.SetRow(refreshBtn, 2);
        root.Children.Add(refreshBtn);

        var advStack = new StackPanel();

        _recoverBmBoot.Content = new TextBlock
        {
            Text = "Create bootable GPT disk with EFI System Partition (volume snapshots only)",
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)),
            TextWrapping = TextWrapping.Wrap
        };
        advStack.Children.Add(_recoverBmBoot);

        var freeRow = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 8, 0, 0) };
        freeRow.Children.Add(Labeled("Extra free space", StyledInput(_recoverBmExtraFree)));
        freeRow.Children.Add(StyledInput(_recoverBmFreeUnit));
        advStack.Children.Add(freeRow);

        _recoverBmDhr.Content = new TextBlock
        {
            Text = "Inject storage drivers for different hardware (DISM)",
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)),
            TextWrapping = TextWrapping.Wrap
        };
        _recoverBmDhr.Margin = new Thickness(0, 8, 0, 0);
        advStack.Children.Add(_recoverBmDhr);

        var driverRow = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(20, 4, 0, 0) };
        driverRow.Children.Add(Labeled("Driver path", StyledInput(_recoverBmDriverPath)));
        var browseDriverBtn = BtnSub("Browse...", async (_, _) =>
        {
            var path = await PickFolderAsync();
            if (!string.IsNullOrEmpty(path)) _recoverBmDriverPath.Text = path;
        });
        browseDriverBtn.VerticalAlignment = VerticalAlignment.Bottom;
        driverRow.Children.Add(browseDriverBtn);
        advStack.Children.Add(driverRow);

        _recoverBmBestEffort.Content = new TextBlock
        {
            Text = "Continue if chunks are missing (zero-fill gaps)",
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)),
            TextWrapping = TextWrapping.Wrap
        };
        _recoverBmBestEffort.Margin = new Thickness(0, 8, 0, 0);
        advStack.Children.Add(_recoverBmBestEffort);

        var workersRow = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 8, 0, 0) };
        workersRow.Children.Add(Labeled("Workers", StyledInput(_recoverBmWorkers)));
        workersRow.Children.Add(new TextBlock
        {
            Text = "Worker threads (0 = auto)",
            FontSize = 12,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(150, 130, 140, 170)),
            VerticalAlignment = VerticalAlignment.Bottom,
            Margin = new Thickness(4, 0, 0, 4)
        });
        advStack.Children.Add(workersRow);

        _recoverBmPackOrder.Content = new TextBlock
        {
            Text = "Restore in pack order (faster on network)",
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)),
            TextWrapping = TextWrapping.Wrap
        };
        _recoverBmPackOrder.Margin = new Thickness(0, 8, 0, 0);
        advStack.Children.Add(_recoverBmPackOrder);

        _recoverBmRebootAfter.Content = new TextBlock
        {
            Text = "Reboot after successful restore",
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)),
            TextWrapping = TextWrapping.Wrap
        };
        _recoverBmRebootAfter.Margin = new Thickness(0, 12, 0, 0);
        _recoverBmRebootAfter.IsChecked = false;
        advStack.Children.Add(_recoverBmRebootAfter);

        var advBorder = new Border
        {
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(50, 70, 82, 150)),
            BorderThickness = new Thickness(1),
            CornerRadius = new CornerRadius(8),
            Padding = new Thickness(14),
            Margin = new Thickness(0, 0, 0, 0),
            Child = advStack
        };
        var bmAdvExpander = new Expander
        {
            IsExpanded = false,
            Margin = new Thickness(0, 0, 0, 0),
            Foreground = new SolidColorBrush(textColor),
            Header = new TextBlock
            {
                Text = "Advanced bare metal options",
                FontSize = 12,
                FontWeight = FontWeights.SemiBold,
                Foreground = new SolidColorBrush(textColor)
            },
            Content = advBorder
        };
        Grid.SetRow(bmAdvExpander, 3);
        root.Children.Add(bmAdvExpander);

        return root;
    }

    private async Task RefreshBareMetalDiskListAsync()
    {
        if (_recoverBmDiskList == null) return;
        _recoverBmDiskList.Items.Clear();
        _recoverBmSelectedDisk = -1;

        await Task.Run(() =>
        {
            List<DiskDisplayItem> items;
            string? wmiError = null;
            // BENDOC Task 6 phase 4: WinPE often has no working
            // Win32_DiskDrive WMI provider, so the recovery host
            // skips straight to kernel-handle enumeration below.
            if (BsafeUiMode.IsRecoveryMedia)
            {
                items = new List<DiskDisplayItem>();
            }
            else
            {
                try
                {
                    items = EnumerateBareMetalDisksViaWmi();
                }
                catch (Exception ex)
                {
                    wmiError = ex.Message;
                    items = new List<DiskDisplayItem>();
                }
            }

            if (items.Count == 0)
            {
                var native = PhysicalDiskNative.EnumerateBareMetalDisks();
                foreach (var row in native)
                {
                    items.Add(new DiskDisplayItem
                    {
                        DiskId = $"Disk {row.DiskIndex}",
                        Model = row.Model,
                        SizeText = FormatSizeHuman(row.SizeBytes),
                        Partitions = row.Partitions,
                        Status = row.Status,
                        DiskIndex = row.DiskIndex
                    });
                }
            }

            if (items.Count == 0)
            {
                Dispatcher.Invoke(() =>
                {
                    var detail = wmiError != null ? wmiError : "No physical disks found.";
                    AppendOutput($"[{DateTime.Now:T}] [bare_metal] Disk enumeration failed: {detail}");
                    ShowFeedbackOnDispatcher("Could not enumerate disks: " + detail, true);
                });
                return;
            }

            items.Sort((a, b) => a.DiskIndex.CompareTo(b.DiskIndex));
            Dispatcher.Invoke(() =>
            {
                if (wmiError != null)
                    AppendOutput($"[{DateTime.Now:T}] [bare_metal] WMI unavailable ({wmiError}); listed disks via physical scan.");
                foreach (var item in items)
                    _recoverBmDiskList!.Items.Add(item);
                if (_recoverBmDiskList.Items.Count > 0)
                {
                    _recoverBmDiskList.SelectedIndex = 0;
                    if (_recoverBmDiskList.SelectedItem is DiskDisplayItem di)
                        _recoverBmSelectedDisk = di.DiskIndex;
                }

                UpdateRecoverWizardFooter();
            });
        });
    }

    private static List<DiskDisplayItem> EnumerateBareMetalDisksViaWmi()
    {
        using var searcher = new System.Management.ManagementObjectSearcher(
            "SELECT DeviceID, Model, Size, Partitions, Status, Index FROM Win32_DiskDrive");
        using var results = searcher.Get();
        var items = new List<DiskDisplayItem>();
        foreach (System.Management.ManagementObject disk in results)
        {
            var index = Convert.ToInt32(disk["Index"]);
            var model = disk["Model"]?.ToString() ?? "Unknown";
            var sizeBytes = Convert.ToUInt64(disk["Size"] ?? 0);
            var partitions = disk["Partitions"]?.ToString() ?? "0";
            var status = disk["Status"]?.ToString() ?? "";
            items.Add(new DiskDisplayItem
            {
                DiskId = $"Disk {index}",
                Model = model,
                SizeText = FormatSizeHuman(sizeBytes),
                Partitions = partitions,
                Status = status,
                DiskIndex = index
            });
        }

        return items;
    }

    private void ResetWinPeRestoreTelemetryState()
    {
        _winPeRestoreTelemetryEtaSec = 0;
        _winPeRestoreTelemetryElapsedSec = 0;
        _winPeRestoreLastProgressUiUtc = DateTime.MinValue;
    }

    private void QueueWinPeRestoreTelemetryLine(string line, string title)
    {
        Dispatcher.BeginInvoke(DispatcherPriority.Normal, new Action(() => ApplyWinPeRestoreTelemetryLine(line, title)));
    }

    private void ApplyWinPeRestoreTelemetryLine(string line, string title)
    {
        if (string.IsNullOrWhiteSpace(line)) return;
        var parts = line.Split('\t');
        if (parts.Length < 1) return;
        var k = parts[0].Trim();

        if (string.Equals(k, "STATS2", StringComparison.Ordinal) && parts.Length >= 5)
        {
            if (ulong.TryParse(parts[3], NumberStyles.None, CultureInfo.InvariantCulture, out var eta))
                _winPeRestoreTelemetryEtaSec = eta;
            if (ulong.TryParse(parts[4], NumberStyles.None, CultureInfo.InvariantCulture, out var el))
                _winPeRestoreTelemetryElapsedSec = el;
            return;
        }

        if (string.Equals(k, "PROGRESS", StringComparison.Ordinal) && parts.Length >= 3
            && ulong.TryParse(parts[1], NumberStyles.None, CultureInfo.InvariantCulture, out var cur)
            && ulong.TryParse(parts[2], NumberStyles.None, CultureInfo.InvariantCulture, out var tot))
        {
            var now = DateTime.UtcNow;
            if (tot > 0 && cur < tot)
            {
                var pctGuess = (int)Math.Clamp((double)cur * 100.0 / tot, 0, 100);
                if (pctGuess < 99 && (now - _winPeRestoreLastProgressUiUtc).TotalMilliseconds < 200)
                    return;
            }

            _winPeRestoreLastProgressUiUtc = now;

            var indet = tot == 0;
            int displayPct;
            double? barExact = null;
            if (!indet)
            {
                displayPct = (int)Math.Clamp((double)cur * 100.0 / tot, 0, 100);
                if (displayPct == 0 && cur > 0) displayPct = 1;
                else if (displayPct == 0 && cur == 0 && tot > 0) displayPct = 1;
                barExact = displayPct;
            }
            else
            {
                displayPct = cur > 0 ? 1 : 0;
            }

            var detail = FormatProgressDetail(displayPct, barExact, cur, tot, _winPeRestoreTelemetryEtaSec, _winPeRestoreTelemetryElapsedSec);
            var text = string.IsNullOrEmpty(detail) ? title : $"{title}  {detail}";
            UpdateGlobalActivityBar("restore", text, displayPct, indeterminate: indet, showCancel: true, progressBarExactPercent: barExact);
            return;
        }

        if (string.Equals(k, "PHASE", StringComparison.Ordinal) && parts.Length >= 2)
        {
            var phaseName = parts[1].Trim();
            if (string.IsNullOrEmpty(phaseName)) return;
            ulong ptot = 0;
            var hasByteTotal = parts.Length >= 4
                               && ulong.TryParse(parts[3], NumberStyles.None, CultureInfo.InvariantCulture, out ptot)
                               && ptot > 0;
            var text = hasByteTotal
                ? $"{title}: {phaseName} ({FormatByteCount(ptot)})"
                : $"{title}: {phaseName}";
            UpdateGlobalActivityBar("restore", text, 1, indeterminate: !hasByteTotal, showCancel: true);
        }
    }

    /// <summary>WinPE: <c>wpeutil reboot</c>. Full Windows: <c>shutdown /r</c> after a short delay.</summary>
    private void TryRequestRebootAfterRestore()
    {
        try
        {
            var sys = Environment.GetFolderPath(Environment.SpecialFolder.System);
            var wpe = Path.Combine(sys, "wpeutil.exe");
            if (File.Exists(wpe))
            {
                StartConsoleSubsystemNoWindow(wpe, "reboot");
                return;
            }

            var shutdown = Path.Combine(sys, "shutdown.exe");
            if (File.Exists(shutdown))
            {
                StartConsoleSubsystemNoWindow(shutdown, "/r /t 30 /f /c \"BSAFE: restarting after restore (30 seconds).\"");
            }
            else
            {
                System.Windows.MessageBox.Show(this,
                    "Reboot was requested but shutdown.exe was not found. Restart manually when you are ready.",
                    "Restart",
                    MessageBoxButton.OK,
                    MessageBoxImage.Information);
            }
        }
        catch (Exception ex)
        {
            System.Windows.MessageBox.Show(this,
                "Could not start a restart: " + ex.Message,
                "Restart",
                MessageBoxButton.OK,
                MessageBoxImage.Warning);
        }
    }

    internal void RequestActiveRestoreCancel()
    {
        _restoreCancelSession?.RequestCancel();
    }

    private static bool IsPhysicalRestoreTarget(string path)
    {
        var t = (path ?? "").Trim();
        if (t.Length < 4) return false;
        return t.StartsWith(@"\\.\", StringComparison.OrdinalIgnoreCase)
               || t.StartsWith(@"\\?\", StringComparison.OrdinalIgnoreCase);
    }

    private static bool IsRestoreExitCancelled(int exitCode, string? combinedOutput)
    {
        if (exitCode is 130 or -130 or 1223) return true;
        if (string.IsNullOrWhiteSpace(combinedOutput)) return false;
        return combinedOutput.Contains("Cancelled", StringComparison.OrdinalIgnoreCase);
    }

    private void TryCleanupRestoreOutputFile(string? path, string? formatTag)
    {
        if (string.IsNullOrWhiteSpace(path) || IsPhysicalRestoreTarget(path)) return;

        var candidates = new List<string> { path.Trim() };
        if (string.IsNullOrEmpty(Path.GetExtension(path)) && !string.IsNullOrWhiteSpace(formatTag))
        {
            var tag = formatTag.Trim().ToLowerInvariant();
            if (tag is "raw" or "img") candidates.Add(path + ".img");
            else if (tag is "vhd" or "vhd-dynamic") candidates.Add(path + ".vhd");
            else if (tag is "vhdx" or "vhdx-dynamic") candidates.Add(path + ".vhdx");
            else if (tag == "wim") candidates.Add(path + ".wim");
        }

        foreach (var candidate in candidates.Distinct(StringComparer.OrdinalIgnoreCase))
        {
            try
            {
                if (File.Exists(candidate))
                {
                    File.Delete(candidate);
                    AppendOutput($"[{DateTime.Now:T}] [restore] Removed incomplete output: {candidate}");
                    return;
                }
            }
            catch (Exception ex)
            {
                AppendOutput($"[{DateTime.Now:T}] [restore] Could not remove incomplete output ({candidate}): {ex.Message}");
            }
        }
    }

    private void BeginRestoreCancelSession(string outputPath, bool isPhysicalTarget, string? formatTag)
    {
        _restoreCancelSession?.Dispose();
        _restoreCancelSession = new RestoreCancelSession
        {
            OutputPath = outputPath,
            IsPhysicalTarget = isPhysicalTarget,
            FormatTag = formatTag
        };
    }

    private void EndRestoreCancelSession(bool success, int exitCode, string? combinedOutput)
    {
        var session = _restoreCancelSession;
        _restoreCancelSession = null;
        if (session == null) return;

        var cancelled = session.CancelRequested || IsRestoreExitCancelled(exitCode, combinedOutput);
        // Exit 5 = best-effort partial restore; keep the image (matches native cleanup policy).
        if (!success && exitCode != 5 && !session.IsPhysicalTarget)
            TryCleanupRestoreOutputFile(session.OutputPath, session.FormatTag);

        session.Dispose();
        if (cancelled)
            AppendOutput($"[{DateTime.Now:T}] [restore] Restore cancelled.");
    }

    private async Task BareMetalRestoreAsync()
    {
        if (!RequireLicense("Bare metal restore")) return;
        if (_recoverSelectedSnapshot == null)
        {
            ShowFeedbackOnDispatcher("No snapshot selected.", true);
            return;
        }
        if (_recoverBmSelectedDisk < 0)
        {
            ShowFeedbackOnDispatcher("Select a target disk.", true);
            return;
        }

        var repo = _recoverSelectedRepo;
        if (string.IsNullOrWhiteSpace(repo))
        {
            ShowFeedbackOnDispatcher("No location selected.", true);
            return;
        }

        var result = System.Windows.MessageBox.Show(
            $"WARNING: This will ERASE ALL DATA on Disk {_recoverBmSelectedDisk}.\n\n" +
            $"Snapshot: {_recoverSelectedSnapshot.Timestamp:G}\n" +
            $"Volume: {_recoverSelectedSnapshot.Volume}\n" +
            $"Type: {(_recoverSelectedSnapshot.IsDisk ? "Disk" : "Volume")}\n\n" +
            "Are you absolutely sure you want to proceed?",
            "Bare Metal Recovery - Confirm",
            MessageBoxButton.YesNo,
            MessageBoxImage.Warning,
            MessageBoxResult.No);

        if (result != MessageBoxResult.Yes)
            return;

        if (_operationRunning)
        {
            ShowFeedbackOnDispatcher("Another operation is already running.", true);
            return;
        }
        _operationRunning = true;

        var manifest = _recoverSelectedSnapshot.Filename;
        var isDisk = _recoverSelectedSnapshot.IsDisk;
        var outPath = $@"\\.\PhysicalDrive{_recoverBmSelectedDisk}";

        BeginRestoreCancelSession(outPath, isPhysicalTarget: true, formatTag: "raw");
        // RecoveryEnvironment with a typed argv list (no shell
        // quoting needed); standard agent dispatches "run_cli"
        // over IPC with a shell-escaped string. We build both
        // representations and choose at the dispatch step.
        List<string>? bmArgv = null;
        string? args = null;
        if (BsafeUiMode.IsRecoveryMedia)
        {
            bmArgv = new List<string> { "restore", "--repo", repo };
            if (!string.IsNullOrEmpty(_recoverSelectedDest))
            {
                bmArgv.Add("--destination");
                bmArgv.Add(_recoverSelectedDest);
            }
            AppendRecoverUncArgv(bmArgv, repo);
            AppendRecoverEscrowArgv(bmArgv);
            if (isDisk)
            {
                bmArgv.Add("--disk-manifest");
                bmArgv.Add(manifest);
            }
            else
            {
                bmArgv.Add("--manifest");
                bmArgv.Add(manifest);
            }
            bmArgv.Add("--out");
            bmArgv.Add(outPath);
            bmArgv.Add("--format");
            bmArgv.Add("raw");
            if (_recoverBmBoot.IsChecked == true && !isDisk)
                bmArgv.Add("--boot");
            var extraFree = _recoverBmExtraFree.Text?.Trim();
            if (!string.IsNullOrWhiteSpace(extraFree))
            {
                var unit = (_recoverBmFreeUnit.SelectedItem as ComboBoxItem)?.Content?.ToString() ?? "GB";
                bmArgv.Add("--extra-free");
                bmArgv.Add(extraFree + unit);
            }
            if (_recoverBmDhr.IsChecked == true)
            {
                bmArgv.Add("--dhr");
                var driverPath = _recoverBmDriverPath.Text?.Trim();
                if (!string.IsNullOrWhiteSpace(driverPath))
                {
                    bmArgv.Add("--driver-path");
                    bmArgv.Add(driverPath);
                }
            }
            if (_recoverBmBestEffort.IsChecked == true)
                bmArgv.Add("--best-effort");
            var workers = _recoverBmWorkers.Text?.Trim();
            if (!string.IsNullOrWhiteSpace(workers) && workers != "0")
            {
                bmArgv.Add("--restore-workers");
                bmArgv.Add(workers);
            }
            if (_recoverBmPackOrder.IsChecked == true)
                bmArgv.Add("--restore-pack-order");
            bmArgv.Add("--telemetry");
            var pwd = _recoverEncryptPassword.Password;
            if (!string.IsNullOrEmpty(pwd))
            {
                bmArgv.Add("--password");
                bmArgv.Add(pwd);
            }
        }
        else
        {
            args = $"restore --repo \"{EscapeCliArg(repo)}\"";
            if (!string.IsNullOrEmpty(_recoverSelectedDest))
                args += $" --destination \"{EscapeCliArg(_recoverSelectedDest)}\"";
            args += BuildRecoverUncCliSuffix(repo);
            args += BuildRecoverEscrowCliSuffix();

            if (isDisk)
                args += $" --disk-manifest \"{EscapeCliArg(manifest)}\"";
            else
                args += $" --manifest \"{EscapeCliArg(manifest)}\"";

            args += $" --out \"{EscapeCliArg(outPath)}\"";
            args += " --format raw";

            if (_recoverBmBoot.IsChecked == true && !isDisk)
                args += " --boot";

            var extraFreeLegacy = _recoverBmExtraFree.Text?.Trim();
            if (!string.IsNullOrWhiteSpace(extraFreeLegacy))
            {
                var unit = (_recoverBmFreeUnit.SelectedItem as ComboBoxItem)?.Content?.ToString() ?? "GB";
                args += $" --extra-free {extraFreeLegacy}{unit}";
            }

            if (_recoverBmDhr.IsChecked == true)
            {
                args += " --dhr";
                var driverPath = _recoverBmDriverPath.Text?.Trim();
                if (!string.IsNullOrWhiteSpace(driverPath))
                    args += $" --driver-path \"{EscapeCliArg(driverPath)}\"";
            }

            if (_recoverBmBestEffort.IsChecked == true)
                args += " --best-effort";

            var workersLegacy = _recoverBmWorkers.Text?.Trim();
            if (!string.IsNullOrWhiteSpace(workersLegacy) && workersLegacy != "0")
                args += $" --restore-workers {workersLegacy}";

            if (_recoverBmPackOrder.IsChecked == true)
                args += " --restore-pack-order";

            args += " --telemetry";

            var pwdLegacy = _recoverEncryptPassword.Password;
            if (!string.IsNullOrEmpty(pwdLegacy))
                args += $" --password \"{EscapeCliArg(pwdLegacy)}\"";
        }

        _busyRing.IsIndeterminate = true;
        _statusText.Text = "Restoring to disk...";
        ResetWinPeRestoreTelemetryState();
        UpdateGlobalActivityBar("restore",
            "Starting bare metal restore...",
            BsafeUiMode.IsRecoveryMedia ? 0 : 1,
            indeterminate: BsafeUiMode.IsRecoveryMedia,
            showCancel: true);
        var ok = false;
        var exitCode = 1;
        var cancelled = false;
        string? failureDetail = null;
        string combinedOutput = "";
        try
        {
            string output;
            IpcMessage? resp = null;
            if (BsafeUiMode.IsRecoveryMedia)
            {
                var (code, stdout, stderr) = await RecoveryEnvironment.RunArgvAsync(
                    bmArgv!, TimeSpan.FromHours(8), _restoreCancelSession!.Token,
                    onStdoutLine: line => QueueWinPeRestoreTelemetryLine(line, "Bare metal restore"));
                exitCode = code;
                cancelled = IsRestoreExitCancelled(code, stdout + stderr);
                ok = code == 0;
                output = string.IsNullOrWhiteSpace(stdout) ? stderr : stdout;
                combinedOutput = output;
                AppendOutput($"[{DateTime.Now:T}] [bare_metal] {(ok ? "OK" : cancelled ? "CANCELLED" : "ERROR")} exit {code}");
            }
            else
            {
                var req = new IpcMessage { Verb = "run_cli" };
                req.Fields["args"] = args!;
                resp = await LocalIpcClient.RequestAsync(req);
                ok = string.Equals(GetField(resp, "ok"), "1", StringComparison.Ordinal);
                exitCode = int.TryParse(GetField(resp, "exitCode"), out var ec) ? ec : (ok ? 0 : 1);
                output = GetField(resp, "output") ?? string.Empty;
                combinedOutput = output;
                cancelled = IsRestoreExitCancelled(exitCode, output);
                AppendOutput($"[{DateTime.Now:T}] [bare_metal] {(ok ? "OK" : cancelled ? "CANCELLED" : "ERROR")} {GetField(resp, "message")}");
            }
            if (!string.IsNullOrWhiteSpace(output))
                AppendOutput(output);
            if (!ok && !cancelled)
            {
                failureDetail = ExtractFirstError(output)
                    ?? (resp != null ? GetField(resp, "message") : null)
                    ?? "The restore operation reported an error.";
            }
        }
        catch (Exception ex)
        {
            AppendOutput($"[{DateTime.Now:T}] [bare_metal] ERROR " + ex.Message);
            ok = false;
            failureDetail = ex.Message;
        }
        finally
        {
            EndRestoreCancelSession(ok, exitCode, combinedOutput);
            _operationRunning = false;
            _busyRing.IsIndeterminate = false;
            _statusText.Text = ok ? "Done: bare metal restore" : cancelled ? "Restore cancelled" : "Error: bare metal restore";
            HideGlobalActivityBar();
        }

        var rebootAfter = _recoverBmRebootAfter.IsChecked == true;
        if (ok)
        {
            System.Windows.MessageBox.Show(this,
                $"Bare metal restore finished successfully.\n\nTarget: physical disk {_recoverBmSelectedDisk}",
                "Restore complete",
                MessageBoxButton.OK,
                MessageBoxImage.Information);
            if (rebootAfter)
                TryRequestRebootAfterRestore();
        }
        else if (cancelled)
        {
            System.Windows.MessageBox.Show(this,
                "Bare metal restore was cancelled.\n\n"
                + "The target disk may contain partial data from an incomplete restore. "
                + "Do not boot from it until you run a full restore again.",
                "Restore cancelled",
                MessageBoxButton.OK,
                MessageBoxImage.Warning);
        }
        else
        {
            var msg = string.IsNullOrWhiteSpace(failureDetail) ? "See the Logs tab for details." : failureDetail;
            System.Windows.MessageBox.Show(this,
                "Bare metal restore did not complete successfully.\n\n" + msg,
                "Restore failed",
                MessageBoxButton.OK,
                MessageBoxImage.Error);
        }
    }

    // ═══════════════════════════════════════════════════════════════════
    //  Recover section helpers
    // ═══════════════════════════════════════════════════════════════════

    private void OnRecoverSectionShown()
    {
        _recoverChosenAction = "";
        _recoverSelectedSnapshot = null;
        _recoverOriginalDiskSnapshot = null;
        ShowRecoverStep(1);
        ResetRecoverEncryptPanelStyle();
        if (_recoverStoredKeyNote != null)
        {
            _recoverStoredKeyNote.Text = "";
            _recoverStoredKeyNote.Visibility = Visibility.Collapsed;
        }
        ClearRecoverPickedRepo();
    }

    private void ClearRecoverPickedRepo()
    {
        _recoverSelectedRepo = "";
        _recoverSelectedDest = null;
        _recoverManifestToSelect = null;
        ClearRecoverBackupSummary();
        if (_recoverRepoPathBox != null)
            _recoverRepoPathBox.Text = "";
        _recoverUncUser.Text = "";
        _recoverUncPassword.Password = "";
        UpdateRecoverWizardFooter();
    }

    private static bool RecoverRepoLayoutLooksLikeBsafe(string repoRoot)
    {
        try
        {
            return Directory.Exists(Path.Combine(repoRoot, "repo"));
        }
        catch
        {
            return false;
        }
    }

    /// <summary>Split stderr/out into trimmed lines and drop exact duplicates (avoids doubled Log + ERROR lines).</summary>
    private static IEnumerable<string> DistinctNonEmptyLines(string? text)
    {
        if (string.IsNullOrWhiteSpace(text)) yield break;
        var seen = new HashSet<string>(StringComparer.Ordinal);
        foreach (var line in text.Replace("\r\n", "\n", StringComparison.Ordinal).Split('\n'))
        {
            var t = line.Trim();
            if (t.Length == 0 || !seen.Add(t)) continue;
            yield return t;
        }
    }

    private static bool TryResolveRepoRootFromPickedBackupFile(string fullPath, out string repoRoot, out string? manifestBaseName)
    {
        repoRoot = "";
        manifestBaseName = null;
        var trimmed = fullPath.Trim().Replace('/', '\\');
        string normalized;
        try
        {
            // GetFullPath can mis-handle or throw for some UNC/device forms; keep typed path as-is.
            normalized = IsUncPath(trimmed) ? trimmed : Path.GetFullPath(trimmed);
        }
        catch
        {
            normalized = trimmed;
        }

        var fileName = Path.GetFileName(normalized);
        var ext = Path.GetExtension(normalized);
        // Accept either the plain (bsafe.bst) or encrypted (bsafe.bse) repo
        // database; an encrypted repo only has bsafe.bse on disk.
        if (string.Equals(fileName, "bsafe.bst", StringComparison.OrdinalIgnoreCase)
            || string.Equals(fileName, "bsafe.bse", StringComparison.OrdinalIgnoreCase))
        {
            var dir = Path.GetDirectoryName(normalized);
            if (string.IsNullOrEmpty(dir)) return false;
            repoRoot = dir;
            return true;
        }

        if (string.Equals(ext, ".bsm", StringComparison.OrdinalIgnoreCase))
        {
            var manDir = Path.GetDirectoryName(normalized);
            if (string.IsNullOrEmpty(manDir)) return false;
            if (!string.Equals(Path.GetFileName(manDir.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar)), "manifests", StringComparison.OrdinalIgnoreCase))
                return false;
            var repoDataDir = Directory.GetParent(manDir);
            var rootDir = repoDataDir?.Parent;
            if (string.IsNullOrEmpty(rootDir?.FullName)) return false;
            repoRoot = rootDir.FullName;
            manifestBaseName = fileName;
            return true;
        }

        if (string.Equals(ext, ".bdm", StringComparison.OrdinalIgnoreCase))
        {
            var disksDir = Path.GetDirectoryName(normalized);
            if (string.IsNullOrEmpty(disksDir)) return false;
            if (!string.Equals(Path.GetFileName(disksDir.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar)), "disks", StringComparison.OrdinalIgnoreCase))
                return false;
            var repoDataDir = Directory.GetParent(disksDir);
            var rootDir = repoDataDir?.Parent;
            if (string.IsNullOrEmpty(rootDir?.FullName)) return false;
            repoRoot = rootDir.FullName;
            manifestBaseName = fileName;
            return true;
        }

        return false;
    }

    private string? FindRecoverDestinationNameForRepo(string repoRoot)
    {
        var n = NormalizeRepoPath(repoRoot);
        foreach (var (name, path) in _destinationsList)
        {
            if (string.Equals(NormalizeRepoPath(path), n, StringComparison.OrdinalIgnoreCase))
                return name;
        }
        return null;
    }

    private void ApplyRecoverUncToRequest(IpcMessage req, string repoPath)
    {
        if (string.IsNullOrWhiteSpace(repoPath) || !IsUncPath(repoPath)) return;
        var u = _recoverUncUser.Text?.Trim();
        if (string.IsNullOrEmpty(u)) return;
        req.Fields["unc_user"] = u;
        req.Fields["unc_password"] = _recoverUncPassword.Password ?? "";
    }

    private void ApplyRecoverCryptoToRequest(IpcMessage req)
    {
        var pwd = _recoverEncryptPassword?.Password ?? "";
        if (!string.IsNullOrEmpty(pwd))
            req.Fields["password"] = pwd;
        var escrow = _recoverEscrowFilePath?.Text?.Trim() ?? "";
        if (escrow.Length > 0)
            req.Fields["recovery_escrow"] = escrow;
        var rpw = _recoverEscrowPassword?.Password ?? "";
        if (rpw.Length > 0)
            req.Fields["recovery_password"] = rpw;
        var bind = _recoverEscrowBindingPathOverride?.Text?.Trim() ?? "";
        if (bind.Length > 0)
            req.Fields["escrow_binding_repo_path"] = bind;
    }

    private SnapshotBrowserWindow.EscrowContext BuildRecoverEscrowContext()
    {
        var escrow = _recoverEscrowFilePath?.Text?.Trim() ?? "";
        if (escrow.Length == 0) return new SnapshotBrowserWindow.EscrowContext(null, null, null);
        return new SnapshotBrowserWindow.EscrowContext(
            escrow,
            string.IsNullOrEmpty(_recoverEscrowPassword?.Password) ? null : _recoverEscrowPassword.Password,
            string.IsNullOrEmpty(_recoverEscrowBindingPathOverride?.Text?.Trim()) ? null : _recoverEscrowBindingPathOverride.Text.Trim());
    }

    /// <summary>
    /// Builds the "Offline escrow (advanced)" sub-panel for the Review step:
    /// .bsescrow file picker + recovery passphrase + binding-path override.
    /// All three controls are optional and have no effect on plaintext repos.
    /// Layout style mirrors the SMB credential block above so the recovery
    /// review panel stays visually consistent in WinPE.
    /// </summary>
    private UIElement BuildRecoverEscrowSection()
    {
        var sp = new StackPanel { Margin = new Thickness(0, 10, 0, 0) };
        sp.Children.Add(new TextBlock
        {
            Text = "Offline escrow (use when you do not know the repo passphrase)",
            FontSize = 12,
            FontWeight = FontWeights.SemiBold,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)),
            Margin = new Thickness(0, 0, 0, 6),
            TextWrapping = TextWrapping.Wrap
        });
        sp.Children.Add(new TextBlock
        {
            Text =
                "Point this at the .bsescrow file produced by recovery-kit escrow-create, then enter the matching "
                + "recovery passphrase. The binding-path override is only required when the repo is accessed at a "
                + "different path than the one used when the escrow file was created (paste the "
                + "'Credential-normalized repo key' line from recovery_kit.txt).",
            FontSize = 11,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(170, 140, 150, 180)),
            Margin = new Thickness(0, 0, 0, 8),
            TextWrapping = TextWrapping.Wrap
        });

        StyledInput(_recoverEscrowFilePath);
        var browseEscrow = new Button
        {
            Content = "Browse...",
            Margin = new Thickness(8, 0, 0, 0),
            Padding = new Thickness(10, 4, 10, 4)
        };
        browseEscrow.Click += (_, _) => OnBrowseRecoverEscrowFile();
        var escrowRow = new DockPanel { LastChildFill = true, Margin = new Thickness(0, 0, 0, 6) };
        DockPanel.SetDock(browseEscrow, Dock.Right);
        escrowRow.Children.Add(browseEscrow);
        escrowRow.Children.Add(_recoverEscrowFilePath);
        sp.Children.Add(Labeled("Escrow file (.bsescrow)", escrowRow));

        sp.Children.Add(WithTopMargin(
            Labeled("Recovery passphrase (from recovery-kit escrow-create)", PasswordWithReveal(_recoverEscrowPassword)),
            6));

        StyledInput(_recoverEscrowBindingPathOverride);
        sp.Children.Add(WithTopMargin(
            Labeled("Binding-path override (optional; paste from recovery_kit.txt)",
                _recoverEscrowBindingPathOverride),
            6));

        return sp;
    }

    /// <summary>
    /// File picker for the .bsescrow. Uses the classic Win32 dialog in WinPE
    /// (same fallback that the .bst/.bsm browse path uses) because the
    /// modern WPF dialog needs IFileDialog pieces that WinPE often lacks.
    /// </summary>
    private void OnBrowseRecoverEscrowFile()
    {
        try
        {
            string? picked;
            if (BsafeUiMode.IsRecoveryMedia)
            {
                RecoverPePrepareUncForBrowse();
                using var dlgPe = new WinForms.OpenFileDialog
                {
                    Title = "Select offline escrow file",
                    Filter = "BSAFE escrow (*.bsescrow)|*.bsescrow|All files|*.*",
                    CheckFileExists = true,
                    AutoUpgradeEnabled = false,
                    RestoreDirectory = true,
                    DereferenceLinks = true
                };
                dlgPe.InitialDirectory = GetRecoverPeBrowseInitialDirectory();
                var helper = new WindowInteropHelper(this);
                Win32Window? owner = helper.Handle != IntPtr.Zero ? new Win32Window(helper.Handle) : null;
                var dr = owner != null ? dlgPe.ShowDialog(owner) : dlgPe.ShowDialog();
                picked = dr == WinForms.DialogResult.OK ? dlgPe.FileName : null;
            }
            else
            {
                var dlg = new Microsoft.Win32.OpenFileDialog
                {
                    Title = "Select offline escrow file",
                    Filter = "BSAFE escrow (*.bsescrow)|*.bsescrow|All files|*.*",
                    CheckFileExists = true
                };
                picked = dlg.ShowDialog() == true ? dlg.FileName : null;
            }

            if (!string.IsNullOrEmpty(picked))
                _recoverEscrowFilePath.Text = picked;
        }
        catch (Exception ex)
        {
            ShowFeedbackOnDispatcher("Could not open the escrow file browser: " + ex.Message, true);
        }
    }

    /// <summary>
    /// Appends <c>--recovery-escrow</c>, <c>--recovery-password</c>, and
    /// optional <c>--escrow-binding-repo-path</c> tokens whenever an escrow
    /// file is selected. Used by every CLI shell-out the recovery wizard
    /// makes (repo-preview, list-disk-volumes, list, restore, get, etc.).
    /// No-op when the escrow file box is empty, so plaintext-repo paths are
    /// unaffected.
    /// </summary>
    private void AppendRecoverEscrowArgv(List<string> argv)
    {
        var escrow = _recoverEscrowFilePath?.Text?.Trim() ?? "";
        if (escrow.Length == 0) return;
        argv.Add("--recovery-escrow");
        argv.Add(escrow);
        var rpw = _recoverEscrowPassword?.Password ?? "";
        if (rpw.Length > 0)
        {
            argv.Add("--recovery-password");
            argv.Add(rpw);
        }
        var bind = _recoverEscrowBindingPathOverride?.Text?.Trim() ?? "";
        if (bind.Length > 0)
        {
            argv.Add("--escrow-binding-repo-path");
            argv.Add(bind);
        }
    }

    /// <summary>String form of <see cref="AppendRecoverEscrowArgv"/> for run_cli (agent IPC, quoted args).</summary>
    private string BuildRecoverEscrowCliSuffix()
    {
        var escrow = _recoverEscrowFilePath?.Text?.Trim() ?? "";
        if (escrow.Length == 0) return "";
        var sb = new StringBuilder();
        sb.Append($" --recovery-escrow \"{EscapeCliArg(escrow)}\"");
        var rpw = _recoverEscrowPassword?.Password ?? "";
        if (rpw.Length > 0)
            sb.Append($" --recovery-password \"{EscapeCliArg(rpw)}\"");
        var bind = _recoverEscrowBindingPathOverride?.Text?.Trim() ?? "";
        if (bind.Length > 0)
            sb.Append($" --escrow-binding-repo-path \"{EscapeCliArg(bind)}\"");
        return sb.ToString();
    }

    /// <summary>WinPE: append <c>--connect</c> and optional <c>--user</c>/<c>--pass</c> as argv tokens (never double-escape UNC for CommandLineToArgvW).</summary>
    private void AppendRecoverUncArgv(List<string> argv, string repo)
    {
        if (string.IsNullOrWhiteSpace(repo) || !IsUncPath(repo)) return;
        if (!TryGetUncShareRoot(repo, out var share)) return;
        argv.Add("--connect");
        argv.Add(share);
        var u = _recoverUncUser.Text?.Trim() ?? "";
        var p = _recoverUncPassword.Password ?? "";
        if (u.Length > 0)
        {
            argv.Add("--user");
            argv.Add(u);
        }
        if (p.Length > 0)
        {
            argv.Add("--pass");
            argv.Add(p);
        }
    }

    /// <summary>Agent <c>run_cli</c> string only; service parser expects quoted UNC escaping (see <see cref="EscapeCliArg"/>).</summary>
    private string BuildRecoverUncCliSuffix(string repo)
    {
        if (string.IsNullOrWhiteSpace(repo) || !IsUncPath(repo)) return "";
        if (!TryGetUncShareRoot(repo, out var share)) return "";
        var u = _recoverUncUser.Text?.Trim() ?? "";
        var p = _recoverUncPassword.Password ?? "";
        var sb = new StringBuilder();
        sb.Append($" --connect \"{EscapeCliArg(share)}\"");
        if (u.Length > 0)
            sb.Append($" --user \"{EscapeCliArg(u)}\"");
        if (p.Length > 0)
            sb.Append($" --pass \"{EscapeCliArg(p)}\"");
        return sb.ToString();
    }

    private static bool TryGetUncShareRoot(string repo, out string shareRoot)
    {
        shareRoot = "";
        var t = repo.Trim().TrimEnd('\\', '/');
        if (t.Length < 3 || !t.StartsWith(@"\\", StringComparison.OrdinalIgnoreCase)) return false;
        var slash1 = t.IndexOf('\\', 2);
        if (slash1 < 0) return false;
        var slash2 = t.IndexOf('\\', slash1 + 1);
        if (slash2 < 0)
        {
            shareRoot = t;
            return true;
        }

        shareRoot = t[..slash2];
        return true;
    }

    private void ApplyRecoverPickedRepoRoot(string repoRoot, string? manifestBaseName, string? ipcDestinationName = null)
    {
        _recoverSelectedRepo = repoRoot;
        _recoverManifestToSelect = manifestBaseName;
        _recoverSelectedDest = ipcDestinationName ?? FindRecoverDestinationNameForRepo(repoRoot);
        if (_recoverRepoPathBox != null)
            _recoverRepoPathBox.Text = repoRoot;

        RefreshRecoverBackupSummaryAsync(repoRoot)
            .FireAndForget("recover: refresh backup summary after repo selection");
        UpdateRecoverWizardFooter();
    }

    private void OnBrowseRecoverBackupFile()
    {
        string? picked;
        // BENDOC Task 6 phase 4: recovery uses the classic
        // WinForms GetOpenFileName path because the Vista IFileDialog
        // is often missing in stripped WinPE; standard agent uses
        // the modern WPF OpenFileDialog.
        if (BsafeUiMode.IsRecoveryMedia)
        {
            try
            {
                picked = ShowRecoverBackupOpenDialogWinPe();
            }
            catch (Exception ex)
            {
                ShowFeedbackOnDispatcher(
                    "Could not open the file browser: " + ex.Message
                    + " Paste the full path to bsafe.bst (or a .bsm/.bdm snapshot) in the field below and click Apply typed path.",
                    true);
                return;
            }
        }
        else
        {
            var dlg = new Microsoft.Win32.OpenFileDialog
            {
                Title = "Open backup database or restore point",
                Filter = "Backup database (bsafe.bst, bsafe.bse)|bsafe.bst;bsafe.bse|Volume snapshot (*.bsm)|*.bsm|Disk snapshot (*.bdm)|*.bdm|All supported|*.bst;*.bse;*.bsm;*.bdm",
                CheckFileExists = true
            };
            if (dlg.ShowDialog() != true) return;
            picked = dlg.FileName;
        }
        if (string.IsNullOrEmpty(picked)) return;
        TryApplyRecoverPickedBackupFile(picked);
    }

    private void TryApplyRecoverPickedBackupFile(string pickedFullPath)
    {
        if (!TryResolveRepoRootFromPickedBackupFile(pickedFullPath.Trim(), out var root, out var manifestHint))
        {
            ShowFeedbackOnDispatcher(
                "Could not determine the backup folder. Choose bsafe.bst at the backup root, or a .bsm in repo\\manifests, or a .bdm in repo\\disks.",
                true);
            return;
        }

        var norm = NormalizeRepoPath(root);
        // BENDOC Task 6 phase 4: recovery host must establish the
        // SMB mapping itself (no service to broker it). Standard
        // agent leaves SMB connection management to the service.
        if (BsafeUiMode.IsRecoveryMedia)
        {
            if (!RecoverPeEnsureUncConnectedForRepo(norm, out var uncErr))
            {
                ShowFeedbackOnDispatcher(uncErr, true);
                return;
            }
        }
        if (!RecoverRepoLayoutLooksLikeBsafe(norm))
        {
            ShowFeedbackOnDispatcher("That path does not look like a BSAFE backup (expected a repo folder next to bsafe.bst).", true);
            return;
        }

        ApplyRecoverPickedRepoRoot(norm, manifestHint);
    }

    // BENDOC Task 6 phase 4: these WinPE-only helpers now compile
    // unconditionally so the runtime-gated branches above can call
    // them without a preprocessor seam. Standard agent code paths
    // never invoke them (Browse goes through the WPF
    // OpenFileDialog, UNC connections are owned by the service
    // process), so the body is harmless dead code in that build.
    // Underlying PeUncConnection.TryConnectDiskShare has its own
    // BsafeUiMode runtime assertion (see phase 3).
    /// <summary>
    /// WinPE often lacks pieces the WPF <see cref="Microsoft.Win32.OpenFileDialog"/> needs (Vista-style IFileDialog).
    /// WinForms with <see cref="WinForms.FileDialog.AutoUpgradeEnabled"/> false uses the classic GetOpenFileName path.
    /// </summary>
    private string? ShowRecoverBackupOpenDialogWinPe()
    {
        RecoverPePrepareUncForBrowse();
        using var dlg = new WinForms.OpenFileDialog
        {
            Title = "Open backup database or restore point",
            Filter = "Backup database (bsafe.bst, bsafe.bse)|bsafe.bst;bsafe.bse|Volume snapshot (*.bsm)|*.bsm|Disk snapshot (*.bdm)|*.bdm|All supported|*.bst;*.bse;*.bsm;*.bdm",
            CheckFileExists = true,
            AutoUpgradeEnabled = false,
            RestoreDirectory = true,
            DereferenceLinks = true
        };
        dlg.InitialDirectory = GetRecoverPeBrowseInitialDirectory();
        var helper = new WindowInteropHelper(this);
        Win32Window? owner = helper.Handle != IntPtr.Zero ? new Win32Window(helper.Handle) : null;
        var dr = owner != null ? dlg.ShowDialog(owner) : dlg.ShowDialog();
        return dr == WinForms.DialogResult.OK ? dlg.FileName : null;
    }

    private void OnRecoverPeConnectShareClick()
    {
        if (!RecoverPeTryConnectShareForCurrentFields(out var err))
        {
            ShowFeedbackOnDispatcher(err, true);
            return;
        }

        ShowFeedbackOnDispatcher("Share is reachable. Use Browse for bsafe.bst or Apply typed path.", false);
    }

    /// <summary>Uses <see cref="PeUncConnection"/> (no console) so Browse and <see cref="Directory"/> checks can see the share.</summary>
    private bool RecoverPeTryConnectShareForCurrentFields(out string error)
    {
        error = "";
        var pathText = _recoverRepoPathBox?.Text?.Trim() ?? "";
        if (string.IsNullOrEmpty(pathText) || !IsUncPath(pathText))
        {
            error = "Enter a UNC path in Backup path (for example \\\\NAS\\Backups\\bsafe.bst).";
            return false;
        }

        if (!TryGetUncShareRoot(pathText, out var share))
        {
            error = "Could not parse \\\\server\\share from that path.";
            return false;
        }

        var u = _recoverUncUser.Text?.Trim();
        var p = _recoverUncPassword.Password ?? "";
        var allowWindowsCredUi = string.IsNullOrEmpty(u) && p.Length == 0;
        if (string.IsNullOrEmpty(u))
            return PeUncConnection.TryConnectDiskShare(share, null, p.Length > 0 ? p : null, out error, allowWindowsCredUi);

        return PeUncConnection.TryConnectDiskShare(share, u, p, out error);
    }

    private void RecoverPePrepareUncForBrowse()
    {
        var t = _recoverRepoPathBox?.Text?.Trim() ?? "";
        if (string.IsNullOrEmpty(t) || !IsUncPath(t) || !TryGetUncShareRoot(t, out var share))
            return;

        var u = _recoverUncUser.Text?.Trim();
        var p = _recoverUncPassword.Password ?? "";
        if (string.IsNullOrEmpty(u))
            _ = PeUncConnection.TryConnectDiskShare(share, null, p.Length > 0 ? p : null, out _, false);
        else
            _ = PeUncConnection.TryConnectDiskShare(share, u, p, out _, false);
    }

    private bool RecoverPeEnsureUncConnectedForRepo(string repoRoot, out string error)
    {
        error = "";
        if (string.IsNullOrWhiteSpace(repoRoot) || !IsUncPath(repoRoot))
            return true;

        try
        {
            if (Directory.Exists(Path.Combine(repoRoot, "repo")))
                return true;
        }
        catch
        {
            /* continue to WNet */
        }

        if (!TryGetUncShareRoot(repoRoot, out var share))
        {
            error = "Invalid UNC backup path.";
            return false;
        }

        var u = _recoverUncUser.Text?.Trim();
        var p = _recoverUncPassword.Password ?? "";
        if (string.IsNullOrEmpty(u))
        {
            if (PeUncConnection.TryConnectDiskShare(share, null, p.Length > 0 ? p : null, out _, false))
                return true;
            if (p.Length == 0 &&
                PeUncConnection.TryConnectDiskShare(share, null, null, out _, allowSystemCredentialPrompt: true))
                return true;
            error =
                "Could not open this UNC backup. Click Connect to SMB share, or enter SMB user and password (or leave both blank for a Windows sign-in prompt when supported).";
            return false;
        }

        return PeUncConnection.TryConnectDiskShare(share, u, p, out error);
    }

    private string GetRecoverPeBrowseInitialDirectory()
    {
        var t = _recoverRepoPathBox?.Text?.Trim() ?? "";
        if (string.IsNullOrEmpty(t) || !IsUncPath(t))
            return GetRecoverBrowseInitialDirectory();

        try
        {
            if (Directory.Exists(t))
                return t.TrimEnd('\\');

            var dir = Path.GetDirectoryName(t.TrimEnd('\\', '/'));
            if (!string.IsNullOrEmpty(dir))
            {
                var d = dir.TrimEnd('\\');
                if (Directory.Exists(d))
                    return d;
            }

            if (TryGetUncShareRoot(t, out var sh) && Directory.Exists(sh))
                return sh;
        }
        catch
        {
            /* ignore */
        }

        return GetRecoverBrowseInitialDirectory();
    }

    // BENDOC Task 6 phase 2/4: GetRecoverBrowseInitialDirectory
    // uses only standard .NET (Environment / Path / DriveInfo) and
    // has no recovery-only dependencies, so MainWindow.Helpers.cs::
    // PickFolderAsync can call it unconditionally from either host.
    private static string GetRecoverBrowseInitialDirectory()
    {
        try
        {
            var sys = Environment.GetFolderPath(Environment.SpecialFolder.System);
            if (!string.IsNullOrEmpty(sys))
            {
                var root = Path.GetPathRoot(Path.GetFullPath(sys));
                if (!string.IsNullOrEmpty(root))
                {
                    var r = root.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
                    if (Directory.Exists(r)) return r;
                }
            }
        }
        catch
        {
            /* ignore */
        }

        try
        {
            foreach (var d in DriveInfo.GetDrives())
            {
                if (d.DriveType is not DriveType.Fixed and not DriveType.Removable) continue;
                try
                {
                    if (d.IsReady && Directory.Exists(d.Name))
                        return d.Name.TrimEnd('\\');
                }
                catch
                {
                    /* ignore */
                }
            }
        }
        catch
        {
            /* ignore */
        }

        return @"C:\";
    }

    // BENDOC Task 6 phase 4: OnApplyRecoverTypedPath is a pure UI
    // event handler the recovery host wires to its "Apply typed
    // path" button. The standard agent never registers that button,
    // so this method is harmless dead code there but compiles in
    // both builds for symmetry.
    private void OnApplyRecoverTypedPath()
    {
        var t = _recoverRepoPathBox?.Text?.Trim();
        if (string.IsNullOrEmpty(t))
        {
            ShowFeedbackOnDispatcher("Enter the full path to bsafe.bst, or to a .bsm/.bdm file under the repo.", true);
            return;
        }

        TryApplyRecoverPickedBackupFile(t);
    }

    private void ClearRecoverBackupSummary()
    {
        Interlocked.Increment(ref _recoverSummarySeq);
        if (_recoverBackupSummaryPanel != null)
            _recoverBackupSummaryPanel.Visibility = Visibility.Collapsed;
        if (_recoverBackupSummaryText != null)
            _recoverBackupSummaryText.Text = "";
    }

    private static bool RecoverSummaryTextIsBusyPlaceholder(string? t)
    {
        if (string.IsNullOrWhiteSpace(t)) return true;
        return t.Contains("Refreshing backup summary", StringComparison.OrdinalIgnoreCase)
               || t.Contains("Loading backup details", StringComparison.OrdinalIgnoreCase);
    }

    private bool RecoverSummaryApplyIfCurrent(long seq)
    {
        return seq == Volatile.Read(ref _recoverSummarySeq);
    }

    private async Task RefreshRecoverBackupSummaryAsync(string repoRoot)
    {
        if (_recoverBackupSummaryText == null || _recoverBackupSummaryPanel == null) return;
        var norm = NormalizeRepoPath(repoRoot);
        if (string.IsNullOrEmpty(norm)) return;

        var seq = Interlocked.Increment(ref _recoverSummarySeq);

        await Dispatcher.InvokeAsync(() =>
        {
            if (!RecoverSummaryApplyIfCurrent(seq)) return;
            var t = _recoverBackupSummaryText.Text ?? "";
            if (RecoverSummaryTextIsBusyPlaceholder(t))
                _recoverBackupSummaryText.Text = "Refreshing backup summary...";
            _recoverBackupSummaryPanel.Visibility = Visibility.Visible;
        });

        static string? PreviewJsonString(JsonElement root, string key)
        {
            if (!root.TryGetProperty(key, out var p) || p.ValueKind != JsonValueKind.String) return null;
            return p.GetString();
        }

        var bstPath = Path.Combine(norm, "bsafe.bst");
        var bsePath = Path.Combine(norm, "bsafe.bse");
        var hasBst = File.Exists(bstPath);
        var hasBse = File.Exists(bsePath);

        var lines = new List<string>();
        if (!hasBst && hasBse)
            lines.Add(
                "Encrypted backup (bsafe.bse present). Open text details require the repo encryption password; counts below come from the agent if the path is reachable.");

        try
        {
            string? previewData = null;
            // BENDOC Task 6 phase 4: recovery shells out to engine;
            // standard agent dispatches over IPC to the service.
            if (BsafeUiMode.IsRecoveryMedia)
            {
                var rpArgv = new List<string> { "repo-preview", "--repo", norm };
                AppendRecoverUncArgv(rpArgv, norm);
                AppendRecoverEscrowArgv(rpArgv);
                // Encrypted repos: pass the typed password so repo-preview can read
                // the encrypted database (bsafe.bse), not just escrow-only unlock.
                var rpPwd = _recoverEncryptPassword.Password;
                if (!string.IsNullOrEmpty(rpPwd))
                {
                    rpArgv.Add("--password");
                    rpArgv.Add(rpPwd);
                }
                var (rpCode, rpOut, rpErr) = await RecoveryEnvironment.RunArgvAsync(rpArgv, TimeSpan.FromMinutes(2));
                if (rpCode != 0)
                {
                    var err = string.IsNullOrWhiteSpace(rpErr) ? rpOut : rpErr;
                    foreach (var ln in DistinctNonEmptyLines(err))
                        lines.Add(ln);
                    const string uncHintPe = "For UNC paths, enter SMB user and password above.";
                    if (!lines.Exists(l => l.Contains("For UNC paths", StringComparison.OrdinalIgnoreCase)))
                        lines.Add(uncHintPe);
                }
                else
                {
                    previewData = rpOut?.Trim();
                }
            }
            else
            {
                var req = new IpcMessage { Verb = "recover_repo_preview" };
                req.Fields["repo"] = norm;
                ApplyRecoverUncToRequest(req, norm);
                ApplyRecoverCryptoToRequest(req);
                var resp = await LocalIpcClient.RequestAsync(req);
                if (!string.Equals(GetField(resp, "ok"), "1", StringComparison.Ordinal))
                {
                    var msg = GetField(resp, "message");
                    if (!string.IsNullOrWhiteSpace(msg))
                        lines.Add("Agent: " + msg.Trim());
                    else
                        lines.Add("Could not load backup summary from the agent.");
                }
                else
                    previewData = GetField(resp, "data");
            }

            if (!string.IsNullOrWhiteSpace(previewData))
            {
                using var doc = JsonDocument.Parse(previewData);
                var root = doc.RootElement;
                    var innerOk = root.TryGetProperty("ok", out var okEl) && okEl.ValueKind == JsonValueKind.True;
                    if (!innerOk)
                    {
                        var err = PreviewJsonString(root, "error")?.Trim();
                        lines.Add(string.IsNullOrWhiteSpace(err) ? "recover_repo_preview failed." : err);
                        // BENDOC Task 6 phase 4: standard agent
                        // also mentions stored credentials under
                        // Backup > Locations (which the recovery
                        // host does not expose).
                        var uncHintJson = BsafeUiMode.IsRecoveryMedia
                            ? "For UNC paths, enter SMB user and password above."
                            : "For UNC paths, enter SMB user and password above, or add matching credentials under Backup > Locations.";
                        if (!lines.Exists(l => l.Contains("For UNC paths", StringComparison.OrdinalIgnoreCase)))
                            lines.Add(uncHintJson);
                    }
                    else
                    {
                        if (PreviewJsonString(root, "computerName") is { } cn && !string.IsNullOrWhiteSpace(cn))
                            lines.Add("Computer: " + cn.Trim());
                        else if (PreviewJsonString(root, "dnsHostName") is { } dns && !string.IsNullOrWhiteSpace(dns))
                            lines.Add("Computer: " + dns.Trim());

                        if (PreviewJsonString(root, "systemVolume") is { } sysv && !string.IsNullOrWhiteSpace(sysv))
                            lines.Add("System volume: " + sysv.Trim());

                        if (PreviewJsonString(root, "volumes") is { } vols && !string.IsNullOrWhiteSpace(vols))
                        {
                            var flat = vols.Replace('\r', ' ').Replace('\n', ' ').Trim();
                            if (flat.Length > 200)
                                flat = flat[..200] + "...";
                            lines.Add("Volumes in repo record: " + flat);
                        }

                        var vol = PreviewJsonString(root, "latestVolume");
                        var fs = PreviewJsonString(root, "latestFs");
                        var metaBits = new List<string>();
                        if (!string.IsNullOrEmpty(vol)) metaBits.Add(vol);
                        if (!string.IsNullOrEmpty(fs)) metaBits.Add(fs);
                        if (metaBits.Count > 0)
                            lines.Add("Latest restore point: " + string.Join(" • ", metaBits));

                        if (PreviewJsonString(root, "latestTs") is { } ts && !string.IsNullOrWhiteSpace(ts))
                            lines.Add("Latest snapshot time: " + FormatShortDate(ts.Trim()));
                        else if (PreviewJsonString(root, "latestMachine") is { } mach &&
                                 !string.IsNullOrWhiteSpace(mach))
                            lines.Add("Manifest machine tag: " + mach.Trim());

                        if (PreviewJsonString(root, "captureTimeIso") is { } cap && !string.IsNullOrWhiteSpace(cap))
                            lines.Add("Identity captured: " + FormatShortDate(cap.Trim()));

                        if (PreviewJsonString(root, "manifestCount") is { } mc && !string.IsNullOrWhiteSpace(mc))
                            lines.Add("Volume snapshots (.bsm): " + mc.Trim());

                        if (PreviewJsonString(root, "diskManifestCount") is { } dc && dc != "0" &&
                            !string.IsNullOrWhiteSpace(dc))
                            lines.Add("Disk snapshots (.bdm): " + dc.Trim());

                        if (PreviewJsonString(root, "lastOp") is { } lo && !string.IsNullOrWhiteSpace(lo))
                            lines.Add("Last operation: " + lo.Trim());
                        if (PreviewJsonString(root, "lastResult") is { } lr && !string.IsNullOrWhiteSpace(lr))
                            lines.Add("Last result: " + lr.Trim());
                        if (PreviewJsonString(root, "lastFinished") is { } lf && !string.IsNullOrWhiteSpace(lf))
                            lines.Add("Last backup finished: " + FormatShortDate(lf.Trim()));
                    }
            }

            await Dispatcher.InvokeAsync(() =>
            {
                if (!RecoverSummaryApplyIfCurrent(seq)) return;
                if (lines.Count == 0)
                {
                    _recoverBackupSummaryText.Text = BsafeUiMode.IsRecoveryMedia
                        ? "No summary yet. If this is a UNC path, enter SMB user and password above."
                        : "No summary yet. If this is a UNC path, enter SMB user and password above or add stored credentials under Backup > Locations.";
                    _recoverBackupSummaryPanel.Visibility = Visibility.Visible;
                    return;
                }

                _recoverBackupSummaryText.Text = string.Join(Environment.NewLine, lines);
                _recoverBackupSummaryPanel.Visibility = Visibility.Visible;
            });
        }
        catch
        {
            await Dispatcher.InvokeAsync(() =>
            {
                if (!RecoverSummaryApplyIfCurrent(seq)) return;
                _recoverBackupSummaryText.Text =
                    "Could not load backup summary from the agent. You can still try Next if the service can access the folder.";
                _recoverBackupSummaryPanel.Visibility = Visibility.Visible;
            });
        }
    }

    private void SelectRecoverSnapshotByPickedManifestHint()
    {
        var hint = _recoverManifestToSelect;
        _recoverManifestToSelect = null;
        if (string.IsNullOrWhiteSpace(hint) || _recoverSnapshotList == null) return;
        for (var i = 0; i < _recoverSnapshotList.Items.Count; i++)
        {
            if (_recoverSnapshotList.Items[i] is SnapshotDisplayItem s && s.Entry != null &&
                string.Equals(s.Entry.Filename, hint, StringComparison.OrdinalIgnoreCase))
            {
                _recoverSnapshotList.SelectedIndex = i;
                return;
            }
        }
    }

    private void UpdateRecoverStep2Description()
    {
        if (_recoverStep2Desc == null) return;
        var actionText = string.IsNullOrWhiteSpace(_recoverChosenAction) ? "Not selected" : RecoverActionDisplayName(_recoverChosenAction);
        var repoText = string.IsNullOrWhiteSpace(_recoverSelectedRepo) ? "..." : _recoverSelectedRepo;
        _recoverStep2Desc.Text = $"Action: {actionText}    Location: {repoText}";
    }

    private void UpdateRecoverSnapshotActionButtons()
    {
        if (_recoverSnapshotSecondaryBtn == null)
            return;

        _recoverSnapshotSecondaryBtn.Visibility = Visibility.Collapsed;

        if (_recoverSelectedSnapshot == null)
        {
            UpdateRecoverWizardFooter();
            return;
        }

        var isDisk = _recoverSelectedSnapshot.IsDisk;
        switch (_recoverChosenAction)
        {
            case RecoverActionImage:
            case RecoverActionBareMetal:
                if (isDisk)
                    _recoverSnapshotSecondaryBtn.Visibility = Visibility.Visible;
                break;
        }

        UpdateRecoverWizardFooter();
    }

    private static string RecoverActionDisplayName(string? action)
    {
        return action switch
        {
            RecoverActionBrowse => "Browse Files",
            RecoverActionImage => "Restore to Image",
            RecoverActionBareMetal => "Bare Metal Recovery",
            _ => "Action"
        };
    }

    private void ContinueRecoverWithSelectedSnapshot()
    {
        if (_recoverSelectedSnapshot == null)
        {
            ShowFeedbackOnDispatcher("Select a snapshot to continue.", true);
            return;
        }

        if (_recoverChosenAction == RecoverActionBrowse && _recoverSelectedSnapshot.IsDisk)
        {
            ContinueRecoverWithSelectedVolume();
            return;
        }

        ContinueRecoverAfterVolumeSelection();
    }

    private void ContinueRecoverWithSelectedVolume()
    {
        if (_recoverSelectedSnapshot == null)
        {
            ShowFeedbackOnDispatcher("Select a snapshot to continue.", true);
            return;
        }

        if (!_recoverSelectedSnapshot.IsDisk)
        {
            ContinueRecoverAfterVolumeSelection();
            return;
        }

        _recoverOriginalDiskSnapshot = _recoverSelectedSnapshot;
        ShowRecoverStep(7);
    }

    private void ContinueRecoverAfterVolumeSelection()
    {
        if (_recoverSelectedSnapshot == null)
        {
            ShowFeedbackOnDispatcher("Select a snapshot to continue.", true);
            return;
        }

        switch (_recoverChosenAction)
        {
            case RecoverActionBrowse:
                OpenSnapshotBrowserFromRecover();
                break;
            case RecoverActionImage:
                ShowRecoverStep(5);
                break;
            case RecoverActionBareMetal:
                ShowRecoverStep(6);
                break;
            default:
                ShowFeedbackOnDispatcher("Choose a recovery action to continue.", true);
                ShowRecoverStep(1);
                break;
        }
    }

    /// <summary>True for per-partition .bsm files written under repo/manifests during a disk backup (not user-facing restore points).</summary>
    private static bool IsDiskBackupInternalBsm(string filename)
    {
        if (string.IsNullOrEmpty(filename) || !filename.EndsWith(".bsm", StringComparison.OrdinalIgnoreCase))
            return false;
        return DiskInternalBsmRegex().IsMatch(filename);
    }

    [GeneratedRegex(@"-disk\d+-(?:meta-|part\d+-)", RegexOptions.IgnoreCase | RegexOptions.CultureInvariant)]
    private static partial Regex DiskInternalBsmRegex();

    private static void ApplyDarkListViewColors(ListView lv, bool constrainRowHighlightToColumns = false)
    {
        var defaultFg = new SolidColorBrush(System.Windows.Media.Color.FromArgb(220, 200, 210, 230));
        var selectedBg = new SolidColorBrush(System.Windows.Media.Color.FromArgb(80, 59, 130, 246));
        var selectedFg = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 240, 244, 248));
        var hoverBg = new SolidColorBrush(System.Windows.Media.Color.FromArgb(40, 59, 130, 246));
        var transparentBrush = new SolidColorBrush(System.Windows.Media.Colors.Transparent);

        var template = new ControlTemplate(typeof(ListViewItem));

        var border = new FrameworkElementFactory(typeof(Border));
        border.Name = "Bd";
        border.SetValue(Border.BackgroundProperty, transparentBrush);
        border.SetValue(Border.PaddingProperty, new Thickness(4, 4, 4, 4));
        border.SetValue(Border.SnapsToDevicePixelsProperty, true);
        if (constrainRowHighlightToColumns)
            border.SetValue(FrameworkElement.HorizontalAlignmentProperty, System.Windows.HorizontalAlignment.Left);

        var gridViewPresenter = new FrameworkElementFactory(typeof(GridViewRowPresenter));
        gridViewPresenter.SetValue(FrameworkElement.VerticalAlignmentProperty, VerticalAlignment.Center);

        var contentPresenter = new FrameworkElementFactory(typeof(ContentPresenter));
        contentPresenter.SetValue(FrameworkElement.VerticalAlignmentProperty, VerticalAlignment.Center);

        bool isGridView = lv.View is GridView;
        border.AppendChild(isGridView ? gridViewPresenter : contentPresenter);
        template.VisualTree = border;

        var selectedTrigger = new Trigger { Property = ListViewItem.IsSelectedProperty, Value = true };
        selectedTrigger.Setters.Add(new Setter(Border.BackgroundProperty, selectedBg) { TargetName = "Bd" });
        selectedTrigger.Setters.Add(new Setter(ListViewItem.ForegroundProperty, selectedFg));
        template.Triggers.Add(selectedTrigger);

        var hoverTrigger = new Trigger { Property = ListViewItem.IsMouseOverProperty, Value = true };
        hoverTrigger.Setters.Add(new Setter(Border.BackgroundProperty, hoverBg) { TargetName = "Bd" });
        template.Triggers.Add(hoverTrigger);

        var style = new Style(typeof(ListViewItem));
        style.Setters.Add(new Setter(ListViewItem.ForegroundProperty, defaultFg));
        style.Setters.Add(new Setter(ListViewItem.BackgroundProperty, transparentBrush));
        style.Setters.Add(new Setter(ListViewItem.BorderThicknessProperty, new Thickness(0)));
        style.Setters.Add(new Setter(ListViewItem.TemplateProperty, template));
        lv.ItemContainerStyle = style;
    }

    private static Button CreateBlueAccentButton(string text)
    {
        var btn = new Button
        {
            Content = text,
            Padding = new Thickness(16, 8, 16, 8),
            MinWidth = 100,
            FontSize = 13,
            FontWeight = FontWeights.SemiBold,
            BorderThickness = new Thickness(1),
            Cursor = Cursors.Hand,
            HorizontalAlignment = System.Windows.HorizontalAlignment.Left
        };
        btn.Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 59, 130, 246));
        btn.BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 59, 130, 246));
        btn.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 245, 248, 255));
        return btn;
    }

    // ═══════════════════════════════════════════════════════════════════
    //  Recover section logic
    // ═══════════════════════════════════════════════════════════════════

    private async Task ListSnapshotsForRecoverAsync()
    {
        var repo = _recoverSelectedRepo;
        if (string.IsNullOrWhiteSpace(repo))
        {
            ShowFeedbackOnDispatcher("Location path is empty.", true);
            return;
        }

        var listSnapSeq = Interlocked.Increment(ref _recoverListSnapshotsSeq);
        _busyRing.IsIndeterminate = true;
        _statusText.Text = "Collecting snapshot list from the repository...";
        SetRecoverReviewSnapshotLoading(true);
        _recoverSnapshots.Clear();

        try
        {
            string output;
            bool ok;
            string msg = "ok";

            // BENDOC Task 6 phase 4: recovery shells out via
            // RecoveryEnvironment; standard agent first tries the
            // typed "list_snapshots" IPC verb and falls back to
            // "run_cli list ..." if that verb is not implemented.
            if (BsafeUiMode.IsRecoveryMedia)
            {
                var listArgv = new List<string> { "list", "--repo", repo, "--list-disks" };
                AppendRecoverUncArgv(listArgv, repo);
                AppendRecoverEscrowArgv(listArgv);
                var listPwd = _recoverEncryptPassword.Password;
                if (!string.IsNullOrEmpty(listPwd))
                {
                    listArgv.Add("--password");
                    listArgv.Add(listPwd);
                }
                listArgv.Add("--telemetry");
                var (listEx, listStdout, listStderr) = await RecoveryEnvironment.RunArgvAsync(listArgv, TimeSpan.FromHours(1));
                if (listSnapSeq != Volatile.Read(ref _recoverListSnapshotsSeq))
                    return;
                ok = listEx == 0;
                output = listStdout ?? "";
                if (string.IsNullOrWhiteSpace(output))
                    output = listStderr ?? "";
                msg = ok ? "ok" : "list failed";
            }
            else
            {
                var listReq = new IpcMessage { Verb = "list_snapshots" };
                listReq.Fields["repo"] = repo;
                if (!string.IsNullOrEmpty(_recoverSelectedDest))
                    listReq.Fields["destination"] = _recoverSelectedDest;
                ApplyRecoverUncToRequest(listReq, repo);
                ApplyRecoverCryptoToRequest(listReq);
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

                if (listSnapSeq != Volatile.Read(ref _recoverListSnapshotsSeq))
                    return;

                if (!ok)
                {
                    var args = $"list --repo \"{EscapeCliArg(repo)}\" --list-disks";
                    if (!string.IsNullOrEmpty(_recoverSelectedDest))
                        args += $" --destination \"{EscapeCliArg(_recoverSelectedDest)}\"";
                    args += BuildRecoverUncCliSuffix(repo);
                    args += BuildRecoverEscrowCliSuffix();
                    var pwd = _recoverEncryptPassword.Password;
                    if (!string.IsNullOrEmpty(pwd))
                        args += $" --password \"{EscapeCliArg(pwd)}\"";
                    args += " --telemetry";

                    var req = new IpcMessage { Verb = "run_cli" };
                    req.Fields["args"] = args;
                    var resp = await LocalIpcClient.RequestAsync(req);
                    ok = string.Equals(GetField(resp, "ok"), "1", StringComparison.Ordinal);
                    output = GetField(resp, "output") ?? string.Empty;
                    msg = GetField(resp, "message") ?? msg;
                }

                if (listSnapSeq != Volatile.Read(ref _recoverListSnapshotsSeq))
                    return;
            }

            if (listSnapSeq != Volatile.Read(ref _recoverListSnapshotsSeq))
                return;

            AppendOutput($"[{DateTime.Now:T}] [list] {(ok ? "OK" : "ERROR")} {msg}");

            if (!ok)
            {
                _statusText.Text = "Error: list snapshots";
                var combined = (msg + " " + output).ToLowerInvariant();
                if (combined.Contains("encrypt") || combined.Contains("password") || combined.Contains("crypt"))
                {
                    SetRecoverEncryptPanelWarning("This backup location is encrypted. Enter the decryption password:");
                    ShowFeedbackOnDispatcher("This backup location appears to be encrypted. Enter the password and try again.", true);
                }
                else
                {
                    var detail = msg;
                    if (string.IsNullOrWhiteSpace(detail) || string.Equals(detail, "ok", StringComparison.OrdinalIgnoreCase))
                        detail = output.Trim();
                    ShowFeedbackOnDispatcher(
                        string.IsNullOrWhiteSpace(detail)
                            ? "Could not list snapshots. Check the Logs tab for details."
                            : detail,
                        true);
                }
                return;
            }

            if (!string.IsNullOrEmpty(output) && output.StartsWith("LIST_ERROR\t", StringComparison.Ordinal))
            {
                _statusText.Text = "Error: list snapshots";
                var u = output["LIST_ERROR\t".Length..].Trim();
                ShowFeedbackOnDispatcher(string.IsNullOrEmpty(u) ? "Could not access location path." : u, true);
                return;
            }

            _statusText.Text = "Done: list snapshots";
            CheckRecoverStoredPasswordAsync()
                .FireAndForget("recover: check stored password after list snapshots");

            var lines = output.Replace("\r", string.Empty).Split('\n', StringSplitOptions.RemoveEmptyEntries);
            foreach (var line in lines)
            {
                if (line.StartsWith("ENTRY\t", StringComparison.Ordinal))
                {
                    var parts = line.Split('\t');
                    if (parts.Length < 8) continue;
                    var filename = parts[1];
                    if (IsDiskBackupInternalBsm(filename))
                        continue;
                    var tsRaw = parts[2];
                    var tIdx = tsRaw.IndexOf('T');
                    if (tIdx >= 0)
                    {
                        var datePart = tsRaw[..tIdx];
                        var timePart = tsRaw[(tIdx + 1)..];
                        var segs = timePart.TrimEnd('Z', 'z').Split('-');
                        if (segs.Length >= 3)
                            tsRaw = datePart + "T" + string.Join(":", segs) + (timePart.EndsWith('Z') || timePart.EndsWith('z') ? "Z" : "");
                    }
                    DateTime.TryParse(tsRaw, CultureInfo.InvariantCulture, DateTimeStyles.AssumeUniversal | DateTimeStyles.AdjustToUniversal, out var tsUtc);
                    var ts = tsUtc == DateTime.MinValue ? tsUtc : tsUtc.ToLocalTime();
                    var machine = parts.Length > 3 ? parts[3] : "";
                    var volume = parts.Length > 4 ? parts[4] : "";
                    var mode = parts.Length > 5 ? parts[5] : "";
                    var fs = parts.Length > 6 ? parts[6] : "";
                    ulong.TryParse(parts.Length > 7 ? parts[7] : "0", out var size);
                    ulong backupStored = 0;
                    if (parts.Length > 8)
                        ulong.TryParse(parts[8], out backupStored);
                    _recoverSnapshots.Add(new SnapshotEntry(filename, ts, machine, volume, mode, fs, size, backupStored, false));
                }
                else if (line.StartsWith("DISK\t", StringComparison.Ordinal))
                {
                    var parts = line.Split('\t');
                    if (parts.Length < 2) continue;
                    var diskFilename = parts[1];
                    var diskTs = DateTime.MinValue;
                    var diskMachine = "";
                    var diskVolCount = 0;
                    ulong diskTotalBytes = 0;
                    var diskVolCsv = "";
                    ulong diskBackupStored = 0;
                    if (parts.Length >= 7)
                    {
                        var tsRaw = parts[2];
                        var tIdx2 = tsRaw.IndexOf('T');
                        if (tIdx2 >= 0)
                        {
                            var datePart2 = tsRaw[..tIdx2];
                            var timePart2 = tsRaw[(tIdx2 + 1)..];
                            var segs2 = timePart2.TrimEnd('Z', 'z').Split('-');
                            if (segs2.Length >= 3)
                                tsRaw = datePart2 + "T" + string.Join(":", segs2) + (timePart2.EndsWith('Z') || timePart2.EndsWith('z') ? "Z" : "");
                        }
                        DateTime.TryParse(tsRaw, CultureInfo.InvariantCulture, DateTimeStyles.AssumeUniversal | DateTimeStyles.AdjustToUniversal, out var diskTsUtc);
                        diskTs = diskTsUtc == DateTime.MinValue ? diskTsUtc : diskTsUtc.ToLocalTime();
                        diskMachine = parts[3];
                        int.TryParse(parts[4], out diskVolCount);
                        ulong.TryParse(parts[5], out diskTotalBytes);
                        diskVolCsv = parts[6];
                        if (parts.Length > 7)
                            ulong.TryParse(parts[7], out diskBackupStored);
                    }
                    _recoverSnapshots.Add(new SnapshotEntry(diskFilename, diskTs, diskMachine, "", "", "", diskTotalBytes, diskBackupStored, true, diskVolCount, diskVolCsv));
                }
            }

            _recoverSnapshots.Sort((a, b) => b.Timestamp.CompareTo(a.Timestamp));

            if (_recoverSnapshotList != null)
            {
                _recoverSnapshotList.Items.Clear();
                foreach (var entry in _recoverSnapshots)
                {
                    string volText;
                    if (entry.IsDisk)
                        volText = string.IsNullOrEmpty(entry.VolumesCsv) ? $"Disk ({entry.VolumeCount} vol)" : entry.VolumesCsv.Replace(",", ", ");
                    else
                        volText = entry.Volume;

                    _recoverSnapshotList.Items.Add(new SnapshotDisplayItem
                    {
                        DateTimeText = entry.Timestamp == DateTime.MinValue ? "-" : entry.Timestamp.ToString("G"),
                        Volume = volText,
                        Type = entry.IsDisk ? "Disk" : "Volume",
                        SourceSize = FormatSizeHuman(entry.SizeBytes),
                        BackupSize = entry.BackupSizeBytes > 0 ? FormatSizeHuman(entry.BackupSizeBytes) : "-",
                        Machine = entry.Machine,
                        Entry = entry
                    });
                }
                if (_recoverSnapshotList.Items.Count > 0)
                    _recoverSnapshotList.SelectedIndex = 0;
            }

            if (_recoverSnapshots.Count == 0)
            {
                AppendOutput($"[{DateTime.Now:T}] [list] No snapshots found at backup location {repo}.");
                ShowFeedbackOnDispatcher(
                    "No snapshots found. Verify the backup location path, SMB credentials for UNC paths, and that backups have completed.",
                    true);
            }
        }
        catch (Exception ex)
        {
            if (listSnapSeq != Volatile.Read(ref _recoverListSnapshotsSeq))
                return;
            AppendOutput($"[{DateTime.Now:T}] [list] ERROR {ex.Message}");
            _statusText.Text = "Error: list snapshots";
            ShowFeedbackOnDispatcher("Could not list snapshots: " + ex.Message, true);
        }
        finally
        {
            if (listSnapSeq == Volatile.Read(ref _recoverListSnapshotsSeq))
            {
                SetRecoverReviewSnapshotLoading(false);
                _busyRing.IsIndeterminate = false;
                UpdateRecoverWizardFooter();
            }
        }
    }

    private void OpenSnapshotBrowserFromRecover()
    {
        if (!RequireLicense("Browse files")) return;
        if (string.IsNullOrWhiteSpace(_recoverSelectedRepo))
        {
            ShowFeedbackOnDispatcher("No location selected.", true);
            return;
        }
        if (_recoverSelectedSnapshot == null)
        {
            ShowFeedbackOnDispatcher("No snapshot selected.", true);
            return;
        }
        var exePath = GetBsafeExePath();
        var pwd = _recoverEncryptPassword.Password;
        var uncU = _recoverUncUser.Text?.Trim();
        var w = new SnapshotBrowserWindow(exePath, _recoverSelectedRepo, _recoverSelectedSnapshot.Filename, _recoverSelectedDest, string.IsNullOrEmpty(pwd) ? null : pwd,
            string.IsNullOrEmpty(uncU) ? null : uncU, _recoverUncPassword.Password, BuildRecoverEscrowContext())
        {
            Owner = this
        };
        w.Show();
    }

    private async Task RestoreToImageFromRecoverAsync()
    {
        if (!RequireLicense("Restore")) return;
        if (_recoverSelectedSnapshot == null)
        {
            ShowFeedbackOnDispatcher("No snapshot selected.", true);
            return;
        }

        var repo = _recoverSelectedRepo;
        if (string.IsNullOrWhiteSpace(repo))
        {
            ShowFeedbackOnDispatcher("No location selected.", true);
            return;
        }

        var outPath = _recoverImgOutPath.Text?.Trim();
        if (string.IsNullOrWhiteSpace(outPath))
        {
            ShowFeedbackOnDispatcher("Choose an output path for the image.", true);
            return;
        }

        if (_operationRunning)
        {
            ShowFeedbackOnDispatcher("Another operation is already running.", true);
            return;
        }
        _operationRunning = true;

        var manifest = _recoverSelectedSnapshot.Filename;
        var isDisk = _recoverSelectedSnapshot.IsDisk;
        var formatTag = (_recoverImgFormat.SelectedItem as ComboBoxItem)?.Tag as string ?? "vhdx-dynamic";
        BeginRestoreCancelSession(outPath, IsPhysicalRestoreTarget(outPath), formatTag);

        List<string>? imgArgv = null;
        string? args = null;
        if (BsafeUiMode.IsRecoveryMedia)
        {
            if (formatTag == "wim" && !isDisk)
            {
                imgArgv = new List<string> { "export-wim", "--repo", repo };
                if (!string.IsNullOrEmpty(_recoverSelectedDest))
                {
                    imgArgv.Add("--destination");
                    imgArgv.Add(_recoverSelectedDest);
                }
                AppendRecoverUncArgv(imgArgv, repo);
                AppendRecoverEscrowArgv(imgArgv);
                imgArgv.Add("--manifest");
                imgArgv.Add(manifest);
                imgArgv.Add("--out");
                imgArgv.Add(outPath);
                imgArgv.Add("--telemetry");
            }
            else
            {
                imgArgv = new List<string> { "restore", "--repo", repo };
                if (!string.IsNullOrEmpty(_recoverSelectedDest))
                {
                    imgArgv.Add("--destination");
                    imgArgv.Add(_recoverSelectedDest);
                }
                AppendRecoverUncArgv(imgArgv, repo);
                AppendRecoverEscrowArgv(imgArgv);
                if (isDisk)
                {
                    imgArgv.Add("--disk-manifest");
                    imgArgv.Add(manifest);
                }
                else
                {
                    imgArgv.Add("--manifest");
                    imgArgv.Add(manifest);
                }
                imgArgv.Add("--out");
                imgArgv.Add(outPath);
                imgArgv.Add("--format");
                imgArgv.Add(formatTag);
                if (_recoverImgBootable.IsChecked == true)
                    imgArgv.Add("--boot");
                if (_recoverImgWrapDisk.IsChecked == true)
                    imgArgv.Add("--wrap-volume-disk");
                var outSizePe = _recoverImgOutSize.Text?.Trim();
                if (!string.IsNullOrWhiteSpace(outSizePe))
                {
                    var unit = (_recoverImgSizeUnit.SelectedItem as ComboBoxItem)?.Content?.ToString() ?? "GB";
                    imgArgv.Add("--out-size");
                    imgArgv.Add(outSizePe + unit);
                }
                var extraFreePe = _recoverImgExtraFree.Text?.Trim();
                if (!string.IsNullOrWhiteSpace(extraFreePe))
                {
                    var unit = (_recoverImgFreeUnit.SelectedItem as ComboBoxItem)?.Content?.ToString() ?? "GB";
                    imgArgv.Add("--extra-free");
                    imgArgv.Add(extraFreePe + unit);
                }
                if (_recoverImgDhr.IsChecked == true)
                {
                    imgArgv.Add("--dhr");
                    var driverPath = _recoverImgDriverPath.Text?.Trim();
                    if (!string.IsNullOrWhiteSpace(driverPath))
                    {
                        imgArgv.Add("--driver-path");
                        imgArgv.Add(driverPath);
                    }
                }
                if (_recoverImgBestEffort.IsChecked == true)
                    imgArgv.Add("--best-effort");
                var workersPe = _recoverImgWorkers.Text?.Trim();
                if (!string.IsNullOrWhiteSpace(workersPe) && workersPe != "0")
                {
                    imgArgv.Add("--restore-workers");
                    imgArgv.Add(workersPe);
                }
                if (_recoverImgPackOrder.IsChecked == true)
                    imgArgv.Add("--restore-pack-order");
                imgArgv.Add("--telemetry");
            }
            var pwd = _recoverEncryptPassword.Password;
            if (!string.IsNullOrEmpty(pwd))
            {
                imgArgv.Add("--password");
                imgArgv.Add(pwd);
            }
        }
        else
        {
            if (formatTag == "wim" && !isDisk)
            {
                args = $"export-wim --repo \"{EscapeCliArg(repo)}\"";
                if (!string.IsNullOrEmpty(_recoverSelectedDest))
                    args += $" --destination \"{EscapeCliArg(_recoverSelectedDest)}\"";
                args += BuildRecoverUncCliSuffix(repo);
                args += BuildRecoverEscrowCliSuffix();
                args += $" --manifest \"{EscapeCliArg(manifest)}\"";
                args += $" --out \"{EscapeCliArg(outPath)}\"";
                args += " --telemetry";
            }
            else
            {
                args = $"restore --repo \"{EscapeCliArg(repo)}\"";
                if (!string.IsNullOrEmpty(_recoverSelectedDest))
                    args += $" --destination \"{EscapeCliArg(_recoverSelectedDest)}\"";
                args += BuildRecoverUncCliSuffix(repo);
                args += BuildRecoverEscrowCliSuffix();

                if (isDisk)
                    args += $" --disk-manifest \"{EscapeCliArg(manifest)}\"";
                else
                    args += $" --manifest \"{EscapeCliArg(manifest)}\"";

                args += $" --out \"{EscapeCliArg(outPath)}\"";
                args += $" --format {formatTag}";

                if (_recoverImgBootable.IsChecked == true)
                    args += " --boot";
                if (_recoverImgWrapDisk.IsChecked == true)
                    args += " --wrap-volume-disk";

                var outSize = _recoverImgOutSize.Text?.Trim();
                if (!string.IsNullOrWhiteSpace(outSize))
                {
                    var unit = (_recoverImgSizeUnit.SelectedItem as ComboBoxItem)?.Content?.ToString() ?? "GB";
                    args += $" --out-size {outSize}{unit}";
                }

                var extraFree = _recoverImgExtraFree.Text?.Trim();
                if (!string.IsNullOrWhiteSpace(extraFree))
                {
                    var unit = (_recoverImgFreeUnit.SelectedItem as ComboBoxItem)?.Content?.ToString() ?? "GB";
                    args += $" --extra-free {extraFree}{unit}";
                }

                if (_recoverImgDhr.IsChecked == true)
                {
                    args += " --dhr";
                    var driverPath = _recoverImgDriverPath.Text?.Trim();
                    if (!string.IsNullOrWhiteSpace(driverPath))
                        args += $" --driver-path \"{EscapeCliArg(driverPath)}\"";
                }

                if (_recoverImgBestEffort.IsChecked == true)
                    args += " --best-effort";

                var workers = _recoverImgWorkers.Text?.Trim();
                if (!string.IsNullOrWhiteSpace(workers) && workers != "0")
                    args += $" --restore-workers {workers}";

                if (_recoverImgPackOrder.IsChecked == true)
                    args += " --restore-pack-order";

                args += " --telemetry";
            }

            var pwdAgent = _recoverEncryptPassword.Password;
            if (!string.IsNullOrEmpty(pwdAgent))
                args += $" --password \"{EscapeCliArg(pwdAgent)}\"";
        }

        _busyRing.IsIndeterminate = true;
        _statusText.Text = "Restoring to image...";
        ResetWinPeRestoreTelemetryState();
        UpdateGlobalActivityBar("restore",
            "Starting restore...",
            BsafeUiMode.IsRecoveryMedia ? 0 : 1,
            indeterminate: BsafeUiMode.IsRecoveryMedia,
            showCancel: true);
        var ok = false;
        var exitCode = 1;
        var cancelled = false;
        string? failureDetail = null;
        string combinedOutput = "";
        try
        {
            string output;
            IpcMessage? resp = null;
            if (BsafeUiMode.IsRecoveryMedia)
            {
                var (imgCode, imgOut, imgErr) = await RecoveryEnvironment.RunArgvAsync(
                    imgArgv!, TimeSpan.FromHours(8), _restoreCancelSession!.Token,
                    onStdoutLine: line => QueueWinPeRestoreTelemetryLine(line, "Restore"));
                exitCode = imgCode;
                cancelled = IsRestoreExitCancelled(imgCode, imgOut + imgErr);
                ok = imgCode == 0;
                output = string.IsNullOrWhiteSpace(imgOut) ? imgErr : imgOut;
                combinedOutput = output;
                AppendOutput($"[{DateTime.Now:T}] [recover] {(ok ? "OK" : cancelled ? "CANCELLED" : "ERROR")} exit {imgCode}");
            }
            else
            {
                var req = new IpcMessage { Verb = "run_cli" };
                req.Fields["args"] = args!;
                resp = await LocalIpcClient.RequestAsync(req);
                ok = string.Equals(GetField(resp, "ok"), "1", StringComparison.Ordinal);
                exitCode = int.TryParse(GetField(resp, "exitCode"), out var ec) ? ec : (ok ? 0 : 1);
                output = GetField(resp, "output") ?? string.Empty;
                combinedOutput = output;
                cancelled = IsRestoreExitCancelled(exitCode, output);
                AppendOutput($"[{DateTime.Now:T}] [recover] {(ok ? "OK" : cancelled ? "CANCELLED" : "ERROR")} {GetField(resp, "message")}");
            }
            if (!string.IsNullOrWhiteSpace(output))
                AppendOutput(output);
            if (!ok && !cancelled)
            {
                failureDetail = ExtractFirstError(output)
                    ?? (resp != null ? GetField(resp, "message") : null)
                    ?? "The restore operation reported an error.";
            }
        }
        catch (Exception ex)
        {
            AppendOutput($"[{DateTime.Now:T}] [recover] ERROR " + ex.Message);
            ok = false;
            failureDetail = ex.Message;
        }
        finally
        {
            EndRestoreCancelSession(ok, exitCode, combinedOutput);
            _operationRunning = false;
            _busyRing.IsIndeterminate = false;
            _statusText.Text = ok ? "Done: restore" : cancelled ? "Restore cancelled" : "Error: restore";
            HideGlobalActivityBar();
        }

        var rebootAfter = _recoverImgRebootAfter.IsChecked == true;
        if (ok)
        {
            System.Windows.MessageBox.Show(this,
                "Restore finished successfully.\n\nOutput:\n" + outPath,
                "Restore complete",
                MessageBoxButton.OK,
                MessageBoxImage.Information);
            if (rebootAfter)
                TryRequestRebootAfterRestore();
        }
        else if (cancelled)
        {
            System.Windows.MessageBox.Show(this,
                "Restore was cancelled.\n\nAny incomplete image file was removed when possible.",
                "Restore cancelled",
                MessageBoxButton.OK,
                MessageBoxImage.Information);
        }
        else
        {
            var msg = string.IsNullOrWhiteSpace(failureDetail) ? "See the Logs tab for details." : failureDetail;
            System.Windows.MessageBox.Show(this,
                "Restore did not complete successfully.\n\n" + msg,
                "Restore failed",
                MessageBoxButton.OK,
                MessageBoxImage.Error);
        }
    }

    private async Task PickImageOutputPathAsync()
    {
        var formatTag = (_recoverImgFormat.SelectedItem as ComboBoxItem)?.Tag as string ?? "vhdx-dynamic";
        if (formatTag == "wim")
        {
            // BENDOC Task 6 phase 4: recovery uses the classic
            // WinForms SaveFileDialog (Vista IFileDialog often
            // missing in WinPE); standard agent uses the WPF
            // Microsoft.Win32 SaveFileDialog.
            if (BsafeUiMode.IsRecoveryMedia)
            {
                using var sdlg = new WinForms.SaveFileDialog
                {
                    Filter = "WIM files|*.wim|All files|*.*",
                    DefaultExt = "wim",
                    FileName = "restore.wim",
                    AutoUpgradeEnabled = false,
                    RestoreDirectory = true,
                    InitialDirectory = GetRecoverBrowseInitialDirectory()
                };
                var hh = new WindowInteropHelper(this);
                Win32Window? sow = hh.Handle != IntPtr.Zero ? new Win32Window(hh.Handle) : null;
                if ((sow != null ? sdlg.ShowDialog(sow) : sdlg.ShowDialog()) != WinForms.DialogResult.OK) return;
                _recoverImgOutPath.Text = sdlg.FileName;
            }
            else
            {
                var dlg = new Microsoft.Win32.SaveFileDialog
                {
                    Filter = "WIM files|*.wim|All files|*.*",
                    DefaultExt = "wim",
                    FileName = "restore.wim"
                };
                if (dlg.ShowDialog() != true) return;
                _recoverImgOutPath.Text = dlg.FileName;
            }
        }
        else
        {
            // BENDOC Task 6 phase 4: recovery host saves the image
            // as a file (no folder browser in WinPE); standard
            // agent picks a folder and appends "restore.<ext>".
            if (BsafeUiMode.IsRecoveryMedia)
            {
                var ext = formatTag switch
                {
                    "img" or "raw" => ".img",
                    "vhd" or "vhd-dynamic" => ".vhd",
                    _ => ".vhdx"
                };
                var filter = formatTag switch
                {
                    "img" or "raw" => "Raw / IMG (*.img)|*.img|All files|*.*",
                    "vhd" or "vhd-dynamic" => "VHD (*.vhd)|*.vhd|All files|*.*",
                    "vhdx" or "vhdx-dynamic" => "VHDX (*.vhdx)|*.vhdx|All files|*.*",
                    _ => "VHDX (*.vhdx)|*.vhdx|All files|*.*"
                };
                using var sdlg = new WinForms.SaveFileDialog
                {
                    Title = "Save restore image as",
                    Filter = filter,
                    DefaultExt = ext.TrimStart('.'),
                    FileName = "restore" + ext,
                    AutoUpgradeEnabled = false,
                    OverwritePrompt = true,
                    RestoreDirectory = true,
                    InitialDirectory = GetRecoverBrowseInitialDirectory()
                };
                var hh = new WindowInteropHelper(this);
                Win32Window? sow = hh.Handle != IntPtr.Zero ? new Win32Window(hh.Handle) : null;
                if ((sow != null ? sdlg.ShowDialog(sow) : sdlg.ShowDialog()) != WinForms.DialogResult.OK) return;
                _recoverImgOutPath.Text = sdlg.FileName;
            }
            else
            {
                var picked = await PickFolderAsync();
                if (string.IsNullOrEmpty(picked)) return;
                var ext = formatTag switch
                {
                    "img" or "raw" => ".img",
                    "vhd" or "vhd-dynamic" => ".vhd",
                    _ => ".vhdx"
                };
                _recoverImgOutPath.Text = Path.Combine(picked, "restore" + ext);
            }
        }
    }

    private static string FormatSnapshotDescLine(SnapshotEntry snap)
    {
        var tsText = snap.Timestamp == DateTime.MinValue ? snap.Filename : snap.Timestamp.ToString("G");
        var src = FormatSizeHuman(snap.SizeBytes);
        var bak = snap.BackupSizeBytes > 0 ? FormatSizeHuman(snap.BackupSizeBytes) : "-";
        return $"Snapshot: {tsText}  |  {snap.Volume}  |  {(snap.IsDisk ? "Disk" : "Volume")}  |  source {src}  |  in repo {bak}";
    }

    private void SetRecoverEncryptPanelWarning(string message)
    {
        if (_recoverEncryptPanel == null) return;
        _recoverEncryptPanel.BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(120, 234, 179, 8));
        _recoverEncryptPanel.Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 30, 28, 20));
        if (_recoverEncryptMessage != null)
        {
            _recoverEncryptMessage.Text = message;
            _recoverEncryptMessage.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(220, 251, 191, 36));
        }
    }

    private void ResetRecoverEncryptPanelStyle()
    {
        if (_recoverEncryptPanel == null) return;
        _recoverEncryptPanel.BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(60, 70, 82, 150));
        _recoverEncryptPanel.Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 22, 25, 48));
        if (_recoverEncryptMessage != null)
        {
            _recoverEncryptMessage.Text = "Decryption password (for encrypted backup locations):";
            _recoverEncryptMessage.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 170, 180, 210));
        }
    }

    private async Task CheckRecoverStoredPasswordAsync()
    {
        if (string.IsNullOrWhiteSpace(_recoverSelectedRepo))
            return;

        // BENDOC Task 6 phase 4: the recovery host has no IPC
        // channel to query the service for a stored credential
        // and WinPE has no per-user Credential Manager hive, so
        // there is nothing to check.
        if (BsafeUiMode.IsRecoveryMedia)
        {
            await Task.CompletedTask;
            return;
        }

        try
        {
            var req = new IpcMessage { Verb = "has_repo_encrypt_password" };
            req.Fields["repo"] = _recoverSelectedRepo;
            var resp = await LocalIpcClient.RequestAsync(req);
            var has = string.Equals(GetField(resp, "has"), "1", StringComparison.Ordinal);

            ResetRecoverEncryptPanelStyle();
            if (_recoverStoredKeyNote != null)
            {
                if (has)
                {
                    _recoverStoredKeyNote.Text = "A stored encryption password was found in Windows Credential Manager and will be used automatically. You can override it by entering a password above.";
                    _recoverStoredKeyNote.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 74, 222, 128));
                    _recoverStoredKeyNote.Visibility = Visibility.Visible;
                }
                else
                {
                    _recoverStoredKeyNote.Text = "";
                    _recoverStoredKeyNote.Visibility = Visibility.Collapsed;
                }
            }
        }
        catch
        {
            // Non-critical; stored password check failure should not block the flow
        }
    }

    private static string FormatSizeHuman(ulong bytes)
    {
        const double TB = 1024.0 * 1024 * 1024 * 1024;
        const double GB = 1024.0 * 1024 * 1024;
        const double MB = 1024.0 * 1024;
        const double KB = 1024.0;
        if (bytes >= (ulong)TB) return $"{bytes / TB:F1} TB";
        if (bytes >= (ulong)GB) return $"{bytes / GB:F1} GB";
        if (bytes >= (ulong)MB) return $"{bytes / MB:F1} MB";
        if (bytes >= (ulong)KB) return $"{bytes / KB:F0} KB";
        return $"{bytes} B";
    }
}
