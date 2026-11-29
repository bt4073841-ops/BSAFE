// BENDOC Task 6 phase 3: this MainWindow partial was historically
// gated by `#if BSAFE_RECOVERY_MEDIA`. It is now compiled in BOTH
// builds. See `MainWindow.RecoveryDriversUi.cs` for the full
// rationale; in particular `BuildRecoveryCliSection` is never
// called from standard-build control flow (the matching
// `RegisterSection("cli", ...)` in MainWindow.xaml.cs is still
// inside `#if BSAFE_RECOVERY_MEDIA`), and the shutdown/reboot
// helpers are only wired up inside that section's UI which the
// standard build never instantiates.
using System.Diagnostics;
using System.IO;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Documents;
using System.Windows.Interop;
using System.Windows.Media;
using WinForms = System.Windows.Forms;
using FontFamily = System.Windows.Media.FontFamily;
using Orientation = System.Windows.Controls.Orientation;

namespace bsafe_ui;

public partial class MainWindow
{
    private UIElement BuildRecoveryCliSection()
    {
        var sp = new StackPanel();
        sp.Children.Add(SectionTitle("Command line"));
        var intro = new TextBlock
        {
            Text =
                "Use bsafe_recovery.exe from this folder for scripting and advanced workflows. This build has no backup commands. Typical flow: list snapshots, then restore or get files. " +
                "Use Command Prompt for diskpart, dism, and drvload. Windows PowerShell appears only if your WinPE image was built with the optional PowerShell packages (see Build-RecoveryIso.ps1). " +
                "WinPE usually has no working Windows Explorer; use Browse Files for the same classic file dialog as the Drivers tab (all file types). After you pick a file, its full path is copied to the clipboard for use in Command Prompt or PowerShell.",
            FontSize = 13,
            TextWrapping = TextWrapping.Wrap,
            Foreground = new System.Windows.Media.SolidColorBrush(System.Windows.Media.Color.FromArgb(210, 180, 190, 215)),
            Margin = new Thickness(2, 0, 0, 12)
        };
        sp.Children.Add(intro);

        var examples = new TextBlock
        {
            FontSize = 12,
            TextWrapping = TextWrapping.Wrap,
            Foreground = new System.Windows.Media.SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 150, 160, 190)),
            Margin = new Thickness(2, 0, 0, 8),
            Inlines =
            {
                new Run("Examples (run from the folder that contains bsafe_recovery.exe):\n") { FontWeight = FontWeights.SemiBold },
                new Run(
                    "bsafe_recovery.exe list --no-reg --repo D:\\Backups\\MyPC --list-disks --telemetry\n" +
                    "bsafe_recovery.exe restore --no-reg --repo ... --manifest ... --out D:\\disk.vhdx --format vhdx-dynamic --telemetry\n" +
                    "bsafe_recovery.exe browse --no-reg --repo ... --manifest ... --path \\\\ --list-dir\n")
            }
        };
        sp.Children.Add(examples);

        var row = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 8, 0, 0) };
        row.Children.Add(BtnSub("Command Prompt", (_, _) => OpenRecoveryExternalShell(usePowerShell: false)));
        row.Children.Add(BtnSub("Windows PowerShell", (_, _) => OpenRecoveryExternalShell(usePowerShell: true)));
        row.Children.Add(BtnSub("Browse Files", (_, _) => ShowRecoveryBrowseFilesDialog()));
        row.Children.Add(BtnSub("Copy tool path", (_, _) =>
        {
            try
            {
                System.Windows.Clipboard.SetText(RecoveryEnvironment.CliPath);
                ShowFeedbackOnDispatcher("Path copied to clipboard.", false);
            }
            catch (Exception ex)
            {
                ShowFeedbackOnDispatcher("Copy failed: " + ex.Message, true);
            }
        }));
        sp.Children.Add(GlassCard(row, 12, 12));

        return sp;
    }

    /// <summary>Directory containing bsafe_recovery.exe (starting folder for cmd/powershell).</summary>
    private static string GetRecoveryToolsDirectory()
    {
        var dir = Path.GetDirectoryName(RecoveryEnvironment.CliPath);
        if (string.IsNullOrEmpty(dir)) dir = AppContext.BaseDirectory;
        return dir;
    }

    /// <summary>
    /// Same WinPE-safe pattern as driver browse: WinForms <see cref="WinForms.OpenFileDialog"/> with
    /// <see cref="WinForms.FileDialog.AutoUpgradeEnabled"/> false (classic dialog), all files (*.*).
    /// </summary>
    private void ShowRecoveryBrowseFilesDialog()
    {
        try
        {
            using var dlg = new WinForms.OpenFileDialog
            {
                Title = "Browse Files",
                Filter = "All files (*.*)|*.*",
                CheckFileExists = true,
                AutoUpgradeEnabled = false,
                RestoreDirectory = true,
                DereferenceLinks = true
            };
            dlg.InitialDirectory = GetRecoverBrowseInitialDirectory();
            var helper = new WindowInteropHelper(this);
            Win32Window? owner = helper.Handle != IntPtr.Zero ? new Win32Window(helper.Handle) : null;
            var dr = owner != null ? dlg.ShowDialog(owner) : dlg.ShowDialog();
            if (dr != WinForms.DialogResult.OK) return;

            try
            {
                System.Windows.Clipboard.SetText(dlg.FileName);
                ShowFeedbackOnDispatcher("File path copied to clipboard.", false);
            }
            catch (Exception ex)
            {
                ShowFeedbackOnDispatcher("Could not copy path: " + ex.Message, true);
            }
        }
        catch (Exception ex)
        {
            ShowFeedbackOnDispatcher("Could not open file browser: " + ex.Message, true);
        }
    }

    private void OpenRecoveryExternalShell(bool usePowerShell)
    {
        try
        {
            var dir = GetRecoveryToolsDirectory();
            var systemDir = Environment.GetFolderPath(Environment.SpecialFolder.System);
            if (usePowerShell)
            {
                var psExe = Path.Combine(systemDir, "WindowsPowerShell", "v1.0", "powershell.exe");
                if (!File.Exists(psExe))
                {
                    ShowFeedbackOnDispatcher(
                        "PowerShell is not in this WinPE image. Rebuild the recovery ISO/USB with tools\\Build-RecoveryIso.ps1 " +
                        "(it adds WinPE-WMI, WinPE-NetFx, and WinPE-PowerShell when the ADK WinPE_OCs folder is present). " +
                        "Or pass -SkipWinPePowerShell only when you want a smaller image without PowerShell.",
                        true);
                    return;
                }

                Process.Start(new ProcessStartInfo
                {
                    FileName = psExe,
                    Arguments = "-NoExit -NoLogo",
                    WorkingDirectory = dir,
                    UseShellExecute = true
                });
            }
            else
            {
                var cmdExe = Path.Combine(systemDir, "cmd.exe");
                Process.Start(new ProcessStartInfo
                {
                    FileName = File.Exists(cmdExe) ? cmdExe : "cmd.exe",
                    Arguments = "/k",
                    WorkingDirectory = dir,
                    UseShellExecute = true
                });
            }
        }
        catch (Exception ex)
        {
            ShowFeedbackOnDispatcher(usePowerShell
                ? "Could not open PowerShell: " + ex.Message
                : "Could not open Command Prompt: " + ex.Message, true);
        }
    }

    /// <summary>Shut down and restart icons (Segoe MDL2). Cmd/PowerShell stay on the Command line tab.</summary>
    private UIElement BuildRecoveryPowerButtons()
    {
        var row = new StackPanel { Orientation = Orientation.Horizontal, VerticalAlignment = VerticalAlignment.Center };
        row.Children.Add(BuildRecoveryPowerIconButton(
            "\uE7E8",
            "Shut down",
            "Shut down",
            (_, _) => RunRecoveryShutdownOrReboot(isReboot: false)));
        row.Children.Add(BuildRecoveryPowerIconButton(
            "\uE777",
            "Restart",
            "Restart",
            (_, _) => RunRecoveryShutdownOrReboot(isReboot: true)));
        return row;
    }

    private static System.Windows.Controls.Button BuildRecoveryPowerIconButton(string mdl2Glyph, string automationName, string toolTip, RoutedEventHandler click)
    {
        var fg = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 236, 238, 248));
        var glyph = new TextBlock
        {
            Text = mdl2Glyph,
            FontFamily = new FontFamily("Segoe MDL2 Assets"),
            FontSize = 18,
            Foreground = fg,
            HorizontalAlignment = System.Windows.HorizontalAlignment.Center,
            VerticalAlignment = System.Windows.VerticalAlignment.Center
        };
        var btn = new System.Windows.Controls.Button
        {
            Content = glyph,
            Width = 40,
            Height = 34,
            Padding = new Thickness(0),
            Margin = new Thickness(0, 0, 8, 0),
            Cursor = System.Windows.Input.Cursors.Hand,
            Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 52, 58, 92)),
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(120, 100, 120, 200)),
            BorderThickness = new Thickness(1),
            ToolTip = toolTip
        };
        AutomationProperties.SetName(btn, automationName);
        btn.Click += click;
        return btn;
    }

    /// <summary>WinPE: <c>wpeutil</c>. Full Windows: <c>shutdown.exe</c>.</summary>
    /// <remarks>
    /// E4: a single click on the toolbar shut down/restart icons used to power
    /// the machine off immediately, which is dangerous mid-restore (a
    /// half-written volume is unbootable, and re-running the restore loses
    /// the in-progress state). We now require explicit confirmation in a
    /// modal dialog before invoking wpeutil/shutdown.exe. The dialog spells
    /// out the action and warns about in-flight restores; the user must click
    /// "Yes" to proceed.
    /// </remarks>
    private void RunRecoveryShutdownOrReboot(bool isReboot)
    {
        var verb = isReboot ? "Restart" : "Shut down";
        var lower = isReboot ? "restart" : "shut down";
        var prompt =
            $"{verb} this recovery environment now?\n\n" +
            $"Any restore, verification, or download in progress will be interrupted and may " +
            $"leave the target volume unbootable until you re-run the operation. Save your " +
            $"work and let active jobs finish before you {lower}.";
        var result = System.Windows.MessageBox.Show(
            this,
            prompt,
            $"Confirm {lower}",
            System.Windows.MessageBoxButton.YesNo,
            System.Windows.MessageBoxImage.Warning,
            System.Windows.MessageBoxResult.No);
        if (result != System.Windows.MessageBoxResult.Yes) return;

        var sys = Environment.GetFolderPath(Environment.SpecialFolder.System);
        var wpe = Path.Combine(sys, "wpeutil.exe");
        if (File.Exists(wpe))
        {
            try
            {
                StartConsoleSubsystemNoWindow(wpe, isReboot ? "reboot" : "shutdown");
            }
            catch (Exception ex)
            {
                ShowFeedbackOnDispatcher("Could not run wpeutil: " + ex.Message, true);
            }

            return;
        }

        var shutdownExe = Path.Combine(sys, "shutdown.exe");
        if (!File.Exists(shutdownExe))
        {
            ShowFeedbackOnDispatcher("Could not find wpeutil or shutdown.exe.", true);
            return;
        }

        try
        {
            StartConsoleSubsystemNoWindow(shutdownExe, isReboot ? "/r /t 0 /f" : "/s /t 0 /f");
        }
        catch (Exception ex)
        {
            ShowFeedbackOnDispatcher("Could not run shutdown: " + ex.Message, true);
        }
    }
}
