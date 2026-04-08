#if !BSAFE_RECOVERY_MEDIA
using System.Diagnostics;
using System.IO;
using System.Text;
using Microsoft.Win32;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using Button = System.Windows.Controls.Button;
using ComboBox = System.Windows.Controls.ComboBox;
using CheckBox = System.Windows.Controls.CheckBox;
using RadioButton = System.Windows.Controls.RadioButton;
using TextBox = System.Windows.Controls.TextBox;
using Orientation = System.Windows.Controls.Orientation;

namespace bsafe_ui;

public partial class MainWindow
{
    /// <summary>Microsoft’s ADK landing page (linked from our setup guide and secondary UI button).</summary>
    private const string MicrosoftAdkLearnUrl = "https://learn.microsoft.com/en-us/windows-hardware/get-started/adk-install";

    private TextBlock? _recoverBuildMediaAdkStatus;
    private ComboBox? _recoverBuildMediaUsbCombo;
    private CheckBox? _recoverBuildMediaForceUsb;
    private CheckBox? _recoverBuildMediaForceIso;
    private RadioButton? _recoverBuildMediaRbUsb;
    private TextBox? _recoverBuildMediaRepoBox;
    private StackPanel? _recoverBuildMediaUsbPanel;
    private StackPanel? _recoverBuildMediaIsoPanel;

    private static string? TryFindBsafeRepoRootForWinPeBuild()
    {
        try
        {
            var exe = GetBsafeExePath();
            if (string.IsNullOrWhiteSpace(exe) || exe.Equals("bsafe.exe", StringComparison.OrdinalIgnoreCase))
                return null;
            var dir = Path.GetDirectoryName(exe);
            if (string.IsNullOrEmpty(dir)) return null;
            var d = dir;
            for (var i = 0; i < 24; i++)
            {
                var script = Path.Combine(d, "tools", "Build-RecoveryIso.ps1");
                if (File.Exists(script)) return d;
                var parent = Directory.GetParent(d);
                if (parent == null) break;
                d = parent.FullName;
            }
        }
        catch
        {
            // ignore
        }

        return null;
    }

    private static string FormatFreeSpace(long bytes)
    {
        if (bytes < 0) return "?";
        var gb = bytes / (1024.0 * 1024.0 * 1024.0);
        if (gb >= 1.0) return $"{gb:0.#} GB free";
        var mb = bytes / (1024.0 * 1024.0);
        return $"{mb:0} MB free";
    }

    /// <summary>PE tool layouts under Assessment and Deployment Kit (amd64 is what Build-RecoveryIso uses; arm64/x86 cover other hosts).</summary>
    private static readonly string[] AdkPeArchFolders = { "amd64", "arm64", "x86" };

    private static string? FindCopypeCmdPath()
    {
        foreach (var baseDir in AdkAssessmentRoots())
        {
            foreach (var arch in AdkPeArchFolders)
            {
                var a = Path.Combine(baseDir, "Windows Preinstallation Environment", arch, "Copype.cmd");
                if (File.Exists(a)) return a;
                var b = Path.Combine(baseDir, "Deployment Tools", arch, "Oscdimg", "copype.cmd");
                if (File.Exists(b)) return b;
            }
        }

        return FindAdkCmdByTreeScan("copype.cmd");
    }

    private static string? FindMakeWinPeMediaCmdPath()
    {
        foreach (var baseDir in AdkAssessmentRoots())
        {
            foreach (var arch in AdkPeArchFolders)
            {
                var p = Path.Combine(baseDir, "Deployment Tools", arch, "Oscdimg", "MakeWinPEMedia.cmd");
                if (File.Exists(p)) return p;
            }
        }

        return FindAdkCmdByTreeScan("MakeWinPEMedia.cmd");
    }

    /// <summary>
    /// Last resort: some ADK or preview layouts place Oscdimg under unexpected subpaths. Enumerate by name only (not *.cmd) to avoid scanning every cab.
    /// </summary>
    private static string? FindAdkCmdByTreeScan(string cmdFileName)
    {
        foreach (var baseDir in AdkAssessmentRoots())
        {
            try
            {
                foreach (var path in Directory.EnumerateFiles(baseDir, cmdFileName, SearchOption.AllDirectories))
                    return path;
            }
            catch (UnauthorizedAccessException)
            {
            }
            catch (IOException)
            {
            }
        }

        foreach (var verRoot in WindowsKitVersionRootPaths())
        {
            var adk = Path.Combine(verRoot, "Assessment and Deployment Kit");
            if (Directory.Exists(adk)) continue;
            try
            {
                foreach (var path in Directory.EnumerateFiles(verRoot, cmdFileName, SearchOption.AllDirectories))
                    return path;
            }
            catch (UnauthorizedAccessException)
            {
            }
            catch (IOException)
            {
            }
        }

        return null;
    }

    private static string? FindWinPeOcsDir()
    {
        foreach (var baseDir in AdkAssessmentRoots())
        {
            foreach (var arch in AdkPeArchFolders)
            {
                var p = Path.Combine(baseDir, "Windows Preinstallation Environment", arch, "WinPE_OCs");
                if (Directory.Exists(p)) return p;
            }
        }

        return null;
    }

    /// <summary>True when WinPE optional-component cabs are present (WinPE add-on installed), not just an empty WinPE_OCs folder.</summary>
    private static bool WinPeOcsHasAddonCabs(string ocsDir)
    {
        try
        {
            foreach (var _ in Directory.EnumerateFiles(ocsDir, "*.cab", SearchOption.AllDirectories))
                return true;
        }
        catch
        {
            // ignore
        }

        return false;
    }

    /// <summary>Paths like ...\Windows Kits\10 (from registry KitsRoot* or disk).</summary>
    private static List<string> WindowsKitVersionRootPaths()
    {
        var list = new List<string>();
        var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

        void TryAddVersionRoot(string? candidate)
        {
            if (string.IsNullOrWhiteSpace(candidate)) return;
            try
            {
                var full = Path.GetFullPath(candidate.Trim());
                if (!seen.Add(full)) return;
                if (Directory.Exists(full)) list.Add(full);
            }
            catch
            {
                // ignore invalid paths
            }
        }

        foreach (var keyPath in new[]
                 {
                     @"SOFTWARE\Microsoft\Windows Kits\Installed Roots",
                     @"SOFTWARE\WOW6432Node\Microsoft\Windows Kits\Installed Roots"
                 })
        {
            try
            {
                using var k = Registry.LocalMachine.OpenSubKey(keyPath);
                if (k == null) continue;
                foreach (var valueName in new[] { "KitsRoot10", "KitsRoot81", "KitsRoot" })
                {
                    var root = k.GetValue(valueName) as string;
                    if (string.IsNullOrWhiteSpace(root)) continue;
                    TryAddVersionRoot(root.TrimEnd('\\', '/'));
                }
            }
            catch
            {
                // ignore
            }
        }

        foreach (var special in new[] { Environment.SpecialFolder.ProgramFilesX86, Environment.SpecialFolder.ProgramFiles })
        {
            var kitsRoot = Path.Combine(Environment.GetFolderPath(special), "Windows Kits");
            if (!Directory.Exists(kitsRoot)) continue;
            string[] verDirs;
            try
            {
                verDirs = Directory.GetDirectories(kitsRoot);
            }
            catch
            {
                continue;
            }

            foreach (var verDir in verDirs)
            {
                var leaf = Path.GetFileName(verDir);
                if (leaf.Length == 0 || !char.IsDigit(leaf[0])) continue;
                TryAddVersionRoot(verDir);
            }
        }

        var pf86 = Environment.GetEnvironmentVariable("ProgramFiles(x86)");
        if (!string.IsNullOrWhiteSpace(pf86))
        {
            var kitsRoot = Path.Combine(pf86.Trim(), "Windows Kits");
            if (Directory.Exists(kitsRoot))
            {
                try
                {
                    foreach (var verDir in Directory.GetDirectories(kitsRoot))
                    {
                        var leaf = Path.GetFileName(verDir);
                        if (leaf.Length == 0 || !char.IsDigit(leaf[0])) continue;
                        TryAddVersionRoot(verDir);
                    }
                }
                catch
                {
                    // ignore
                }
            }
        }

        var pf64 = Environment.GetEnvironmentVariable("ProgramW6432");
        if (!string.IsNullOrWhiteSpace(pf64))
        {
            var kitsRoot = Path.Combine(pf64.Trim(), "Windows Kits");
            if (Directory.Exists(kitsRoot))
            {
                try
                {
                    foreach (var verDir in Directory.GetDirectories(kitsRoot))
                    {
                        var leaf = Path.GetFileName(verDir);
                        if (leaf.Length == 0 || !char.IsDigit(leaf[0])) continue;
                        TryAddVersionRoot(verDir);
                    }
                }
                catch
                {
                    // ignore
                }
            }
        }

        return list;
    }

    private static IEnumerable<string> AdkAssessmentRoots()
    {
        var list = new List<string>();
        var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

        void TryAddAssessmentKitRoot(string? candidate)
        {
            if (string.IsNullOrWhiteSpace(candidate)) return;
            try
            {
                var full = Path.GetFullPath(candidate.Trim());
                if (!seen.Add(full)) return;
                if (Directory.Exists(full)) list.Add(full);
            }
            catch
            {
                // ignore invalid paths
            }
        }

        foreach (var verRoot in WindowsKitVersionRootPaths())
            TryAddAssessmentKitRoot(Path.Combine(verRoot, "Assessment and Deployment Kit"));

        return list;
    }

    private static void DetectAdkWinPe(out bool ok, out string userMessage)
    {
        var ocs = FindWinPeOcsDir();
        var ocsHasCabs = ocs != null && WinPeOcsHasAddonCabs(ocs);
        var copype = FindCopypeCmdPath();
        var mk = FindMakeWinPeMediaCmdPath();
        if (ocsHasCabs && copype != null && mk != null)
        {
            ok = true;
            userMessage =
                "Windows ADK: Deployment Tools and WinPE add-on look good. WinPE optional packages (.cab), copype, and MakeWinPEMedia are present.";
            return;
        }

        ok = false;
        var parts = new List<string>();
        if (ocs == null)
            parts.Add("WinPE_OCs folder was not found (install the Windows Preinstallation Environment / WinPE add-on for the ADK)");
        else if (!ocsHasCabs)
            parts.Add(
                "WinPE_OCs exists but has no .cab files; the WinPE add-on payload is missing or incomplete. Re-run ADK setup and enable Windows Preinstallation Environment (Windows PE)");
        if (copype == null) parts.Add("copype.cmd was not found (Deployment Tools feature)");
        if (mk == null) parts.Add("MakeWinPEMedia.cmd was not found (Deployment Tools feature)");
        userMessage = string.Join(". ", parts) +
                      ". In ADK setup choose Deployment Tools and the WinPE add-on, then click Check again.";
    }

    private static List<(char Letter, string Label)> ListRemovableUsbDrives()
    {
        var list = new List<(char Letter, string Label)>();
        foreach (var di in DriveInfo.GetDrives())
        {
            try
            {
                if (di.DriveType != DriveType.Removable) continue;
                if (!di.IsReady) continue;
                var name = di.Name.TrimEnd('\\');
                if (name.Length < 2 || name[1] != ':') continue;
                var letter = char.ToUpperInvariant(name[0]);
                if (!char.IsLetter(letter)) continue;
                var vol = string.IsNullOrWhiteSpace(di.VolumeLabel) ? "Removable" : di.VolumeLabel.Trim();
                var label = $"{letter}:  {vol}  ({FormatFreeSpace(di.AvailableFreeSpace)})";
                list.Add((letter, label));
            }
            catch
            {
                // skip
            }
        }

        list.Sort((a, b) => a.Letter.CompareTo(b.Letter));
        return list;
    }

    private UIElement BuildWinPeRecoveryUsbSection()
    {
        var muted = new SolidColorBrush(System.Windows.Media.Color.FromArgb(170, 140, 150, 180));
        var okGreen = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 130, 200, 150));
        var warnAmber = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 251, 191, 36));

        var adkStatus = new TextBlock
        {
            FontSize = 12,
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 6, 0, 0),
            LineHeight = 18
        };

        var usbCombo = new ComboBox
        {
            MinWidth = 320,
            Margin = new Thickness(0, 4, 0, 0),
            ToolTip = "Removable drives only. If your stick shows as a fixed disk, use Advanced and type its drive letter."
        };

        var forceOverwrite = new CheckBox
        {
            IsChecked = true,
            Content = new TextBlock
            {
                Text = "Skip extra overwrite prompts during USB creation (recommended)",
                Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)),
                TextWrapping = TextWrapping.Wrap
            }
        };

        var repoHint = TryFindBsafeRepoRootForWinPeBuild();
        var repoBoxAdv = new TextBox
        {
            MinWidth = 280,
            Text = repoHint ?? "",
            ToolTip = "BSAFE checkout containing tools\\Build-RecoveryIso.ps1 (optional if auto-detect works)."
        };
        var usbLetterAdv = new TextBox { Width = 48, MaxLength = 1, ToolTip = "Drive letter if not listed above (e.g. fixed-disk USB)" };
        var publishOnlyAdv = new CheckBox
        {
            Content = new TextBlock
            {
                Text = "Publish only (no ISO/USB)",
                Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230))
            }
        };
        var forceAdv = new CheckBox
        {
            Content = new TextBlock { Text = "Force media overwrite", Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)) }
        };

        void ApplyAdkStatusUi()
        {
            DetectAdkWinPe(out var ok, out var msg);
            adkStatus.Text = msg;
            adkStatus.Foreground = ok ? okGreen : warnAmber;
        }

        void RepopulateUsbCombo()
        {
            usbCombo.Items.Clear();
            foreach (var (letter, label) in ListRemovableUsbDrives())
            {
                var item = new ComboBoxItem { Content = label, Tag = letter.ToString() };
                usbCombo.Items.Add(item);
            }

            if (usbCombo.Items.Count == 0)
                usbCombo.Items.Add(new ComboBoxItem { Content = "(No removable drive detected — connect USB, then Refresh)", IsEnabled = false });
            else
                usbCombo.SelectedIndex = 0;
        }

        ApplyAdkStatusUi();
        RepopulateUsbCombo();

        string BuildArgsForUsb(char letter, bool force)
        {
            var sb = new StringBuilder();
            sb.Append(" --usb-drive ").Append(letter);
            if (force) sb.Append(" --force-media");
            var root = NormalizeRepoPath(repoBoxAdv.Text);
            if (string.IsNullOrEmpty(root))
                root = TryFindBsafeRepoRootForWinPeBuild() ?? "";
            if (!string.IsNullOrEmpty(root))
            {
                sb.Append(" --bsafe-root \"");
                sb.Append(root.Replace("\"", "\\\""));
                sb.Append('"');
            }

            return sb.ToString();
        }

        string BuildAdvancedArgString()
        {
            var sb = new StringBuilder();
            var root = NormalizeRepoPath(repoBoxAdv.Text);
            if (!string.IsNullOrEmpty(root))
            {
                sb.Append(" --bsafe-root \"");
                sb.Append(root.Replace("\"", "\\\""));
                sb.Append('"');
            }

            if (publishOnlyAdv.IsChecked == true) sb.Append(" --publish-only");
            if (forceAdv.IsChecked == true) sb.Append(" --force-media");
            var usb = (usbLetterAdv.Text ?? "").Trim();
            if (usb.Length == 1 && char.IsLetter(usb[0]))
                sb.Append(" --usb-drive ").Append(char.ToUpperInvariant(usb[0]));
            return sb.ToString();
        }

        string RecoveryBuildCliVerbAdvanced()
        {
            if (publishOnlyAdv.IsChecked == true) return "build-recovery-media";
            var usb = (usbLetterAdv.Text ?? "").Trim();
            if (usb.Length == 1 && char.IsLetter(usb[0])) return "build-recovery-usb";
            return "build-recovery-media";
        }

        var createBtn = new Button
        {
            Content = "Create recovery USB",
            Padding = new Thickness(18, 10, 18, 10),
            MinWidth = 220,
            FontSize = 13,
            Margin = new Thickness(0, 12, 0, 0),
            Cursor = System.Windows.Input.Cursors.Hand,
            Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 52, 120, 200)),
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 120, 170, 240)),
            BorderThickness = new Thickness(1),
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 245, 248, 255))
        };
        createBtn.Click += (_, _) =>
        {
            DetectAdkWinPe(out var adkOk, out _);
            if (!adkOk)
            {
                var openGuide = System.Windows.MessageBox.Show(
                    this,
                    "BSAFE could not find the Windows Assessment and Deployment Kit (ADK) with WinPE on this computer.\n\n" +
                    "You need the ADK Deployment Tools and the WinPE optional component. We have step-by-step instructions on our website (ADK download, which features to enable, and how to use Create recovery USB).\n\n" +
                    "Open the setup guide in your browser now?",
                    "Install ADK and WinPE",
                    MessageBoxButton.YesNo,
                    MessageBoxImage.Information,
                    MessageBoxResult.Yes);
                if (openGuide == MessageBoxResult.Yes)
                    SafeOpenUrl(RecoveryWinPeSetupDocsUrl, "recovery-adk-prompt");
                return;
            }

            if (usbCombo.SelectedItem is not ComboBoxItem sel || sel.Tag is not string tag || tag.Length != 1 || !char.IsLetter(tag[0]))
            {
                ShowFeedbackOnDispatcher("Select a USB drive, or use Advanced to enter a drive letter.", true);
                return;
            }

            var letter = char.ToUpperInvariant(tag[0]);
            var friendly = sel.Content?.ToString() ?? $"{letter}:";
            var r = System.Windows.MessageBox.Show(
                this,
                "This will erase everything on the selected volume and write a new BSAFE WinPE recovery USB.\n\n" +
                "Selected: " + friendly + "\n\n" +
                "Unplug other removable drives if you are unsure. Continue?",
                "Confirm USB target",
                MessageBoxButton.YesNo,
                MessageBoxImage.Warning,
                MessageBoxResult.No);
            if (r != MessageBoxResult.Yes) return;

            var typedRoot = NormalizeRepoPath(repoBoxAdv.Text);
            if (!string.IsNullOrEmpty(typedRoot) && !File.Exists(Path.Combine(typedRoot, "tools", "Build-RecoveryIso.ps1")))
            {
                ShowFeedbackOnDispatcher("Advanced: that folder does not contain tools\\Build-RecoveryIso.ps1.", true);
                return;
            }

            try
            {
                var exe = GetBsafeExePath();
                if (!File.Exists(exe))
                {
                    ShowFeedbackOnDispatcher("bsafe.exe not found. Install the BSAFE agent or set BSAFE_INSTALL_DIR.", true);
                    return;
                }

                var args = "build-recovery-usb" + BuildArgsForUsb(letter, forceOverwrite.IsChecked == true);
                Process.Start(new ProcessStartInfo
                {
                    FileName = exe,
                    Arguments = args,
                    Verb = "runas",
                    UseShellExecute = true
                });
                ShowFeedbackOnDispatcher(
                    "Accept the UAC prompt. A console window will show progress (several minutes). Leave the USB connected until it finishes.",
                    false);
            }
            catch (Exception ex)
            {
                ShowFeedbackOnDispatcher("Could not start build: " + ex.Message, true);
            }
        };

        var adkRow = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 8, 0, 0) };
        adkRow.Children.Add(BtnSub("Setup instructions", (_, _) =>
        {
            SafeOpenUrl(RecoveryWinPeSetupDocsUrl, "recovery-winpe-docs");
            ShowFeedbackOnDispatcher("Follow the guide to install the ADK and WinPE add-on, then click Check again.", false);
        }));
        adkRow.Children.Add(BtnSub("Microsoft ADK", (_, _) =>
        {
            SafeOpenUrl(MicrosoftAdkLearnUrl, "microsoft-adk");
            ShowFeedbackOnDispatcher("Microsoft hosts the ADK downloads. Our setup guide lists which options to select.", false);
        }));
        adkRow.Children.Add(BtnSub("Check again", (_, _) =>
        {
            ApplyAdkStatusUi();
            RepopulateUsbCombo();
            ShowFeedbackOnDispatcher("Refreshed ADK status and USB list.", false);
        }));
        adkRow.Children.Add(BtnSub("Refresh drives", (_, _) =>
        {
            RepopulateUsbCombo();
            ShowFeedbackOnDispatcher("USB list refreshed.", false);
        }));

        var advanced = new Expander
        {
            Header = new TextBlock
            {
                Text = "Advanced: ISO build, manual drive letter, CLI",
                FontSize = 12,
                Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(220, 180, 190, 215))
            },
            Margin = new Thickness(0, 14, 0, 0),
            IsExpanded = false
        };
        var advPanel = new StackPanel { Margin = new Thickness(0, 6, 0, 0) };
        advPanel.Children.Add(new TextBlock
        {
            Text = "Use this if you need dist\\BSAFE-Recovery.iso, publish-only, or a fixed-disk USB letter.",
            FontSize = 11,
            Foreground = muted,
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 0, 0, 8)
        });
        advPanel.Children.Add(Labeled("BSAFE source root (optional)", StyledInput(repoBoxAdv)));
        advPanel.Children.Add(Labeled("Manual drive letter", StyledInput(usbLetterAdv)));
        advPanel.Children.Add(publishOnlyAdv);
        advPanel.Children.Add(forceAdv);
        var advBtns = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 8, 0, 0) };
        advBtns.Children.Add(BtnSub("Copy CLI command", (_, _) =>
        {
            try
            {
                var exe = GetBsafeExePath();
                var verb = RecoveryBuildCliVerbAdvanced();
                var a = BuildAdvancedArgString();
                var line = exe.Contains(' ', StringComparison.Ordinal)
                    ? $"\"{exe}\" {verb}{a}"
                    : $"{exe} {verb}{a}";
                System.Windows.Clipboard.SetText(line);
                ShowFeedbackOnDispatcher("Command copied to clipboard.", false);
            }
            catch (Exception ex)
            {
                ShowFeedbackOnDispatcher("Copy failed: " + ex.Message, true);
            }
        }));
        advBtns.Children.Add(BtnSub("Run build (UAC)", (_, _) =>
        {
            try
            {
                var exe = GetBsafeExePath();
                if (!File.Exists(exe))
                {
                    ShowFeedbackOnDispatcher("bsafe.exe not found.", true);
                    return;
                }

                var verb = RecoveryBuildCliVerbAdvanced();
                Process.Start(new ProcessStartInfo
                {
                    FileName = exe,
                    Arguments = verb + BuildAdvancedArgString(),
                    Verb = "runas",
                    UseShellExecute = true
                });
                ShowFeedbackOnDispatcher("UAC prompt opened.", false);
            }
            catch (Exception ex)
            {
                ShowFeedbackOnDispatcher("Could not start: " + ex.Message, true);
            }
        }));
        advPanel.Children.Add(advBtns);
        advanced.Content = advPanel;

        return GlassCard(new StackPanel
        {
            Children =
            {
                new TextBlock
                {
                    Text = "Recovery USB (WinPE)",
                    FontSize = 13,
                    FontWeight = FontWeights.SemiBold,
                    Foreground = new SolidColorBrush(System.Windows.Media.Colors.White)
                },
                new TextBlock
                {
                    Text =
                        "Create a bootable BSAFE recovery USB. Install the Windows ADK and WinPE add-on on this PC once (BSAFE cannot ship Microsoft’s WinPE). The build bundles the recovery app, scripts, and WinPE branding from this product. If the ADK is not detected, you will be offered a link to our website setup guide.",
                    FontSize = 12,
                    TextWrapping = TextWrapping.Wrap,
                    Foreground = muted,
                    LineHeight = 18,
                    Margin = new Thickness(0, 6, 0, 0)
                },
                new TextBlock
                {
                    Text = "ADK status",
                    FontSize = 11,
                    FontWeight = FontWeights.SemiBold,
                    Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 150, 160, 190)),
                    Margin = new Thickness(0, 10, 0, 0)
                },
                adkStatus,
                adkRow,
                new TextBlock
                {
                    Text = "USB drive",
                    FontSize = 11,
                    FontWeight = FontWeights.SemiBold,
                    Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 150, 160, 190)),
                    Margin = new Thickness(0, 12, 0, 0)
                },
                usbCombo,
                forceOverwrite,
                createBtn,
                advanced
            }
        }, 16, 14);
    }

    /// <summary>Recover tab step 8: guided WinPE media build (USB or ISO).</summary>
    private StackPanel BuildRecoverStepBuildMedia()
    {
        var muted = new SolidColorBrush(System.Windows.Media.Color.FromArgb(170, 140, 150, 180));
        var okGreen = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 130, 200, 150));
        var warnAmber = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 251, 191, 36));
        var labelBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 150, 160, 190));

        _recoverBuildMediaAdkStatus = new TextBlock
        {
            FontSize = 12,
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 6, 0, 0),
            LineHeight = 18
        };

        void ApplyAdkStatusUi()
        {
            if (_recoverBuildMediaAdkStatus == null) return;
            DetectAdkWinPe(out var ok, out var msg);
            _recoverBuildMediaAdkStatus.Text = msg;
            _recoverBuildMediaAdkStatus.Foreground = ok ? okGreen : warnAmber;
        }

        _recoverBuildMediaUsbCombo = new ComboBox
        {
            MinWidth = 320,
            Margin = new Thickness(0, 4, 0, 0),
            ToolTip = "Removable drives only. If your stick shows as a fixed disk, use Manage → Advanced and type its drive letter."
        };

        void RepopulateUsbCombo()
        {
            if (_recoverBuildMediaUsbCombo == null) return;
            _recoverBuildMediaUsbCombo.Items.Clear();
            foreach (var (letter, label) in ListRemovableUsbDrives())
            {
                var item = new ComboBoxItem { Content = label, Tag = letter.ToString() };
                _recoverBuildMediaUsbCombo.Items.Add(item);
            }

            if (_recoverBuildMediaUsbCombo.Items.Count == 0)
                _recoverBuildMediaUsbCombo.Items.Add(new ComboBoxItem
                {
                    Content = "(No removable drive detected — connect USB, then Refresh)",
                    IsEnabled = false
                });
            else
                _recoverBuildMediaUsbCombo.SelectedIndex = 0;
        }

        _recoverBuildMediaForceUsb = new CheckBox
        {
            IsChecked = true,
            Content = new TextBlock
            {
                Text = "Skip extra overwrite prompts during USB creation (recommended)",
                Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)),
                TextWrapping = TextWrapping.Wrap
            }
        };

        _recoverBuildMediaForceIso = new CheckBox
        {
            Content = new TextBlock
            {
                Text = "Overwrite existing ISO if present (--force-media)",
                Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)),
                TextWrapping = TextWrapping.Wrap
            }
        };

        var repoHint = TryFindBsafeRepoRootForWinPeBuild();
        _recoverBuildMediaRepoBox = new TextBox
        {
            MinWidth = 280,
            Text = repoHint ?? "",
            ToolTip = "Folder containing tools\\Build-RecoveryIso.ps1 (optional if auto-detect from bsafe.exe works)."
        };

        _recoverBuildMediaRbUsb = new RadioButton
        {
            IsChecked = true,
            Margin = new Thickness(0, 8, 0, 0),
            GroupName = "RecoverBuildMediaOutput",
            Content = new TextBlock
            {
                Text = "Bootable USB drive",
                Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)),
                TextWrapping = TextWrapping.Wrap
            }
        };
        var rbIso = new RadioButton
        {
            Margin = new Thickness(0, 6, 0, 0),
            GroupName = "RecoverBuildMediaOutput",
            Content = new TextBlock
            {
                Text = "ISO file (dist\\BSAFE-Recovery.iso under your BSAFE source folder)",
                Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)),
                TextWrapping = TextWrapping.Wrap
            }
        };

        _recoverBuildMediaUsbPanel = new StackPanel();
        _recoverBuildMediaUsbPanel.Children.Add(new TextBlock
        {
            Text = "USB drive",
            FontSize = 11,
            FontWeight = FontWeights.SemiBold,
            Foreground = labelBrush,
            Margin = new Thickness(0, 12, 0, 0)
        });
        _recoverBuildMediaUsbPanel.Children.Add(_recoverBuildMediaUsbCombo);
        _recoverBuildMediaUsbPanel.Children.Add(_recoverBuildMediaForceUsb);

        _recoverBuildMediaIsoPanel = new StackPanel { Visibility = Visibility.Collapsed };
        _recoverBuildMediaIsoPanel.Children.Add(new TextBlock
        {
            Text =
                "The build runs in an elevated console for several minutes. When it finishes, open dist\\BSAFE-Recovery.iso in your BSAFE checkout (or the folder you set below). Burn or mount that ISO as needed.",
            FontSize = 12,
            Foreground = muted,
            TextWrapping = TextWrapping.Wrap,
            LineHeight = 18,
            Margin = new Thickness(0, 12, 0, 0)
        });
        _recoverBuildMediaIsoPanel.Children.Add(_recoverBuildMediaForceIso);

        void SyncOutputPanels()
        {
            var usb = _recoverBuildMediaRbUsb?.IsChecked == true;
            if (_recoverBuildMediaUsbPanel != null)
                _recoverBuildMediaUsbPanel.Visibility = usb ? Visibility.Visible : Visibility.Collapsed;
            if (_recoverBuildMediaIsoPanel != null)
                _recoverBuildMediaIsoPanel.Visibility = usb ? Visibility.Collapsed : Visibility.Visible;
        }

        _recoverBuildMediaRbUsb.Checked += (_, _) => SyncOutputPanels();
        rbIso.Checked += (_, _) => SyncOutputPanels();

        string BuildBsafeRootArg()
        {
            var root = NormalizeRepoPath(_recoverBuildMediaRepoBox?.Text);
            if (string.IsNullOrEmpty(root))
                root = TryFindBsafeRepoRootForWinPeBuild() ?? "";
            if (string.IsNullOrEmpty(root)) return "";
            return " --bsafe-root \"" + root.Replace("\"", "\\\"") + '"';
        }

        void ValidateTypedRootOrFeedback()
        {
            var typed = NormalizeRepoPath(_recoverBuildMediaRepoBox?.Text);
            if (string.IsNullOrEmpty(typed)) return;
            if (!File.Exists(Path.Combine(typed, "tools", "Build-RecoveryIso.ps1")))
                ShowFeedbackOnDispatcher("That folder does not contain tools\\Build-RecoveryIso.ps1.", true);
        }

        var startBtn = new Button
        {
            Content = "Start build (UAC)",
            Padding = new Thickness(18, 10, 18, 10),
            MinWidth = 220,
            FontSize = 13,
            Margin = new Thickness(0, 16, 0, 0),
            Cursor = System.Windows.Input.Cursors.Hand,
            Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 52, 120, 200)),
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 120, 170, 240)),
            BorderThickness = new Thickness(1),
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 245, 248, 255))
        };
        startBtn.Click += (_, _) =>
        {
            DetectAdkWinPe(out var adkOk, out _);
            if (!adkOk)
            {
                var openGuide = System.Windows.MessageBox.Show(
                    this,
                    "BSAFE could not find the Windows Assessment and Deployment Kit (ADK) with WinPE on this computer.\n\n" +
                    "You need the ADK Deployment Tools and the WinPE optional component. We have step-by-step instructions on our website.\n\n" +
                    "Open the setup guide in your browser now?",
                    "Install ADK and WinPE",
                    MessageBoxButton.YesNo,
                    MessageBoxImage.Information,
                    MessageBoxResult.Yes);
                if (openGuide == MessageBoxResult.Yes)
                    SafeOpenUrl(RecoveryWinPeSetupDocsUrl, "recover-build-media-adk");
                return;
            }

            var typedRoot = NormalizeRepoPath(_recoverBuildMediaRepoBox?.Text);
            if (!string.IsNullOrEmpty(typedRoot) && !File.Exists(Path.Combine(typedRoot, "tools", "Build-RecoveryIso.ps1")))
            {
                ShowFeedbackOnDispatcher("BSAFE source root must contain tools\\Build-RecoveryIso.ps1.", true);
                return;
            }

            if (_recoverBuildMediaRbUsb?.IsChecked == true)
            {
                if (_recoverBuildMediaUsbCombo?.SelectedItem is not ComboBoxItem sel || sel.Tag is not string tag ||
                    tag.Length != 1 || !char.IsLetter(tag[0]))
                {
                    ShowFeedbackOnDispatcher("Select a USB drive, or choose ISO instead, or use Manage → Advanced for a fixed-disk letter.", true);
                    return;
                }

                var letter = char.ToUpperInvariant(tag[0]);
                var friendly = sel.Content?.ToString() ?? $"{letter}:";
                var r = System.Windows.MessageBox.Show(
                    "This will erase everything on the selected volume and write a new BSAFE WinPE recovery USB.\n\n" +
                    "Selected: " + friendly + "\n\n" +
                    "Unplug other removable drives if you are unsure. Continue?",
                    "Confirm USB target",
                    MessageBoxButton.YesNo,
                    MessageBoxImage.Warning,
                    MessageBoxResult.No);
                if (r != MessageBoxResult.Yes) return;

                try
                {
                    var exe = GetBsafeExePath();
                    if (!File.Exists(exe))
                    {
                        ShowFeedbackOnDispatcher("bsafe.exe not found. Install the BSAFE agent or set BSAFE_INSTALL_DIR.", true);
                        return;
                    }

                    var args = "build-recovery-usb --usb-drive " + letter;
                    if (_recoverBuildMediaForceUsb?.IsChecked == true) args += " --force-media";
                    args += BuildBsafeRootArg();
                    Process.Start(new ProcessStartInfo
                    {
                        FileName = exe,
                        Arguments = args,
                        Verb = "runas",
                        UseShellExecute = true
                    });
                    ShowFeedbackOnDispatcher(
                        "Accept the UAC prompt. A console window will show progress (several minutes). Leave the USB connected until it finishes.",
                        false);
                }
                catch (Exception ex)
                {
                    ShowFeedbackOnDispatcher("Could not start build: " + ex.Message, true);
                }
            }
            else
            {
                var r = System.Windows.MessageBox.Show(
                    "This starts an elevated build that can take several minutes.\n\n" +
                    "Output: dist\\BSAFE-Recovery.iso under your BSAFE source folder (see optional path below).\n\n" +
                    "Continue?",
                    "Build recovery ISO",
                    MessageBoxButton.YesNo,
                    MessageBoxImage.Information,
                    MessageBoxResult.Yes);
                if (r != MessageBoxResult.Yes) return;

                try
                {
                    var exe = GetBsafeExePath();
                    if (!File.Exists(exe))
                    {
                        ShowFeedbackOnDispatcher("bsafe.exe not found. Install the BSAFE agent or set BSAFE_INSTALL_DIR.", true);
                        return;
                    }

                    var args = "build-recovery-media";
                    if (_recoverBuildMediaForceIso?.IsChecked == true) args += " --force-media";
                    args += BuildBsafeRootArg();
                    Process.Start(new ProcessStartInfo
                    {
                        FileName = exe,
                        Arguments = args,
                        Verb = "runas",
                        UseShellExecute = true
                    });
                    ShowFeedbackOnDispatcher(
                        "Accept the UAC prompt. When the script finishes, look for dist\\BSAFE-Recovery.iso.",
                        false);
                }
                catch (Exception ex)
                {
                    ShowFeedbackOnDispatcher("Could not start build: " + ex.Message, true);
                }
            }
        };

        var adkRow = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 8, 0, 0) };
        adkRow.Children.Add(BtnSub("Setup instructions", (_, _) =>
        {
            SafeOpenUrl(RecoveryWinPeSetupDocsUrl, "recover-build-media-docs");
            ShowFeedbackOnDispatcher("Follow the guide to install the ADK and WinPE add-on, then click Check again.", false);
        }));
        adkRow.Children.Add(BtnSub("Microsoft ADK", (_, _) =>
        {
            SafeOpenUrl(MicrosoftAdkLearnUrl, "recover-build-media-ms");
            ShowFeedbackOnDispatcher("Microsoft hosts the ADK downloads. Our setup guide lists which options to select.", false);
        }));
        adkRow.Children.Add(BtnSub("Check again", (_, _) =>
        {
            ApplyAdkStatusUi();
            RepopulateUsbCombo();
            ShowFeedbackOnDispatcher("Refreshed ADK status and USB list.", false);
        }));
        adkRow.Children.Add(BtnSub("Refresh drives", (_, _) =>
        {
            RepopulateUsbCombo();
            ShowFeedbackOnDispatcher("USB list refreshed.", false);
        }));

        ApplyAdkStatusUi();
        RepopulateUsbCombo();
        SyncOutputPanels();

        try
        {
            var chkStyle = (Style)FindResource("EncryptCheckBoxStyle");
            if (_recoverBuildMediaForceUsb != null) _recoverBuildMediaForceUsb.Style = chkStyle;
            if (_recoverBuildMediaForceIso != null) _recoverBuildMediaForceIso.Style = chkStyle;
        }
        catch
        {
            // style may be missing in some themes
        }

        var root = new StackPanel();
        root.Children.Add(new TextBlock
        {
            Text = "Build recovery media",
            FontSize = 16,
            FontWeight = FontWeights.SemiBold,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 240, 244, 248)),
            Margin = new Thickness(2, 0, 0, 4)
        });
        root.Children.Add(new TextBlock
        {
            Text =
                "Install the Windows ADK with Deployment Tools and the WinPE add-on on this PC once. BSAFE cannot ship Microsoft WinPE files; the build uses your ADK and bundles this product’s recovery app and scripts.",
            FontSize = 12,
            Foreground = muted,
            Margin = new Thickness(2, 0, 0, 12),
            TextWrapping = TextWrapping.Wrap,
            LineHeight = 18
        });
        root.Children.Add(new TextBlock
        {
            Text = "ADK status",
            FontSize = 11,
            FontWeight = FontWeights.SemiBold,
            Foreground = labelBrush,
            Margin = new Thickness(2, 0, 0, 0)
        });
        root.Children.Add(_recoverBuildMediaAdkStatus);
        root.Children.Add(adkRow);
        root.Children.Add(new TextBlock
        {
            Text = "Output",
            FontSize = 11,
            FontWeight = FontWeights.SemiBold,
            Foreground = labelBrush,
            Margin = new Thickness(2, 10, 0, 0)
        });
        root.Children.Add(_recoverBuildMediaRbUsb);
        root.Children.Add(rbIso);
        root.Children.Add(_recoverBuildMediaUsbPanel);
        root.Children.Add(_recoverBuildMediaIsoPanel);
        root.Children.Add(WithTopMargin(Labeled("BSAFE source root (optional)", StyledInput(_recoverBuildMediaRepoBox)), 12));
        root.Children.Add(new TextBlock
        {
            Text = "Manage → Recovery USB has Advanced options (publish-only, manual drive letter, copy CLI).",
            FontSize = 11,
            Foreground = muted,
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(2, 8, 0, 0)
        });
        root.Children.Add(startBtn);

        _recoverBuildMediaRepoBox.LostFocus += (_, _) => ValidateTypedRootOrFeedback();

        return root;
    }

    internal void RecoverRefreshBuildMediaStep()
    {
        if (_recoverBuildMediaAdkStatus == null || _recoverBuildMediaUsbCombo == null) return;
        DetectAdkWinPe(out var ok, out var msg);
        _recoverBuildMediaAdkStatus.Text = msg;
        var okGreen = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 130, 200, 150));
        var warnAmber = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 251, 191, 36));
        _recoverBuildMediaAdkStatus.Foreground = ok ? okGreen : warnAmber;
        _recoverBuildMediaUsbCombo.Items.Clear();
        foreach (var (letter, label) in ListRemovableUsbDrives())
            _recoverBuildMediaUsbCombo.Items.Add(new ComboBoxItem { Content = label, Tag = letter.ToString() });
        if (_recoverBuildMediaUsbCombo.Items.Count == 0)
            _recoverBuildMediaUsbCombo.Items.Add(new ComboBoxItem
            {
                Content = "(No removable drive detected — connect USB, then Refresh)",
                IsEnabled = false
            });
        else
            _recoverBuildMediaUsbCombo.SelectedIndex = 0;
    }
}
#endif
