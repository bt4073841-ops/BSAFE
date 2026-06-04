using System.Diagnostics;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;
using System.Text.RegularExpressions;
using System.Windows;
using System.Windows.Automation;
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

namespace bsafe_ui;

public partial class MainWindow
{
    // ── IPC operation guard ──────────────────────────────────────────────

    private bool _operationRunning;
    private bool _startupComplete;
    private bool _backupConfigLoading;
    private bool _suppressPlanTypeVolumeSync;

    // ── UI Factory / Styling ─────────────────────────────────────────────

    private static TextBlock SectionTitle(string title)
    {
        return new TextBlock
        {
            Text = title,
            FontSize = 14,
            FontWeight = FontWeights.SemiBold,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 110, 120, 150)),
            Margin = new Thickness(2, 0, 0, 2)
        };
    }

    private static Border GlassCard(UIElement content, double corner, double padding)
    {
        return new Border
        {
            CornerRadius = new CornerRadius(corner),
            Padding = new Thickness(padding),
            Margin = new Thickness(0, 0, 0, 8),
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(38, 80, 90, 165)),
            BorderThickness = new Thickness(1),
            Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 26, 30, 55)),
            Child = content
        };
    }

    private static Button BtnSub(string title, RoutedEventHandler handler)
    {
        var b = new Button
        {
            Content = title,
            Padding = new Thickness(11, 5, 11, 5),
            MinWidth = 80,
            Margin = new Thickness(0, 0, 6, 0),
            FontSize = 12,
            BorderThickness = new Thickness(1)
        };
        b.Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 30, 34, 60));
        b.BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(48, 75, 88, 155));
        b.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(230, 195, 205, 225));
        b.Click += handler;
        return b;
    }

    private static UIElement Row(params UIElement[] children)
    {
        var row = new StackPanel { Orientation = Orientation.Horizontal };
        foreach (var c in children) row.Children.Add(c);
        return new ScrollViewer
        {
            HorizontalScrollBarVisibility = ScrollBarVisibility.Auto,
            VerticalScrollBarVisibility = ScrollBarVisibility.Hidden,
            Content = row
        };
    }

    private static StackPanel Labeled(string title, UIElement control)
    {
        var box = new StackPanel { Margin = new Thickness(0, 0, 8, 0) };
        box.Children.Add(new TextBlock
        {
            Text = title,
            FontSize = 12,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 130, 140, 170))
        });
        AutomationProperties.SetName(control, title);
        box.Children.Add(control);
        return box;
    }

    private static UIElement StyledInput(UIElement control)
    {
        if (control is TextBox tb)
        {
            tb.Padding = new Thickness(10, 7, 10, 7);
            tb.Margin = new Thickness(0, 0, 8, 0);
            tb.FontSize = 13;
            tb.BorderThickness = new Thickness(1);
            tb.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 240, 244, 248));
            tb.Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 18, 20, 40));
            tb.BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(50, 70, 82, 150));
        }
        else if (control is ComboBox cb)
        {
            cb.Margin = new Thickness(0, 0, 8, 0);
            cb.FontSize = 13;
            cb.BorderThickness = new Thickness(1);
            cb.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 240, 244, 248));
            cb.Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 18, 20, 40));
            cb.BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(50, 70, 82, 150));
            cb.VerticalContentAlignment = VerticalAlignment.Center;
            cb.MaxDropDownHeight = 280;
            if (cb.MinWidth <= 0)
                cb.MinWidth = 200;
            if (double.IsInfinity(cb.MaxWidth) || double.IsNaN(cb.MaxWidth))
                cb.MaxWidth = cb.MinWidth >= 120 ? 560 : Math.Max(cb.MinWidth + 32, 88);
        }
        else if (control is CheckBox chk)
        {
            chk.Margin = new Thickness(0, 0, 8, 0);
        }
        else if (control is PasswordBox pb)
        {
            pb.Padding = new Thickness(10, 7, 10, 7);
            pb.Margin = new Thickness(0, 0, 8, 0);
            pb.FontSize = 13;
            pb.BorderThickness = new Thickness(1);
            pb.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 240, 244, 248));
            pb.Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 18, 20, 40));
            pb.BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(50, 70, 82, 150));
        }
        else if (control is ListBox lb)
        {
            lb.Margin = new Thickness(0, 0, 8, 0);
            lb.FontSize = 13;
            lb.BorderThickness = new Thickness(0);
            lb.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 240, 244, 248));
            lb.Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 18, 20, 40));
        }

        if (control is FrameworkElement fe && double.IsNaN(fe.Width) && control is not ComboBox)
        {
            fe.MinWidth = 230;
        }

        return control;
    }

    private static UIElement WithTopMargin(UIElement el, double top)
    {
        if (el is FrameworkElement fe) { var m = fe.Margin; fe.Margin = new Thickness(m.Left, top, m.Right, m.Bottom); }
        return el;
    }

    // ── Navigation ───────────────────────────────────────────────────────

    private Button NavBtn(string key, string title)
    {
        var textBlock = new TextBlock
        {
            Text = title,
            FontSize = 13,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 110, 120, 150))
        };
        var indicator = new Border
        {
            Height = 2,
            Margin = new Thickness(2, 3, 2, 0),
            CornerRadius = new CornerRadius(1),
            Background = new SolidColorBrush(System.Windows.Media.Colors.Transparent)
        };
        var stack = new StackPanel();
        stack.Children.Add(textBlock);
        stack.Children.Add(indicator);

        var b = new Button
        {
            Content = stack,
            Padding = new Thickness(10, 6, 10, 4),
            Margin = new Thickness(0, 0, 1, 0),
            BorderThickness = new Thickness(1)
        };
        b.Background = new SolidColorBrush(System.Windows.Media.Colors.Transparent);
        b.BorderBrush = new SolidColorBrush(System.Windows.Media.Colors.Transparent);
        AutomationProperties.SetName(b, title);
        AutomationProperties.SetAutomationId(b, "nav_" + key);
        b.Click += (_, _) => ShowSection(key);
        _navButtons[key] = b;
        return b;
    }

    private UIElement LinkRow(string label, string url, System.Windows.Media.Brush foregroundBrush)
    {
        var grid = new Grid { Margin = new Thickness(0, 2, 0, 2) };
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(64, GridUnitType.Pixel) });
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        var labelBlock = new TextBlock
        {
            Text = label + ":",
            FontSize = 12,
            Foreground = foregroundBrush,
            VerticalAlignment = VerticalAlignment.Center
        };
        Grid.SetColumn(labelBlock, 0);
        grid.Children.Add(labelBlock);
        var copyBtn = new Button
        {
            Content = new TextBlock
            {
                Text = "\uE8C8",
                FontFamily = new FontFamily("Segoe MDL2 Assets"),
                FontSize = 12,
                Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 160, 170, 195))
            },
            Padding = new Thickness(4, 2, 4, 2),
            Margin = new Thickness(4, 0, 4, 0),
            VerticalAlignment = VerticalAlignment.Center
        };
        copyBtn.Background = new SolidColorBrush(System.Windows.Media.Colors.Transparent);
        copyBtn.BorderBrush = new SolidColorBrush(System.Windows.Media.Colors.Transparent);
        copyBtn.BorderThickness = new Thickness(1);
        copyBtn.Click += (_, _) =>
        {
            if (!IsSafeWebUrl(url))
            {
                _statusText.Text = "Blocked: invalid URL";
                return;
            }
            try
            {
                System.Windows.Clipboard.SetText(url);
                _statusText.Text = "Link copied";
            }
            catch (Exception ex) { _statusText.Text = "Copy failed: " + ex.Message; }
        };
        Grid.SetColumn(copyBtn, 1);
        grid.Children.Add(copyBtn);
        copyBtn.ToolTip = "Copy link";
        var linkText = new TextBlock
        {
            Text = url,
            FontSize = 12,
            Foreground = foregroundBrush,
            VerticalAlignment = VerticalAlignment.Center
        };
        var linkBtn = new Button
        {
            Content = linkText,
            HorizontalAlignment = System.Windows.HorizontalAlignment.Left,
            HorizontalContentAlignment = System.Windows.HorizontalAlignment.Left,
            Padding = new Thickness(0, 2, 0, 2),
            MinWidth = 0,
            Background = new SolidColorBrush(System.Windows.Media.Colors.Transparent),
            BorderThickness = new Thickness(1)
        };
        linkBtn.Background = new SolidColorBrush(System.Windows.Media.Colors.Transparent);
        linkBtn.BorderBrush = new SolidColorBrush(System.Windows.Media.Colors.Transparent);
        linkBtn.MouseEnter += (_, _) =>
        {
            linkText.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 235));
            linkText.FontWeight = FontWeights.SemiBold;
        };
        linkBtn.MouseLeave += (_, _) =>
        {
            linkText.Foreground = foregroundBrush;
            linkText.FontWeight = FontWeights.Normal;
        };
        linkBtn.Click += (_, _) => SafeOpenUrl(url, "link");
        Grid.SetColumn(linkBtn, 2);
        grid.Children.Add(linkBtn);
        return grid;
    }

    private enum SectionOuterScrollMode
    {
        /// <summary>Outer scroll viewer scrolls when content overflows.</summary>
        Default,
        /// <summary>No outer scroll; section lays out its own scrolling (recover wizard).</summary>
        None
    }

    private void RegisterSection(string key, UIElement content,
        SectionOuterScrollMode outerScroll = SectionOuterScrollMode.Default)
    {
        var vScroll = outerScroll == SectionOuterScrollMode.None ? ScrollBarVisibility.Disabled : ScrollBarVisibility.Auto;
        var hScroll = outerScroll == SectionOuterScrollMode.None ? ScrollBarVisibility.Disabled : ScrollBarVisibility.Auto;
        var scroll = new ScrollViewer
        {
            Content = content,
            VerticalScrollBarVisibility = vScroll,
            HorizontalScrollBarVisibility = hScroll
        };
        var host = new Border
        {
            Child = scroll,
            Visibility = Visibility.Collapsed
        };
        _sections[key] = host;
        _sectionHost.Children.Add(host);
        // BENDOC Task 2 scaffolding. Mirror into the view model so future
        // declarative chrome (bound TabControl/ItemsControl) sees the same
        // section list. The title here is a human-readable friendly form;
        // when sections migrate to UserControls (later sub-phase) the
        // title becomes the binding target for the nav button caption.
        _mainViewModel.AddSection(new ViewModels.SectionDescriptor(
            key,
            FriendlyTitleForSection(key),
            host));
    }

    private static string FriendlyTitleForSection(string key) => key switch
    {
        "plans" => "Backup",
        "destinations" => "Destinations",
        "recover" => "Recover",
        "reports" => "Reports",
        "licensing" => "Manage",
        "license" => "License",
        "output" => "Logs",
        "about" => "About",
        "cli" => "Command line",
        "drivers" => "Drivers",
        "network" => "Network",
        _ => key
    };

    private void ShowSection(string key)
    {
        _currentSection = key ?? "service";
        // BENDOC Task 2 scaffolding. Keep the view model's ActiveSection
        // in sync so future declarative chrome resolves to the same
        // current section. TrySelectSection is silently a no-op for keys
        // that never reached RegisterSection (e.g. the synthetic
        // "service" id used before the UI has finished startup).
        _mainViewModel.TrySelectSection(_currentSection);
        foreach (var kv in _sections)
        {
            kv.Value.Visibility = string.Equals(kv.Key, key, StringComparison.OrdinalIgnoreCase)
                ? Visibility.Visible
                : Visibility.Collapsed;
        }
        if (_startupComplete)
        {
            if (string.Equals(key, "service", StringComparison.OrdinalIgnoreCase))
                RefreshActivityStateAsync().FireAndForget("section shown: service");
            if (string.Equals(key, "plans", StringComparison.OrdinalIgnoreCase))
                RefreshActivityStateAsync().FireAndForget("section shown: plans (activity)");
            if (string.Equals(key, "licensing", StringComparison.OrdinalIgnoreCase))
            {
                RefreshManagerStatusAsync().FireAndForget("section shown: licensing (manager status)");
                RefreshRecoveryEscrowPanelAsync().FireAndForget("section shown: licensing (recovery escrow)");
            }
            if (string.Equals(key, "about", StringComparison.OrdinalIgnoreCase))
            {
                // BENDOC Task 6 phase 2: RefreshAboutInfoAsync is
                // unconditional but only meaningful when there's a
                // service to query (it pulls service version info
                // via IPC). Runtime gate replaces compile-time #if.
                if (!BsafeUiMode.IsRecoveryMedia)
                    RefreshAboutInfoAsync().FireAndForget("section shown: about");
            }
            if (string.Equals(key, "recover", StringComparison.OrdinalIgnoreCase))
                OnRecoverSectionShown();
            // BENDOC Task 6 phase 3: OnRecoveryDriversSectionShown
            // and OnRecoveryNetworkSectionShown now compile in both
            // builds (the recovery partials they live in were
            // un-conditioned in phase 3). The standard build never
            // navigates to "drivers" or "network" because the
            // matching RegisterSection calls in
            // MainWindow.xaml.cs::BuildUi are still inside
            // #if BSAFE_RECOVERY_MEDIA. The runtime gate here
            // documents that intent and is defence-in-depth.
            if (BsafeUiMode.IsRecoveryMedia)
            {
                if (string.Equals(key, "drivers", StringComparison.OrdinalIgnoreCase))
                    OnRecoveryDriversSectionShown();
                if (string.Equals(key, "network", StringComparison.OrdinalIgnoreCase))
                    OnRecoveryNetworkSectionShown();
            }
            if (string.Equals(key, "plans", StringComparison.OrdinalIgnoreCase))
            {
                // Loads plans then auto-skips to the saved-plans list when plans exist.
                ShowBackupSectionEntryAsync().FireAndForget("section shown: plans (entry)");
            }
            if (string.Equals(key, "reports", StringComparison.OrdinalIgnoreCase))
            {
                ShowReportsHomeView();
            }
            if (string.Equals(key, "destinations", StringComparison.OrdinalIgnoreCase))
            {
                LoadDestinationsAsync().FireAndForget("section shown: destinations");
            }
        }
        if (string.Equals(key, "license", StringComparison.OrdinalIgnoreCase) || string.Equals(key, "about", StringComparison.OrdinalIgnoreCase))
        {
            // BENDOC Task 6 phase 2: license server URL prefill is
            // a standard-agent affordance; the recovery host's
            // License/About cards do not expose this box.
            if (!BsafeUiMode.IsRecoveryMedia && string.IsNullOrWhiteSpace(_licenseServerUrlBox.Text))
                _licenseServerUrlBox.Text = ManagedApiServerUrl;
        }
        foreach (var kv in _navButtons)
        {
            var active = string.Equals(kv.Key, key, StringComparison.OrdinalIgnoreCase);
            if (kv.Value.Content is StackPanel sp && sp.Children.Count >= 2)
            {
                if (sp.Children[0] is TextBlock tb)
                {
                    tb.Foreground = new SolidColorBrush(active
                        ? System.Windows.Media.Color.FromArgb(255, 230, 234, 248)
                        : System.Windows.Media.Color.FromArgb(255, 110, 120, 150));
                    tb.FontWeight = active ? FontWeights.SemiBold : FontWeights.Normal;
                }
                if (sp.Children[1] is Border bar)
                {
                    bar.Background = new SolidColorBrush(active ? System.Windows.Media.Color.FromArgb(255, 59, 130, 246) : System.Windows.Media.Colors.Transparent);
                }
            }
        }
    }

    // ── Input helpers ────────────────────────────────────────────────────

    private Task<string?> PickFolderAsync()
    {
        return Dispatcher.InvokeAsync(() =>
        {
            // BENDOC Task 6 phase 2: WinPE's SHBrowseForFolder (the
            // backing for FolderBrowserDialog) is known to crash or
            // kill the shell on minimal images, so the recovery
            // host falls back to OpenFileDialog and infers the
            // folder from the picked file. Runtime gate replaces
            // the compile-time #if; both WinForms dialog types are
            // unconditional and GetRecoverBrowseInitialDirectory is
            // a static helper defined unconditionally.
            if (BsafeUiMode.IsRecoveryMedia)
            {
                try
                {
                    using var dlg = new WinForms.OpenFileDialog
                    {
                        Title = "Pick any file inside the folder (we use that folder path)",
                        Filter = "All files (*.*)|*.*",
                        CheckFileExists = true,
                        AutoUpgradeEnabled = false,
                        RestoreDirectory = true
                    };
                    var init = GetRecoverBrowseInitialDirectory();
                    if (!string.IsNullOrEmpty(init)) dlg.InitialDirectory = init;
                    var helper = new WindowInteropHelper(this);
                    var dr = helper.Handle != IntPtr.Zero
                        ? dlg.ShowDialog(new Win32Window(helper.Handle))
                        : dlg.ShowDialog();
                    if (dr != WinForms.DialogResult.OK) return null;
                    var dir = Path.GetDirectoryName(dlg.FileName);
                    return string.IsNullOrEmpty(dir) ? null : dir;
                }
                catch
                {
                    return null;
                }
            }

            try
            {
                using var dialog = new WinForms.FolderBrowserDialog();
                var helper = new WindowInteropHelper(this);
                var dr = helper.Handle != IntPtr.Zero
                    ? dialog.ShowDialog(new Win32Window(helper.Handle))
                    : dialog.ShowDialog();
                if (dr == WinForms.DialogResult.OK) return dialog.SelectedPath;
            }
            catch
            {
                /* ignore */
            }

            return null;
        }).Task;
    }

    private UIElement PasswordWithReveal(PasswordBox passwordBox)
    {
        var revealTextBox = new TextBox { Visibility = Visibility.Collapsed };
        StyledInput(passwordBox);
        StyledInput(revealTextBox);
        var innerGrid = new Grid();
        innerGrid.Children.Add(passwordBox);
        innerGrid.Children.Add(revealTextBox);
        revealTextBox.TextChanged += (_, _) => passwordBox.Password = revealTextBox.Text ?? "";

        var eyeIcon = new TextBlock
        {
            Text = "\uE7B3",
            FontFamily = new FontFamily("Segoe MDL2 Assets"),
            FontSize = 14,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(220, 200, 210, 230))
        };
        var toggleBtn = new Button
        {
            Content = eyeIcon,
            Padding = new Thickness(10, 6, 10, 6),
            VerticalAlignment = VerticalAlignment.Stretch,
            Margin = new Thickness(6, 0, 0, 0),
            ToolTip = "Show password"
        };
        toggleBtn.Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 30, 34, 60));
        toggleBtn.BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(48, 75, 88, 155));
        toggleBtn.Click += (_, _) =>
        {
            if (revealTextBox.Visibility == Visibility.Visible)
            {
                passwordBox.Password = revealTextBox.Text ?? "";
                revealTextBox.Visibility = Visibility.Collapsed;
                passwordBox.Visibility = Visibility.Visible;
                eyeIcon.Text = "\uE7B3";
                toggleBtn.ToolTip = "Show password";
            }
            else
            {
                revealTextBox.Text = passwordBox.Password ?? "";
                passwordBox.Visibility = Visibility.Collapsed;
                revealTextBox.Visibility = Visibility.Visible;
                eyeIcon.Text = "\uE740";
                toggleBtn.ToolTip = "Hide password";
            }
        };

        var grid = new Grid();
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        if (innerGrid is FrameworkElement fe) fe.HorizontalAlignment = System.Windows.HorizontalAlignment.Stretch;
        Grid.SetColumn(innerGrid, 0);
        grid.Children.Add(innerGrid);
        Grid.SetColumn(toggleBtn, 1);
        grid.Children.Add(toggleBtn);
        return grid;
    }

    private UIElement RepoPathWithBrowse(TextBox textBox)
    {
        var grid = new Grid();
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        var input = StyledInput(textBox);
        if (input is FrameworkElement fe) fe.HorizontalAlignment = System.Windows.HorizontalAlignment.Stretch;
        Grid.SetColumn((FrameworkElement)input, 0);
        grid.Children.Add(input);
        var browseBtn = new Button
        {
            Content = new TextBlock
            {
                Text = "\uE8B7",
                FontFamily = new FontFamily("Segoe MDL2 Assets"),
                FontSize = 14,
                Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(220, 200, 210, 230))
            },
            Padding = new Thickness(10, 6, 10, 6),
            VerticalAlignment = VerticalAlignment.Stretch,
            Margin = new Thickness(6, 0, 0, 0)
        };
        browseBtn.Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 30, 34, 60));
        browseBtn.BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(48, 75, 88, 155));
        browseBtn.Click += async (_, _) =>
        {
            var path = await PickFolderAsync();
            if (!string.IsNullOrEmpty(path)) textBox.Text = path;
        };
        Grid.SetColumn(browseBtn, 1);
        grid.Children.Add(browseBtn);
        return grid;
    }

    // ── Path / CLI utilities ─────────────────────────────────────────────

    /// <summary>
    /// Validates that a URL is safe to open (http/https only). Rejects file://, javascript:, cmd:, etc.
    /// </summary>
    private static bool IsSafeWebUrl(string? url)
    {
        if (string.IsNullOrWhiteSpace(url)) return false;
        if (!Uri.TryCreate(url, UriKind.Absolute, out var uri) || !uri.IsAbsoluteUri) return false;
        var scheme = uri.Scheme.ToLowerInvariant();
        return scheme is "http" or "https";
    }

    /// <summary>
    /// Opens a URL in the default browser only if it passes validation. Returns true if opened.
    /// </summary>
    private bool SafeOpenUrl(string? url, string contextForError = "link")
    {
        if (!IsSafeWebUrl(url))
        {
            AppendOutput($"[{DateTime.Now:T}] [{contextForError}] Blocked: invalid or unsafe URL");
            _statusText.Text = "Blocked: invalid URL";
            return false;
        }
        try
        {
            Process.Start(new ProcessStartInfo { FileName = url!, UseShellExecute = true });
            return true;
        }
        catch (Exception ex)
        {
            AppendOutput($"[{DateTime.Now:T}] [{contextForError}] ERROR {ex.Message}");
            _statusText.Text = $"Open failed: {ex.Message}";
            return false;
        }
    }

    /// <summary>Escapes a string for use inside double-quoted CLI arguments (backslash before inner quotes).</summary>
    // Escape for run_cli args: service parser collapses \\ to \ inside quotes, so double backslashes (e.g. UNC \\server\share).
    private static string EscapeCliArg(string? s) => (s ?? "").Replace("\\", "\\\\").Replace("\"", "\\\"");

    private static string NormalizeRepoPath(string? path)
    {
        if (string.IsNullOrWhiteSpace(path)) return string.Empty;
        path = path.Trim().Replace('/', '\\');
        while (path.Length > 1 && (path.EndsWith('\\') || path.EndsWith('/')))
            path = path[..^1];
        return path;
    }

    private static string GetBsafeExePath()
    {
        // BENDOC Task 6 phase 2: pick the matching CLI binary for
        // the current host. The recovery host ships
        // bsafe_recovery.exe (a WinPE-tolerant variant); the
        // standard agent ships bsafe.exe. All three compile-time
        // branches collapse to a single string selection driven by
        // BsafeUiMode.
        var exeName = BsafeUiMode.IsRecoveryMedia ? "bsafe_recovery.exe" : "bsafe.exe";

        var baseDir = AppContext.BaseDirectory;
        if (!string.IsNullOrEmpty(baseDir))
        {
            var dir = baseDir.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
            var exeInSameDir = Path.Combine(dir, exeName);
            if (File.Exists(exeInSameDir))
                return exeInSameDir;
        }
        var installDir = Environment.GetEnvironmentVariable("BSAFE_INSTALL_DIR");
        if (!string.IsNullOrWhiteSpace(installDir))
        {
            var id = installDir.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
            var exeInInstall = Path.Combine(id, exeName);
            if (File.Exists(exeInInstall))
                return exeInInstall;
        }
        return exeName;
    }

    // ── License gating ──────────────────────────────────────────────────

    private Border? _licenseBanner;

    private bool RequireLicense(string operation = "This operation")
    {
        // BENDOC Task 6 phase 2: the recovery host has no license
        // model (you cannot pay for a license from inside WinPE and
        // the offline media is licensed as a sibling of the agent
        // entitlement). Pretend everything is licensed there.
        if (BsafeUiMode.IsRecoveryMedia) return true;
        if (_licenseActive) return true;
        ShowFeedbackOnDispatcher($"{operation} requires an active license. Go to the License tab to activate.", true);
        AppendOutput($"[{DateTime.Now:T}] [{operation}] Blocked: no active license.");
        return false;
    }

    private void UpdateLicenseGateVisuals()
    {
        if (_licenseBanner != null)
            _licenseBanner.Visibility = _licenseActive ? Visibility.Collapsed : Visibility.Visible;
    }

    // ── IPC / feedback utilities ─────────────────────────────────────────

    private async Task<bool> ExecuteIpcAsync(string verb, Dictionary<string, string>? fields = null, bool allowDuringBusy = false, bool silent = false)
    {
        if (!allowDuringBusy)
        {
            if (_operationRunning)
            {
                AppendOutput($"[{DateTime.Now:T}] [{verb}] Busy - please wait for the current task to finish.");
                ShowFeedbackOnDispatcher("Please wait, a task is still running...", false);
                return false;
            }
            _operationRunning = true;
            _busyRing.IsIndeterminate = true;
        }
        var result = false;
        if (!silent && !LicenseVerbs.Contains(verb))
            _statusText.Text = $"Running: {verb}";
        try
        {
            var req = new IpcMessage { Verb = verb };
            if (fields is not null)
            {
                foreach (var kv in fields) req.Fields[kv.Key] = kv.Value;
            }

            var resp = await LocalIpcClient.RequestAsync(req);
            result = string.Equals(GetField(resp, "ok"), "1", StringComparison.Ordinal);
            var errorCode = GetField(resp, "errorCode");
            var message = GetField(resp, "message");
            var output = GetField(resp, "output");
            if (!silent)
            {
                AppendOutput($"[{DateTime.Now:T}] [{verb}] {(result ? "OK" : "ERROR")} {FormatFields(resp.Fields)}");
                var evt = EventTranslator.TranslateIpcResponse(verb, result, message, output, errorCode);
                if (evt != null) AppendEvent(evt);
                if (verb is "report_email_set" or "report_email_clear" or "report_email_test" && !string.IsNullOrWhiteSpace(message))
                {
                    _statusText.Text = message;
                    ShowFeedbackOnDispatcher(message, !result);
                }
                else if (verb == "plan_run" && result)
                    _statusText.Text = "Backup started.";
                else if (LicenseVerbs.Contains(verb))
                    _statusText.Text = "Ready";
                else
                {
                    _statusText.Text = result ? $"Done: {verb}" : (!string.IsNullOrWhiteSpace(message) ? message : $"Error: {verb}");
                    if (!result)
                        ShowFeedbackOnDispatcher(!string.IsNullOrWhiteSpace(message) ? message : $"{verb} failed. Check the Logs tab for details.", true);
                }
            }
            UpdateLicenseStatusFromResponse(verb, result, resp);
            if (!silent)
            {
                if (!result && (verb == "license_activate" || verb == "license_refresh") && IsCertRelatedError(output))
                {
                    if (IsLicenseDontVerifyCertRegistryEnabled())
                        AppendOutput($"[{DateTime.Now:T}] Tip: If using a self-signed or unavailable certificate, check 'Do not verify cert' on the License tab and try again.");
                    else
                        AppendOutput($"[{DateTime.Now:T}] Tip: Self-signed licensing TLS: an admin can set HKLM\\SOFTWARE\\bsafe\\Config DWORD ShowLicenseDontVerifyCert=1, restart BSAFE Agent, then use 'Do not verify cert' on the License tab (dev only).");
                }
                if (!result && verb == "report_email_test")
                    AppendOutput($"[{DateTime.Now:T}] Tip: Check SMTP host, port (587 for TLS, 465 for SSL), username/password, and firewall. Many providers require app-specific passwords.");
                if (!result && string.Equals(errorCode, "error.auth.untrusted_client", StringComparison.Ordinal))
                {
                    AppendOutput($"[{DateTime.Now:T}] [IPC] Blocked by LocalIpcTrustMode policy. Install under Program Files or set LocalIpcTrustMode=permissive for testing.");
                    AppendOutput($"[{DateTime.Now:T}] [IPC] To allow dev builds: run as Administrator: reg add HKLM\\SOFTWARE\\bsafe\\Config /v LocalIpcTrustMode /t REG_SZ /d permissive");
                    AppendOutput($"[{DateTime.Now:T}] [IPC] Then restart the BSAFE service.");
                }
            }
        }
        catch (OperationCanceledException)
        {
            if (!silent)
            {
                AppendOutput($"[{DateTime.Now:T}] [{verb}] Operation timed out. The BSAFE service may be busy or unresponsive.");
                _statusText.Text = LicenseVerbs.Contains(verb) ? "Ready" : $"Timeout: {verb}";
                if (!LicenseVerbs.Contains(verb))
                    ShowFeedbackOnDispatcher("Operation timed out. The service may be busy or unresponsive.", true);
            }
            return false;
        }
        catch (IOException ioEx) when (ioEx.Message.Contains("pipe"))
        {
            if (!silent)
            {
                AppendOutput($"[{DateTime.Now:T}] [{verb}] Could not connect. The BSAFE Service may not be running.");
                _statusText.Text = LicenseVerbs.Contains(verb) ? "Ready" : "Error: service not available";
                if (!LicenseVerbs.Contains(verb))
                    ShowFeedbackOnDispatcher("Could not connect. The BSAFE service may not be running.", true);
            }
            return false;
        }
        catch (Exception ex)
        {
            if (!silent)
            {
                AppendOutput($"[{DateTime.Now:T}] [{verb}] ERROR {ex.Message}");
                _statusText.Text = LicenseVerbs.Contains(verb) ? "Ready" : $"Error: {verb}";
                if (!LicenseVerbs.Contains(verb))
                    ShowFeedbackOnDispatcher(string.IsNullOrWhiteSpace(ex.Message) ? $"{verb} failed." : ex.Message, true);
            }
            return false;
        }
        finally
        {
            if (!allowDuringBusy)
            {
                _busyRing.IsIndeterminate = false;
                _operationRunning = false;
            }
        }
        return result;
    }

    private async Task<(bool ok, string message)> ExecuteIpcWithDetailAsync(string verb, Dictionary<string, string>? fields = null,
        bool allowDuringBusy = false)
    {
        if (!allowDuringBusy)
        {
            if (_operationRunning)
            {
                AppendOutput($"[{DateTime.Now:T}] [{verb}] Busy - please wait for the current task to finish.");
                ShowFeedbackOnDispatcher("Please wait, a task is still running...", false);
                return (false, "Busy - please wait for the current task to finish.");
            }
            _operationRunning = true;
            _busyRing.IsIndeterminate = true;
        }
        try
        {
            var req = new IpcMessage { Verb = verb };
            if (fields is not null)
                foreach (var kv in fields) req.Fields[kv.Key] = kv.Value;
            var resp = await LocalIpcClient.RequestAsync(req);
            var ok = string.Equals(GetField(resp, "ok"), "1", StringComparison.Ordinal);
            var message = GetField(resp, "message");
            AppendOutput($"[{DateTime.Now:T}] [{verb}] {(ok ? "OK" : "ERROR")} {FormatFields(resp.Fields)}");
            return (ok, message);
        }
        catch (OperationCanceledException)
        {
            AppendOutput($"[{DateTime.Now:T}] [{verb}] Operation timed out.");
            return (false, "Operation timed out. The BSAFE service may be busy or unresponsive.");
        }
        catch (IOException ioEx) when (ioEx.Message.Contains("pipe"))
        {
            AppendOutput($"[{DateTime.Now:T}] [{verb}] Could not connect to the BSAFE service.");
            return (false, "Could not connect. The BSAFE service may not be running.");
        }
        catch (Exception ex)
        {
            AppendOutput($"[{DateTime.Now:T}] [{verb}] ERROR {ex.Message}");
            return (false, ex.Message);
        }
        finally
        {
            if (!allowDuringBusy)
            {
                _busyRing.IsIndeterminate = false;
                _operationRunning = false;
            }
        }
    }

    private static string GetField(IpcMessage msg, string key)
    {
        return msg.Fields.TryGetValue(key, out var value) ? value : string.Empty;
    }

    // Audit W9.4: keys whose values must NEVER reach the in-memory Logs tab,
    // crash dumps, or pasted bug reports. The set matches what bsafe_manager
    // redacts in JSON forwarding (kSecretFieldNames in bsafe_manager/src/main.cpp)
    // so behaviour is consistent across the agent UI and the manager dashboard.
    // Matching is case-insensitive and substring-based ("password" catches
    // "smtpPassword", "unc_password", "OldPassword" etc.) so a future field
    // named "smtp_app_password" is redacted by default rather than by accident.
    private static readonly string[] _sensitiveFieldHints = new[]
    {
        "password",      // password, smtpPassword, unc_password, OldPassword, app_password
        "secret",        // secret, clientSecret, oauthClientSecret
        "apikey",        // apiKey, api_key
        "licensekey",    // licenseKey, license_key
        "token",         // token, agent_token, authToken, refresh_token
        "credential",    // credential, awsCredential
        "managerkey",    // managerKey
        "accesskey",     // accessKey, access_key
        "portaljwt",     // portalJwt
    };

    private static bool IsSensitiveFieldName(string name)
    {
        if (string.IsNullOrEmpty(name)) return false;
        var lower = name.ToLowerInvariant();
        for (int i = 0; i < _sensitiveFieldHints.Length; i++)
        {
            if (lower.Contains(_sensitiveFieldHints[i])) return true;
        }
        return false;
    }

    private static string MaskFieldValue(string value)
    {
        if (string.IsNullOrEmpty(value)) return value;
        // Keep length information so a "the password is empty" bug is still
        // diagnosable from logs without revealing the actual characters.
        return "********(len=" + value.Length.ToString(System.Globalization.CultureInfo.InvariantCulture) + ")";
    }

    private static string RedactSensitiveText(string value)
    {
        if (string.IsNullOrEmpty(value)) return value;
        var redacted = Regex.Replace(
            value,
            @"(?i)(--(?:password|pass|api-key|pairing-secret|license-key)\s+)(?:""[^""]*""|'[^']*'|\S+)",
            m => m.Groups[1].Value + "********");
        redacted = Regex.Replace(
            redacted,
            @"(?i)(--(?:password|pass|api-key|pairing-secret|license-key)=)(?:""[^""]*""|'[^']*'|\S+)",
            m => m.Groups[1].Value + "********");
        redacted = Regex.Replace(redacted, @"(?i)(Bearer\s+)[A-Za-z0-9._~+/=-]{12,}", "$1********");
        redacted = Regex.Replace(redacted, @"(?i)((?:api[_-]?key|agent[_-]?token|pairing[_-]?secret)\s*[:=]\s*)[A-Za-z0-9._~+/=-]{8,}", "$1********");
        return redacted;
    }

    private static string FormatFields(Dictionary<string, string> fields)
    {
        var sb = new StringBuilder();
        var first = true;
        foreach (var kv in fields)
        {
            if (!first) sb.Append(" | ");
            sb.Append(kv.Key).Append('=');
            if (IsSensitiveFieldName(kv.Key))
                sb.Append(MaskFieldValue(kv.Value));
            else if (kv.Key.Equals("output", StringComparison.OrdinalIgnoreCase) ||
                     kv.Key.Equals("message", StringComparison.OrdinalIgnoreCase) ||
                     kv.Key.Equals("lastError", StringComparison.OrdinalIgnoreCase) ||
                     kv.Key.Equals("outputExcerpt", StringComparison.OrdinalIgnoreCase))
                sb.Append(RedactSensitiveText(kv.Value));
            else
                sb.Append(kv.Value);
            first = false;
        }
        return sb.ToString();
    }

    private static string? ExtractFirstError(string output)
    {
        if (string.IsNullOrWhiteSpace(output)) return null;
        foreach (var line in output.Replace("\r", "").Split('\n'))
        {
            if (line.Contains("ERROR", StringComparison.OrdinalIgnoreCase) ||
                line.Contains("FAIL", StringComparison.OrdinalIgnoreCase))
                return line.Trim();
        }
        return null;
    }

    private void AppendOutput(string line)
    {
        line = RedactSensitiveText(line);
        _outputBox.Text = string.IsNullOrWhiteSpace(_outputBox.Text)
            ? line
            : _outputBox.Text + Environment.NewLine + line;
    }

    /// <summary>
    /// Add a translated, human-readable event card to the Events panel.
    /// Must be called on the UI thread.
    /// </summary>
    private void AppendEvent(BsafeEvent evt, bool persistToDisk = true)
    {
        // BENDOC Task 6 phase 2: enrichment + persistence read/write
        // the on-disk event log, which does not exist on WinPE
        // media (no ProgramData layout). The recovery host shows
        // the raw event without disk side effects. AgentEventLog
        // is an unconditional class.
        BsafeEvent e;
        if (BsafeUiMode.IsRecoveryMedia)
        {
            e = evt;
        }
        else
        {
            e = AgentEventLog.EnrichFromDisk(evt);
            if (persistToDisk)
                AgentEventLog.Append(e);
        }
        var card = BuildEventCard(e);
        // Remove the empty-state placeholder on first real event (identified by Tag).
        if (_eventsStack.Children.Count == 1 &&
            _eventsStack.Children[0] is TextBlock placeholder &&
            placeholder.Tag as string == "events-placeholder")
        {
            _eventsStack.Children.Clear();
        }
        // Newest at top; cap at 120 items.
        _eventsStack.Children.Insert(0, card);
        while (_eventsStack.Children.Count > 120)
            _eventsStack.Children.RemoveAt(_eventsStack.Children.Count - 1);
    }

    private void AppendEventOnDispatcher(BsafeEvent evt, bool persistToDisk = true)
    {
        if (!Dispatcher.CheckAccess())
            Dispatcher.BeginInvoke(() => AppendEvent(evt, persistToDisk));
        else
            AppendEvent(evt, persistToDisk);
    }

    private static Border BuildEventCard(BsafeEvent evt)
    {
        // Level colours: (foreground, card-background, left-accent-border)
        var (fg, bg, accent, icon) = evt.Level switch
        {
            BsafeEventLevel.Error   => (System.Windows.Media.Color.FromArgb(255, 255, 215, 205),
                                        System.Windows.Media.Color.FromArgb(255, 55, 28, 25),
                                        System.Windows.Media.Color.FromArgb(255, 190, 70, 60),
                                        "X"),
            BsafeEventLevel.Success => (System.Windows.Media.Color.FromArgb(255, 210, 255, 225),
                                        System.Windows.Media.Color.FromArgb(255, 22, 52, 35),
                                        System.Windows.Media.Color.FromArgb(255, 60, 155, 90),
                                        "+"),
            BsafeEventLevel.Warning => (System.Windows.Media.Color.FromArgb(255, 255, 235, 190),
                                        System.Windows.Media.Color.FromArgb(255, 55, 42, 18),
                                        System.Windows.Media.Color.FromArgb(255, 185, 135, 50),
                                        "!"),
            _                       => (System.Windows.Media.Color.FromArgb(210, 200, 215, 235),
                                        System.Windows.Media.Color.FromArgb(255, 22, 26, 50),
                                        System.Windows.Media.Color.FromArgb(255, 65, 90, 155),
                                        "-"),
        };
        var dimFg    = System.Windows.Media.Color.FromArgb(130, fg.R, fg.G, fg.B);
        var hintFg   = System.Windows.Media.Color.FromArgb(200, 130, 175, 230);

        var sp = new StackPanel { Margin = new Thickness(10, 7, 10, 7) };

        // Header row: icon + timestamp + title
        var header = new StackPanel { Orientation = Orientation.Horizontal };
        header.Children.Add(new TextBlock
        {
            Text = icon,
            Foreground = new SolidColorBrush(accent),
            FontSize = 13,
            FontWeight = FontWeights.Bold,
            VerticalAlignment = VerticalAlignment.Center,
            Margin = new Thickness(0, 0, 7, 0),
            Width = 14
        });
        header.Children.Add(new TextBlock
        {
            Text = $"[{evt.Time:T}]",
            Foreground = new SolidColorBrush(dimFg),
            FontSize = 11,
            VerticalAlignment = VerticalAlignment.Center,
            Margin = new Thickness(0, 0, 8, 0)
        });
        header.Children.Add(new TextBlock
        {
            Text = evt.Title,
            Foreground = new SolidColorBrush(fg),
            FontSize = 13,
            FontWeight = FontWeights.SemiBold,
            TextWrapping = TextWrapping.Wrap,
            VerticalAlignment = VerticalAlignment.Center
        });
        sp.Children.Add(header);

        if (!string.IsNullOrWhiteSpace(evt.Detail))
            sp.Children.Add(new TextBlock
            {
                Text = evt.Detail,
                Foreground = new SolidColorBrush(dimFg),
                FontSize = 11.5,
                TextWrapping = TextWrapping.Wrap,
                Margin = new Thickness(21, 3, 0, 0)
            });

        void AddMutedLine(string label, string value)
        {
            if (string.IsNullOrWhiteSpace(value)) return;
            sp.Children.Add(new TextBlock
            {
                Text = label + value,
                Foreground = new SolidColorBrush(dimFg),
                FontSize = 11,
                TextWrapping = TextWrapping.Wrap,
                Margin = new Thickness(21, 2, 0, 0)
            });
        }

        AddMutedLine("Repo: ", evt.RepoPath ?? "");
        AddMutedLine("Plan: ", evt.PlanName ?? "");
        AddMutedLine("Log (tail): ", evt.OutputExcerpt ?? "");

        if (!string.IsNullOrWhiteSpace(evt.Suggestion))
            sp.Children.Add(new TextBlock
            {
                Text = "-> " + evt.Suggestion,
                Foreground = new SolidColorBrush(hintFg),
                FontSize = 11,
                FontStyle = FontStyles.Italic,
                TextWrapping = TextWrapping.Wrap,
                Margin = new Thickness(21, 2, 0, 0)
            });

        return new Border
        {
            Background = new SolidColorBrush(bg),
            BorderBrush = new SolidColorBrush(accent),
            BorderThickness = new Thickness(3, 0, 0, 0),
            CornerRadius = new CornerRadius(4),
            Margin = new Thickness(0, 0, 0, 4),
            Child = sp
        };
    }

    /// <summary>Show a feedback message in the strip below the nav bar. Visible across all sections. Use for success/error/info after actions.</summary>
    /// <param name="message">Message to show; null or empty hides the strip.</param>
    /// <param name="isError">True for error styling (red/amber), false for success (green).</param>
    /// <param name="autoHideSeconds">If &gt; 0, hide the message after this many seconds.</param>
    /// <param name="infoStyle">True for blue info/get-started styling instead of success green.</param>
    private void ShowFeedback(string? message, bool isError, int autoHideSeconds = 8, bool infoStyle = false)
    {
        _feedbackHideTimer?.Stop();
        _feedbackHideTimer = null;
        if (_feedbackStrip == null || _feedbackText == null) return;
        if (_feedbackStripPanel != null && _startServiceBtn != null && _feedbackStripPanel.Children.Contains(_startServiceBtn))
            _feedbackStripPanel.Children.Remove(_startServiceBtn);
        if (string.IsNullOrWhiteSpace(message))
        {
            _feedbackStrip.Visibility = Visibility.Collapsed;
            return;
        }
        _feedbackText.Text = message.Trim();
        System.Windows.Media.Color fg, bg, border;
        if (isError)
        {
            fg = System.Windows.Media.Color.FromArgb(255, 255, 220, 210);
            bg = System.Windows.Media.Color.FromArgb(255, 80, 45, 40);
            border = System.Windows.Media.Color.FromArgb(255, 180, 80, 70);
        }
        else if (infoStyle)
        {
            fg = System.Windows.Media.Color.FromArgb(255, 210, 225, 255);
            bg = System.Windows.Media.Color.FromArgb(255, 35, 55, 85);
            border = System.Windows.Media.Color.FromArgb(255, 70, 110, 170);
        }
        else
        {
            fg = System.Windows.Media.Color.FromArgb(255, 220, 255, 230);
            bg = System.Windows.Media.Color.FromArgb(255, 35, 65, 50);
            border = System.Windows.Media.Color.FromArgb(255, 70, 140, 90);
        }
        _feedbackText.Foreground = new SolidColorBrush(fg);
        _feedbackStrip.Background = new SolidColorBrush(bg);
        _feedbackStrip.BorderBrush = new SolidColorBrush(border);
        _feedbackStrip.BorderThickness = new Thickness(0, 0, 0, 1);
        _feedbackStrip.Visibility = Visibility.Visible;
        if (autoHideSeconds > 0)
        {
            _feedbackHideTimer = new DispatcherTimer
            {
                Interval = TimeSpan.FromSeconds(autoHideSeconds)
            };
            _feedbackHideTimer.Tick += (_, _) =>
            {
                _feedbackHideTimer?.Stop();
                _feedbackHideTimer = null;
                if (_feedbackStrip != null) _feedbackStrip.Visibility = Visibility.Collapsed;
            };
            _feedbackHideTimer.Start();
        }
    }

    private void ShowFeedbackOnDispatcher(string? message, bool isError, int autoHideSeconds = 8, bool infoStyle = false)
    {
        if (!Dispatcher.CheckAccess())
        {
            Dispatcher.BeginInvoke(() => ShowFeedback(message, isError, autoHideSeconds, infoStyle));
            return;
        }
        ShowFeedback(message, isError, autoHideSeconds, infoStyle);
    }

    private static bool IsServiceConnectionException(Exception ex)
    {
        var msg = (ex.Message ?? "").ToLowerInvariant();
        return msg.Contains("pipe") || msg.Contains("connect") || msg.Contains("could not connect") || ex is IOException;
    }

    /// <summary>
    /// Starts a console-subsystem EXE (e.g. <c>wpeutil</c>, <c>shutdown</c>) without flashing a black window.
    /// Do not use for <c>cmd.exe</c> / <c>powershell.exe</c> when the user expects a visible terminal.
    /// </summary>
    private static void StartConsoleSubsystemNoWindow(string fileName, string? arguments = null)
    {
        using var _ = Process.Start(new ProcessStartInfo
        {
            FileName = fileName,
            Arguments = arguments ?? "",
            UseShellExecute = false,
            CreateNoWindow = true,
            WindowStyle = ProcessWindowStyle.Hidden,
            WorkingDirectory = Environment.GetFolderPath(Environment.SpecialFolder.System)
        });
    }

    private void ShowServiceUnreachableOnce()
    {
        if (_serviceUnreachableShown) return;
        _serviceUnreachableShown = true;
        ShowFeedbackOnDispatcher("BSAFE Service is not running. Start the service to use locations, plans, and backups.", true, 0);
        if (_feedbackStripPanel != null && _startServiceBtn != null && !_feedbackStripPanel.Children.Contains(_startServiceBtn))
            _feedbackStripPanel.Children.Add(_startServiceBtn);
        AppendOutput($"[{DateTime.Now:T}] [IPC] BSAFE Service is not running. Start the service (e.g. sc start BSAFEService) or use Services to start BSAFE Service.");
    }
}
