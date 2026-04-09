using System.Diagnostics;
using System.IO;
using System.Text;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Threading;

namespace Bsafe.PeBuilder;

public partial class MainWindow
{
    private static string SetupDocsUrl =>
        string.IsNullOrWhiteSpace(Environment.GetEnvironmentVariable("BSAFE_DOCS_PE_BUILDER"))
            ? "https://www.bsafesoft.com/docs/user/USER_RECOVERY_USB_WINPE_SETUP.html"
            : Environment.GetEnvironmentVariable("BSAFE_DOCS_PE_BUILDER")!.Trim();

    public MainWindow()
    {
        InitializeComponent();
        Loaded += OnLoaded;
    }

    private void OnLoaded(object sender, RoutedEventArgs e)
    {
        var fromExe = RepoPathHelper.FindRepoRootFrom(RepoPathHelper.AppInstallDirectory);
        var fromCwd = RepoPathHelper.FindRepoRootFrom(Environment.CurrentDirectory);
        RepoPathBox.Text = fromExe ?? fromCwd ?? "";
        SyncOutputPanels();
        AdkStatusText.Text = "Checking Windows ADK and WinPE…";
        AdkStatusText.Foreground = new System.Windows.Media.SolidColorBrush(
            System.Windows.Media.Color.FromRgb(170, 180, 200));
        SetStatus("Checking removable drives and ADK (first open may take a few seconds)…");

        Dispatcher.BeginInvoke(
            () =>
            {
                try
                {
                    RefreshAdkUi();
                    RefreshUsbCombo();
                    SetStatus("Ready.");
                }
                catch (Exception ex)
                {
                    SetStatus("Could not refresh ADK or drives. Use Check again or see error dialog.");
                    MessageBox.Show(this,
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
        AdkWinPeProbe.DetectAdkWinPe(out var ok, out var msg);
        AdkStatusText.Text = msg;
        AdkStatusText.Foreground = ok
            ? new System.Windows.Media.SolidColorBrush(System.Windows.Media.Color.FromRgb(130, 200, 150))
            : new System.Windows.Media.SolidColorBrush(System.Windows.Media.Color.FromRgb(251, 191, 36));
    }

    private void RefreshUsbCombo()
    {
        UsbCombo.Items.Clear();
        foreach (var (letter, label) in AdkWinPeProbe.ListRemovableUsbDrives())
            UsbCombo.Items.Add(new ComboBoxItem { Content = label, Tag = letter.ToString() });
        if (UsbCombo.Items.Count == 0)
            UsbCombo.Items.Add(new ComboBoxItem
            {
                Content = "(No removable drive detected — connect USB, then Refresh drives)",
                IsEnabled = false
            });
        else
            UsbCombo.SelectedIndex = 0;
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
    }

    private void OnOutputModeChanged(object sender, RoutedEventArgs e) => SyncOutputPanels();

    private void OnSetupDocsClick(object sender, RoutedEventArgs e)
    {
        OpenUrl(SetupDocsUrl);
        SetStatus("Open the setup guide, install the ADK and WinPE add-on, then click Check again.");
    }

    private void OnMicrosoftAdkClick(object sender, RoutedEventArgs e)
    {
        OpenUrl(AdkWinPeProbe.MicrosoftAdkUrl);
        SetStatus("Microsoft hosts the ADK downloads.");
    }

    private void OnRefreshAdkClick(object sender, RoutedEventArgs e)
    {
        RefreshAdkUi();
        RefreshUsbCombo();
        SetStatus("Refreshed ADK status and USB list.");
    }

    private void OnRefreshUsbClick(object sender, RoutedEventArgs e)
    {
        RefreshUsbCombo();
        SetStatus("USB list refreshed.");
    }

    private void OpenUrl(string url)
    {
        try
        {
            Process.Start(new ProcessStartInfo { FileName = url, UseShellExecute = true });
        }
        catch (Exception ex)
        {
            MessageBox.Show(this, "Could not open browser: " + ex.Message, "BSAFE PE Builder", MessageBoxButton.OK,
                MessageBoxImage.Warning);
        }
    }

    private void SetStatus(string text) => StatusText.Text = text;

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

    private void OnCopyCliClick(object sender, RoutedEventArgs e)
    {
        var repo = ResolveRepoRoot();
        if (string.IsNullOrEmpty(repo) || !File.Exists(Path.Combine(repo, "tools", "Build-RecoveryIso.ps1")))
        {
            MessageBox.Show(this,
                "Set a valid folder that contains tools\\Build-RecoveryIso.ps1 (full customer package or repo checkout).",
                "BSAFE PE Builder", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        if (ChkPublishOnly.IsChecked != true && RbUsb.IsChecked == true &&
            !TryGetSelectedUsbLetter(out _))
        {
            MessageBox.Show(this,
                "USB mode needs a drive: pick a removable drive, or type one drive letter under Advanced.",
                "BSAFE PE Builder",
                MessageBoxButton.OK,
                MessageBoxImage.Warning);
            return;
        }

        var script = Path.Combine(repo, "tools", "Build-RecoveryIso.ps1");
        var ps = FindPowerShellExe();
        var sb = new StringBuilder();
        sb.Append('"').Append(ps).Append("\" -NoProfile -ExecutionPolicy Bypass -File \"");
        sb.Append(script.Replace("\"", "\\\"")).Append('"');
        AppendScriptParams(sb, out _, out _, repo);
        try
        {
            Clipboard.SetText(sb.ToString());
            SetStatus("Command copied to clipboard. Run it from an elevated PowerShell if needed.");
        }
        catch (Exception ex)
        {
            MessageBox.Show(this, "Copy failed: " + ex.Message, "BSAFE PE Builder", MessageBoxButton.OK,
                MessageBoxImage.Warning);
        }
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
            if (ChkForceIso.IsChecked == true) sb.Append(" -ForceMedia");
        }
    }

    private void OnStartBuildClick(object sender, RoutedEventArgs e)
    {
        AdkWinPeProbe.DetectAdkWinPe(out var adkOk, out _);
        if (!adkOk)
        {
            var open = MessageBox.Show(this,
                "BSAFE PE Builder could not find the Windows ADK with WinPE on this PC.\n\nOpen the setup guide?",
                "Install ADK and WinPE", MessageBoxButton.YesNo, MessageBoxImage.Information, MessageBoxResult.Yes);
            if (open == MessageBoxResult.Yes) OpenUrl(SetupDocsUrl);
            return;
        }

        var repo = ResolveRepoRoot();
        if (string.IsNullOrEmpty(repo))
        {
            MessageBox.Show(this,
                "Could not find tools\\Build-RecoveryIso.ps1.\n\n" +
                "If you use the customer zip package, extract the entire folder and run BSAFE.PeBuilder.exe from there " +
                "(keep tools, dist, and bsafe_ui next to the exe). Or type the folder path above.",
                "BSAFE PE Builder", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        var script = Path.Combine(repo, "tools", "Build-RecoveryIso.ps1");
        if (!File.Exists(script))
        {
            MessageBox.Show(this, "That folder does not contain tools\\Build-RecoveryIso.ps1.", "BSAFE PE Builder",
                MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        if (ChkPublishOnly.IsChecked != true && RbUsb.IsChecked == true)
        {
            if (!TryGetSelectedUsbLetter(out var letter))
            {
                MessageBox.Show(this, "Select a USB drive, or type a drive letter under Advanced.", "BSAFE PE Builder",
                    MessageBoxButton.OK, MessageBoxImage.Warning);
                return;
            }

            var friendly = letter + ":";
            var manual = (ManualUsbLetter.Text ?? "").Trim();
            if (manual.Length == 1 && char.IsLetter(manual[0]))
                friendly = char.ToUpperInvariant(manual[0]) + ":";
            else if (UsbCombo.SelectedItem is ComboBoxItem cbi && cbi.Tag is string t && t.Length == 1 &&
                     char.IsLetter(t[0]) && cbi.Content != null)
                friendly = cbi.Content.ToString() ?? friendly;
            var r = MessageBox.Show(this,
                "This will erase the selected volume and write a BSAFE WinPE recovery USB.\n\nSelected: " + friendly +
                "\n\nContinue?", "Confirm USB target", MessageBoxButton.YesNo, MessageBoxImage.Warning,
                MessageBoxResult.No);
            if (r != MessageBoxResult.Yes) return;
        }
        else if (ChkPublishOnly.IsChecked != true && RbIso.IsChecked == true)
        {
            var r = MessageBox.Show(this,
                "This starts an elevated build (several minutes). Output: dist\\BSAFE-Recovery.iso under your BSAFE folder.\n\nContinue?",
                "Build recovery ISO", MessageBoxButton.YesNo, MessageBoxImage.Information, MessageBoxResult.Yes);
            if (r != MessageBoxResult.Yes) return;
        }

        try
        {
            var ps = FindPowerShellExe();
            var args = new StringBuilder();
            args.Append("-NoProfile -ExecutionPolicy Bypass -File \"");
            args.Append(script.Replace("\"", "\\\"")).Append('"');
            AppendScriptParams(args, out _, out _, repo);

            Process.Start(new ProcessStartInfo
            {
                FileName = ps,
                Arguments = args.ToString(),
                WorkingDirectory = repo,
                Verb = "runas",
                UseShellExecute = true
            });
            SetStatus("Accept the UAC prompt. A console window will show build progress.");
        }
        catch (Exception ex)
        {
            MessageBox.Show(this, "Could not start build: " + ex.Message, "BSAFE PE Builder", MessageBoxButton.OK,
                MessageBoxImage.Error);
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
}
