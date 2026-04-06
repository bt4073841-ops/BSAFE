#if BSAFE_RECOVERY_MEDIA
using System.Collections.Generic;
using System.IO;
using System.Net;
using System.Net.Sockets;
using System.Text;
using System.Text.RegularExpressions;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Interop;
using System.Windows.Media;
using WinForms = System.Windows.Forms;
using Button = System.Windows.Controls.Button;
using CheckBox = System.Windows.Controls.CheckBox;
using ComboBox = System.Windows.Controls.ComboBox;
using ListBox = System.Windows.Controls.ListBox;
using Orientation = System.Windows.Controls.Orientation;
using TextBox = System.Windows.Controls.TextBox;

namespace bsafe_ui;

public partial class MainWindow
{
    private const string RecoveryNetKindWifi = "wifi";
    private const string RecoveryNetKindEthernet = "ethernet";

    private int _recoveryNetWizardStep = 1;
    private string _recoveryNetConnKind = "";

    private TextBlock? _recoveryNetBreadcrumb;
    private Grid? _recoveryNetStepHost;
    private Button? _recoveryNetWizardBackBtn;
    private Button? _recoveryNetWizardNextBtn;

    private UIElement? _recoveryNetStepPick;
    private UIElement? _recoveryNetStepWifi;
    private UIElement? _recoveryNetStepEth;
    private UIElement? _recoveryNetStepTcp;

    private TextBox? _recoveryNetSsidManual;
    private ListBox? _recoveryNetSsidList;
    private CheckBox? _recoveryNetEnterpriseUseImportedProfileOnly;

    private ComboBox? _recoveryNetInterfaceCombo;
    private TextBox? _recoveryNetOutput;
    private TextBox? _recoveryNetIp;
    private TextBox? _recoveryNetMask;
    private TextBox? _recoveryNetGateway;
    private TextBox? _recoveryNetDns;
    private TextBox? _recoveryNetDns2;
    private PasswordBox? _recoveryNetWifiPassword;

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

        _recoveryNetStepPick = BuildRecoveryNetStepPick();
        _recoveryNetStepWifi = BuildRecoveryNetStepWifi();
        _recoveryNetStepEth = BuildRecoveryNetStepEth();
        _recoveryNetStepTcp = BuildRecoveryNetStepTcp();

        _recoveryNetStepHost = new Grid { MinHeight = 0 };
        foreach (var p in new[] { _recoveryNetStepPick, _recoveryNetStepWifi, _recoveryNetStepEth, _recoveryNetStepTcp })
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

    private UIElement BuildRecoveryNetStepPick()
    {
        var sp = new StackPanel();
        sp.Children.Add(new TextBlock
        {
            Text = "Choose connection type",
            FontSize = 16,
            FontWeight = FontWeights.SemiBold,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 240, 244, 248)),
            Margin = new Thickness(2, 0, 0, 4)
        });
        sp.Children.Add(new TextBlock
        {
            Text = "Use Wi-Fi for wireless, or Ethernet if you are on a cable. Install NIC or wireless drivers on the Drivers tab if nothing appears later.",
            FontSize = 12,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(170, 140, 150, 180)),
            Margin = new Thickness(2, 0, 0, 16),
            TextWrapping = TextWrapping.Wrap
        });
        var row = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 0, 0, 8) };
        row.Children.Add(CreateRecoverActionCard(
            "\uE701", "Wi-Fi",
            "Scan for SSIDs, WPA2 personal passphrase, or import an enterprise WLAN profile (802.1X).",
            true, () =>
            {
                _recoveryNetConnKind = RecoveryNetKindWifi;
                RecoveryNetWizardShowStep(2);
                _ = RecoveryNetWifiScanAsync();
            }));
        row.Children.Add(CreateRecoverActionCard(
            "\uE839", "Ethernet",
            "Select a LAN adapter, then use DHCP or static IPv4.",
            true, () =>
            {
                _recoveryNetConnKind = RecoveryNetKindEthernet;
                RecoveryNetWizardShowStep(2);
                _ = RecoveryNetRefreshAsync();
            }));
        sp.Children.Add(row);
        return GlassCard(sp, 16, 14);
    }

    private UIElement BuildRecoveryNetStepWifi()
    {
        var sp = new StackPanel();
        sp.Children.Add(new TextBlock
        {
            Text = "Wi-Fi",
            FontSize = 16,
            FontWeight = FontWeights.SemiBold,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 240, 244, 248)),
            Margin = new Thickness(2, 0, 0, 8)
        });

        var scanRow = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 0, 0, 8) };
        scanRow.Children.Add(BtnSub("Scan for networks", async (_, _) => await RecoveryNetWifiScanAsync()));
        scanRow.Children.Add(BtnSub("ipconfig /all", async (_, _) => await RecoveryNetRunIpConfigAsync()));
        scanRow.Children.Add(BtnSub("Import WLAN profile (XML)", async (_, _) => await RecoveryNetImportWlanProfileAsync()));
        scanRow.Children.Add(BtnSub("Import CA certificate (.cer)", async (_, _) => await RecoveryNetImportCaCertAsync()));
        sp.Children.Add(scanRow);

        _recoveryNetSsidList = new ListBox { MinHeight = 100, MaxHeight = 140, Margin = new Thickness(0, 0, 0, 8) };
        StyledInput(_recoveryNetSsidList);
        sp.Children.Add(Labeled("SSID (select from scan or type below)", _recoveryNetSsidList));

        _recoveryNetSsidManual = new TextBox { MinWidth = 260, ToolTip = "Optional: SSID if not in the list" };
        StyledInput(_recoveryNetSsidManual);
        sp.Children.Add(WithTopMargin(Labeled("SSID (manual)", _recoveryNetSsidManual), 6));

        _recoveryNetWifiPassword = new PasswordBox();
        StyledInput(_recoveryNetWifiPassword);
        sp.Children.Add(WithTopMargin(Labeled("Passphrase (WPA2 personal; leave empty for open or 802.1X profile)", _recoveryNetWifiPassword), 6));

        _recoveryNetEnterpriseUseImportedProfileOnly = new CheckBox
        {
            Content = new TextBlock
            {
                Text = "I am using an imported enterprise profile for 802.1X (PEAP, TLS, etc.); do not generate WPA2-Personal XML",
                Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(220, 200, 210, 230)),
                TextWrapping = TextWrapping.Wrap
            },
            Margin = new Thickness(0, 8, 0, 0)
        };
        sp.Children.Add(_recoveryNetEnterpriseUseImportedProfileOnly);

        sp.Children.Add(new TextBlock
        {
            Text =
                "Enterprise: import the WLAN profile XML from IT, then import the issuing CA to Trusted Root if Windows cannot validate the RADIUS server. Many WinPE images need wireless packages and drivers loaded first. Adding a root CA trusts that issuer for all TLS; remove it after recovery if policy requires.",
            FontSize = 11,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(150, 130, 140, 170)),
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(2, 10, 0, 0)
        });
        sp.Children.Add(new TextBlock
        {
            Text =
                "WinPE: netsh wlan needs WLAN binaries and NetSh registry (Build-RecoveryIso merges winre.wim and/or tools\\PeWifiResources from Export-PeWifiResourcesFromWinRe.ps1; many ADKs omit the Wi‑Fi .cab) plus the correct Wi‑Fi driver on the Drivers tab. Passphrases are never written to this log.",
            FontSize = 11,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(150, 130, 140, 170)),
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(2, 8, 0, 0)
        });

        return GlassCard(sp, 16, 14);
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
            Text = "Pick the active interface from Refresh. Load a driver on the Drivers tab if the NIC is missing.",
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
            Text = "After Wi-Fi or Ethernet is up, choose DHCP or enter a static address.",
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
        if (_recoveryNetStepPick != null) _recoveryNetStepPick.Visibility = Visibility.Collapsed;
        if (_recoveryNetStepWifi != null) _recoveryNetStepWifi.Visibility = Visibility.Collapsed;
        if (_recoveryNetStepEth != null) _recoveryNetStepEth.Visibility = Visibility.Collapsed;
        if (_recoveryNetStepTcp != null) _recoveryNetStepTcp.Visibility = Visibility.Collapsed;

        if (step == 1)
        {
            _recoveryNetConnKind = "";
            if (_recoveryNetStepPick != null) _recoveryNetStepPick.Visibility = Visibility.Visible;
        }
        else if (step == 2)
        {
            if (_recoveryNetConnKind == RecoveryNetKindWifi && _recoveryNetStepWifi != null)
                _recoveryNetStepWifi.Visibility = Visibility.Visible;
            else if (_recoveryNetConnKind == RecoveryNetKindEthernet && _recoveryNetStepEth != null)
                _recoveryNetStepEth.Visibility = Visibility.Visible;
            else if (_recoveryNetStepPick != null)
                _recoveryNetStepPick.Visibility = Visibility.Visible;
        }
        else if (step == 3 && _recoveryNetStepTcp != null)
            _recoveryNetStepTcp.Visibility = Visibility.Visible;

        RecoveryNetUpdateBreadcrumb();
        RecoveryNetUpdateFooter();
    }

    private void RecoveryNetUpdateBreadcrumb()
    {
        if (_recoveryNetBreadcrumb == null) return;
        var s = _recoveryNetWizardStep;
        var tail = _recoveryNetConnKind == RecoveryNetKindWifi ? "Wi-Fi" : _recoveryNetConnKind == RecoveryNetKindEthernet ? "Ethernet" : "\u2026";
        _recoveryNetBreadcrumb.Text = s switch
        {
            1 => "Connect  \u203A  Type",
            2 => $"Connect  \u203A  {tail}",
            3 => $"Connect  \u203A  {tail}  \u203A  TCP/IPv4",
            _ => "Network"
        };
    }

    private void RecoveryNetUpdateFooter()
    {
        if (_recoveryNetWizardBackBtn == null || _recoveryNetWizardNextBtn == null) return;
        var s = _recoveryNetWizardStep;
        _recoveryNetWizardBackBtn.IsEnabled = s > 1;
        if (s == 1)
        {
            _recoveryNetWizardNextBtn.Visibility = Visibility.Collapsed;
            _recoveryNetWizardNextBtn.IsEnabled = false;
        }
        else if (s == 3)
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
        if (_recoveryNetWizardStep == 3)
            RecoveryNetWizardShowStep(2);
        else if (_recoveryNetWizardStep == 2)
            RecoveryNetWizardShowStep(1);
    }

    private async Task RecoveryNetWizardNextAsync()
    {
        if (_recoveryNetWizardStep == 3)
        {
            RecoveryNetWizardShowStep(1);
            return;
        }

        if (_recoveryNetWizardStep == 2)
        {
            if (_recoveryNetConnKind == RecoveryNetKindWifi)
                await RecoveryNetWifiConnectAsync();

            await RecoveryNetRefreshAsync();
            RecoveryNetWizardShowStep(3);
            return;
        }
    }

    private void OnRecoveryNetworkSectionShown()
    {
        RecoveryNetWizardShowStep(1);
    }

    private static bool RecoveryPeTryGetValidatedExistingFilePath(string? path, out string fullPath)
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

    private static bool RecoveryNetTryValidateSsid(string? ssid, out string error)
    {
        error = "";
        if (string.IsNullOrWhiteSpace(ssid))
        {
            error = "SSID is required.";
            return false;
        }

        var t = ssid.Trim();
        if (t.Length > 32)
        {
            error = "SSID is too long (max 32 characters).";
            return false;
        }

        foreach (var c in t)
        {
            if (char.IsControl(c) || c == '"')
            {
                error = "SSID contains invalid characters.";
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

    private static string RecoveryNetXmlEscape(string s)
    {
        return s.Replace("&", "&amp;").Replace("<", "&lt;").Replace(">", "&gt;").Replace("\"", "&quot;");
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

    private static async Task<string> RecoveryNetWlansvcStartLogAsync()
    {
        var (code, combined, log) = await RecoveryEnvironment.TryStartWlansvcAsync();
        var tail = "";
        if (code != 0 && (code == 2 || combined.Contains("invalid", StringComparison.OrdinalIgnoreCase)))
        {
            if (combined.Contains("1075", StringComparison.Ordinal))
            {
                tail =
                    "\r\nSystem error 1075 means a wlansvc dependency service is missing under HKLM\\SYSTEM\\...\\Services in WinPE. " +
                    "Rebuild with a current Build-RecoveryIso.ps1: WinRE merge walks DependOnService and DependOnGroup (load-order groups such as NDIS) and copies missing service keys from WinRE. " +
                    "Re-run Export-PeWifiResourcesFromWinRe.ps1 if you rely on PeWifiResources only.\r\n\r\n";
            }
            else if (combined.Contains("1068", StringComparison.Ordinal) || combined.Contains("dependency service or group", StringComparison.OrdinalIgnoreCase))
            {
                tail =
                    "\r\nError 1068 (dependency service or group failed) usually means a wlansvc dependency is not running or not registered. " +
                    "Rebuild with the latest Build-RecoveryIso.ps1: WinRE merge writes BSAFE_StartWlanStack.cmd (net start in full dependency order) next to the recovery UI. " +
                    "If it persists, WinRE must be the same Windows generation as your ADK WinPE and DependOnGroup members (NDIS, etc.) must be merged.\r\n\r\n";
            }
            else
            {
                tail =
                    "\r\nThe wlansvc service is not registered in this WinPE image (common if only WLAN DLLs were copied). " +
                    "Rebuild recovery media with WinRE WLAN merge, or run Export-PeWifiResourcesFromWinRe.ps1 and rebuild so Wlansvc-Service.reg applies when WinRE merge is unavailable.\r\n\r\n";
            }
        }

        return $"WLAN stack:\r\n{log}\r\nexit {code} (wlansvc)\r\n{combined}\r\n{tail}";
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

    private string? RecoveryNetPickCertPath()
    {
        using var dlg = new WinForms.OpenFileDialog
        {
            Title = "CA certificate",
            Filter = "Certificate (*.cer;*.crt)|*.cer;*.crt|All files|*.*",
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

    private async Task RecoveryNetImportCaCertAsync()
    {
        var path = RecoveryNetPickCertPath();
        if (!RecoveryPeTryGetValidatedExistingFilePath(path, out var full))
            return;

        var argv = new[] { "-addstore", "Root", full };
        var (code, o, logLine) = await RecoveryEnvironment.RunSystemProcessArgvAsync("certutil", argv);
        await Dispatcher.InvokeAsync(() => RecoveryNetAppend($"{logLine}\r\nexit {code}\r\n{o}", append: true));
        ShowFeedbackOnDispatcher(
            code == 0 ? "Certificate added to Trusted Root. Retry Wi-Fi connect or import your WLAN profile again if needed. Remove untrusted roots after recovery if your policy requires." : "certutil failed; see output.",
            code != 0);
    }

    private async Task RecoveryNetWifiScanAsync()
    {
        try
        {
            var wlansvcLog = await RecoveryNetWlansvcStartLogAsync();
            var argv = new[] { "wlan", "show", "networks", "mode=bssid" };
            var (_, o, scanLog) = await RecoveryEnvironment.RunSystemProcessArgvAsync("netsh", argv);
            var ssids = RecoveryNetParseSsidsFromWlanShow(o);
            await Dispatcher.InvokeAsync(() =>
            {
                RecoveryNetAppend($"{wlansvcLog}{scanLog}\r\n{o}", append: true);
                if (_recoveryNetSsidList == null) return;
                _recoveryNetSsidList.Items.Clear();
                foreach (var s in ssids)
                    _recoveryNetSsidList.Items.Add(s);
                if (_recoveryNetSsidList.Items.Count > 0)
                    _recoveryNetSsidList.SelectedIndex = 0;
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
        if (!RecoveryPeTryGetValidatedExistingFilePath(path, out var full))
            return;

        var wlansvcLog = await RecoveryNetWlansvcStartLogAsync();
        var argv = new[] { "wlan", "add", "profile", "filename=" + full, "user=all" };
        var (code, o, logLine) = await RecoveryEnvironment.RunSystemProcessArgvAsync("netsh", argv);
        await Dispatcher.InvokeAsync(() => RecoveryNetAppend($"{wlansvcLog}{logLine}\r\nexit {code}\r\n{o}", append: true));
        ShowFeedbackOnDispatcher(
            code == 0 ? "Profile imported. Scan or connect; for 802.1X import a CA cert if validation fails." : "Profile import failed; see output.",
            code != 0);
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
                      "Use Drivers \u203A Network, install the vendor .inf for your Ethernet or Wi-Fi chip, then refresh again."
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

    private string? RecoveryNetSelectedOrManualSsid()
    {
        if (_recoveryNetSsidList?.SelectedItem is string sel && !string.IsNullOrWhiteSpace(sel))
            return sel.Trim();
        if (!string.IsNullOrWhiteSpace(_recoveryNetSsidManual?.Text))
            return _recoveryNetSsidManual.Text.Trim();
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

    private async Task RecoveryNetWifiConnectAsync()
    {
        var ssid = RecoveryNetSelectedOrManualSsid();
        if (!RecoveryNetTryValidateSsid(ssid, out var ssidErr))
        {
            ShowFeedbackOnDispatcher(ssidErr, true);
            return;
        }

        var ssidTrim = ssid!.Trim();
        var nameArg = "name=" + ssidTrim;
        var ssidArg = "ssid=" + ssidTrim;
        var connectArgv = new[] { "wlan", "connect", nameArg, ssidArg };
        var wlansvcLog = await RecoveryNetWlansvcStartLogAsync();

        if (_recoveryNetEnterpriseUseImportedProfileOnly?.IsChecked == true)
        {
            var (c0, o0, connectLog) = await RecoveryEnvironment.RunSystemProcessArgvAsync("netsh", connectArgv);
            await Dispatcher.InvokeAsync(() => RecoveryNetAppend($"{wlansvcLog}{connectLog}\r\nexit {c0}\r\n{o0}", append: true));
            ShowFeedbackOnDispatcher(
                c0 == 0 ? "Connect requested using imported profile." : "Connect failed; import CA or check profile.",
                c0 != 0);
            return;
        }

        var pass = _recoveryNetWifiPassword?.Password ?? "";
        if (string.IsNullOrEmpty(pass))
        {
            var (c0, o0, connectLog) = await RecoveryEnvironment.RunSystemProcessArgvAsync("netsh", connectArgv);
            await Dispatcher.InvokeAsync(() => RecoveryNetAppend($"{wlansvcLog}{connectLog}\r\nexit {c0}\r\n{o0}", append: true));
            if (c0 == 0)
            {
                ShowFeedbackOnDispatcher("Wi-Fi connect requested. Continue to TCP/IPv4 if needed.", false);
                return;
            }

            var openXml = new StringBuilder();
            openXml.AppendLine("<?xml version=\"1.0\"?>");
            openXml.AppendLine("<WLANProfile xmlns=\"http://www.microsoft.com/networking/WLAN/profile/v1\">");
            openXml.AppendLine($"  <name>{RecoveryNetXmlEscape(ssidTrim)}</name>");
            openXml.AppendLine("  <SSIDConfig><SSID><name>" + RecoveryNetXmlEscape(ssidTrim) + "</name></SSID></SSIDConfig>");
            openXml.AppendLine("  <connectionType>ESS</connectionType>");
            openXml.AppendLine("  <connectionMode>auto</connectionMode>");
            openXml.AppendLine("  <MSM><security><authEncryption>");
            openXml.AppendLine("    <authentication>open</authentication><encryption>none</encryption><useOneX>false</useOneX>");
            openXml.AppendLine("  </authEncryption></security></MSM></WLANProfile>");
            var openPath = Path.Combine(Path.GetTempPath(), "bsafe_wifi_open_" + Path.GetRandomFileName() + ".xml");
            try
            {
                await File.WriteAllTextAsync(openPath, openXml.ToString(), Encoding.UTF8);
            }
            catch (Exception ex)
            {
                ShowFeedbackOnDispatcher("Could not write profile: " + ex.Message, true);
                return;
            }

            try
            {
                var addArgv = new[] { "wlan", "add", "profile", "filename=" + openPath, "user=all" };
                var (cOpenAdd, oOpenAdd, addLog) = await RecoveryEnvironment.RunSystemProcessArgvAsync("netsh", addArgv);
                await Dispatcher.InvokeAsync(() => RecoveryNetAppend($"{addLog}\r\nexit {cOpenAdd}\r\n{oOpenAdd}", append: true));
                var (cOpenConn, oOpenConn, connectLog2) = await RecoveryEnvironment.RunSystemProcessArgvAsync("netsh", connectArgv);
                await Dispatcher.InvokeAsync(() => RecoveryNetAppend($"{connectLog2}\r\nexit {cOpenConn}\r\n{oOpenConn}", append: true));
                ShowFeedbackOnDispatcher(
                    cOpenConn == 0
                        ? "Wi-Fi connect requested (open network)."
                        : "Connect failed. For enterprise Wi-Fi import an XML profile and CA; for WPA2 enter a passphrase.",
                    cOpenConn != 0);
            }
            finally
            {
                try
                {
                    if (File.Exists(openPath)) File.Delete(openPath);
                }
                catch
                {
                    /* ignore */
                }
            }

            return;
        }

        var xml = new StringBuilder();
        xml.AppendLine("<?xml version=\"1.0\"?>");
        xml.AppendLine("<WLANProfile xmlns=\"http://www.microsoft.com/networking/WLAN/profile/v1\">");
        xml.AppendLine($"  <name>{RecoveryNetXmlEscape(ssidTrim)}</name>");
        xml.AppendLine("  <SSIDConfig><SSID><name>" + RecoveryNetXmlEscape(ssidTrim) + "</name></SSID></SSIDConfig>");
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

        var profilePath = Path.Combine(Path.GetTempPath(), "bsafe_wifi_psk_" + Path.GetRandomFileName() + ".xml");
        try
        {
            await File.WriteAllTextAsync(profilePath, xml.ToString(), Encoding.UTF8);
        }
        catch (Exception ex)
        {
            ShowFeedbackOnDispatcher("Could not write profile: " + ex.Message, true);
            return;
        }

        try
        {
            var addArgv = new[] { "wlan", "add", "profile", "filename=" + profilePath, "user=all" };
            var (a1, o1, addLog) = await RecoveryEnvironment.RunSystemProcessArgvAsync("netsh", addArgv);
            await Dispatcher.InvokeAsync(() => RecoveryNetAppend($"{wlansvcLog}{addLog}\r\nexit {a1}\r\n{o1}", append: true));
            var (a2, o2, connectLog3) = await RecoveryEnvironment.RunSystemProcessArgvAsync("netsh", connectArgv);
            await Dispatcher.InvokeAsync(() => RecoveryNetAppend($"{connectLog3}\r\nexit {a2}\r\n{o2}", append: true));
            ShowFeedbackOnDispatcher(
                a2 == 0 ? "Wi-Fi connect requested. Continue to TCP/IPv4." : "Wi-Fi command failed; many WinPE images need wireless drivers. See output.",
                a2 != 0);
        }
        finally
        {
            try
            {
                if (File.Exists(profilePath)) File.Delete(profilePath);
            }
            catch
            {
                /* ignore */
            }
        }
    }
}
#endif
