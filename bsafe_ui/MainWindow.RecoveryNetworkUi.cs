// BENDOC Task 6 phase 3: this MainWindow partial was historically
// gated by `#if BSAFE_RECOVERY_MEDIA`. It is now compiled in BOTH
// builds. See `MainWindow.RecoveryDriversUi.cs` for the full
// rationale; the same conditions hold here:
//   - `BuildRecoveryNetworkSection` and
//     `OnRecoveryNetworkSectionShown` are never invoked from
//     standard-build control flow.
//   - All shell-out commands (`netsh interface ...`, `ipconfig`)
//     route through `RecoveryEnvironment.RunSystemProcessArgvAsync`
//     which throws if called outside the recovery build.
//   - Added fields use the `_recoveryNet*` prefix; no collisions
//     verified.
using System.Collections.Generic;
using System.IO;
using System.Net;
using System.Net.Sockets;
using System.Text;
using System.Text.RegularExpressions;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Media;
using Button = System.Windows.Controls.Button;
using ComboBox = System.Windows.Controls.ComboBox;
using Orientation = System.Windows.Controls.Orientation;
using RadioButton = System.Windows.Controls.RadioButton;
using TextBox = System.Windows.Controls.TextBox;

namespace bsafe_ui;

public partial class MainWindow
{
    private TextBlock? _recoveryNetBreadcrumb;
    private Button? _recoveryNetTabBtnAdapters;
    private Button? _recoveryNetTabBtnIpConfig;
    private UIElement? _recoveryNetPaneAdapters;
    private UIElement? _recoveryNetPaneIpConfig;
    private ComboBox? _recoveryNetInterfaceCombo;
    private TextBlock? _recoveryNetIpv4Current;
    private TextBlock? _recoveryNetMaskCurrent;
    private TextBlock? _recoveryNetGatewayCurrent;
    private TextBlock? _recoveryNetDhcpCurrent;
    private TextBlock? _recoveryNetDnsCurrent;
    private TextBlock? _recoveryNetIpv6Current;
    private RadioButton? _recoveryNetRadioDhcp;
    private RadioButton? _recoveryNetRadioStatic;
    private StackPanel? _recoveryNetStaticFieldsPanel;
    private TextBox? _recoveryNetIp;
    private TextBox? _recoveryNetMask;
    private TextBox? _recoveryNetGateway;
    private TextBox? _recoveryNetDns;
    private TextBox? _recoveryNetDns2;
    private TextBox? _recoveryNetIpConfigOutput;
    private Button? _recoveryNetClearIpConfigBtn;
    private string _recoveryNetLastIpConfigRaw = "";

    private readonly Dictionary<string, RecoveryNetAdapterIpInfo> _recoveryNetParsedByAdapter = new(StringComparer.OrdinalIgnoreCase);

    private sealed class RecoveryNetAdapterIpInfo
    {
        public string? Ipv4Address;
        public string? Ipv4Mask;
        public string? Ipv4Gateway;
        public string? Ipv6Text;
        public bool? DhcpEnabled;
        public string? DnsServers;
    }

    private UIElement BuildRecoveryNetworkSection()
    {
        var grid = new Grid();
        grid.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        grid.RowDefinitions.Add(new RowDefinition { Height = new GridLength(1, GridUnitType.Star), MinHeight = 0 });

        _recoveryNetBreadcrumb = new TextBlock
        {
            Text = "Ethernet (wired)",
            FontSize = 13,
            Margin = new Thickness(4, 0, 0, 0),
            VerticalAlignment = System.Windows.VerticalAlignment.Center,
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
            Child = _recoveryNetBreadcrumb
        };
        Grid.SetRow(breadcrumbBar, 0);
        grid.Children.Add(breadcrumbBar);

        var host = new Grid();
        host.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        host.RowDefinitions.Add(new RowDefinition { Height = new GridLength(1, GridUnitType.Star), MinHeight = 0 });

        var strip = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 0, 0, 10) };
        _recoveryNetTabBtnAdapters = RecoveryNetCreateTabStripButton("Adapters", (_, _) => RecoveryNetSelectTab(0));
        _recoveryNetTabBtnIpConfig = RecoveryNetCreateTabStripButton("ipconfig /all", (_, _) => RecoveryNetSelectTab(1));
        AutomationProperties.SetAutomationId(_recoveryNetTabBtnAdapters, "recovery_net_tab_adapters");
        AutomationProperties.SetName(_recoveryNetTabBtnAdapters, "Adapters");
        AutomationProperties.SetAutomationId(_recoveryNetTabBtnIpConfig, "recovery_net_tab_ipconfig");
        AutomationProperties.SetName(_recoveryNetTabBtnIpConfig, "ipconfig all");
        strip.Children.Add(_recoveryNetTabBtnAdapters);
        strip.Children.Add(_recoveryNetTabBtnIpConfig);
        Grid.SetRow(strip, 0);
        host.Children.Add(strip);

        var paneGrid = new Grid();
        _recoveryNetPaneAdapters = BuildRecoveryNetworkAdaptersTabContent();
        _recoveryNetPaneIpConfig = BuildRecoveryNetworkIpConfigTabContent();
        paneGrid.Children.Add(_recoveryNetPaneAdapters);
        paneGrid.Children.Add(_recoveryNetPaneIpConfig);
        Grid.SetRow(paneGrid, 1);
        host.Children.Add(paneGrid);

        Grid.SetRow(host, 1);
        grid.Children.Add(host);

        RecoveryNetSelectTab(0);

        RecoveryNetApplySectionAutomation(grid);

        return grid;
    }

    private UIElement BuildRecoveryNetworkAdaptersTabContent()
    {
        var scroll = new ScrollViewer
        {
            VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
            HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled,
            Padding = new Thickness(0, 0, 0, 8)
        };

        var outer = new StackPanel { MaxWidth = 520, HorizontalAlignment = System.Windows.HorizontalAlignment.Left };

        outer.Children.Add(new TextBlock
        {
            Text = "Wired Ethernet",
            FontSize = 16,
            FontWeight = FontWeights.SemiBold,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 240, 244, 248)),
            Margin = new Thickness(2, 0, 0, 6)
        });
        outer.Children.Add(new TextBlock
        {
            Text =
                "Refresh loads adapter names and runs ipconfig /all to fill the status card and the other tab. Pick an interface, review IPv4 and IPv6, then choose DHCP or static and Apply.",
            FontSize = 12,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(170, 140, 150, 180)),
            Margin = new Thickness(2, 0, 0, 10),
            TextWrapping = TextWrapping.Wrap
        });

        outer.Children.Add(BtnSub("Refresh adapters", async (_, _) => await RecoveryNetRefreshAsync()));

        _recoveryNetInterfaceCombo = new ComboBox
        {
            MaxWidth = 440,
            HorizontalAlignment = System.Windows.HorizontalAlignment.Left,
            IsEditable = false,
            Margin = new Thickness(0, 10, 0, 0)
        };
        StyledInput(_recoveryNetInterfaceCombo);
        _recoveryNetInterfaceCombo.SelectionChanged += (_, _) => RecoveryNetOnInterfaceSelectionChanged();
        outer.Children.Add(Labeled("Interface", _recoveryNetInterfaceCombo));

        var statusCard = new Border
        {
            Margin = new Thickness(0, 12, 0, 0),
            Padding = new Thickness(12, 10, 12, 10),
            Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 22, 25, 48)),
            CornerRadius = new CornerRadius(8),
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(30, 70, 82, 150)),
            BorderThickness = new Thickness(1),
            MaxWidth = 440,
            HorizontalAlignment = System.Windows.HorizontalAlignment.Left
        };
        var statusStack = new StackPanel();
        statusStack.Children.Add(NetStatusLine("IPv4 address", out _recoveryNetIpv4Current));
        statusStack.Children.Add(NetStatusLine("Subnet mask", out _recoveryNetMaskCurrent));
        statusStack.Children.Add(NetStatusLine("Default gateway", out _recoveryNetGatewayCurrent));
        statusStack.Children.Add(NetStatusLine("DHCP enabled", out _recoveryNetDhcpCurrent));
        statusStack.Children.Add(NetStatusLine("DNS servers", out _recoveryNetDnsCurrent));
        statusStack.Children.Add(new TextBlock
        {
            Text = "IPv6",
            FontSize = 11,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(160, 140, 150, 175)),
            Margin = new Thickness(0, 8, 0, 2)
        });
        _recoveryNetIpv6Current = new TextBlock
        {
            Text = "\u2014",
            FontSize = 12,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)),
            TextWrapping = TextWrapping.Wrap
        };
        statusStack.Children.Add(_recoveryNetIpv6Current);
        statusCard.Child = statusStack;
        outer.Children.Add(statusCard);

        outer.Children.Add(new TextBlock
        {
            Text = "IPv4 configuration",
            FontSize = 13,
            FontWeight = FontWeights.SemiBold,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 230, 236, 245)),
            Margin = new Thickness(2, 16, 0, 6)
        });

        var radioRow = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(2, 0, 0, 8) };
        _recoveryNetRadioDhcp = new RadioButton
        {
            Content = "Automatic (DHCP)",
            GroupName = "RecoveryNetIpv4Mode",
            IsChecked = true,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 220, 224, 235)),
            Margin = new Thickness(0, 0, 16, 0)
        };
        _recoveryNetRadioStatic = new RadioButton
        {
            Content = "Static IPv4",
            GroupName = "RecoveryNetIpv4Mode",
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 220, 224, 235))
        };
        _recoveryNetRadioDhcp.Checked += (_, _) => RecoveryNetUpdateStaticPanelVisibility();
        _recoveryNetRadioStatic.Checked += (_, _) => RecoveryNetUpdateStaticPanelVisibility();
        radioRow.Children.Add(_recoveryNetRadioDhcp);
        radioRow.Children.Add(_recoveryNetRadioStatic);
        outer.Children.Add(radioRow);

        _recoveryNetStaticFieldsPanel = new StackPanel { Visibility = Visibility.Collapsed };
        _recoveryNetIp = new TextBox { ToolTip = "Example: 192.168.1.50", MaxWidth = 400, HorizontalAlignment = System.Windows.HorizontalAlignment.Left };
        _recoveryNetMask = new TextBox { ToolTip = "Example: 255.255.255.0", MaxWidth = 400, HorizontalAlignment = System.Windows.HorizontalAlignment.Left };
        _recoveryNetGateway = new TextBox { ToolTip = "Example: 192.168.1.1 (optional)", MaxWidth = 400, HorizontalAlignment = System.Windows.HorizontalAlignment.Left };
        _recoveryNetDns = new TextBox { ToolTip = "Primary DNS (optional)", MaxWidth = 400, HorizontalAlignment = System.Windows.HorizontalAlignment.Left };
        _recoveryNetDns2 = new TextBox { ToolTip = "Alternate DNS (optional)", MaxWidth = 400, HorizontalAlignment = System.Windows.HorizontalAlignment.Left };
        StyledInput(_recoveryNetIp);
        StyledInput(_recoveryNetMask);
        StyledInput(_recoveryNetGateway);
        StyledInput(_recoveryNetDns);
        StyledInput(_recoveryNetDns2);
        _recoveryNetStaticFieldsPanel.Children.Add(Labeled("IPv4 address", _recoveryNetIp));
        _recoveryNetStaticFieldsPanel.Children.Add(WithTopMargin(Labeled("Subnet mask", _recoveryNetMask), 4));
        _recoveryNetStaticFieldsPanel.Children.Add(WithTopMargin(Labeled("Default gateway (optional)", _recoveryNetGateway), 4));
        _recoveryNetStaticFieldsPanel.Children.Add(WithTopMargin(Labeled("DNS server (optional)", _recoveryNetDns), 4));
        _recoveryNetStaticFieldsPanel.Children.Add(WithTopMargin(Labeled("Alternate DNS (optional)", _recoveryNetDns2), 4));
        outer.Children.Add(_recoveryNetStaticFieldsPanel);

        var applyRow = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 14, 0, 0) };
        var applyBtn = CreateBlueAccentButton("Apply");
        applyBtn.Click += async (_, _) => await RecoveryNetApplyFromModeAsync();
        applyRow.Children.Add(applyBtn);
        applyRow.Children.Add(BtnSub("Use DHCP only", async (_, _) => await RecoveryNetApplyDhcpAsync()));
        outer.Children.Add(applyRow);

        scroll.Content = outer;
        return scroll;
    }

    private static UIElement NetStatusLine(string label, out TextBlock valueBlock)
    {
        valueBlock = new TextBlock
        {
            Text = "\u2014",
            FontSize = 12,
            FontWeight = FontWeights.SemiBold,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)),
            TextWrapping = TextWrapping.Wrap
        };
        var sp = new StackPanel { Margin = new Thickness(0, 0, 0, 6) };
        sp.Children.Add(new TextBlock
        {
            Text = label,
            FontSize = 11,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(160, 140, 150, 175))
        });
        sp.Children.Add(valueBlock);
        return sp;
    }

    private UIElement BuildRecoveryNetworkIpConfigTabContent()
    {
        var g = new Grid { MinHeight = 200 };
        g.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        g.RowDefinitions.Add(new RowDefinition { Height = new GridLength(1, GridUnitType.Star), MinHeight = 120 });
        g.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });

        var topRow = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 0, 0, 8) };
        topRow.Children.Add(BtnSub("Run ipconfig /all", async (_, _) => await RecoveryNetRunIpConfigTabAsync()));
        _recoveryNetClearIpConfigBtn = BtnSub("Clear", (_, _) =>
        {
            if (_recoveryNetIpConfigOutput != null)
                _recoveryNetIpConfigOutput.Text = "";
        });
        topRow.Children.Add(_recoveryNetClearIpConfigBtn);
        Grid.SetRow(topRow, 0);
        g.Children.Add(topRow);

        _recoveryNetIpConfigOutput = new TextBox
        {
            IsReadOnly = true,
            TextWrapping = TextWrapping.NoWrap,
            VerticalAlignment = System.Windows.VerticalAlignment.Stretch,
            VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
            HorizontalScrollBarVisibility = ScrollBarVisibility.Auto,
            FontFamily = new System.Windows.Media.FontFamily("Consolas"),
            FontSize = 11,
            Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 14, 16, 28)),
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 210, 215, 230))
        };
        Grid.SetRow(_recoveryNetIpConfigOutput, 1);
        g.Children.Add(_recoveryNetIpConfigOutput);

        var hint = new TextBlock
        {
            Text = "Refresh on the Adapters tab also updates this output.",
            FontSize = 11,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(150, 130, 140, 170)),
            Margin = new Thickness(0, 8, 0, 0),
            TextWrapping = TextWrapping.Wrap
        };
        Grid.SetRow(hint, 2);
        g.Children.Add(hint);

        return g;
    }

    private static Button RecoveryNetCreateTabStripButton(string text, RoutedEventHandler click)
    {
        var b = new Button
        {
            Content = text,
            Padding = new Thickness(14, 7, 14, 7),
            Margin = new Thickness(0, 0, 8, 0),
            FontSize = 12,
            BorderThickness = new Thickness(1),
            Cursor = System.Windows.Input.Cursors.Hand
        };
        b.Click += click;
        return b;
    }

    private static void RecoveryNetApplyTabButtonVisual(Button? btn, bool selected)
    {
        if (btn == null) return;
        if (selected)
        {
            btn.Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 52, 58, 92));
            btn.BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(120, 100, 120, 200));
        }
        else
        {
            btn.Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 30, 34, 60));
            btn.BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(48, 75, 88, 155));
        }

        btn.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(230, 195, 205, 225));
    }

    private void RecoveryNetSelectTab(int index)
    {
        if (_recoveryNetPaneAdapters != null)
            _recoveryNetPaneAdapters.Visibility = index == 0 ? Visibility.Visible : Visibility.Collapsed;
        if (_recoveryNetPaneIpConfig != null)
            _recoveryNetPaneIpConfig.Visibility = index == 1 ? Visibility.Visible : Visibility.Collapsed;
        RecoveryNetApplyTabButtonVisual(_recoveryNetTabBtnAdapters, index == 0);
        RecoveryNetApplyTabButtonVisual(_recoveryNetTabBtnIpConfig, index == 1);

        if (index != 1) return;
        if (string.IsNullOrEmpty(_recoveryNetLastIpConfigRaw))
            RecoveryNetRunIpConfigTabAsync().FireAndForget("recovery network ipconfig tab refresh");
        else if (_recoveryNetIpConfigOutput != null)
            _recoveryNetIpConfigOutput.Text = _recoveryNetLastIpConfigRaw;
    }

    private void RecoveryNetUpdateStaticPanelVisibility()
    {
        if (_recoveryNetStaticFieldsPanel == null) return;
        _recoveryNetStaticFieldsPanel.Visibility = _recoveryNetRadioStatic?.IsChecked == true
            ? Visibility.Visible
            : Visibility.Collapsed;
    }

    private void RecoveryNetOnInterfaceSelectionChanged()
    {
        RecoveryNetApplyParsedInfoToDisplay(RecoveryNetSelectedInterface());
    }

    private async Task RecoveryNetApplyFromModeAsync()
    {
        if (_recoveryNetRadioStatic?.IsChecked == true)
            await RecoveryNetApplyStaticAsync();
        else
            await RecoveryNetApplyDhcpAsync();
    }

    private void RecoveryNetApplySectionAutomation(Grid root)
    {
        AutomationProperties.SetAutomationId(root, "recovery_network_wizard");
        AutomationProperties.SetName(root, "Ethernet network settings");
        if (_recoveryNetBreadcrumb != null)
        {
            AutomationProperties.SetAutomationId(_recoveryNetBreadcrumb, "recovery_net_breadcrumb");
            AutomationProperties.SetName(_recoveryNetBreadcrumb, "Section title");
        }

        if (_recoveryNetIpConfigOutput != null)
        {
            AutomationProperties.SetAutomationId(_recoveryNetIpConfigOutput, "recovery_net_command_output");
            AutomationProperties.SetName(_recoveryNetIpConfigOutput, "ipconfig output");
        }

        if (_recoveryNetClearIpConfigBtn != null)
        {
            AutomationProperties.SetAutomationId(_recoveryNetClearIpConfigBtn, "recovery_net_clear_output");
            AutomationProperties.SetName(_recoveryNetClearIpConfigBtn, "Clear ipconfig output");
        }
    }

    private void OnRecoveryNetworkSectionShown()
    {
        RecoveryNetRefreshAsync().FireAndForget("recovery network section shown");
    }

    internal static bool RecoveryPeTryGetValidatedExistingFilePath(string? path, out string fullPath)
    {
        fullPath = "";
        if (string.IsNullOrWhiteSpace(path)) return false;
        try
        {
            fullPath = Path.GetFullPath(path.Trim());
        }
        catch
        {
            return false;
        }

        try
        {
            if (!Path.IsPathRooted(fullPath) || !File.Exists(fullPath) || (File.GetAttributes(fullPath) & FileAttributes.Directory) != 0)
                return false;
        }
        catch
        {
            return false;
        }

        return true;
    }

    private static bool RecoveryNetTryValidateNetshLabel(string? value, int maxLen, string fieldLabel, out string error)
    {
        error = "";
        if (string.IsNullOrWhiteSpace(value))
        {
            error = $"{fieldLabel} is required.";
            return false;
        }

        var t = value.Trim();
        if (t.Length > maxLen)
        {
            error = $"{fieldLabel} is too long.";
            return false;
        }

        foreach (var c in t)
        {
            if (char.IsControl(c) || c == '"' || c == '\u007F')
            {
                error = $"{fieldLabel} contains invalid characters.";
                return false;
            }
        }

        return true;
    }

    private static bool RecoveryNetTryParseIpv4(string? s, out string normalized)
    {
        normalized = "";
        if (string.IsNullOrWhiteSpace(s)) return false;
        if (!IPAddress.TryParse(s.Trim(), out var ip) || ip.AddressFamily != AddressFamily.InterNetwork)
            return false;
        normalized = ip.ToString();
        return true;
    }

    private async Task RecoveryNetRefreshAsync()
    {
        try
        {
            var argv = new[] { "interface", "show", "interface" };
            var (_, netshOut, _) = await RecoveryEnvironment.RunSystemProcessArgvAsync("netsh", argv);
            var ifNames = RecoveryNetParseInterfaceNames(netshOut);

            var ipArgv = new[] { "/all" };
            var (_, ipconfigOut, _) = await RecoveryEnvironment.RunSystemProcessArgvAsync("ipconfig", ipArgv);
            _recoveryNetLastIpConfigRaw = ipconfigOut ?? "";
            _recoveryNetParsedByAdapter.Clear();
            foreach (var kv in RecoveryNetParseIpConfigAllAdapters(_recoveryNetLastIpConfigRaw))
                _recoveryNetParsedByAdapter[kv.Key] = kv.Value;

            await Dispatcher.InvokeAsync(() =>
            {
                if (_recoveryNetIpConfigOutput != null)
                    _recoveryNetIpConfigOutput.Text = _recoveryNetLastIpConfigRaw;

                if (_recoveryNetInterfaceCombo == null) return;
                _recoveryNetInterfaceCombo.Items.Clear();
                foreach (var name in ifNames)
                    _recoveryNetInterfaceCombo.Items.Add(name);

                if (_recoveryNetInterfaceCombo.Items.Count == 0)
                {
                    ShowFeedbackOnDispatcher(
                        "No adapters listed. Load the Ethernet .inf on the Drivers tab, then refresh. Open the ipconfig /all tab for raw output.",
                        true);
                    RecoveryNetClearStatusDisplay();
                }
                else
                {
                    _recoveryNetInterfaceCombo.SelectedIndex = 0;
                    RecoveryNetApplyParsedInfoToDisplay(RecoveryNetSelectedInterface());
                    ShowFeedbackOnDispatcher($"Refreshed {ifNames.Count} adapter(s).", false);
                }
            });
        }
        catch (Exception ex)
        {
            await Dispatcher.InvokeAsync(() => ShowFeedbackOnDispatcher("Refresh failed: " + ex.Message, true));
        }
    }

    private void RecoveryNetClearStatusDisplay()
    {
        void Dash(TextBlock? tb)
        {
            if (tb != null) tb.Text = "\u2014";
        }

        Dash(_recoveryNetIpv4Current);
        Dash(_recoveryNetMaskCurrent);
        Dash(_recoveryNetGatewayCurrent);
        Dash(_recoveryNetDhcpCurrent);
        Dash(_recoveryNetDnsCurrent);
        Dash(_recoveryNetIpv6Current);
    }

    private async Task RecoveryNetRunIpConfigTabAsync()
    {
        try
        {
            var ipArgv = new[] { "/all" };
            var (_, o, _) = await RecoveryEnvironment.RunSystemProcessArgvAsync("ipconfig", ipArgv);
            _recoveryNetLastIpConfigRaw = o ?? "";
            await Dispatcher.InvokeAsync(() =>
            {
                if (_recoveryNetIpConfigOutput != null)
                    _recoveryNetIpConfigOutput.Text = _recoveryNetLastIpConfigRaw;
            });
        }
        catch (Exception ex)
        {
            await Dispatcher.InvokeAsync(() =>
            {
                if (_recoveryNetIpConfigOutput != null)
                    _recoveryNetIpConfigOutput.Text = "Error: " + ex.Message;
            });
        }
    }

    private static IEnumerable<KeyValuePair<string, RecoveryNetAdapterIpInfo>> RecoveryNetParseIpConfigAllAdapters(string raw)
    {
        var lines = raw.Replace("\r\n", "\n", StringComparison.Ordinal).Split('\n');
        var i = 0;
        while (i < lines.Length)
        {
            if (!RecoveryNetTryParseAdapterHeader(lines[i], out var friendlyName))
            {
                i++;
                continue;
            }

            i++;
            var block = new StringBuilder();
            while (i < lines.Length && !RecoveryNetIsAdapterHeaderLine(lines[i]))
            {
                block.AppendLine(lines[i]);
                i++;
            }

            var info = RecoveryNetParseAdapterBlock(block.ToString());
            if (info != null && !string.IsNullOrWhiteSpace(friendlyName))
                yield return new KeyValuePair<string, RecoveryNetAdapterIpInfo>(friendlyName.Trim(), info);
        }
    }

    private static bool RecoveryNetIsAdapterHeaderLine(string line) => RecoveryNetTryParseAdapterHeader(line, out _);

    private static bool RecoveryNetTryParseAdapterHeader(string line, out string friendlyName)
    {
        friendlyName = "";
        var t = line.Trim();
        if (t.Length < 4 || !t.EndsWith(":", StringComparison.Ordinal)) return false;
        var idx = t.IndexOf(" adapter ", StringComparison.OrdinalIgnoreCase);
        if (idx < 0) return false;
        friendlyName = t[(idx + " adapter ".Length)..].TrimEnd(':').Trim();
        return friendlyName.Length > 0;
    }

    private static RecoveryNetAdapterIpInfo? RecoveryNetParseAdapterBlock(string block)
    {
        var info = new RecoveryNetAdapterIpInfo();
        var ipv6 = new List<string>();
        foreach (var raw in block.Split(['\r', '\n'], StringSplitOptions.RemoveEmptyEntries))
        {
            var line = raw.Trim();
            if (RecoveryNetTryConfigLine(line, "IPv4 Address", out var v4))
            {
                info.Ipv4Address = RecoveryNetStripIpconfigSuffix(v4);
                continue;
            }

            if (RecoveryNetTryConfigLine(line, "Subnet Mask", out var mask))
            {
                info.Ipv4Mask = mask.Trim();
                continue;
            }

            if (RecoveryNetTryConfigLine(line, "Default Gateway", out var gw))
            {
                var g = RecoveryNetStripIpconfigSuffix(gw).Trim();
                if (!string.IsNullOrWhiteSpace(g) && g != ":")
                    info.Ipv4Gateway = string.IsNullOrEmpty(info.Ipv4Gateway) ? g : info.Ipv4Gateway;
                continue;
            }

            if (RecoveryNetTryConfigLine(line, "DHCP Enabled", out var dhcp))
            {
                var d = dhcp.Trim();
                if (d.StartsWith("Yes", StringComparison.OrdinalIgnoreCase)) info.DhcpEnabled = true;
                else if (d.StartsWith("No", StringComparison.OrdinalIgnoreCase)) info.DhcpEnabled = false;
                continue;
            }

            if (RecoveryNetTryConfigLine(line, "DNS Servers", out var dns))
            {
                var d = dns.Trim();
                if (!string.IsNullOrWhiteSpace(d))
                    info.DnsServers = string.IsNullOrEmpty(info.DnsServers) ? d : info.DnsServers + " " + d;
                continue;
            }

            if (RecoveryNetTryConfigLine(line, "IPv6 Address", out var v6))
                ipv6.Add(RecoveryNetStripIpconfigSuffix(v6).Trim());
        }

        if (ipv6.Count > 0)
            info.Ipv6Text = string.Join(Environment.NewLine, ipv6);

        if (info.Ipv4Address == null && info.Ipv6Text == null && info.DhcpEnabled == null)
            return null;

        return info;
    }

    private static bool RecoveryNetTryConfigLine(string line, string label, out string value)
    {
        value = "";
        if (!line.StartsWith(label, StringComparison.OrdinalIgnoreCase)) return false;
        var colon = line.IndexOf(':');
        if (colon < 0 || colon >= line.Length - 1) return false;
        value = line[(colon + 1)..].Trim();
        return true;
    }

    private static string RecoveryNetStripIpconfigSuffix(string s)
    {
        var t = s.Trim();
        var p = t.IndexOf('(');
        return p > 0 ? t[..p].Trim() : t;
    }

    private static RecoveryNetAdapterIpInfo? RecoveryNetFindInfoForInterface(Dictionary<string, RecoveryNetAdapterIpInfo> map, string netshName)
    {
        if (string.IsNullOrWhiteSpace(netshName)) return null;
        if (map.TryGetValue(netshName, out var hit)) return hit;

        foreach (var kv in map)
        {
            if (string.Equals(kv.Key, netshName, StringComparison.OrdinalIgnoreCase))
                return kv.Value;
        }

        foreach (var kv in map)
        {
            if (kv.Key.IndexOf(netshName, StringComparison.OrdinalIgnoreCase) >= 0 ||
                netshName.IndexOf(kv.Key, StringComparison.OrdinalIgnoreCase) >= 0)
                return kv.Value;
        }

        return null;
    }

    private void RecoveryNetApplyParsedInfoToDisplay(string? iface)
    {
        RecoveryNetAdapterIpInfo? info = null;
        if (!string.IsNullOrWhiteSpace(iface))
            info = RecoveryNetFindInfoForInterface(_recoveryNetParsedByAdapter, iface);

        void Set(TextBlock? tb, string? text)
        {
            if (tb == null) return;
            tb.Text = string.IsNullOrWhiteSpace(text) ? "\u2014" : text!;
        }

        Set(_recoveryNetIpv4Current, info?.Ipv4Address);
        Set(_recoveryNetMaskCurrent, info?.Ipv4Mask);
        Set(_recoveryNetGatewayCurrent, info?.Ipv4Gateway);
        Set(_recoveryNetDhcpCurrent, info?.DhcpEnabled == true ? "Yes" : info?.DhcpEnabled == false ? "No" : null);
        Set(_recoveryNetDnsCurrent, info?.DnsServers);
        Set(_recoveryNetIpv6Current, info?.Ipv6Text);

        if (info != null)
        {
            if (_recoveryNetIp != null) _recoveryNetIp.Text = info.Ipv4Address ?? "";
            if (_recoveryNetMask != null) _recoveryNetMask.Text = info.Ipv4Mask ?? "";
            if (_recoveryNetGateway != null) _recoveryNetGateway.Text = info.Ipv4Gateway ?? "";
            if (_recoveryNetDns != null)
                _recoveryNetDns.Text = RecoveryNetFirstDnsToken(info.DnsServers);
            if (_recoveryNetDns2 != null)
                _recoveryNetDns2.Text = RecoveryNetSecondDnsToken(info.DnsServers);

            if (info.DhcpEnabled == true)
            {
                if (_recoveryNetRadioDhcp != null) _recoveryNetRadioDhcp.IsChecked = true;
            }
            else if (info.DhcpEnabled == false && !string.IsNullOrWhiteSpace(info.Ipv4Address))
            {
                if (_recoveryNetRadioStatic != null) _recoveryNetRadioStatic.IsChecked = true;
            }
        }

        RecoveryNetUpdateStaticPanelVisibility();
    }

    private static string RecoveryNetFirstDnsToken(string? dns)
    {
        if (string.IsNullOrWhiteSpace(dns)) return "";
        foreach (var part in dns.Split(new[] { ' ', '\t', ',' }, StringSplitOptions.RemoveEmptyEntries))
        {
            var t = part.Trim();
            if (RecoveryNetTryParseIpv4(t, out _)) return t;
        }

        var toks = dns.Trim().Split(new[] { ' ', '\t' }, StringSplitOptions.RemoveEmptyEntries);
        return toks.Length > 0 ? toks[0] : "";
    }

    private static string RecoveryNetSecondDnsToken(string? dns)
    {
        if (string.IsNullOrWhiteSpace(dns)) return "";
        var list = new List<string>();
        foreach (var part in dns.Split(new[] { ' ', '\t', ',' }, StringSplitOptions.RemoveEmptyEntries))
        {
            var t = part.Trim();
            if (RecoveryNetTryParseIpv4(t, out _)) list.Add(t);
        }

        return list.Count > 1 ? list[1] : "";
    }

    private static List<string> RecoveryNetParseInterfaceNames(string netshOutput)
    {
        var list = new List<string>();
        var inTable = false;
        foreach (var raw in netshOutput.Split(['\r', '\n'], StringSplitOptions.RemoveEmptyEntries))
        {
            var line = raw.Trim();
            if (line.StartsWith("---", StringComparison.Ordinal))
            {
                inTable = true;
                continue;
            }

            if (!inTable) continue;
            if (line.Contains("Admin State", StringComparison.Ordinal) && line.Contains("Interface Name", StringComparison.Ordinal))
                continue;
            var parts = Regex.Split(line.Trim(), @"\s{2,}");
            if (parts.Length < 4) continue;
            var name = parts[^1].Trim();
            if (name.Length == 0 || name.Equals("Interface Name", StringComparison.OrdinalIgnoreCase)) continue;
            if (!list.Contains(name, StringComparer.OrdinalIgnoreCase)) list.Add(name);
        }

        return list;
    }

    private string? RecoveryNetSelectedInterface()
    {
        if (_recoveryNetInterfaceCombo?.SelectedItem is string s && !string.IsNullOrWhiteSpace(s)) return s;
        if (_recoveryNetInterfaceCombo?.SelectedItem != null)
            return _recoveryNetInterfaceCombo.SelectedItem.ToString()?.Trim();
        return null;
    }

    private async Task RecoveryNetApplyStaticAsync()
    {
        var iface = RecoveryNetSelectedInterface();
        if (!RecoveryNetTryValidateNetshLabel(iface, 256, "Interface", out _))
        {
            ShowFeedbackOnDispatcher("Select an interface (use Refresh adapters).", true);
            return;
        }

        var ipRaw = _recoveryNetIp?.Text?.Trim();
        var maskRaw = _recoveryNetMask?.Text?.Trim();
        if (!RecoveryNetTryParseIpv4(ipRaw, out var ip) || !RecoveryNetTryParseIpv4(maskRaw, out var mask))
        {
            ShowFeedbackOnDispatcher("Enter valid IPv4 address and subnet mask.", true);
            return;
        }

        var nameArg = "name=" + iface!.Trim();
        var addrArgv = new List<string> { "interface", "ip", "set", "address", nameArg, "static", ip, mask };
        var gwRaw = _recoveryNetGateway?.Text?.Trim();
        if (!string.IsNullOrWhiteSpace(gwRaw))
        {
            if (!RecoveryNetTryParseIpv4(gwRaw, out var gw))
            {
                ShowFeedbackOnDispatcher("Default gateway is not a valid IPv4 address.", true);
                return;
            }

            addrArgv.Add(gw);
        }

        var (code, out1, _) = await RecoveryEnvironment.RunSystemProcessArgvAsync("netsh", addrArgv);

        var dnsRaw = _recoveryNetDns?.Text?.Trim();
        var dns2Raw = _recoveryNetDns2?.Text?.Trim();
        if (string.IsNullOrWhiteSpace(dnsRaw) && !string.IsNullOrWhiteSpace(dns2Raw))
        {
            ShowFeedbackOnDispatcher("Enter a primary DNS server before adding an alternate DNS.", true);
            return;
        }

        var netOk = code == 0;
        if (!string.IsNullOrWhiteSpace(dnsRaw))
        {
            if (!RecoveryNetTryParseIpv4(dnsRaw, out var dns))
            {
                ShowFeedbackOnDispatcher("DNS server is not a valid IPv4 address.", true);
                return;
            }

            var dnsArgv = new[] { "interface", "ip", "set", "dnsservers", nameArg, "source=static", "address=" + dns, "validate=no" };
            var (c2, _, _) = await RecoveryEnvironment.RunSystemProcessArgvAsync("netsh", dnsArgv);
            netOk = netOk && c2 == 0;

            if (!string.IsNullOrWhiteSpace(dns2Raw))
            {
                if (!RecoveryNetTryParseIpv4(dns2Raw, out var dns2))
                {
                    ShowFeedbackOnDispatcher("Alternate DNS is not a valid IPv4 address.", true);
                    return;
                }

                var addDns2 = new[] { "interface", "ip", "add", "dns", nameArg, dns2, "index=2" };
                var (c3, _, _) = await RecoveryEnvironment.RunSystemProcessArgvAsync("netsh", addDns2);
                netOk = netOk && c3 == 0;
            }
        }

        ShowFeedbackOnDispatcher(netOk ? "Static IPv4 applied (and DNS if configured)." : "netsh reported an error: " + out1, !netOk);
        if (netOk)
            await RecoveryNetRefreshAsync();
    }

    private async Task RecoveryNetApplyDhcpAsync()
    {
        var iface = RecoveryNetSelectedInterface();
        if (!RecoveryNetTryValidateNetshLabel(iface, 256, "Interface", out _))
        {
            ShowFeedbackOnDispatcher("Select an interface (use Refresh adapters).", true);
            return;
        }

        var nameArg = "name=" + iface!.Trim();
        var argv1 = new[] { "interface", "ip", "set", "address", nameArg, "dhcp" };
        var argv2 = new[] { "interface", "ip", "set", "dnsservers", nameArg, "source=dhcp" };
        var (c1, o1, _) = await RecoveryEnvironment.RunSystemProcessArgvAsync("netsh", argv1);
        var (c2, o2, _) = await RecoveryEnvironment.RunSystemProcessArgvAsync("netsh", argv2);
        var ok = c1 == 0 && c2 == 0;
        ShowFeedbackOnDispatcher(ok ? "DHCP requested for interface." : "netsh error: " + o1 + " " + o2, !ok);
        if (ok)
            await RecoveryNetRefreshAsync();
    }
}
