#if BSAFE_RECOVERY_MEDIA
using System.Diagnostics;
using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Documents;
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
                "Use bsafe_recovery.exe from this folder for scripting and advanced workflows. This build has no backup commands. Typical flow: list snapshots, then restore or get files.",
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
        row.Children.Add(BtnSub("Open console here", (_, _) =>
        {
            try
            {
                var dir = Path.GetDirectoryName(RecoveryEnvironment.CliPath);
                if (string.IsNullOrEmpty(dir)) dir = AppContext.BaseDirectory;
                Process.Start(new ProcessStartInfo
                {
                    FileName = "cmd.exe",
                    Arguments = "/k cd /d \"" + dir.Replace("\"", "\"\"") + "\"",
                    UseShellExecute = true
                });
            }
            catch (Exception ex)
            {
                ShowFeedbackOnDispatcher("Could not open console: " + ex.Message, true);
            }
        }));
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
}
#endif
