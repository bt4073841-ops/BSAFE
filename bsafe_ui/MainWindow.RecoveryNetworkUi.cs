#if BSAFE_RECOVERY_MEDIA
using System.Diagnostics;
using System.IO;
using System.Text;
using System.Text.RegularExpressions;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using Button = System.Windows.Controls.Button;
using ComboBox = System.Windows.Controls.ComboBox;
using Orientation = System.Windows.Controls.Orientation;
using TextBox = System.Windows.Controls.TextBox;

namespace bsafe_ui;

public partial class MainWindow
{
    private ComboBox? _recoveryNetInterfaceCombo;
    private TextBox? _recoveryNetOutput;
    private TextBox? _recoveryNetIp;
    private TextBox? _recoveryNetMask;
    private TextBox? _recoveryNetGateway;
    private TextBox? _recoveryNetDns;
    private TextBox? _recoveryNetWifiSsid;
    private PasswordBox? _recoveryNetWifiPassword;

    private UIElement BuildRecoveryNetworkSection()
    {
        var sp = new StackPanel();
        sp.Children.Add(SectionTitle("Network"));
        sp.Children.Add(new TextBlock
        {
            Text =
                "Configure TCP/IP and (if your WinPE image includes wireless support) Wi-Fi. Ethernet is available when the correct driver is loaded; use the USB folder BSAFE-PE-Drivers for extra drivers. Many default WinPE images do not include Wi-Fi: use Ethernet or add ADK WinPE optional components when building media.",
            FontSize = 13,
            TextWrapping = TextWrapping.Wrap,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(210, 180, 190, 215)),
            Margin = new Thickness(2, 0, 0, 12)
        });

        _recoveryNetOutput = new TextBox
        {
            IsReadOnly = true,
            TextWrapping = TextWrapping.Wrap,
            VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
            MinHeight = 140,
            FontFamily = new System.Windows.Media.FontFamily("Consolas"),
            FontSize = 11
        };
        StyledInput(_recoveryNetOutput);

        var refreshBtn = BtnSub("Refresh adapters", async (_, _) => await RecoveryNetRefreshAsync());
        var ipCfgBtn = BtnSub("Run ipconfig /all", async (_, _) => await RecoveryNetRunIpConfigAsync());
        var topRow = new StackPanel
        {
            Orientation = Orientation.Horizontal,
            Margin = new Thickness(0, 0, 0, 8),
            Children = { refreshBtn, ipCfgBtn }
        };

        _recoveryNetInterfaceCombo = new ComboBox { MinWidth = 280, IsEditable = false };
        StyledInput(_recoveryNetInterfaceCombo);

        _recoveryNetIp = new TextBox { ToolTip = "Example: 192.168.1.50" };
        _recoveryNetMask = new TextBox { ToolTip = "Example: 255.255.255.0" };
        _recoveryNetGateway = new TextBox { ToolTip = "Example: 192.168.1.1 (optional)" };
        _recoveryNetDns = new TextBox { ToolTip = "Example: 8.8.8.8 (optional)" };
        StyledInput(_recoveryNetIp);
        StyledInput(_recoveryNetMask);
        StyledInput(_recoveryNetGateway);
        StyledInput(_recoveryNetDns);

        var applyStaticBtn = BtnSub("Apply static IPv4", async (_, _) => await RecoveryNetApplyStaticAsync());
        var dhcpBtn = BtnSub("Use DHCP", async (_, _) => await RecoveryNetApplyDhcpAsync());

        var staticRow = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 6, 0, 0), Children = { applyStaticBtn, dhcpBtn } };

        _recoveryNetWifiSsid = new TextBox();
        _recoveryNetWifiPassword = new PasswordBox();
        StyledInput(_recoveryNetWifiSsid);
        StyledInput(_recoveryNetWifiPassword);
        var wifiConnectBtn = BtnSub("Connect Wi-Fi", async (_, _) => await RecoveryNetWifiConnectAsync());

        var inner = new StackPanel();
        inner.Children.Add(topRow);
        inner.Children.Add(_recoveryNetOutput);
        inner.Children.Add(WithTopMargin(Labeled("Interface name (from Refresh)", _recoveryNetInterfaceCombo), 10));
        inner.Children.Add(WithTopMargin(Labeled("IPv4 address", _recoveryNetIp), 6));
        inner.Children.Add(WithTopMargin(Labeled("Subnet mask", _recoveryNetMask), 4));
        inner.Children.Add(WithTopMargin(Labeled("Default gateway (optional)", _recoveryNetGateway), 4));
        inner.Children.Add(WithTopMargin(Labeled("DNS server (optional)", _recoveryNetDns), 4));
        inner.Children.Add(staticRow);
        inner.Children.Add(new TextBlock
        {
            Text = "Wi-Fi (optional)",
            FontSize = 13,
            FontWeight = FontWeights.SemiBold,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(230, 220, 225, 240)),
            Margin = new Thickness(2, 16, 0, 6)
        });
        inner.Children.Add(Labeled("SSID", _recoveryNetWifiSsid));
        inner.Children.Add(WithTopMargin(Labeled("Passphrase", _recoveryNetWifiPassword), 4));
        inner.Children.Add(WithTopMargin(wifiConnectBtn, 8));

        sp.Children.Add(GlassCard(inner, 16, 14));
        return sp;
    }

    private static string RecoveryNetXmlEscape(string s)
    {
        return s.Replace("&", "&amp;").Replace("<", "&lt;").Replace(">", "&gt;").Replace("\"", "&quot;");
    }

    private static async Task<(int exitCode, string combined)> RecoveryNetRunProcessAsync(string fileName, string arguments)
    {
        var psi = new ProcessStartInfo
        {
            FileName = fileName,
            Arguments = arguments,
            UseShellExecute = false,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            StandardOutputEncoding = Encoding.UTF8,
            StandardErrorEncoding = Encoding.UTF8,
            CreateNoWindow = true
        };
        using var p = new Process { StartInfo = psi };
        try
        {
            p.Start();
        }
        catch (Exception ex)
        {
            return (-1, ex.Message);
        }

        var stdout = await p.StandardOutput.ReadToEndAsync();
        var stderr = await p.StandardError.ReadToEndAsync();
        await p.WaitForExitAsync();
        var combined = (stdout + "\n" + stderr).Trim();
        if (string.IsNullOrWhiteSpace(combined)) combined = "(no output)";
        return (p.ExitCode, combined);
    }

    private void RecoveryNetAppend(string text)
    {
        if (_recoveryNetOutput == null) return;
        _recoveryNetOutput.Text = text;
        _recoveryNetOutput.ScrollToEnd();
    }

    private async Task RecoveryNetRefreshAsync()
    {
        try
        {
            var (_, netshOut) = await RecoveryNetRunProcessAsync("netsh", "interface show interface");
            await Dispatcher.InvokeAsync(() =>
            {
                RecoveryNetAppend(netshOut);
                if (_recoveryNetInterfaceCombo == null) return;
                _recoveryNetInterfaceCombo.Items.Clear();
                foreach (var name in RecoveryNetParseInterfaceNames(netshOut))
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
            var (_, o) = await RecoveryNetRunProcessAsync("ipconfig", "/all");
            await Dispatcher.InvokeAsync(() => RecoveryNetAppend(o));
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
        if (string.IsNullOrWhiteSpace(iface))
        {
            ShowFeedbackOnDispatcher("Select an interface (click Refresh adapters first).", true);
            return;
        }

        var ip = _recoveryNetIp?.Text?.Trim();
        var mask = _recoveryNetMask?.Text?.Trim();
        if (string.IsNullOrWhiteSpace(ip) || string.IsNullOrWhiteSpace(mask))
        {
            ShowFeedbackOnDispatcher("Enter IPv4 address and subnet mask.", true);
            return;
        }

        var gw = _recoveryNetGateway?.Text?.Trim();
        var args = string.IsNullOrWhiteSpace(gw)
            ? $"interface ip set address name=\"{EscapeNetshArg(iface)}\" static \"{EscapeNetshArg(ip)}\" \"{EscapeNetshArg(mask)}\""
            : $"interface ip set address name=\"{EscapeNetshArg(iface)}\" static \"{EscapeNetshArg(ip)}\" \"{EscapeNetshArg(mask)}\" \"{EscapeNetshArg(gw)}\"";
        var (code, out1) = await RecoveryNetRunProcessAsync("netsh", args);
        await Dispatcher.InvokeAsync(() => RecoveryNetAppend($"netsh {args}\r\nexit {code}\r\n{out1}"));

        var dns = _recoveryNetDns?.Text?.Trim();
        if (!string.IsNullOrWhiteSpace(dns))
        {
            var (c2, o2) = await RecoveryNetRunProcessAsync("netsh",
                $"interface ip set dns name=\"{EscapeNetshArg(iface)}\" static \"{EscapeNetshArg(dns)}\"");
            await Dispatcher.InvokeAsync(() => RecoveryNetAppend($"netsh dns\r\nexit {c2}\r\n{o2}"));
        }

        ShowFeedbackOnDispatcher(code == 0 ? "Static IPv4 applied." : "netsh reported an error; see Network output.", code != 0);
    }

    private async Task RecoveryNetApplyDhcpAsync()
    {
        var iface = RecoveryNetSelectedInterface();
        if (string.IsNullOrWhiteSpace(iface))
        {
            ShowFeedbackOnDispatcher("Select an interface (click Refresh adapters first).", true);
            return;
        }

        var (c1, o1) = await RecoveryNetRunProcessAsync("netsh",
            $"interface ip set address name=\"{EscapeNetshArg(iface)}\" dhcp");
        var (c2, o2) = await RecoveryNetRunProcessAsync("netsh",
            $"interface ip set dnsservers name=\"{EscapeNetshArg(iface)}\" dhcp");
        await Dispatcher.InvokeAsync(() => RecoveryNetAppend($"DHCP:\r\n{o1}\r\n{o2}"));
        ShowFeedbackOnDispatcher(c1 == 0 && c2 == 0 ? "DHCP requested for interface." : "netsh reported an error; see Network output.", c1 != 0 || c2 != 0);
    }

    private static string EscapeNetshArg(string s) => s.Replace("\"", "\\\"");

    private async Task RecoveryNetWifiConnectAsync()
    {
        var ssid = _recoveryNetWifiSsid?.Text?.Trim();
        if (string.IsNullOrWhiteSpace(ssid))
        {
            ShowFeedbackOnDispatcher("Enter Wi-Fi SSID.", true);
            return;
        }

        var pass = _recoveryNetWifiPassword?.Password ?? "";
        var xml = new StringBuilder();
        xml.AppendLine("<?xml version=\"1.0\"?>");
        xml.AppendLine("<WLANProfile xmlns=\"http://www.microsoft.com/networking/WLAN/profile/v1\">");
        xml.AppendLine($"  <name>{RecoveryNetXmlEscape(ssid)}</name>");
        xml.AppendLine("  <SSIDConfig><SSID><name>" + RecoveryNetXmlEscape(ssid) + "</name></SSID></SSIDConfig>");
        xml.AppendLine("  <connectionType>ESS</connectionType>");
        xml.AppendLine("  <connectionMode>auto</connectionMode>");
        xml.AppendLine("  <MSM>");
        xml.AppendLine("    <security>");
        if (string.IsNullOrEmpty(pass))
        {
            xml.AppendLine("      <authEncryption>");
            xml.AppendLine("        <authentication>open</authentication>");
            xml.AppendLine("        <encryption>none</encryption>");
            xml.AppendLine("        <useOneX>false</useOneX>");
            xml.AppendLine("      </authEncryption>");
        }
        else
        {
            xml.AppendLine("      <authEncryption>");
            xml.AppendLine("        <authentication>WPA2PSK</authentication>");
            xml.AppendLine("        <encryption>AES</encryption>");
            xml.AppendLine("        <useOneX>false</useOneX>");
            xml.AppendLine("      </authEncryption>");
            xml.AppendLine("      <sharedKey>");
            xml.AppendLine("        <keyType>passPhrase</keyType>");
            xml.AppendLine("        <protected>false</protected>");
            xml.AppendLine("        <keyMaterial>" + RecoveryNetXmlEscape(pass) + "</keyMaterial>");
            xml.AppendLine("      </sharedKey>");
        }

        xml.AppendLine("    </security>");
        xml.AppendLine("  </MSM>");
        xml.AppendLine("</WLANProfile>");

        var profilePath = Path.Combine(Path.GetTempPath(), "bsafe_recovery_wifi_profile.xml");
        try
        {
            await File.WriteAllTextAsync(profilePath, xml.ToString(), Encoding.UTF8);
        }
        catch (Exception ex)
        {
            ShowFeedbackOnDispatcher("Could not write profile: " + ex.Message, true);
            return;
        }

        var (a1, o1) = await RecoveryNetRunProcessAsync("netsh", $"wlan add profile filename=\"{profilePath}\" user=all");
        await Dispatcher.InvokeAsync(() => RecoveryNetAppend($"wlan add profile\r\n{o1}"));
        var (a2, o2) = await RecoveryNetRunProcessAsync("netsh",
            $"wlan connect name=\"{EscapeNetshArg(ssid)}\" ssid=\"{EscapeNetshArg(ssid)}\"");
        await Dispatcher.InvokeAsync(() => RecoveryNetAppend($"wlan connect\r\n{o2}"));
        ShowFeedbackOnDispatcher(
            a2 == 0 ? "Wi-Fi connect requested. Refresh adapters or run ipconfig if needed." : "Wi-Fi command failed (many WinPE images have no wireless stack). See output.",
            a2 != 0);
    }
}
#endif
