#if BSAFE_RECOVERY_MEDIA
using System.Diagnostics;
using System.IO;
using System.Text;
using System.Text.RegularExpressions;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Interop;
using System.Windows.Media;
using WinForms = System.Windows.Forms;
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
    private ComboBox? _recoveryNetWifiSsid;
    private PasswordBox? _recoveryNetWifiPassword;

    private UIElement BuildRecoveryNetworkSection()
    {
        var sp = new StackPanel();
        sp.Children.Add(SectionTitle("Network"));
        sp.Children.Add(new TextBlock
        {
            Text =
                "Configure TCP/IP and Wi-Fi where the WinPE image exposes netsh wlan (often Ethernet-only on stock copype). Load NIC and wireless drivers from USB folder BSAFE-PE-Drivers if hardware is missing. Personal Wi-Fi: Scan for networks, pick or type SSID, passphrase, Connect. Enterprise (802.1X): use Import Wi-Fi profile (XML) from IT or a reference PC, then Refresh adapters and connect.",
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

        _recoveryNetWifiSsid = new ComboBox { MinWidth = 260, IsEditable = true };
        StyledInput(_recoveryNetWifiSsid);
        _recoveryNetWifiPassword = new PasswordBox();
        StyledInput(_recoveryNetWifiPassword);
        var wifiScanBtn = BtnSub("Scan for Wi-Fi networks", async (_, _) => await RecoveryNetWifiScanAsync());
        var wifiImportBtn = BtnSub("Import Wi-Fi profile (XML)", async (_, _) => await RecoveryNetImportWlanProfileAsync());
        var wifiConnectBtn = BtnSub("Connect Wi-Fi", async (_, _) => await RecoveryNetWifiConnectAsync());
        var wifiTopRow = new StackPanel
        {
            Orientation = Orientation.Horizontal,
            Margin = new Thickness(0, 0, 0, 8),
            Children = { wifiScanBtn, wifiImportBtn }
        };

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
        inner.Children.Add(wifiTopRow);
        inner.Children.Add(Labeled("SSID (type or choose after scan)", _recoveryNetWifiSsid));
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

    private void RecoveryNetAppend(string text, bool append = false)
    {
        if (_recoveryNetOutput == null) return;
        if (append && !string.IsNullOrWhiteSpace(_recoveryNetOutput.Text))
            _recoveryNetOutput.Text += "\r\n\r\n" + text;
        else
            _recoveryNetOutput.Text = text;
        _recoveryNetOutput.ScrollToEnd();
    }

    private static List<string> RecoveryNetParseSsidsFromWlanShow(string netshOutput)
    {
        var list = new List<string>();
        foreach (var raw in netshOutput.Split(['\r', '\n'], StringSplitOptions.RemoveEmptyEntries))
        {
            var m = Regex.Match(raw.Trim(), @"^SSID\s+\d+\s*:\s*(.+)$", RegexOptions.IgnoreCase);
            if (!m.Success) continue;
            var s = m.Groups[1].Value.Trim();
            if (s.Length == 0) continue;
            if (!list.Contains(s, StringComparer.Ordinal))
                list.Add(s);
        }

        return list;
    }

    private string? RecoveryNetPickWlanProfilePath()
    {
        using var dlg = new WinForms.OpenFileDialog
        {
            Title = "WLAN profile XML",
            Filter = "WLAN profile (*.xml)|*.xml|All files|*.*",
            CheckFileExists = true,
            AutoUpgradeEnabled = false,
            RestoreDirectory = true
        };
        dlg.InitialDirectory = GetRecoverBrowseInitialDirectory();
        var helper = new WindowInteropHelper(this);
        Win32Window? owner = helper.Handle != IntPtr.Zero ? new Win32Window(helper.Handle) : null;
        var dr = owner != null ? dlg.ShowDialog(owner) : dlg.ShowDialog();
        return dr == WinForms.DialogResult.OK ? dlg.FileName : null;
    }

    private async Task RecoveryNetWifiScanAsync()
    {
        try
        {
            var (_, o) = await RecoveryNetRunProcessAsync("netsh", "wlan show networks mode=bssid");
            var ssids = RecoveryNetParseSsidsFromWlanShow(o);
            await Dispatcher.InvokeAsync(() =>
            {
                RecoveryNetAppend(o, append: true);
                if (_recoveryNetWifiSsid == null) return;
                _recoveryNetWifiSsid.Items.Clear();
                foreach (var s in ssids)
                    _recoveryNetWifiSsid.Items.Add(s);
                if (_recoveryNetWifiSsid.Items.Count > 0)
                    _recoveryNetWifiSsid.SelectedIndex = 0;
            });
        }
        catch (Exception ex)
        {
            await Dispatcher.InvokeAsync(() => RecoveryNetAppend("Wi-Fi scan error: " + ex.Message));
        }
    }

    private async Task RecoveryNetImportWlanProfileAsync()
    {
        var path = RecoveryNetPickWlanProfilePath();
        if (string.IsNullOrWhiteSpace(path) || !File.Exists(path))
            return;

        var q = path.Replace("\"", "\\\"", StringComparison.Ordinal);
        var (code, o) = await RecoveryNetRunProcessAsync("netsh", $"wlan add profile filename=\"{q}\" user=all");
        await Dispatcher.InvokeAsync(() => RecoveryNetAppend($"wlan add profile (import)\r\nexit {code}\r\n{o}", append: true));
        ShowFeedbackOnDispatcher(
            code == 0 ? "Profile imported. Click Refresh adapters, then connect to the SSID if needed." : "Profile import failed; see Network output.",
            code != 0);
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
        if (string.IsNullOrWhiteSpace(ssid) && _recoveryNetWifiSsid?.SelectedItem is string sel)
            ssid = sel.Trim();
        if (string.IsNullOrWhiteSpace(ssid))
        {
            ShowFeedbackOnDispatcher("Enter Wi-Fi SSID.", true);
            return;
        }

        var pass = _recoveryNetWifiPassword?.Password ?? "";
        if (string.IsNullOrEmpty(pass))
        {
            var (c0, o0) = await RecoveryNetRunProcessAsync("netsh",
                $"wlan connect name=\"{EscapeNetshArg(ssid)}\" ssid=\"{EscapeNetshArg(ssid)}\"");
            await Dispatcher.InvokeAsync(() => RecoveryNetAppend($"wlan connect (no passphrase)\r\n{o0}"));
            if (c0 == 0)
            {
                ShowFeedbackOnDispatcher("Wi-Fi connect requested. Refresh adapters or run ipconfig if needed.", false);
                return;
            }

            var openXml = new StringBuilder();
            openXml.AppendLine("<?xml version=\"1.0\"?>");
            openXml.AppendLine("<WLANProfile xmlns=\"http://www.microsoft.com/networking/WLAN/profile/v1\">");
            openXml.AppendLine($"  <name>{RecoveryNetXmlEscape(ssid)}</name>");
            openXml.AppendLine("  <SSIDConfig><SSID><name>" + RecoveryNetXmlEscape(ssid) + "</name></SSID></SSIDConfig>");
            openXml.AppendLine("  <connectionType>ESS</connectionType>");
            openXml.AppendLine("  <connectionMode>auto</connectionMode>");
            openXml.AppendLine("  <MSM><security><authEncryption>");
            openXml.AppendLine("    <authentication>open</authentication><encryption>none</encryption><useOneX>false</useOneX>");
            openXml.AppendLine("  </authEncryption></security></MSM></WLANProfile>");
            var openPath = Path.Combine(Path.GetTempPath(), "bsafe_recovery_wifi_open.xml");
            try
            {
                await File.WriteAllTextAsync(openPath, openXml.ToString(), Encoding.UTF8);
            }
            catch (Exception ex)
            {
                ShowFeedbackOnDispatcher("Could not write profile: " + ex.Message, true);
                return;
            }

            var (cOpenAdd, oOpenAdd) = await RecoveryNetRunProcessAsync("netsh", $"wlan add profile filename=\"{openPath.Replace("\"", "\\\"", StringComparison.Ordinal)}\" user=all");
            await Dispatcher.InvokeAsync(() => RecoveryNetAppend($"wlan add profile (open fallback)\r\n{oOpenAdd}", append: true));
            var (cOpenConn, oOpenConn) = await RecoveryNetRunProcessAsync("netsh",
                $"wlan connect name=\"{EscapeNetshArg(ssid)}\" ssid=\"{EscapeNetshArg(ssid)}\"");
            await Dispatcher.InvokeAsync(() => RecoveryNetAppend($"wlan connect\r\n{oOpenConn}", append: true));
            ShowFeedbackOnDispatcher(
                cOpenConn == 0
                    ? "Wi-Fi connect requested (open network). Refresh adapters or run ipconfig if needed."
                    : "Connect failed. For enterprise Wi-Fi import an XML profile; for WPA2 personal enter a passphrase.",
                cOpenConn != 0);
            return;
        }

        var xml = new StringBuilder();
        xml.AppendLine("<?xml version=\"1.0\"?>");
        xml.AppendLine("<WLANProfile xmlns=\"http://www.microsoft.com/networking/WLAN/profile/v1\">");
        xml.AppendLine($"  <name>{RecoveryNetXmlEscape(ssid)}</name>");
        xml.AppendLine("  <SSIDConfig><SSID><name>" + RecoveryNetXmlEscape(ssid) + "</name></SSID></SSIDConfig>");
        xml.AppendLine("  <connectionType>ESS</connectionType>");
        xml.AppendLine("  <connectionMode>auto</connectionMode>");
        xml.AppendLine("  <MSM>");
        xml.AppendLine("    <security>");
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
