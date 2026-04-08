#if BSAFE_RECOVERY_MEDIA
using System.Collections.Generic;
using System.IO;
using System.Net;
using System.Net.Sockets;
using System.Text.RegularExpressions;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Media;
using Button = System.Windows.Controls.Button;
using ComboBox = System.Windows.Controls.ComboBox;
using Orientation = System.Windows.Controls.Orientation;
using TextBox = System.Windows.Controls.TextBox;

namespace bsafe_ui;

public partial class MainWindow
{
    private int _recoveryNetWizardStep = 1;

    private TextBlock? _recoveryNetBreadcrumb;
    private Grid? _recoveryNetStepHost;
    private Button? _recoveryNetWizardBackBtn;
    private Button? _recoveryNetWizardNextBtn;

    private UIElement? _recoveryNetStepEth;
    private UIElement? _recoveryNetStepTcp;

    private ComboBox? _recoveryNetInterfaceCombo;
    private TextBox? _recoveryNetOutput;
    private TextBox? _recoveryNetIp;
    private TextBox? _recoveryNetMask;
    private TextBox? _recoveryNetGateway;
    private TextBox? _recoveryNetDns;
    private TextBox? _recoveryNetDns2;

    private UIElement BuildRecoveryNetworkSection()
    {
        var grid = new Grid();
        grid.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        grid.RowDefinitions.Add(new RowDefinition { Height = new GridLength(1, GridUnitType.Star), MinHeight = 0 });
        grid.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });

        _recoveryNetBreadcrumb = new TextBlock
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
            Child = _recoveryNetBreadcrumb
        };
        Grid.SetRow(breadcrumbBar, 0);
        grid.Children.Add(breadcrumbBar);

        _recoveryNetStepEth = BuildRecoveryNetStepEth();
        _recoveryNetStepTcp = BuildRecoveryNetStepTcp();

        _recoveryNetStepHost = new Grid { MinHeight = 0 };
        foreach (var p in new[] { _recoveryNetStepEth, _recoveryNetStepTcp })
        {
            if (p == null) continue;
            p.Visibility = Visibility.Collapsed;
            Grid.SetRow(p, 0);
            _recoveryNetStepHost.Children.Add(p);
        }

        _recoveryNetOutput = new TextBox
        {
            IsReadOnly = true,
            TextWrapping = TextWrapping.Wrap,
            VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
            MaxHeight = 96,
            FontFamily = new System.Windows.Media.FontFamily("Consolas"),
            FontSize = 10,
            Margin = new Thickness(0, 8, 0, 0)
        };
        StyledInput(_recoveryNetOutput);
        var logLabel = new TextBlock
        {
            Text = "Command output",
            FontSize = 11,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(160, 140, 150, 175)),
            Margin = new Thickness(0, 0, 0, 2)
        };
        var logStack = new StackPanel();
        logStack.Children.Add(logLabel);
        logStack.Children.Add(_recoveryNetOutput);

        var inner = new Grid { MinHeight = 0 };
        inner.RowDefinitions.Add(new RowDefinition { Height = new GridLength(1, GridUnitType.Star), MinHeight = 0 });
        inner.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        Grid.SetRow(_recoveryNetStepHost, 0);
        Grid.SetRow(logStack, 1);
        inner.Children.Add(_recoveryNetStepHost);
        inner.Children.Add(logStack);

        Grid.SetRow(inner, 1);
        grid.Children.Add(inner);

        _recoveryNetWizardBackBtn = BtnSub("\u2039 Back", (_, _) => RecoveryNetWizardBack());
        _recoveryNetWizardNextBtn = CreateBlueAccentButton("Next \u203A");
        _recoveryNetWizardNextBtn.Click += async (_, _) => await RecoveryNetWizardNextAsync();
        _recoveryNetWizardBackBtn.Margin = new Thickness(0, 0, 8, 0);
        var footerButtons = new StackPanel
        {
            Orientation = Orientation.Horizontal,
            HorizontalAlignment = System.Windows.HorizontalAlignment.Right
        };
        footerButtons.Children.Add(_recoveryNetWizardBackBtn);
        footerButtons.Children.Add(_recoveryNetWizardNextBtn);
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

        RecoveryNetApplySectionAutomation(grid);

        RecoveryNetWizardShowStep(1);
        return grid;
    }

    private void RecoveryNetApplySectionAutomation(Grid root)
    {
        AutomationProperties.SetAutomationId(root, "recovery_network_wizard");
        AutomationProperties.SetName(root, "Network connection wizard");
        if (_recoveryNetBreadcrumb != null)
        {
            AutomationProperties.SetAutomationId(_recoveryNetBreadcrumb, "recovery_net_breadcrumb");
            AutomationProperties.SetName(_recoveryNetBreadcrumb, "Wizard step");
        }

        if (_recoveryNetOutput != null)
        {
            AutomationProperties.SetAutomationId(_recoveryNetOutput, "recovery_net_command_output");
            AutomationProperties.SetName(_recoveryNetOutput, "Command output");
        }

        if (_recoveryNetWizardBackBtn != null)
        {
            AutomationProperties.SetAutomationId(_recoveryNetWizardBackBtn, "recovery_net_back");
            AutomationProperties.SetName(_recoveryNetWizardBackBtn, "Previous step");
        }

        if (_recoveryNetWizardNextBtn != null)
        {
            AutomationProperties.SetAutomationId(_recoveryNetWizardNextBtn, "recovery_net_next");
            AutomationProperties.SetName(_recoveryNetWizardNextBtn, "Next step");
        }
    }

    private UIElement BuildRecoveryNetStepEth()
    {
        var sp = new StackPanel();
        sp.Children.Add(new TextBlock
        {
            Text = "Ethernet",
            FontSize = 16,
            FontWeight = FontWeights.SemiBold,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 240, 244, 248)),
            Margin = new Thickness(2, 0, 0, 8)
        });
        sp.Children.Add(new TextBlock
        {
            Text = "Recovery PE supports wired Ethernet only. Pick the active interface from Refresh. Load a driver on the Drivers tab if the NIC is missing.",
            FontSize = 12,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(170, 140, 150, 180)),
            Margin = new Thickness(2, 0, 0, 8),
            TextWrapping = TextWrapping.Wrap
        });
        var refreshRow = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 0, 0, 8) };
        refreshRow.Children.Add(BtnSub("Refresh adapters", async (_, _) => await RecoveryNetRefreshAsync()));
        refreshRow.Children.Add(BtnSub("ipconfig /all", async (_, _) => await RecoveryNetRunIpConfigAsync()));
        sp.Children.Add(refreshRow);

        return GlassCard(sp, 16, 14);
    }

    private UIElement BuildRecoveryNetStepTcp()
    {
        var sp = new StackPanel();
        sp.Children.Add(new TextBlock
        {
            Text = "TCP/IPv4",
            FontSize = 16,
            FontWeight = FontWeights.SemiBold,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 240, 244, 248)),
            Margin = new Thickness(2, 0, 0, 8)
        });
        sp.Children.Add(new TextBlock
        {
            Text = "After the link is up, choose DHCP or enter a static IPv4 address.",
            FontSize = 12,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(170, 140, 150, 180)),
            Margin = new Thickness(2, 0, 0, 12),
            TextWrapping = TextWrapping.Wrap
        });
        sp.Children.Add(new TextBlock
        {
            Text = "This step configures IPv4 only. IPv6 and DHCPv6 are not changed here.",
            FontSize = 11,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(150, 130, 140, 170)),
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(2, 0, 0, 8)
        });

        var tcpRefRow = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 0, 0, 8) };
        tcpRefRow.Children.Add(BtnSub("Refresh adapters", async (_, _) => await RecoveryNetRefreshAsync()));
        sp.Children.Add(tcpRefRow);

        _recoveryNetInterfaceCombo = new ComboBox { MinWidth = 280, IsEditable = false };
        StyledInput(_recoveryNetInterfaceCombo);
        sp.Children.Add(Labeled("Interface to configure", _recoveryNetInterfaceCombo));

        _recoveryNetIp = new TextBox { ToolTip = "Example: 192.168.1.50" };
        _recoveryNetMask = new TextBox { ToolTip = "Example: 255.255.255.0" };
        _recoveryNetGateway = new TextBox { ToolTip = "Example: 192.168.1.1 (optional)" };
        _recoveryNetDns = new TextBox { ToolTip = "Primary DNS, example: 8.8.8.8 (optional)" };
        _recoveryNetDns2 = new TextBox { ToolTip = "Secondary DNS, example: 8.8.4.4 (optional; requires primary if set)" };
        StyledInput(_recoveryNetIp);
        StyledInput(_recoveryNetMask);
        StyledInput(_recoveryNetGateway);
        StyledInput(_recoveryNetDns);
        StyledInput(_recoveryNetDns2);

        sp.Children.Add(Labeled("IPv4 address", _recoveryNetIp));
        sp.Children.Add(WithTopMargin(Labeled("Subnet mask", _recoveryNetMask), 4));
        sp.Children.Add(WithTopMargin(Labeled("Default gateway (optional)", _recoveryNetGateway), 4));
        sp.Children.Add(WithTopMargin(Labeled("DNS server (optional)", _recoveryNetDns), 4));
        sp.Children.Add(WithTopMargin(Labeled("Alternate DNS (optional)", _recoveryNetDns2), 4));

        var row = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 12, 0, 0) };
        row.Children.Add(BtnSub("Use DHCP", async (_, _) => await RecoveryNetApplyDhcpAsync()));
        row.Children.Add(BtnSub("Apply static IPv4", async (_, _) => await RecoveryNetApplyStaticAsync()));
        sp.Children.Add(row);

        return GlassCard(sp, 16, 14);
    }

    private void RecoveryNetWizardShowStep(int step)
    {
        _recoveryNetWizardStep = step;
        if (_recoveryNetStepEth != null) _recoveryNetStepEth.Visibility = Visibility.Collapsed;
        if (_recoveryNetStepTcp != null) _recoveryNetStepTcp.Visibility = Visibility.Collapsed;

        if (step == 1)
        {
            if (_recoveryNetStepEth != null) _recoveryNetStepEth.Visibility = Visibility.Visible;
        }
        else if (step == 2 && _recoveryNetStepTcp != null)
            _recoveryNetStepTcp.Visibility = Visibility.Visible;

        RecoveryNetUpdateBreadcrumb();
        RecoveryNetUpdateFooter();
    }

    private void RecoveryNetUpdateBreadcrumb()
    {
        if (_recoveryNetBreadcrumb == null) return;
        var s = _recoveryNetWizardStep;
        _recoveryNetBreadcrumb.Text = s switch
        {
            1 => "Connect  \u203A  Ethernet",
            2 => "Connect  \u203A  Ethernet  \u203A  TCP/IPv4",
            _ => "Network"
        };
    }

    private void RecoveryNetUpdateFooter()
    {
        if (_recoveryNetWizardBackBtn == null || _recoveryNetWizardNextBtn == null) return;
        var s = _recoveryNetWizardStep;
        _recoveryNetWizardBackBtn.IsEnabled = s > 1;
        if (s == 2)
        {
            _recoveryNetWizardNextBtn.Visibility = Visibility.Visible;
            _recoveryNetWizardNextBtn.Content = "Start over";
            _recoveryNetWizardNextBtn.IsEnabled = true;
        }
        else
        {
            _recoveryNetWizardNextBtn.Visibility = Visibility.Visible;
            _recoveryNetWizardNextBtn.Content = "Next \u203A";
            _recoveryNetWizardNextBtn.IsEnabled = true;
        }
    }

    private void RecoveryNetWizardBack()
    {
        if (_recoveryNetWizardStep <= 1)
            return;
        if (_recoveryNetWizardStep == 2)
            RecoveryNetWizardShowStep(1);
    }

    private async Task RecoveryNetWizardNextAsync()
    {
        if (_recoveryNetWizardStep == 2)
        {
            RecoveryNetWizardShowStep(1);
            return;
        }

        if (_recoveryNetWizardStep == 1)
        {
            await RecoveryNetRefreshAsync();
            RecoveryNetWizardShowStep(2);
        }
    }

    private void OnRecoveryNetworkSectionShown()
    {
        RecoveryNetWizardShowStep(1);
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

    private void RecoveryNetAppend(string text, bool append = false)
    {
        if (_recoveryNetOutput == null) return;
        if (append && !string.IsNullOrWhiteSpace(_recoveryNetOutput.Text))
            _recoveryNetOutput.Text += "\r\n\r\n" + text;
        else
            _recoveryNetOutput.Text = text;
        _recoveryNetOutput.ScrollToEnd();
    }

    private async Task RecoveryNetRefreshAsync()
    {
        try
        {
            var argv = new[] { "interface", "show", "interface" };
            var (_, netshOut, logLine) = await RecoveryEnvironment.RunSystemProcessArgvAsync("netsh", argv);
            var ifNames = RecoveryNetParseInterfaceNames(netshOut);
            await Dispatcher.InvokeAsync(() =>
            {
                var hint = ifNames.Count == 0
                    ? "\r\n\r\nNo adapters listed: WinPE only shows interfaces when drivers are loaded. " +
                      "Use Drivers \u203A Network, install the vendor .inf for your Ethernet adapter, then refresh again."
                    : "";

                RecoveryNetAppend($"{logLine}\r\n{netshOut}{hint}");
                if (_recoveryNetInterfaceCombo == null) return;
                _recoveryNetInterfaceCombo.Items.Clear();
                foreach (var name in ifNames)
                    _recoveryNetInterfaceCombo.Items.Add(name);
                if (_recoveryNetInterfaceCombo.Items.Count > 0)
                    _recoveryNetInterfaceCombo.SelectedIndex = 0;
            });
        }
        catch (Exception ex)
        {
            await Dispatcher.InvokeAsync(() => RecoveryNetAppend("Error: " + ex.Message));
        }
    }

    private async Task RecoveryNetRunIpConfigAsync()
    {
        try
        {
            var ipArgv = new[] { "/all" };
            var (_, o, logLine) = await RecoveryEnvironment.RunSystemProcessArgvAsync("ipconfig", ipArgv);
            await Dispatcher.InvokeAsync(() => RecoveryNetAppend($"{logLine}\r\n{o}", append: true));
        }
        catch (Exception ex)
        {
            await Dispatcher.InvokeAsync(() => RecoveryNetAppend("Error: " + ex.Message));
        }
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
            ShowFeedbackOnDispatcher("Select an interface (use Refresh adapters on the TCP/IPv4 step).", true);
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

        var (code, out1, logAddr) = await RecoveryEnvironment.RunSystemProcessArgvAsync("netsh", addrArgv);
        await Dispatcher.InvokeAsync(() => RecoveryNetAppend($"{logAddr}\r\nexit {code}\r\n{out1}", append: true));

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
            var (c2, o2, logDns) = await RecoveryEnvironment.RunSystemProcessArgvAsync("netsh", dnsArgv);
            await Dispatcher.InvokeAsync(() => RecoveryNetAppend($"{logDns}\r\nexit {c2}\r\n{o2}", append: true));
            netOk = netOk && c2 == 0;

            if (!string.IsNullOrWhiteSpace(dns2Raw))
            {
                if (!RecoveryNetTryParseIpv4(dns2Raw, out var dns2))
                {
                    ShowFeedbackOnDispatcher("Alternate DNS is not a valid IPv4 address.", true);
                    return;
                }

                var addDns2 = new[] { "interface", "ip", "add", "dns", nameArg, dns2, "index=2" };
                var (c3, o3, logDns2) = await RecoveryEnvironment.RunSystemProcessArgvAsync("netsh", addDns2);
                await Dispatcher.InvokeAsync(() => RecoveryNetAppend($"{logDns2}\r\nexit {c3}\r\n{o3}", append: true));
                netOk = netOk && c3 == 0;
            }
        }

        ShowFeedbackOnDispatcher(netOk ? "Static IPv4 applied (and DNS if configured)." : "netsh reported an error; see output.", !netOk);
    }

    private async Task RecoveryNetApplyDhcpAsync()
    {
        var iface = RecoveryNetSelectedInterface();
        if (!RecoveryNetTryValidateNetshLabel(iface, 256, "Interface", out _))
        {
            ShowFeedbackOnDispatcher("Select an interface (use Refresh adapters on the TCP/IPv4 step).", true);
            return;
        }

        var nameArg = "name=" + iface!.Trim();
        var argv1 = new[] { "interface", "ip", "set", "address", nameArg, "dhcp" };
        var argv2 = new[] { "interface", "ip", "set", "dnsservers", nameArg, "source=dhcp" };
        var (c1, o1, log1) = await RecoveryEnvironment.RunSystemProcessArgvAsync("netsh", argv1);
        var (c2, o2, log2) = await RecoveryEnvironment.RunSystemProcessArgvAsync("netsh", argv2);
        await Dispatcher.InvokeAsync(() => RecoveryNetAppend($"{log1}\r\nexit {c1}\r\n{o1}\r\n\r\n{log2}\r\nexit {c2}\r\n{o2}", append: true));
        ShowFeedbackOnDispatcher(c1 == 0 && c2 == 0 ? "DHCP requested for interface." : "netsh reported an error; see output.", c1 != 0 || c2 != 0);
    }
}
#endif
