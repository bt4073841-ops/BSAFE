// BENDOC Task 6 phase 3: this MainWindow partial was historically
// gated by `#if BSAFE_RECOVERY_MEDIA`. It is now compiled in BOTH
// builds so the two assemblies are produced from one source set.
//
// Why this is safe in the standard agent build:
//   - The standard build never calls `BuildRecoveryDriversSection`
//     or `OnRecoveryDriversSectionShown`; the matching
//     `RegisterSection("drivers", ...)` line in MainWindow.xaml.cs
//     is still inside an `#if BSAFE_RECOVERY_MEDIA` block. The
//     methods exist as dead code in standard mode.
//   - All side-effecting operations route through
//     `RecoveryEnvironment.RunSystemProcessArgvAsync`, which throws
//     `InvalidOperationException` if called outside the recovery
//     build (guard added in phase 3).
//   - All added fields use the `_recoveryDrv*` prefix; no collision
//     with any standard MainWindow partial.
using System.IO;
using System.Text;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Interop;
using System.Windows.Media;
using WinForms = System.Windows.Forms;
using Button = System.Windows.Controls.Button;
using Orientation = System.Windows.Controls.Orientation;
using TextBox = System.Windows.Controls.TextBox;

namespace bsafe_ui;

public partial class MainWindow
{
    private const string RecoveryDrvCatNet = "net";
    private const string RecoveryDrvCatStorage = "storage";
    private const string RecoveryDrvCatChipset = "chipset";
    private const string RecoveryDrvCatInput = "input";

    private int _recoveryDrvStep = 1;
    private string _recoveryDrvCategory = "";

    private TextBlock? _recoveryDrvBreadcrumb;
    private Grid? _recoveryDrvStepHost;
    private Button? _recoveryDrvBackBtn;
    private Button? _recoveryDrvNextBtn;
    private TextBox? _recoveryDrvLog;

    private UIElement? _recoveryDrvStepPick;
    private UIElement? _recoveryDrvStepWork;

    private UIElement BuildRecoveryDriversSection()
    {
        var grid = new Grid();
        grid.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        grid.RowDefinitions.Add(new RowDefinition { Height = new GridLength(1, GridUnitType.Star), MinHeight = 0 });
        grid.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });

        _recoveryDrvBreadcrumb = new TextBlock
        {
            FontSize = 13,
            Margin = new Thickness(4, 0, 0, 0),
            VerticalAlignment = VerticalAlignment.Center,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 230, 234, 242))
        };
        var breadcrumbBar = new Border
        {
            Padding = new Thickness(12, 10, 12, 10),
            Margin = new Thickness(0, 0, 0, 8),
            Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 22, 25, 48)),
            CornerRadius = new CornerRadius(8),
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(30, 70, 82, 150)),
            BorderThickness = new Thickness(1),
            Child = _recoveryDrvBreadcrumb
        };
        Grid.SetRow(breadcrumbBar, 0);
        grid.Children.Add(breadcrumbBar);

        _recoveryDrvStepPick = BuildRecoveryDrvStepPick();
        _recoveryDrvStepWork = BuildRecoveryDrvStepWork();

        _recoveryDrvStepHost = new Grid { MinHeight = 0 };
        foreach (var p in new[] { _recoveryDrvStepPick, _recoveryDrvStepWork })
        {
            if (p == null) continue;
            p.Visibility = Visibility.Collapsed;
            Grid.SetRow(p, 0);
            _recoveryDrvStepHost.Children.Add(p);
        }

        Grid.SetRow(_recoveryDrvStepHost, 1);
        grid.Children.Add(_recoveryDrvStepHost);

        _recoveryDrvBackBtn = BtnSub("\u2039 Back", (_, _) => RecoveryDrvWizardBack());
        _recoveryDrvNextBtn = CreateBlueAccentButton("Next \u203A");
        _recoveryDrvNextBtn.Click += async (_, _) => await RecoveryDrvWizardNextAsync();
        _recoveryDrvBackBtn.Margin = new Thickness(0, 0, 8, 0);
        var footer = new StackPanel
        {
            Orientation = Orientation.Horizontal,
            HorizontalAlignment = System.Windows.HorizontalAlignment.Right
        };
        footer.Children.Add(_recoveryDrvBackBtn);
        footer.Children.Add(_recoveryDrvNextBtn);
        var footerBar = new Border
        {
            Padding = new Thickness(12, 10, 12, 10),
            Margin = new Thickness(0, 8, 0, 0),
            Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 22, 25, 48)),
            CornerRadius = new CornerRadius(8),
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(30, 70, 82, 150)),
            BorderThickness = new Thickness(1),
            Child = footer
        };
        Grid.SetRow(footerBar, 2);
        grid.Children.Add(footerBar);

        RecoveryDrvWizardShowStep(1);
        return grid;
    }

    private UIElement BuildRecoveryDrvStepPick()
    {
        var sp = new StackPanel();
        sp.Children.Add(new TextBlock
        {
            Text = "Driver category",
            FontSize = 16,
            FontWeight = FontWeights.SemiBold,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 240, 244, 248)),
            Margin = new Thickness(2, 0, 0, 4)
        });
        sp.Children.Add(new TextBlock
        {
            Text = "Load drivers before the Network tab if hardware is missing. WinPE loads packages with drvload against an .inf. Self-extracting .exe or .msi installers often need to be expanded on another PC first. Recovery PE is wired Ethernet only.",
            FontSize = 12,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(170, 140, 150, 180)),
            Margin = new Thickness(2, 0, 0, 16),
            TextWrapping = TextWrapping.Wrap
        });

        var row1 = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 0, 0, 8) };
        row1.Children.Add(CreateRecoverActionCard(
            "\uF384", "Ethernet",
            "Wired NIC. Test adapters, then install from vendor .inf.",
            true, () =>
            {
                _recoveryDrvCategory = RecoveryDrvCatNet;
                RecoveryDrvWizardShowStep(2);
            }));
        row1.Children.Add(CreateRecoverActionCard(
            "\uEDA2", "Storage",
            "Disk and RAID. Test disk visibility, then load storage .inf.",
            true, () =>
            {
                _recoveryDrvCategory = RecoveryDrvCatStorage;
                RecoveryDrvWizardShowStep(2);
            }));
        sp.Children.Add(row1);

        var row2 = new StackPanel { Orientation = Orientation.Horizontal };
        row2.Children.Add(CreateRecoverActionCard(
            "\uE9F3", "Chipset",
            "Motherboard devices. Probe SMBIOS/board, then install chipset pack .inf.",
            true, () =>
            {
                _recoveryDrvCategory = RecoveryDrvCatChipset;
                RecoveryDrvWizardShowStep(2);
            }));
        row2.Children.Add(CreateRecoverActionCard(
            "\uE765", "Keyboard / mouse / touchpad",
            "Laptop HID. If pointer or keyboard fails, load OEM HID filter or touchpad .inf.",
            true, () =>
            {
                _recoveryDrvCategory = RecoveryDrvCatInput;
                RecoveryDrvWizardShowStep(2);
            }));
        sp.Children.Add(row2);

        return GlassCard(sp, 16, 14);
    }

    private UIElement BuildRecoveryDrvStepWork()
    {
        var sp = new StackPanel();
        var title = new TextBlock
        {
            Text = "Test and install",
            FontSize = 16,
            FontWeight = FontWeights.SemiBold,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 240, 244, 248)),
            Margin = new Thickness(2, 0, 0, 8)
        };
        sp.Children.Add(title);

        var testRow = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 0, 0, 8) };
        testRow.Children.Add(BtnSub("Run hardware check", async (_, _) => await RecoveryDrvRunProbeAsync()));
        testRow.Children.Add(BtnSub("Browse driver package", async (_, _) => await RecoveryDrvInstallPickedAsync()));
        sp.Children.Add(testRow);

        sp.Children.Add(new TextBlock
        {
            Text =
                "drvload loads one .inf. If you only have .exe/.msi, unpack on a full Windows machine, copy the folder to USB, then browse to the .inf here. Optional: pnputil is used when present.",
            FontSize = 11,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(150, 130, 140, 170)),
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(2, 0, 0, 8)
        });

        _recoveryDrvLog = new TextBox
        {
            IsReadOnly = true,
            TextWrapping = TextWrapping.Wrap,
            VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
            MaxHeight = 200,
            FontFamily = new System.Windows.Media.FontFamily("Consolas"),
            FontSize = 10
        };
        StyledInput(_recoveryDrvLog);
        sp.Children.Add(new TextBlock
        {
            Text = "Output",
            FontSize = 11,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(160, 140, 150, 175)),
            Margin = new Thickness(0, 4, 0, 2)
        });
        sp.Children.Add(_recoveryDrvLog);

        return GlassCard(sp, 16, 14);
    }

    private void RecoveryDrvAppend(string text, bool append = false)
    {
        if (_recoveryDrvLog == null) return;
        if (append && !string.IsNullOrWhiteSpace(_recoveryDrvLog.Text))
            _recoveryDrvLog.Text += "\r\n\r\n" + text;
        else
            _recoveryDrvLog.Text = text;
        _recoveryDrvLog.ScrollToEnd();
    }

    private void RecoveryDrvWizardShowStep(int step)
    {
        _recoveryDrvStep = step;
        if (_recoveryDrvStepPick != null) _recoveryDrvStepPick.Visibility = Visibility.Collapsed;
        if (_recoveryDrvStepWork != null) _recoveryDrvStepWork.Visibility = Visibility.Collapsed;

        if (step == 1)
        {
            _recoveryDrvCategory = "";
            _recoveryDrvStepPick!.Visibility = Visibility.Visible;
        }
        else if (step == 2)
            _recoveryDrvStepWork!.Visibility = Visibility.Visible;

        RecoveryDrvUpdateBreadcrumb();
        RecoveryDrvUpdateFooter();
    }

    private void RecoveryDrvUpdateBreadcrumb()
    {
        if (_recoveryDrvBreadcrumb == null) return;
        var cat = _recoveryDrvCategory switch
        {
            RecoveryDrvCatNet => "Ethernet",
            RecoveryDrvCatStorage => "Storage",
            RecoveryDrvCatChipset => "Chipset",
            RecoveryDrvCatInput => "Input",
            _ => "\u2026"
        };
        _recoveryDrvBreadcrumb.Text = _recoveryDrvStep == 1
            ? "Drivers  \u203A  Category"
            : $"Drivers  \u203A  {cat}";
    }

    private void RecoveryDrvUpdateFooter()
    {
        if (_recoveryDrvBackBtn == null || _recoveryDrvNextBtn == null) return;
        _recoveryDrvBackBtn.IsEnabled = _recoveryDrvStep > 1;
        if (_recoveryDrvStep == 1)
        {
            _recoveryDrvNextBtn.Visibility = Visibility.Collapsed;
        }
        else
        {
            _recoveryDrvNextBtn.Visibility = Visibility.Visible;
            _recoveryDrvNextBtn.Content = "Done (category home)";
            _recoveryDrvNextBtn.IsEnabled = true;
        }
    }

    private void RecoveryDrvWizardBack()
    {
        if (_recoveryDrvStep <= 1) return;
        RecoveryDrvWizardShowStep(1);
    }

    private Task RecoveryDrvWizardNextAsync()
    {
        if (_recoveryDrvStep == 2)
            RecoveryDrvWizardShowStep(1);
        return Task.CompletedTask;
    }

    private void OnRecoveryDriversSectionShown() => RecoveryDrvWizardShowStep(1);

    private async Task RecoveryDrvRunProbeAsync()
    {
        switch (_recoveryDrvCategory)
        {
            case RecoveryDrvCatNet:
                await RecoveryDrvRunAndLog("netsh", "interface", "show", "interface");
                return;
            case RecoveryDrvCatStorage:
                var script = Path.Combine(Path.GetTempPath(), "bsafe_dp_" + Path.GetRandomFileName() + ".txt");
                try
                {
                    await File.WriteAllTextAsync(script, "list disk\nexit\n");
                }
                catch (Exception ex)
                {
                    RecoveryDrvAppend("Could not write diskpart script: " + ex.Message);
                    return;
                }

                try
                {
                    if (!RecoveryPeTryGetValidatedExistingFilePath(script, out var scriptFull))
                    {
                        RecoveryDrvAppend("diskpart script path is invalid.");
                        return;
                    }

                    await RecoveryDrvRunAndLog("diskpart", "/s", scriptFull);
                }
                finally
                {
                    try
                    {
                        if (File.Exists(script)) File.Delete(script);
                    }
                    catch
                    {
                        /* ignore */
                    }
                }

                return;
            case RecoveryDrvCatChipset:
                await RecoveryDrvRunAndLog("wmic", "baseboard", "get", "manufacturer,product,version");
                return;
            case RecoveryDrvCatInput:
                RecoveryDrvAppend(
                    "Input devices: if mouse, keyboard, or touchpad do not respond, load the OEM HID or precision touchpad driver .inf from USB. " +
                    "Listing HID classes needs PowerShell (Get-PnpDevice) when your WinPE image includes it.");
                return;
            default:
                RecoveryDrvAppend("Pick a category first.");
                return;
        }
    }

    private async Task RecoveryDrvRunAndLog(string exeBase, params string[] argv)
    {
        var (code, o, log) = await RecoveryEnvironment.RunSystemProcessArgvAsync(exeBase, argv);
        await Dispatcher.InvokeAsync(() => RecoveryDrvAppend($"{log}\r\nexit {code}\r\n{o}", append: true));
    }

    private async Task RecoveryDrvInstallPickedAsync()
    {
        using var dlg = new WinForms.OpenFileDialog
        {
            Title = "Driver package",
            Filter = "Driver (*.inf)|*.inf|Executable (*.exe)|*.exe|MSI (*.msi)|*.msi|Cabinet (*.cab)|*.cab|All files|*.*",
            CheckFileExists = true,
            AutoUpgradeEnabled = false,
            RestoreDirectory = true
        };
        dlg.InitialDirectory = GetRecoverBrowseInitialDirectory();
        var helper = new WindowInteropHelper(this);
        Win32Window? owner = helper.Handle != IntPtr.Zero ? new Win32Window(helper.Handle) : null;
        var dr = owner != null ? dlg.ShowDialog(owner) : dlg.ShowDialog();
        if (dr != WinForms.DialogResult.OK) return;

        var path = dlg.FileName;
        if (!RecoveryPeTryGetValidatedExistingFilePath(path, out var fullPick))
            return;

        var ext = Path.GetExtension(fullPick).ToLowerInvariant();
        if (ext == ".inf")
        {
            await RecoveryDrvDrvloadInfAsync(fullPick);
            return;
        }

        if (ext == ".exe" || ext == ".msi")
        {
            ShowFeedbackOnDispatcher(
                "WinPE cannot reliably run this installer. On a full Windows PC, extract the driver folder (or run the installer and copy DriverStore files), then browse to the .inf here.",
                true);
            return;
        }

        if (ext == ".cab")
        {
            ShowFeedbackOnDispatcher(
                "Expand the .cab on another PC (expand.exe or 7-Zip), locate the .inf inside, then browse to that .inf here.",
                true);
            return;
        }

        ShowFeedbackOnDispatcher("Unsupported type. Browse to a .inf for drvload.", true);
    }

    private async Task RecoveryDrvDrvloadInfAsync(string infPath)
    {
        if (!RecoveryPeTryGetValidatedExistingFilePath(infPath, out var full)
            || !string.Equals(Path.GetExtension(full), ".inf", StringComparison.OrdinalIgnoreCase))
        {
            ShowFeedbackOnDispatcher("Select a valid .inf file.", true);
            return;
        }

        var drvArgv = new[] { full };
        var (code, o, drvLog) = await RecoveryEnvironment.RunSystemProcessArgvAsync("drvload", drvArgv);
        await Dispatcher.InvokeAsync(() => RecoveryDrvAppend($"{drvLog}\r\nexit {code}\r\n{o}", append: true));

        if (code != 0)
        {
            if (RecoveryEnvironment.TryGetSystemExecutablePath("pnputil", out var _))
            {
                var pnpArgv = new[] { "/add-driver", full, "/install" };
                var (c2, o2, pnpLog) = await RecoveryEnvironment.RunSystemProcessArgvAsync("pnputil", pnpArgv);
                await Dispatcher.InvokeAsync(() => RecoveryDrvAppend($"{pnpLog}\r\nexit {c2}\r\n{o2}", append: true));
                ShowFeedbackOnDispatcher(c2 == 0 ? "pnputil reported success." : "Driver load failed; see output.", c2 != 0);
                return;
            }
        }

        ShowFeedbackOnDispatcher(code == 0 ? "drvload completed. Retry the hardware check or Ethernet settings on the Network tab." : "drvload failed; see output.", code != 0);
    }
}
