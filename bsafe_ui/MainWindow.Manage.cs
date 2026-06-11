using System.Diagnostics;
using System.IO;
using Microsoft.Win32;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;
using System.Text.RegularExpressions;
using System.Windows;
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
using Image = System.Windows.Controls.Image;
using Orientation = System.Windows.Controls.Orientation;
using FontFamily = System.Windows.Media.FontFamily;
using Run = System.Windows.Documents.Run;

namespace bsafe_ui;

public partial class MainWindow
{
    // ── Backup locations (IPC: list_destinations / add_destination, etc.) ─
    private readonly List<(string Name, string Path)> _destinationsList = new();
    private readonly List<(string Name, string Path)> _destinationsData = new();
    private readonly StackPanel _destinationsListHost = new();
    private readonly TextBox _destNameBox = new();
    private readonly TextBox _destPathBox = new();
    private readonly TextBox _destUserBox = new();
    private readonly PasswordBox _destPasswordBox = new();
    private int _editingDestIndex = -1;
    private string? _editingDestName;
    private UIElement? _destinationsView;

    // ── License fields ──────────────────────────────────────────────────
    private readonly TextBox _licenseServerUrlBox = new();
    private readonly PasswordBox _apiKeyBox = new();
    private readonly CheckBox _dontVerifyCheck = new()
    {
        Visibility = Visibility.Collapsed,
        Content = new TextBlock
        {
            Text = "Do not verify cert (needed for self-signed or dev servers)",
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230))
        }
    };
    private readonly TextBlock _licenseStatusText = new()
    {
        Text = "Unlicensed",
        FontSize = 13,
        Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 160, 170, 195))
    };
    private readonly Border _licenseStatusBadge = new();
    private readonly Border _topBarLicenseBadge = new();
    private readonly TextBlock _topBarLicenseText = new()
    {
        Text = "Unlicensed",
        FontSize = 12,
        Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 160, 170, 195))
    };
    private readonly Border _managedStatusBadge = new();
    private readonly TextBlock _managedStatusText = new()
    {
        Text = "Managed",
        FontSize = 12,
        Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 160, 170, 195))
    };
    private bool _licenseActive;
    private bool _managed;
    private DispatcherTimer? _statusRefreshTimer;
    private DispatcherTimer? _licenseRefreshTimer;
    private readonly TextBlock _licensePlanText = new()
    {
        Text = "Activate a license to see your plan. See portal or manager for details.",
        FontSize = 12,
        Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 160, 170, 195)),
        TextWrapping = TextWrapping.Wrap
    };
    private bool _canRemoteCommand;
    private bool _canBareMetal;

    // ── Trial banner (shown only when active license is the Trial plan) ─
    private readonly TextBlock _trialBannerText = new()
    {
        Text = "",
        FontSize = 12,
        FontWeight = FontWeights.SemiBold,
        Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 245, 245, 250)),
        TextWrapping = TextWrapping.Wrap,
        VerticalAlignment = VerticalAlignment.Center
    };
    private Button? _trialUpgradeButton;
    private Border? _trialBanner;

    // ── Manager fields ──────────────────────────────────────────────────
    private readonly TextBox _managerUrlBox = new() { Text = "https://localhost:8443" };
    private readonly PasswordBox _managerApiKeyBox = new();
    // Optional one-time enrollment ticket. Two situations need it:
    //   1. The Manager is configured with BSAFE_ENROLLMENT_POLICY=pairing-required (strict mode),
    //      in which case TOFU enrollment is rejected and the agent must present a fresh secret
    //      issued by the Manager admin via POST /api/agents/enroll.
    //   2. The agent's existing AgentToken is in the TokenRejectedNeedsOperator state (auth_state.h):
    //      the Manager admin rotated, the agent's token is now invalid, and recovery requires a
    //      newly-issued pairing secret. Prior to this field, recovery required dropping to a CLI
    //      "bsafe set-server --pairing-secret <key>" which most operators do not know about.
    // Leave empty when running against a TOFU-mode Manager (the default) and not in token-rejected
    // recovery; cmd_set_server treats the empty input as "do not touch the existing PairingSecret".
    private readonly PasswordBox _managerPairingSecretBox = new();
    private readonly CheckBox _managerIgnoreCertCheck = new()
    {
        Content = new TextBlock
        {
            Text = "Do not verify TLS certificate to Manager (typical for internal HTTPS, self-signed, or private CA)",
            TextWrapping = TextWrapping.Wrap,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230))
        }
    };
    private readonly TextBlock _managerStatusText = new()
    {
        Text = "",
        FontSize = 12,
        Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 130, 140, 170)),
        TextWrapping = TextWrapping.Wrap
    };
    private readonly TextBlock _managerPlanNoteText = new()
    {
        Text = "",
        FontSize = 12,
        Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 251, 191, 36)),
        TextWrapping = TextWrapping.Wrap,
        Visibility = Visibility.Collapsed
    };
    private string _lastManagerUrl = string.Empty;

    // Recovery kit + escrow (files under %ProgramData%\BSAFE\Agent\Escrow)
    private readonly TextBlock _recoveryKitStatusText = new()
    {
        Text = "",
        FontSize = 12,
        Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 130, 140, 170)),
        TextWrapping = TextWrapping.Wrap
    };
    private Button? _recoveryKitExportBtn;
    private Button? _recoveryKitEscrowBtn;
    private Button? _recoveryKitOpenFolderBtn;

    // ── Report email fields ─────────────────────────────────────────────
    private readonly TextBox _reportEmailTo = new();
    private readonly TextBox _reportEmailFrom = new();
    private readonly TextBox _reportSmtpHost = new();
    private readonly TextBox _reportSmtpPort = new() { Text = "587" };
    private readonly CheckBox _reportSmtpUseTls = new() { Content = new TextBlock { Text = "Use TLS", Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)) }, IsChecked = true };
    private readonly TextBox _reportSmtpUser = new();
    private readonly PasswordBox _reportSmtpPassword = new();
    private readonly ComboBox _reportSmtpAuth = new();
    private readonly ComboBox _reportSmtpOAuthProvider = new();
    private readonly TextBox _reportSmtpOAuthClientId = new();
    private readonly PasswordBox _reportSmtpOAuthClientSecret = new();
    private readonly TextBox _reportSmtpOAuthTenantId = new();
    private StackPanel? _oauthFieldsPanel;
    private UIElement? _passwordFieldRow;
    private readonly TextBox _schedulerCatchupMinutes = new() { Text = "5" };

    // ── Report selection checkboxes ─────────────────────────────────────
    private readonly CheckBox _reportOnBackupSuccess = new() { Content = new TextBlock { Text = "Backup Successful", Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)) }, IsChecked = true };
    private readonly CheckBox _reportOnBackupFailure = new() { Content = new TextBlock { Text = "Backup Failed", Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)) }, IsChecked = true };
    private readonly CheckBox _reportOnConfigChange = new() { Content = new TextBlock { Text = "Configuration Changes Made", Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)) }, IsChecked = false };
    private readonly CheckBox _reportOnUpdates = new() { Content = new TextBlock { Text = "Updates Available", Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)) }, IsChecked = false };
    private readonly CheckBox _reportOnPlanAdded = new() { Content = new TextBlock { Text = "Plan Added", Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)) }, IsChecked = false };
    private readonly CheckBox _reportOnPlanDeleted = new() { Content = new TextBlock { Text = "Plan Deleted", Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)) }, IsChecked = false };
    private readonly CheckBox _reportOnPlanUpdated = new() { Content = new TextBlock { Text = "Plan Updated", Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)) }, IsChecked = false };
    private readonly CheckBox _reportOnLicenseExpiry = new() { Content = new TextBlock { Text = "License Expiring Soon (within 30 days)", Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 210, 230)) }, IsChecked = false };

    // ── Reports sub-views ───────────────────────────────────────────────
    private StackPanel? _reportsLandingView;
    private UIElement? _reportsConnectionView;
    private UIElement? _reportsSelectionsView;

    // ── Update fields ───────────────────────────────────────────────────
    private readonly TextBlock _updateStatusText = new() { FontSize = 12, Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 160, 170, 195)), Visibility = Visibility.Collapsed };
    private Button? _updateNowBtn;

    // ═══════════════════════════════════════════════════════════════════
    //  Manage Section UI
    // ═══════════════════════════════════════════════════════════════════

    private StackPanel BuildManageSection()
    {
        var sp = new StackPanel();
        sp.Children.Add(SectionTitle("Manage"));
        sp.Children.Add(GlassCard(new StackPanel
        {
            Children =
            {
                new TextBlock
                {
                    Text = "Connect this agent to a BSAFE Manager for centralized monitoring, remote commands, and fleet management. If the Manager uses HTTPS with a certificate that is not trusted by Windows (common on internal networks), enable the TLS option below.",
                    FontSize = 12,
                    TextWrapping = TextWrapping.Wrap,
                    Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(170, 140, 150, 180))
                },
                _managerPlanNoteText,
                Labeled("Manager URL", StyledInput(_managerUrlBox)),
                Labeled("Connection Key", PasswordWithReveal(_managerApiKeyBox)),
                Labeled("Pairing Secret (optional, leave blank for typical TOFU enrollment)",
                    PasswordWithReveal(_managerPairingSecretBox)),
                new TextBlock
                {
                    Text = "Only required when the Manager runs in 'pairing-required' mode, or when the operator needs to recover a rejected agent token after rotating it on the Manager. For a typical Manager, leave this field empty.",
                    FontSize = 11,
                    TextWrapping = TextWrapping.Wrap,
                    Margin = new Thickness(0, 2, 0, 0),
                    Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 130, 140, 170))
                },
                Labeled("Manager HTTPS / TLS", _managerIgnoreCertCheck),
                Row(
                    BtnSub("Save", async (_, _) => await SaveManagerSettingsAsync()),
                    BtnSub("Test Connection", async (_, _) => await TestManagerConnectionAsync()),
                    BtnSub("Clear", async (_, _) => await ClearManagerSettingsAsync())
                ),
                _managerStatusText
            }
        }, 16, 14));
        sp.Children.Add(GlassCard(BuildRecoveryKitCardContent(), 16, 14));
        return sp;
    }

    private static string AgentEscrowDirectory()
        => Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.CommonApplicationData), "BSAFE", "Agent", "Escrow");

    private StackPanel BuildRecoveryKitCardContent()
    {
        _recoveryKitExportBtn = BtnSub("Export recovery kit", async (_, _) => await ExportRecoveryKitFromManageAsync());
        _recoveryKitEscrowBtn = BtnSub("Create escrow file", async (_, _) => await CreateEscrowFromManageAsync());
        _recoveryKitOpenFolderBtn = BtnSub("Open escrow folder", (_, _) => OpenAgentEscrowFolder());

        return new StackPanel
        {
            Children =
            {
                new TextBlock
                {
                    Text = "Recovery kit and offline escrow help you recover if the Windows Credential Manager copy of the repo passphrase is lost. "
                           + "Exports and escrow files are written under the machine-wide folder below (not inside the backup repo). "
                           + "The escrow step only applies when backup encryption at rest is enabled. Store any generated recovery passphrase offline; it is not saved by BSAFE.",
                    FontSize = 12,
                    TextWrapping = TextWrapping.Wrap,
                    Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(170, 140, 150, 180))
                },
                new TextBlock
                {
                    Text = AgentEscrowDirectory(),
                    FontSize = 12,
                    FontFamily = new FontFamily("Consolas"),
                    TextWrapping = TextWrapping.Wrap,
                    Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 160, 200, 230)),
                    Margin = new Thickness(0, 6, 0, 0)
                },
                _recoveryKitStatusText,
                Row(_recoveryKitExportBtn, _recoveryKitEscrowBtn, _recoveryKitOpenFolderBtn)
            }
        };
    }

    private void OpenAgentEscrowFolder()
    {
        try
        {
            var dir = AgentEscrowDirectory();
            Directory.CreateDirectory(dir);
            Process.Start(new ProcessStartInfo { FileName = dir, UseShellExecute = true });
        }
        catch (Exception ex)
        {
            ShowFeedbackOnDispatcher("Could not open folder: " + ex.Message, true);
        }
    }

    private static bool TryParseGeneratedRecoveryPassphrase(string output, out string passphrase)
    {
        passphrase = "";
        if (string.IsNullOrWhiteSpace(output)) return false;
        foreach (var raw in output.Replace("\r\n", "\n").Split('\n'))
        {
            var line = raw.TrimEnd('\r');
            const string prefix = "GENERATED_RECOVERY_PASSPHRASE\t";
            if (line.StartsWith(prefix, StringComparison.Ordinal))
            {
                passphrase = line[prefix.Length..].Trim();
                return passphrase.Length > 0;
            }
        }
        return false;
    }

    internal async Task RefreshRecoveryEscrowPanelAsync()
    {
        try
        {
            string repoHint = "(not set)";
            string encHint = "n/a";
            string credHint = "n/a";

            var pathResp = await LocalIpcClient.RequestAsync(new IpcMessage { Verb = "get_backup_path" });
            var repoPath = GetField(pathResp, "path")?.Trim() ?? "";
            var canRepo = !string.IsNullOrEmpty(repoPath);
            if (canRepo) repoHint = repoPath;

            var encOn = false;
            var hasCred = false;
            if (canRepo)
            {
                var encResp = await LocalIpcClient.RequestAsync(new IpcMessage
                {
                    Verb = "repo_has_encryption_marker",
                    Fields = { ["repo"] = repoPath }
                });
                encOn = string.Equals(GetField(encResp, "encrypted"), "1", StringComparison.Ordinal);
                encHint = encOn ? "encrypted at rest" : "not encrypted";

                var hasResp = await LocalIpcClient.RequestAsync(new IpcMessage
                {
                    Verb = "has_repo_encrypt_password",
                    Fields = { ["repo"] = repoPath }
                });
                hasCred = string.Equals(GetField(hasResp, "has"), "1", StringComparison.Ordinal);
                credHint = hasCred ? "repo passphrase stored for this agent" : "no stored repo passphrase on this agent";
            }

            _recoveryKitStatusText.Text =
                $"Default backup repo: {repoHint}\n"
                + $"Encryption: {encHint}. {credHint}.";

            var licensed = _licenseActive;

            if (_recoveryKitExportBtn != null)
                _recoveryKitExportBtn.IsEnabled = licensed && canRepo;
            if (_recoveryKitEscrowBtn != null)
                _recoveryKitEscrowBtn.IsEnabled = licensed && canRepo && encOn && hasCred;
        }
        catch (Exception ex)
        {
            _recoveryKitStatusText.Text = "Could not load repo status (" + ex.Message + ").";
            if (_recoveryKitExportBtn != null) _recoveryKitExportBtn.IsEnabled = false;
            if (_recoveryKitEscrowBtn != null) _recoveryKitEscrowBtn.IsEnabled = false;
        }
    }

    private async Task<(bool ok, string message, string output)> RunCliWithOutputAsync(string cliArgs)
    {
        if (_operationRunning)
        {
            ShowFeedbackOnDispatcher("Please wait, a task is still running...", false);
            return (false, "Busy", "");
        }
        _operationRunning = true;
        _busyRing.IsIndeterminate = true;
        try
        {
            var req = new IpcMessage { Verb = "run_cli", Fields = { ["args"] = cliArgs } };
            var resp = await LocalIpcClient.RequestAsync(req);
            var ok = string.Equals(GetField(resp, "ok"), "1", StringComparison.Ordinal);
            var message = GetField(resp, "message") ?? "";
            var output = GetField(resp, "output") ?? "";
            AppendOutput($"[{DateTime.Now:T}] [run_cli] {(ok ? "OK" : "ERROR")} {message}");
            return (ok, message, output);
        }
        catch (Exception ex)
        {
            AppendOutput($"[{DateTime.Now:T}] [run_cli] ERROR {ex.Message}");
            return (false, ex.Message, "");
        }
        finally
        {
            _busyRing.IsIndeterminate = false;
            _operationRunning = false;
            _statusText.Text = "Ready";
        }
    }

    private async Task ExportRecoveryKitFromManageAsync()
    {
        if (!RequireLicense("Recovery kit export")) return;
        var pathResp = await LocalIpcClient.RequestAsync(new IpcMessage { Verb = "get_backup_path" });
        var repo = GetField(pathResp, "path")?.Trim() ?? "";
        if (string.IsNullOrEmpty(repo))
        {
            ShowFeedbackOnDispatcher("Set a default backup location before exporting a recovery kit.", true);
            return;
        }

        var root = AgentEscrowDirectory();
        Directory.CreateDirectory(root);
        var stamp = DateTime.UtcNow.ToString("yyyyMMdd_HHmmss", System.Globalization.CultureInfo.InvariantCulture);
        var outDir = Path.Combine(root, "recovery_kit_" + stamp);

        var args = $"recovery-kit export --repo \"{EscapeCliArg(repo)}\" --out \"{EscapeCliArg(outDir)}\" --recovery-label ui-manage";
        _statusText.Text = "Exporting recovery kit...";
        var (ok, message, _) = await RunCliWithOutputAsync(args);
        if (ok)
        {
            ShowFeedbackOnDispatcher("Recovery kit exported to " + outDir, false);
            AppendOutput($"[{DateTime.Now:T}] [recovery-kit] Wrote: {outDir}");
        }
        else
        {
            ShowFeedbackOnDispatcher(string.IsNullOrWhiteSpace(message) ? "Recovery kit export failed." : message, true);
        }
        await RefreshRecoveryEscrowPanelAsync();
    }

    private async Task CreateEscrowFromManageAsync()
    {
        if (!RequireLicense("Escrow file")) return;
        var pathResp = await LocalIpcClient.RequestAsync(new IpcMessage { Verb = "get_backup_path" });
        var repo = GetField(pathResp, "path")?.Trim() ?? "";
        if (string.IsNullOrEmpty(repo))
        {
            ShowFeedbackOnDispatcher("Set a default backup location first.", true);
            return;
        }

        var root = AgentEscrowDirectory();
        Directory.CreateDirectory(root);
        var stamp = DateTime.UtcNow.ToString("yyyyMMdd_HHmmss", System.Globalization.CultureInfo.InvariantCulture);
        var outFile = Path.Combine(root, "recovery_escrow_" + stamp + ".bsescrow");

        var args = "recovery-kit escrow-create --recovery-password-generate "
                     + $"--repo \"{EscapeCliArg(repo)}\" --out \"{EscapeCliArg(outFile)}\"";
        _statusText.Text = "Creating escrow file...";
        var (ok, message, output) = await RunCliWithOutputAsync(args);

        if (ok && TryParseGeneratedRecoveryPassphrase(output, out var phrase))
        {
            try
            {
                System.Windows.Clipboard.SetText(phrase);
            }
            catch
            {
                // clipboard may be unavailable
            }
            System.Windows.MessageBox.Show(
                "Escrow file was written to:\n" + outFile + "\n\n"
                + "A random recovery passphrase was generated and copied to the clipboard.\n"
                + "Store this passphrase offline in a separate place from the .bsescrow file.\n\n"
                + "Passphrase (also in Logs output):\n" + phrase,
                "Escrow created",
                MessageBoxButton.OK,
                MessageBoxImage.Information);
            AppendOutput($"[{DateTime.Now:T}] [recovery-kit] Escrow file: {outFile}");
        }
        else if (ok)
        {
            ShowFeedbackOnDispatcher("Escrow file created: " + outFile, false);
        }
        else
        {
            ShowFeedbackOnDispatcher(string.IsNullOrWhiteSpace(message) ? "Escrow create failed." : message, true);
        }
        await RefreshRecoveryEscrowPanelAsync();
    }

    /// <summary>HKLM\SOFTWARE\bsafe\Config ShowLicenseDontVerifyCert (REG_DWORD ≠ 0): show License tab TLS bypass checkbox.</summary>
    private static bool IsLicenseDontVerifyCertRegistryEnabled()
    {
        try
        {
            using var k = Registry.LocalMachine.OpenSubKey(@"SOFTWARE\bsafe\Config", writable: false);
            if (k == null) return false;
            var v = k.GetValue("ShowLicenseDontVerifyCert");
            return v switch
            {
                int i => i != 0,
                uint u => u != 0,
                long l => l != 0,
                string s => int.TryParse(s.Trim(), out var n) && n != 0,
                _ => false
            };
        }
        catch
        {
            return false;
        }
    }

    private string LicenseDontVerifyForIpc()
        => IsLicenseDontVerifyCertRegistryEnabled() && _dontVerifyCheck.IsChecked == true ? "1" : "0";

    private StackPanel BuildLicenseSection()
    {
        var activateBtn = BtnSub("Activate", async (_, _) =>
        {
            var licKey = _apiKeyBox.Password.Trim();
            if (string.IsNullOrWhiteSpace(licKey))
            {
                AppendOutput($"[{DateTime.Now:T}] [license] License key is required.");
                _statusText.Text = "Error: license key required";
                ShowFeedbackOnDispatcher("License key is required.", true);
                return;
            }
            if (!Regex.IsMatch(licKey, "^BSAFE-[A-Z0-9]{4,8}-[A-Z0-9]{8}-[A-Z0-9]{8}-[A-Z0-9]{8}$", RegexOptions.IgnoreCase))
            {
                AppendOutput($"[{DateTime.Now:T}] [license] License key format is invalid.");
                _statusText.Text = "Error: invalid license key format";
                ShowFeedbackOnDispatcher("License key format is invalid (expected BSAFE-XXXX-XXXXXXXX-XXXXXXXX-XXXXXXXX).", true);
                return;
            }
            var server = _licenseServerUrlBox.Text?.Trim();
            if (string.IsNullOrWhiteSpace(server)) server = ManagedApiServerUrl;
            var licenseFields = new Dictionary<string, string>
            {
                ["server"] = server,
                ["licenseKey"] = licKey,
                ["dontVerify"] = LicenseDontVerifyForIpc()
            };
            await ExecuteIpcAsync("license_activate", licenseFields);
        });
        var sp = new StackPanel();
        sp.Children.Add(SectionTitle("License"));
        sp.Children.Add(BuildTrialBanner());
        sp.Children.Add(GlassCard(new StackPanel
        {
            Children =
            {
                _licenseStatusBadge,
                _licensePlanText,
                new TextBlock
                {
                    Text = "Activate a license with or without a Manager. Set the license server URL below; enter your key and click Activate.",
                    FontSize = 12,
                    TextWrapping = TextWrapping.Wrap,
                    Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 130, 140, 170))
                },
                Labeled("License server URL", StyledInput(_licenseServerUrlBox)),
                Labeled("License Key", PasswordWithReveal(_apiKeyBox)),
                _dontVerifyCheck,
                Row(
                    activateBtn,
                    BtnSub("Refresh", async (_, _) =>
                    {
                        var srv = _licenseServerUrlBox.Text?.Trim();
                        if (string.IsNullOrWhiteSpace(srv)) srv = ManagedApiServerUrl;
                        var f = new Dictionary<string, string> { ["server"] = srv, ["dontVerify"] = LicenseDontVerifyForIpc() };
                        await ExecuteIpcAsync("license_refresh", f);
                    }),
                    BtnSub("Status", async (_, _) => await ExecuteIpcAsync("license_status", null)),
                    BtnSub("Clear Cache", async (_, _) => await ExecuteIpcAsync("license_clear", new Dictionary<string, string>()))
                )
            }
        }, 16, 14));
        if (IsLicenseDontVerifyCertRegistryEnabled())
            _dontVerifyCheck.Visibility = Visibility.Visible;
        else
        {
            _dontVerifyCheck.Visibility = Visibility.Collapsed;
            _dontVerifyCheck.IsChecked = false;
        }
        return sp;
    }

    private StackPanel BuildReportsSection()
    {
        var sp = new StackPanel();
        sp.Children.Add(SectionTitle("Reports"));

        // ── Landing view ────────────────────────────────────────────────
        _reportsLandingView = new StackPanel();
        _reportsLandingView.Children.Add(new TextBlock
        {
            Text = "Configure Reporting",
            FontSize = 16,
            FontWeight = FontWeights.SemiBold,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 240, 244, 248)),
            Margin = new Thickness(2, 0, 0, 4)
        });
        _reportsLandingView.Children.Add(new TextBlock
        {
            Text = "Set up how and when BSAFE sends email notifications. Configure your SMTP connection, then choose which events trigger a report.",
            FontSize = 12,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(170, 140, 150, 180)),
            Margin = new Thickness(2, 0, 0, 16),
            TextWrapping = TextWrapping.Wrap
        });
        var landingCards = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 0, 0, 16) };
        landingCards.Children.Add(CreateRecoverActionCard(
            "\uE715", "Connection Settings",
            "Configure the email address, SMTP server, port, TLS, credentials, and scheduler catch-up window.",
            true, () =>
            {
                LoadReportEmailConfigAsync()
                    .FireAndForget("reports: open connection settings");
                LoadSchedulerCatchupMinutesAsync()
                    .FireAndForget("reports: open connection settings (scheduler catchup)");
                ShowReportsConnectionView();
            }));
        landingCards.Children.Add(CreateRecoverActionCard(
            "\uE8A5", "Report Selections",
            "Choose which events trigger an email notification: backup success, failure, config changes, or updates.",
            true, () =>
            {
                LoadReportEmailConfigAsync()
                    .FireAndForget("reports: open selections view");
                ShowReportsSelectionsView();
            }));
        _reportsLandingView.Children.Add(landingCards);

        // ── Connection Settings view ─────────────────────────────────────

        _reportSmtpAuth.Items.Add(new ComboBoxItem { Content = "Password", Tag = "password" });
        _reportSmtpAuth.Items.Add(new ComboBoxItem { Content = "OAuth2 (M365 / Google)", Tag = "oauth2" });
        _reportSmtpAuth.SelectedIndex = 0;
        _reportSmtpAuth.SelectionChanged += (_, _) => UpdateOAuthFieldsVisibility();
        StyledInput(_reportSmtpAuth);

        _reportSmtpOAuthProvider.Items.Add(new ComboBoxItem { Content = "Microsoft 365", Tag = "microsoft" });
        _reportSmtpOAuthProvider.Items.Add(new ComboBoxItem { Content = "Google Workspace", Tag = "google" });
        _reportSmtpOAuthProvider.SelectedIndex = 0;
        _reportSmtpOAuthProvider.SelectionChanged += (_, _) => UpdateOAuthTenantVisibility();
        StyledInput(_reportSmtpOAuthProvider);

        _oauthFieldsPanel = new StackPanel { Visibility = Visibility.Collapsed };
        _oauthFieldsPanel.Children.Add(WithTopMargin(new TextBlock
        {
            Text = "OAuth2 settings",
            FontSize = 12,
            FontWeight = FontWeights.SemiBold,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 170, 180, 210))
        }, 10));
        _oauthFieldsPanel.Children.Add(WithTopMargin(new TextBlock
        {
            Text = "Register an app in Azure AD (M365) or Google Cloud Console. Grant the SMTP.SendAsApp (M365) or Gmail send scope. Enter the Client Credentials below.",
            FontSize = 11,
            TextWrapping = TextWrapping.Wrap,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(150, 140, 150, 180))
        }, 2));
        _oauthFieldsPanel.Children.Add(WithTopMargin(Labeled("Provider", _reportSmtpOAuthProvider), 4));
        _oauthFieldsPanel.Children.Add(WithTopMargin(Labeled("Client ID", StyledInput(_reportSmtpOAuthClientId)), 4));
        _oauthFieldsPanel.Children.Add(WithTopMargin(Labeled("Client Secret", PasswordWithReveal(_reportSmtpOAuthClientSecret)), 4));
        _oauthFieldsPanel.Children.Add(WithTopMargin(Labeled("Tenant ID (M365 only)", StyledInput(_reportSmtpOAuthTenantId)), 4));

        _passwordFieldRow = WithTopMargin(Labeled("Password (required for authenticated SMTP)", PasswordWithReveal(_reportSmtpPassword)), 4);

        var connStack = new StackPanel
        {
            Children =
            {
                BuildBackupViewHeader(
                    "Connection Settings",
                    "Configure the email address and SMTP server used for all report notifications.",
                    BtnSub("\u2039 Back", (_, _) => ShowReportsHomeView())),
                Labeled("Email To", StyledInput(_reportEmailTo)),
                Labeled("From (optional)", StyledInput(_reportEmailFrom)),
                WithTopMargin(new TextBlock
                {
                    Text = "SMTP server",
                    FontSize = 12,
                    FontWeight = FontWeights.SemiBold,
                    Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 170, 180, 210))
                }, 12),
                WithTopMargin(Labeled("Host", StyledInput(_reportSmtpHost)), 4),
                WithTopMargin(Row(
                    Labeled("Port", StyledInput(_reportSmtpPort)),
                    WithTopMargin(StyledInput(_reportSmtpUseTls), 0)
                ), 4),
                WithTopMargin(Labeled("Authentication", _reportSmtpAuth), 4),
                WithTopMargin(Labeled("User (email address for SMTP login)", StyledInput(_reportSmtpUser)), 4),
                _passwordFieldRow,
                _oauthFieldsPanel,
                WithTopMargin(Row(
                    BtnSub("Save", async (_, _) => await SaveReportEmailConfigAsync()),
                    BtnSub("Clear", async (_, _) => await ClearReportEmailConfigAsync()),
                    BtnSub("Test", async (_, _) => await TestReportEmailAsync())
                ), 14),
                WithTopMargin(new TextBlock
                {
                    Text = "Scheduler catch-up grace window",
                    FontSize = 12,
                    FontWeight = FontWeights.SemiBold,
                    Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 170, 180, 210))
                }, 20),
                WithTopMargin(new TextBlock
                {
                    Text = "If the exact scheduled minute is missed due to a brief UNC/network issue, the scheduler can still start the plan within this many minutes.",
                    FontSize = 12,
                    TextWrapping = TextWrapping.Wrap,
                    Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(170, 140, 150, 180))
                }, 4),
                WithTopMargin(Labeled("Catch-up minutes (0\u201330)", StyledInput(_schedulerCatchupMinutes)), 6),
                WithTopMargin(Row(
                    BtnSub("Save Scheduler", async (_, _) => await SaveSchedulerCatchupMinutesAsync()),
                    BtnSub("Reload Scheduler", async (_, _) => await LoadSchedulerCatchupMinutesAsync())
                ), 8)
            }
        };
        _reportsConnectionView = CreateBackupContentSurface(connStack);
        _reportsConnectionView.Visibility = Visibility.Collapsed;

        // ── Report Selections view ────────────────────────────────────────
        var selStack = new StackPanel
        {
            Children =
            {
                BuildBackupViewHeader(
                    "Report Selections",
                    "Choose which events send an email notification. Connection Settings must be saved before notifications are delivered.",
                    BtnSub("\u2039 Back", (_, _) => ShowReportsHomeView())),
                new TextBlock
                {
                    Text = "Send a notification when:",
                    FontSize = 12,
                    FontWeight = FontWeights.SemiBold,
                    Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 170, 180, 210)),
                    Margin = new Thickness(0, 0, 0, 10)
                },
                StyledInput(_reportOnBackupSuccess),
                WithTopMargin(StyledInput(_reportOnBackupFailure), 6),
                WithTopMargin(StyledInput(_reportOnConfigChange), 6),
                WithTopMargin(StyledInput(_reportOnUpdates), 6),
                WithTopMargin(StyledInput(_reportOnPlanAdded), 6),
                WithTopMargin(StyledInput(_reportOnPlanDeleted), 6),
                WithTopMargin(StyledInput(_reportOnPlanUpdated), 6),
                WithTopMargin(StyledInput(_reportOnLicenseExpiry), 6),
                WithTopMargin(Row(
                    BtnSub("Save", async (_, _) => await SaveReportSelectionsAsync()),
                    BtnSub("Clear All", async (_, _) => await ClearReportEmailConfigAsync())
                ), 16)
            }
        };
        _reportsSelectionsView = CreateBackupContentSurface(selStack);
        _reportsSelectionsView.Visibility = Visibility.Collapsed;

        sp.Children.Add(_reportsLandingView);
        sp.Children.Add(_reportsConnectionView);
        sp.Children.Add(_reportsSelectionsView);
        return sp;
    }

    private void ShowReportsHomeView()
    {
        if (_reportsLandingView != null) _reportsLandingView.Visibility = Visibility.Visible;
        if (_reportsConnectionView != null) _reportsConnectionView.Visibility = Visibility.Collapsed;
        if (_reportsSelectionsView != null) _reportsSelectionsView.Visibility = Visibility.Collapsed;
        ShowFeedback(null, false);
    }

    private void ShowReportsConnectionView()
    {
        if (_reportsLandingView != null) _reportsLandingView.Visibility = Visibility.Collapsed;
        if (_reportsConnectionView != null) _reportsConnectionView.Visibility = Visibility.Visible;
        if (_reportsSelectionsView != null) _reportsSelectionsView.Visibility = Visibility.Collapsed;
        ShowFeedback(null, false);
    }

    private void ShowReportsSelectionsView()
    {
        if (_reportsLandingView != null) _reportsLandingView.Visibility = Visibility.Collapsed;
        if (_reportsConnectionView != null) _reportsConnectionView.Visibility = Visibility.Collapsed;
        if (_reportsSelectionsView != null) _reportsSelectionsView.Visibility = Visibility.Visible;
        ShowFeedback(null, false);
    }

    private StackPanel BuildAboutSection(string ver)
    {
        var mutedBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 160, 170, 195));
        var bodyBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(220, 200, 210, 230));
        var sp = new StackPanel();
        sp.Children.Add(SectionTitle("About"));
        // BENDOC Task 6 phase 2: the two About cards differ only in
        // which children get appended (recovery omits portal links,
        // update buttons, and uses WinPE-specific copy). All
        // referenced symbols are unconditional in both builds, so
        // the compile-time branch becomes a runtime gate.
        if (BsafeUiMode.IsRecoveryMedia)
        {
            sp.Children.Add(GlassCard(new StackPanel
            {
                Children =
                {
                    new TextBlock { Text = "About", FontSize = 12, FontWeight = FontWeights.SemiBold, Foreground = new SolidColorBrush(System.Windows.Media.Colors.White) },
                    new TextBlock { Text = $"Version {ver} (recovery / WinPE)", FontSize = 12, Foreground = mutedBrush, TextWrapping = TextWrapping.Wrap },
                    new TextBlock { Margin = new Thickness(0, 10, 0, 0) },
                    new TextBlock
                    {
                        Inlines =
                        {
                            new Run { Text = "BSAFE: ", FontSize = 12, Foreground = bodyBrush },
                            new Run { Text = "protect what matters", FontSize = 12, Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 96, 165, 250)) },
                            new Run { Text = ", without complexity.", FontSize = 12, Foreground = bodyBrush }
                        },
                        TextWrapping = TextWrapping.Wrap,
                        LineHeight = 18
                    },
                    new TextBlock
                    {
                        Text = "This environment has no agent service, no in-app update checks, and no portal links. Use Ethernet and the Network tab for IPv4 (DHCP or static); add drivers under BSAFE-PE-Drivers on USB if hardware is not detected.",
                        FontSize = 12,
                        Foreground = mutedBrush,
                        TextWrapping = TextWrapping.Wrap,
                        Margin = new Thickness(0, 10, 0, 0),
                        LineHeight = 18
                    },
                    new TextBlock { Margin = new Thickness(0, 12, 0, 0) },
                    new TextBlock { Text = "\u00a9 bsafesoft.com", FontSize = 12, Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 140, 150, 180)) }
                }
            }, 16, 14));
        }
        else
        {
            sp.Children.Add(GlassCard(new StackPanel
            {
                Children =
                {
                    new TextBlock { Text = "About", FontSize = 12, FontWeight = FontWeights.SemiBold, Foreground = new SolidColorBrush(System.Windows.Media.Colors.White) },
                    Row(
                        new TextBlock { Text = $"Version {ver}", FontSize = 12, Foreground = mutedBrush, VerticalAlignment = VerticalAlignment.Center },
                        BtnSub("Check for updates", async (_, _) => await CheckForUpdatesAsync())
                    ),
                    _updateStatusText,
                    CreateUpdateNowButton(),
                    new TextBlock { Margin = new Thickness(0, 8, 0, 0) },
                    new TextBlock
                    {
                        Inlines =
                        {
                            new Run { Text = "BSAFE: ", FontSize = 12, Foreground = bodyBrush },
                            new Run { Text = "protect what matters", FontSize = 12, Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 96, 165, 250)) },
                            new Run { Text = ", without complexity. Backup, recovery, and management in one workspace.", FontSize = 12, Foreground = bodyBrush }
                        },
                        TextWrapping = TextWrapping.Wrap,
                        LineHeight = 18
                    },
                    new TextBlock { Margin = new Thickness(0, 12, 0, 0) },
                    new TextBlock { Text = "Site Support", FontSize = 12, FontWeight = FontWeights.SemiBold, Foreground = new SolidColorBrush(System.Windows.Media.Colors.White) },
                    LinkRow("Web", PortalWebsite, mutedBrush),
                    LinkRow("Sales", SalesUrl, mutedBrush),
                    LinkRow("Support", SupportDocsUrl, mutedBrush),
                    new TextBlock { Margin = new Thickness(0, 12, 0, 0) },
                    new TextBlock { Text = "\u00a9 bsafesoft.com", FontSize = 12, Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 140, 150, 180)) },
                    new TextBlock { Margin = new Thickness(0, 12, 0, 0) },
                    BtnSub("Open Portal", (_, _) => SafeOpenUrl(PortalWebsite, "about"))
                }
            }, 16, 14));
        }
        return sp;
    }

    // ═══════════════════════════════════════════════════════════════════
    //  Locations (saved backup paths)
    // ═══════════════════════════════════════════════════════════════════

    private async Task LoadDestinationsAsync()
    {
        // BENDOC Task 6 phase 2: recovery host has no agent service
        // to call list_destinations against, so we render an empty
        // list. Runtime gate replaces the compile-time #if; all
        // referenced symbols (LocalIpcClient, IpcMessage, GetField,
        // IsServiceConnectionException, ShowServiceUnreachableOnce)
        // are unconditional.
        if (BsafeUiMode.IsRecoveryMedia)
        {
            _destinationsList.Clear();
            _destinationsData.Clear();
            PopulateDestinationCombos();
            RenderDestinationsList();
            await Task.CompletedTask;
            return;
        }
        try
        {
            var resp = await LocalIpcClient.RequestAsync(new IpcMessage { Verb = "list_destinations" });
            _destinationsList.Clear();
            _destinationsData.Clear();
            var ok = string.Equals(GetField(resp, "ok"), "1", StringComparison.Ordinal);
            if (ok)
            {
                var data = GetField(resp, "data");
                var usedJson = !string.IsNullOrWhiteSpace(data) && TryParseDestinationsJson(data);
                if (!usedJson)
                {
                    ParseDestinationsOutput(GetField(resp, "output") ?? "");
                    if (_destinationsList.Count == 0 && !string.IsNullOrWhiteSpace(data))
                        AppendOutput($"[{DateTime.Now:T}] [list_destinations] Response had data but parsing failed; check service version.");
                }
            }
            else
            {
                var msg = GetField(resp, "message") ?? "List locations failed.";
                _statusText.Text = "Error: locations";
                ShowFeedbackOnDispatcher(msg, true);
                AppendOutput($"[{DateTime.Now:T}] [list_destinations] ERROR " + msg);
            }
            PopulateDestinationCombos();
            RenderDestinationsList();
            if (_destinationsList.Any(d => d.Name.StartsWith("Recovered:", StringComparison.Ordinal)))
            {
                ShowFeedbackOnDispatcher(
                    "Backup paths from a previous install were found on this PC. Your plans should appear on the Backup tab. " +
                    "Open Locations, pick each Recovered entry, enter UNC credentials if needed, then Save under a permanent name so they survive the next reinstall.",
                    false, 14, infoStyle: true);
            }
        }
        catch (Exception ex)
        {
            Debug.WriteLine($"[bsafe_ui] LoadDestinations: {ex.Message}");
            AppendOutput($"[{DateTime.Now:T}] [list_destinations] ERROR " + ex.Message);
            _destinationsList.Clear();
            _destinationsData.Clear();
            PopulateDestinationCombos();
            RenderDestinationsList();
            _statusText.Text = "Error: locations";
            ShowFeedbackOnDispatcher("Could not load locations: " + ex.Message, true);
            if (IsServiceConnectionException(ex))
                _ = Dispatcher.BeginInvoke(() => ShowServiceUnreachableOnce());
        }
    }

    private bool TryParseDestinationsJson(string json)
    {
        try
        {
            using var doc = JsonDocument.Parse(json);
            var root = doc.RootElement;
            if (root.ValueKind != JsonValueKind.Array) return false;
            foreach (var el in root.EnumerateArray())
            {
                var name = el.TryGetProperty("name", out var n) ? n.GetString()?.Trim() : null;
                var path = el.TryGetProperty("path", out var p) ? p.GetString()?.Trim() : null;
                if (!string.IsNullOrEmpty(name) && !string.IsNullOrEmpty(path))
                {
                    _destinationsList.Add((name, path));
                    _destinationsData.Add((name, path));
                }
            }
            return true;
        }
        catch
        {
            return false;
        }
    }

    private void ParseDestinationsOutput(string output)
    {
        var lines = output.Replace("\r", "").Split('\n', StringSplitOptions.RemoveEmptyEntries);
        var isTelemetry = false;
        foreach (var l in lines)
        {
            if (l.StartsWith("DESTINATION\t", StringComparison.Ordinal)) { isTelemetry = true; break; }
        }
        if (isTelemetry)
        {
            foreach (var line in lines)
            {
                if (!line.StartsWith("DESTINATION\t", StringComparison.Ordinal)) continue;
                var rest = line.Length > 10 ? line[10..] : "";
                string? name = null, path = null;
                foreach (var kv in rest.Split('\t'))
                {
                    var eq = kv.IndexOf('=');
                    if (eq <= 0) continue;
                    var k = kv[..eq].Trim();
                    var v = eq + 1 < kv.Length ? kv[(eq + 1)..].Trim() : "";
                    if (k.Equals("name", StringComparison.OrdinalIgnoreCase)) name = v;
                    else if (k.Equals("path", StringComparison.OrdinalIgnoreCase)) path = v;
                }
                if (!string.IsNullOrEmpty(name) && !string.IsNullOrEmpty(path))
                { _destinationsList.Add((name, path)); _destinationsData.Add((name, path)); }
            }
            return;
        }
        foreach (var line in lines)
        {
            var parts = line.Split('\t');
            if (parts.Length >= 2)
            {
                var name = parts[0].Trim();
                var path = parts[1].Trim();
                if (!string.IsNullOrEmpty(name)) { _destinationsList.Add((name, path)); _destinationsData.Add((name, path)); }
            }
        }
    }

    /// <summary>
    /// Refills the plan form's location combo from <see cref="_destinationsList"/>.
    /// Always call <see cref="SyncPlanRepoFromDestinationCombo"/> when the combo ends up empty as well as when it has items;
    /// otherwise <see cref="MainWindow._planRepoBox"/> can keep a stale path (e.g. after the last saved location is deleted)
    /// and the backup wizard footer will wrongly enable Save. Always end with <see cref="UpdateBackupWizardFooter"/>.
    /// </summary>
    private void PopulateDestinationCombos()
    {
        string? selectedAddPath = GetSelectedDestinationPath(_addPlanDestinationCombo);
        _addPlanDestinationCombo.Items.Clear();
        foreach (var (name, path) in _destinationsList)
        {
            var itemAdd = new ComboBoxItem { Content = name, Tag = path };
            _addPlanDestinationCombo.Items.Add(itemAdd);
        }
        if (_addPlanDestinationCombo.Items.Count > 0)
        {
            if (!string.IsNullOrEmpty(selectedAddPath))
            {
                for (var i = 0; i < _addPlanDestinationCombo.Items.Count; i++)
                    if (_addPlanDestinationCombo.Items[i] is ComboBoxItem c && c.Tag as string == selectedAddPath)
                        _addPlanDestinationCombo.SelectedIndex = i;
            }
            if (_addPlanDestinationCombo.SelectedIndex < 0) _addPlanDestinationCombo.SelectedIndex = 0;
            SyncPlanRepoFromDestinationCombo();
        }
        else
        {
            // Clear stale repo path when the combo is empty (e.g. last location deleted).
            SyncPlanRepoFromDestinationCombo();
        }

        UpdateBackupWizardFooter();
    }

    private void RenderDestinationsList()
    {
        // Keep the dedicated Destinations tab in sync with the same data.
        RenderDestinationsTabList();
        _destinationsListHost.Children.Clear();
        if (_destinationsData.Count == 0)
        {
            _destinationsListHost.Children.Add(new TextBlock { Text = "No locations. Add one below.", FontSize = 12, Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(140, 130, 140, 170)), Margin = new Thickness(8, 12, 8, 12) });
            return;
        }
        for (var i = 0; i < _destinationsData.Count; i++)
        {
            var (name, path) = _destinationsData[i];
            var row = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(4, 4, 4, 4) };
            row.Children.Add(new TextBlock { Text = name + " \u2192 ", FontSize = 12, Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(220, 200, 210, 230)), VerticalAlignment = VerticalAlignment.Center });
            var pathBlock = new TextBlock
            {
                Text = path,
                FontSize = 11,
                Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 130, 140, 170)),
                VerticalAlignment = VerticalAlignment.Center,
                TextTrimming = TextTrimming.CharacterEllipsis
            };
            row.Children.Add(pathBlock);
            var editBtn = CreateIconButton("\uE70F", "Edit");
            var destName = name;
            var destPath = path;
            editBtn.Click += (_, _) =>
            {
                _editingDestIndex = i;
                _editingDestName = destName;
                _destNameBox.Text = destName;
                _destPathBox.Text = destPath;
                UpdateBackupWizardFooter();
                LoadDestinationCredentialsUserAsync(destName)
                    .FireAndForget("destination edit: load credentials user");
            };
            row.Children.Add(editBtn);
            if (!destName.StartsWith("Recovered:", StringComparison.Ordinal))
            {
                var delBtn = CreateIconButton("\uE74D", "Delete this location");
                delBtn.Click += async (_, _) => await DeleteDestinationByNameAsync(destName);
                row.Children.Add(delBtn);
            }
            _destinationsListHost.Children.Add(row);
        }
    }

    private async Task DeleteDestinationByNameAsync(string name)
    {
        if (string.IsNullOrWhiteSpace(name)) return;
        var ok = await ExecuteIpcAsync("delete_destination", new Dictionary<string, string> { ["name"] = name });
        if (ok)
        {
            _statusText.Text = "Location deleted.";
            ShowFeedbackOnDispatcher("Location deleted.", false);
            if (string.Equals(_editingDestName, name, StringComparison.Ordinal))
            {
                _destNameBox.Text = "";
                _destPathBox.Text = "";
                _destUserBox.Text = "";
                _destPasswordBox.Password = "";
                _editingDestIndex = -1;
                _editingDestName = null;
            }
            await LoadDestinationsAsync();
        }
        else
        {
            _statusText.Text = "Delete failed. Check Logs.";
            ShowFeedbackOnDispatcher("Location delete failed. Check the Logs tab for details.", true);
        }
    }

    private async Task LoadDestinationCredentialsUserAsync(string name)
    {
        try
        {
            var req = new IpcMessage { Verb = "get_destination_credentials_user" };
            req.Fields["name"] = name;
            var resp = await LocalIpcClient.RequestAsync(req);
            if (string.Equals(GetField(resp, "ok"), "1", StringComparison.Ordinal))
                _destUserBox.Text = GetField(resp, "user") ?? "";
        }
        catch { _destUserBox.Text = ""; }
    }

    private void ShowDestinationsView() => _backupFlow.EnterDestinationView();

    private async Task TestDestinationAsync()
    {
        await TestLocationReadWriteAsync(
            _destNameBox.Text?.Trim() ?? "",
            _destPathBox.Text?.Trim() ?? "",
            _destUserBox.Text?.Trim() ?? "",
            _destPasswordBox.Password ?? "");
    }

    /// <summary>Test read/write for a path; for UNC, optionally registers credentials via IPC first (same as Backup Locations form).</summary>
    private async Task TestLocationReadWriteAsync(string name, string path, string user, string password)
    {
        path = path?.Trim() ?? "";
        if (string.IsNullOrWhiteSpace(path))
        {
            AppendOutput($"[{DateTime.Now:T}] [dest] Enter path first.");
            _statusText.Text = "Error: path required";
            ShowFeedbackOnDispatcher("Enter a path first.", true);
            return;
        }
        name = (name ?? "").Trim();
        user = (user ?? "").Trim();
        if (IsUncPath(path) && !string.IsNullOrWhiteSpace(name) && !string.IsNullOrWhiteSpace(user))
        {
            await ExecuteIpcAsync("add_destination", new Dictionary<string, string> { ["name"] = name, ["repo"] = path });
            if (!string.IsNullOrEmpty(password))
                await ExecuteIpcAsync("set_destination_credentials", new Dictionary<string, string> { ["name"] = name, ["user"] = user, ["password"] = password });
        }
        AppendOutput($"[{DateTime.Now:T}] [dest] Testing read/write for: {path}");
        _statusText.Text = "Testing read/write...";
        var testFile = System.IO.Path.Combine(path, "bsafe.tmp");
        const string testContent = "bsafe-test";
        try
        {
            await Task.Run(() =>
            {
                if (!System.IO.Directory.Exists(path))
                    System.IO.Directory.CreateDirectory(path);
                System.IO.File.WriteAllText(testFile, testContent);
                var readBack = System.IO.File.ReadAllText(testFile);
                if (readBack != testContent)
                    throw new Exception("Content mismatch after read-back");
                System.IO.File.Delete(testFile);
            });
            _statusText.Text = "Location is read/writable.";
            ShowFeedbackOnDispatcher("Location is read/writable.", false);
            AppendOutput($"[{DateTime.Now:T}] [dest] Result: Read OK, Write OK.");
        }
        catch (Exception ex)
        {
            _statusText.Text = "Test failed.";
            ShowFeedbackOnDispatcher("Test failed: " + ex.Message, true);
            AppendOutput($"[{DateTime.Now:T}] [dest] Test failed: " + ex.Message);
            try { System.IO.File.Delete(testFile); } catch { }
        }
    }

    /// <summary>Persist a backup location. <paramref name="replaceOldName"/> is set when renaming (delete old IPC entry first).</summary>
    private async Task<bool> SaveLocationAsync(string name, string path, string user, string password, string? replaceOldName)
    {
        name = name?.Trim() ?? "";
        path = path?.Trim() ?? "";
        user = user?.Trim() ?? "";
        password ??= "";
        if (string.IsNullOrWhiteSpace(name) || string.IsNullOrWhiteSpace(path))
        {
            AppendOutput($"[{DateTime.Now:T}] [dest] Name and path required.");
            _statusText.Text = "Error: name and path required";
            ShowFeedbackOnDispatcher("Name and path are required.", true);
            return false;
        }
        if (name.Contains('\\'))
        {
            AppendOutput($"[{DateTime.Now:T}] [dest] Name cannot contain backslash.");
            _statusText.Text = "Error: invalid name";
            ShowFeedbackOnDispatcher("Location name cannot contain backslash.", true);
            return false;
        }
        if (path.Contains('\t') || path.Contains('\n') || path.Contains('\r'))
        {
            AppendOutput($"[{DateTime.Now:T}] [dest] Path cannot contain tab or newline.");
            _statusText.Text = "Error: invalid path";
            ShowFeedbackOnDispatcher("Location path cannot contain tab or newline characters.", true);
            return false;
        }
        AppendOutput($"[{DateTime.Now:T}] [dest] Saving location \"{name}\" -> {path}");
        _statusText.Text = "Saving location...";
        if (!string.IsNullOrEmpty(replaceOldName) && !string.Equals(replaceOldName, name, StringComparison.Ordinal))
            await ExecuteIpcAsync("delete_destination", new Dictionary<string, string> { ["name"] = replaceOldName });
        var ok = await ExecuteIpcAsync("add_destination", new Dictionary<string, string> { ["name"] = name, ["repo"] = path });
        if (ok && IsUncPath(path))
        {
            if (!string.IsNullOrWhiteSpace(user) && !string.IsNullOrEmpty(password))
                await ExecuteIpcAsync("set_destination_credentials", new Dictionary<string, string> { ["name"] = name, ["user"] = user, ["password"] = password });
            else if (!string.IsNullOrWhiteSpace(user) && string.IsNullOrEmpty(password))
                ShowFeedbackOnDispatcher("Credentials not saved: enter the password and click Save again so backup and bsafe.exe --destination can use this location.", true);
        }
        if (ok)
        {
            _statusText.Text = "Location saved.";
            ShowFeedbackOnDispatcher("Location saved successfully.", false);
            AppendOutput($"[{DateTime.Now:T}] [dest] Location \"{name}\" saved successfully.");
            await LoadDestinationsAsync();
        }
        else
        {
            _statusText.Text = "Save failed. Check Logs.";
            ShowFeedbackOnDispatcher("Location save failed. Check the Logs tab for details.", true);
            AppendOutput($"[{DateTime.Now:T}] [dest] Save failed. See message above.");
        }
        return ok;
    }

    private async Task<bool> SaveDestinationAsync()
    {
        if (!CanBackupDestinationWizardSave())
            return false;
        var ok = await SaveLocationAsync(
            _destNameBox.Text?.Trim() ?? "",
            _destPathBox.Text?.Trim() ?? "",
            _destUserBox.Text?.Trim() ?? "",
            _destPasswordBox.Password ?? "",
            _editingDestName);
        if (ok)
        {
            _editingDestIndex = -1;
            _editingDestName = null;
        }

        UpdateBackupWizardFooter();
        return ok;
    }

    private bool CanAdvanceFromDestinationWizard() =>
        CanBackupDestinationWizardSave() || _destinationsList.Count > 0;

    private async Task<bool> TryAdvanceFromDestinationWizardAsync()
    {
        if (CanBackupDestinationWizardSave())
        {
            var saved = await SaveDestinationAsync();
            if (!saved)
                return false;
        }
        else
            await LoadDestinationsAsync();

        if (_destinationsList.Count == 0)
        {
            ShowFeedbackOnDispatcher("Add and save at least one backup location before continuing.", true);
            return false;
        }

        ClearPlanForm();
        _editingPlanIndex = -1;
        await LoadDestinationsAsync();
        SyncPlanRepoFromDestinationCombo();
        return true;
    }

    private async Task DeleteDestinationAsync()
    {
        var name = _destNameBox.Text?.Trim();
        if (string.IsNullOrWhiteSpace(name))
        {
            _statusText.Text = "Select a location (click Edit on a row) or use the delete icon next to a location.";
            return;
        }
        await DeleteDestinationByNameAsync(name);
    }

    // ═══════════════════════════════════════════════════════════════════
    //  License / Manager methods
    // ═══════════════════════════════════════════════════════════════════

    private void UpdateLicenseStatusFromResponse(string verb, bool ok, IpcMessage resp)
    {
        if (!LicenseVerbs.Contains(verb)) return;

        if (verb == "license_clear")
        {
            _licenseRefreshTimer?.Stop();
            _licenseRefreshTimer = null;
            ApplyLicenseStatusVisual("not active");
            UpdateLicensePlanDisplay(null);
            return;
        }

        // Refresh may fail offline while grace still allows backups; service sets
        // license_state from the same enforcement gate backup uses (not allowExpired cache).
        if (verb == "license_refresh" && !ok)
        {
            var refreshState = GetField(resp, "license_state")?.Trim().ToLowerInvariant();
            if (!string.IsNullOrWhiteSpace(refreshState) && refreshState != "active")
            {
                ApplyLicenseStatusVisual(refreshState);
                UpdateLicensePlanDisplay(resp);
                return;
            }
            if (refreshState == "active" || GetField(resp, "license_backups_allowed") == "1")
            {
                ApplyLicenseStatusVisual("active");
                UpdateLicensePlanDisplay(resp);
                return;
            }
        }

        // Audit W9.3: prefer the structured license_state field that the
        // service now emits on every license_* response. We used to substring-
        // search a concatenation of message + output + every field's text,
        // which broke whenever the CLI changed wording or whenever a totally
        // unrelated field happened to contain the word "expired" / "revoked"
        // (e.g. an audit log entry surfaced through the same channel). The
        // structured field is set from BsafeCore::GetLicensePolicy and the
        // CLI's stderr / stdout in the service, so the UI now matches what
        // the agent actually believes. The substring fallback below is kept
        // for the case where the user runs a new UI against an older service
        // that does not yet emit license_state.
        var structuredState = GetField(resp, "license_state");
        if (!string.IsNullOrWhiteSpace(structuredState))
        {
            switch (structuredState.Trim().ToLowerInvariant())
            {
                case "active":   ApplyLicenseStatusVisual("active"); break;
                case "expired":  ApplyLicenseStatusVisual("expired"); break;
                case "revoked":  ApplyLicenseStatusVisual("revoked"); break;
                case "inactive":
                default:         ApplyLicenseStatusVisual("not active"); break;
            }
        }
        else
        {
            var message = GetField(resp, "message");
            var output = GetField(resp, "output");
            var blob = $"{message} {output} {FormatFields(resp.Fields)}".ToLowerInvariant();
            if (ok && (blob.Contains("activated: yes") || blob.Contains("license activated") || blob.Contains("license refreshed")))
                ApplyLicenseStatusVisual("active");
            else if (blob.Contains("expired"))
                ApplyLicenseStatusVisual("expired");
            else if (blob.Contains("revoked"))
                ApplyLicenseStatusVisual("revoked");
            else if (blob.Contains("activated: no") || blob.Contains("no license") || blob.Contains("not found") || blob.Contains("not activated"))
                ApplyLicenseStatusVisual("not active");
            else if (!ok)
                ApplyLicenseStatusVisual("not active");
            else
                ApplyLicenseStatusVisual("active");
        }

        UpdateLicensePlanDisplay(ok ? resp : null);

        if (ok && GetField(resp, "license_activated") == "1")
            ScheduleLicenseRefresh(GetField(resp, "next_check_at"));
    }

    /// <summary>Wake for refresh at the licensing site's nextCheckAt (from activate/refresh API → registry → IPC).</summary>
    private void ScheduleLicenseRefresh(string? nextCheckAtUtc)
    {
        _licenseRefreshTimer?.Stop();
        _licenseRefreshTimer = null;

        var scheduleUtc = ParseLicenseUtc(nextCheckAtUtc);
        if (scheduleUtc == null) return;

        var now = DateTime.UtcNow;
        if (scheduleUtc.Value <= now) return;

        var refreshIn = scheduleUtc.Value - now;
        if (refreshIn < TimeSpan.FromMinutes(1))
            refreshIn = TimeSpan.FromMinutes(1);

        _licenseRefreshTimer = new DispatcherTimer { Interval = refreshIn };
        _licenseRefreshTimer.Tick += async (_, _) =>
        {
            _licenseRefreshTimer?.Stop();
            _licenseRefreshTimer = null;
            try { await DoScheduledLicenseRefreshAsync(); }
            catch (Exception ex)
            {
                Debug.WriteLine($"[bsafe_ui] Scheduled license refresh: {ex.Message}");
                AppendOutput($"[{DateTime.Now:T}] [license_refresh] ERROR " + ex.Message);
            }
        };
        _licenseRefreshTimer.Start();
    }

    private static DateTime? ParseLicenseUtc(string? value)
    {
        if (string.IsNullOrWhiteSpace(value)) return null;
        if (DateTime.TryParse(value.Trim(), System.Globalization.CultureInfo.InvariantCulture,
                System.Globalization.DateTimeStyles.AssumeUniversal | System.Globalization.DateTimeStyles.AdjustToUniversal,
                out var utc))
            return utc;
        return null;
    }

    private async Task DoScheduledLicenseRefreshAsync()
    {
        var srv = _licenseServerUrlBox.Text?.Trim();
        if (string.IsNullOrWhiteSpace(srv)) srv = ManagedApiServerUrl;
        var f = new Dictionary<string, string> { ["server"] = srv, ["dontVerify"] = LicenseDontVerifyForIpc() };
        await ExecuteIpcAsync("license_refresh", f);
    }

    private void UpdateLicensePlanDisplay(IpcMessage? resp)
    {
        if (resp == null)
        {
            _licensePlanText.Text = "Activate a license to see your plan. See portal or manager for details.";
            _canRemoteCommand = false;
            _canBareMetal = false;
            _managerPlanNoteText.Visibility = Visibility.Collapsed;
            UpdateTrialBanner(null, null, false);
            return;
        }
        var planName = GetField(resp, "license_plan");
        var planId = GetField(resp, "license_plan_id");
        var activated = GetField(resp, "license_activated") == "1";
        _canRemoteCommand = GetField(resp, "can_remote_command") == "1";
        _canBareMetal = GetField(resp, "can_bare_metal") == "1";
        var canDelta = GetField(resp, "can_delta") == "1";
        var canEncryption = GetField(resp, "can_encryption") == "1";
        var renewalDate = GetField(resp, "renewal_date");
        var licenseExpiresAt = GetField(resp, "license_expires_at");

        if (!activated || string.IsNullOrWhiteSpace(planName))
        {
            _licensePlanText.Text = "Activate a license to see your plan. See portal or manager for details.";
            _managerPlanNoteText.Visibility = Visibility.Collapsed;
            UpdateTrialBanner(planId, licenseExpiresAt, false);
            return;
        }
        var parts = new List<string> { $"{planName.Trim()} ({planId.Trim()})" };
        var features = new List<string>();
        if (_canRemoteCommand) features.Add("remote commands");
        if (_canBareMetal) features.Add("bare-metal restore");
        if (canDelta) features.Add("delta");
        if (canEncryption) features.Add("encryption");
        if (features.Count > 0) parts.Add("Features: " + string.Join(", ", features));
        var displayExpiry = !string.IsNullOrWhiteSpace(licenseExpiresAt) ? licenseExpiresAt : renewalDate;
        if (!string.IsNullOrWhiteSpace(displayExpiry)) parts.Add($"Renewal: {displayExpiry.Trim()}");
        _licensePlanText.Text = string.Join(". ", parts);

        if (!_canRemoteCommand)
        {
            _managerPlanNoteText.Text = "Your plan does not support remote commands from Manager. Upgrade to Pro or Business for this feature.";
            _managerPlanNoteText.Visibility = Visibility.Visible;
        }
        else
        {
            _managerPlanNoteText.Visibility = Visibility.Collapsed;
        }

        UpdateTrialBanner(planId, licenseExpiresAt, activated);
    }

    /// <summary>The trial banner sits above the License card and is the only place
    /// the user sees an explicit countdown + Upgrade CTA. Hidden for non-trial plans
    /// and when no license is active. Critically, this reads license_expires_at
    /// (the real trial deadline carried in the entitlement token) rather than
    /// renewal_date, which used to point at the 24h JWT expiry.</summary>
    private void UpdateTrialBanner(string? planId, string? licenseExpiresAt, bool activated)
    {
        if (_trialBanner == null) return;
        var isTrial = activated && string.Equals((planId ?? string.Empty).Trim(), "trial", StringComparison.OrdinalIgnoreCase);
        if (!isTrial)
        {
            _trialBanner.Visibility = Visibility.Collapsed;
            return;
        }

        DateTime? expiryUtc = null;
        if (!string.IsNullOrWhiteSpace(licenseExpiresAt) &&
            DateTime.TryParse(licenseExpiresAt.Trim(), System.Globalization.CultureInfo.InvariantCulture,
                System.Globalization.DateTimeStyles.AssumeUniversal | System.Globalization.DateTimeStyles.AdjustToUniversal,
                out var parsed))
        {
            expiryUtc = parsed;
        }

        string text;
        System.Windows.Media.Color bg, border, fg;
        if (expiryUtc == null)
        {
            text = "Trial active. Upgrade to a paid plan to keep your backups running after the evaluation ends.";
            bg = System.Windows.Media.Color.FromArgb(220, 30, 50, 90);
            border = System.Windows.Media.Color.FromArgb(160, 80, 130, 220);
            fg = System.Windows.Media.Color.FromArgb(255, 220, 230, 250);
        }
        else
        {
            var remaining = expiryUtc.Value - DateTime.UtcNow;
            if (remaining.TotalSeconds <= 0)
            {
                text = "Trial has expired. Activate a paid license to resume backups.";
                bg = System.Windows.Media.Color.FromArgb(230, 90, 25, 25);
                border = System.Windows.Media.Color.FromArgb(220, 248, 113, 113);
                fg = System.Windows.Media.Color.FromArgb(255, 255, 235, 235);
            }
            else if (remaining.TotalDays < 2)
            {
                var hours = (int)Math.Ceiling(remaining.TotalHours);
                text = $"Trial expires in {hours} hour{(hours == 1 ? "" : "s")}. Upgrade to keep your backups protected.";
                bg = System.Windows.Media.Color.FromArgb(230, 90, 60, 20);
                border = System.Windows.Media.Color.FromArgb(220, 251, 191, 36);
                fg = System.Windows.Media.Color.FromArgb(255, 255, 240, 220);
            }
            else
            {
                var days = (int)Math.Ceiling(remaining.TotalDays);
                text = $"Trial: {days} days remaining. Upgrade any time to a paid plan; your activation will roll over.";
                bg = System.Windows.Media.Color.FromArgb(220, 30, 50, 90);
                border = System.Windows.Media.Color.FromArgb(160, 80, 130, 220);
                fg = System.Windows.Media.Color.FromArgb(255, 220, 230, 250);
            }
        }

        _trialBannerText.Text = text;
        _trialBannerText.Foreground = new SolidColorBrush(fg);
        _trialBanner.Background = new SolidColorBrush(bg);
        _trialBanner.BorderBrush = new SolidColorBrush(border);
        _trialBanner.Visibility = Visibility.Visible;
    }

    /// <summary>Build the trial banner row once. Stored in <see cref="_trialBanner"/>
    /// so <see cref="UpdateTrialBanner"/> can flip its visibility and recolor it
    /// without rebuilding the visual tree.</summary>
    private Border BuildTrialBanner()
    {
        _trialUpgradeButton = new Button
        {
            Content = "Upgrade now",
            Padding = new Thickness(12, 5, 12, 5),
            MinWidth = 110,
            Margin = new Thickness(12, 0, 0, 0),
            FontSize = 12,
            FontWeight = FontWeights.SemiBold,
            BorderThickness = new Thickness(1),
            Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 60, 130, 246)),
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 120, 170, 255)),
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 255, 255, 255)),
            VerticalAlignment = VerticalAlignment.Center,
            Cursor = System.Windows.Input.Cursors.Hand
        };
        _trialUpgradeButton.Click += (_, _) => OpenLicenseStoreInBrowser();

        var row = new DockPanel { LastChildFill = true };
        DockPanel.SetDock(_trialUpgradeButton, Dock.Right);
        row.Children.Add(_trialUpgradeButton);
        row.Children.Add(_trialBannerText);

        _trialBanner = new Border
        {
            CornerRadius = new CornerRadius(12),
            Padding = new Thickness(14, 10, 14, 10),
            Margin = new Thickness(0, 0, 0, 8),
            BorderThickness = new Thickness(1),
            Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(220, 30, 50, 90)),
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(160, 80, 130, 220)),
            Visibility = Visibility.Collapsed,
            Child = row
        };
        return _trialBanner;
    }

    /// <summary>Open the configured license server's store page in the user's browser.
    /// Falls back to the managed API URL when the user has not customized the
    /// license server box. Surfaces failures (W6.7): previously this swallowed
    /// the exception with a Debug.WriteLine, so a user clicking "Upgrade now"
    /// on a kiosk with no default browser would see absolutely nothing happen.
    /// Now we tell them what went wrong, what the URL was, and offer to copy
    /// it to the clipboard so they can paste it into a browser elsewhere.</summary>
    private void OpenLicenseStoreInBrowser()
    {
        string? storeUrl = null;
        try
        {
            var url = _licenseServerUrlBox.Text?.Trim();
            if (string.IsNullOrWhiteSpace(url)) url = ManagedApiServerUrl;
            if (string.IsNullOrWhiteSpace(url))
            {
                ShowFeedbackOnDispatcher(
                    "Cannot open the upgrade page: no license server URL configured. "
                    + "Set one in the License section, then try again.",
                    true);
                return;
            }
            storeUrl = url.TrimEnd('/', '\\') + "/store";
            var psi = new System.Diagnostics.ProcessStartInfo
            {
                FileName = storeUrl,
                UseShellExecute = true
            };
            System.Diagnostics.Process.Start(psi);
        }
        catch (Exception ex)
        {
            Debug.WriteLine($"[bsafe_ui] OpenLicenseStoreInBrowser: {ex.Message}");
            try
            {
                if (!string.IsNullOrEmpty(storeUrl))
                {
                    System.Windows.Clipboard.SetText(storeUrl);
                    ShowFeedbackOnDispatcher(
                        "Could not launch a browser (" + ex.Message
                        + "). The upgrade URL has been copied to your clipboard: " + storeUrl,
                        true);
                }
                else
                {
                    ShowFeedbackOnDispatcher(
                        "Could not launch a browser to open the upgrade page: " + ex.Message,
                        true);
                }
            }
            catch
            {
                ShowFeedbackOnDispatcher(
                    "Could not launch a browser to open the upgrade page: " + ex.Message,
                    true);
            }
        }
    }

    private async Task SaveManagerSettingsAsync()
    {
        var url = _managerUrlBox.Text?.Trim() ?? string.Empty;
        var apiKey = _managerApiKeyBox.Password?.Trim() ?? string.Empty;
        var pairingSecret = _managerPairingSecretBox.Password?.Trim() ?? string.Empty;
        var ignoreCert = _managerIgnoreCertCheck.IsChecked == true;

        if (string.IsNullOrWhiteSpace(url))
        {
            AppendOutput($"[{DateTime.Now:T}] [manager] Manager URL is required.");
            _managerStatusText.Text = "Manager URL is required.";
            _managerStatusText.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(230, 248, 113, 113));
            ShowFeedbackOnDispatcher("Manager URL is required.", true);
            return;
        }

        AppendOutput($"[{DateTime.Now:T}] [manager] Saving manager settings: {url}");
        _statusText.Text = "Saving manager settings...";
        _managerStatusText.Text = "Saving...";
        _managerStatusText.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 130, 140, 170));

        var cliArgs = $"set-server --server-url \"{EscapeCliArg(url)}\"";
        if (!string.IsNullOrWhiteSpace(apiKey)) cliArgs += $" --api-key \"{EscapeCliArg(apiKey)}\"";
        if (!string.IsNullOrWhiteSpace(pairingSecret)) cliArgs += $" --pairing-secret \"{EscapeCliArg(pairingSecret)}\"";
        if (ignoreCert) cliArgs += " --dont-verify-cert";

        // Manager enrollment must not block on unrelated UI tasks (backups, plan runs).
        var (ok, message) = await ExecuteIpcWithDetailAsync("run_cli", new() { ["args"] = cliArgs }, allowDuringBusy: true);

        var friendlyError = ok ? null : CleanManagerError(message);
        _managerStatusText.Text = ok ? "Manager settings saved." : (friendlyError ?? "Failed to save manager settings.");
        _managerStatusText.Foreground = new SolidColorBrush(ok
            ? System.Windows.Media.Color.FromArgb(230, 110, 231, 183)
            : System.Windows.Media.Color.FromArgb(230, 248, 113, 113));
        AppendOutput(ok ? $"[{DateTime.Now:T}] [manager] Manager settings saved." : $"[{DateTime.Now:T}] [manager] Save failed: {message}");
        ShowFeedbackOnDispatcher(ok ? "Manager settings saved." : (friendlyError ?? "Manager settings save failed. Check the Logs tab for details."), !ok);
        // Pairing secret is single-use; the agent service wipes it as soon as the manager
        // accepts the bootstrap. Always clear the input field after save (success OR failure):
        // - on success, the field would otherwise hold a now-consumed credential
        // - on failure, leaving it visible would tempt the operator to "retry with the same
        //   secret" even though the manager may have already consumed/invalidated it
        if (ok) _managerPairingSecretBox.Password = string.Empty;
        if (ok) _ = RefreshManagerStatusAsync();
    }

    private async Task TestManagerConnectionAsync()
    {
        var url = _managerUrlBox.Text?.Trim() ?? string.Empty;
        if (string.IsNullOrWhiteSpace(url))
        {
            AppendOutput($"[{DateTime.Now:T}] [manager] Enter a Manager URL first.");
            _managerStatusText.Text = "Enter a Manager URL first.";
            _managerStatusText.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(230, 248, 113, 113));
            return;
        }

        var testUrl = url.TrimEnd('/', '\\') + "/api/health";
        AppendOutput($"[{DateTime.Now:T}] [manager] Testing connection to {testUrl}");
        _managerStatusText.Text = "Testing connection...";
        _managerStatusText.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 130, 140, 170));
        _statusText.Text = "Testing manager connection...";

        try
        {
            var ignoreCert = _managerIgnoreCertCheck.IsChecked == true;
            var handler = new System.Net.Http.HttpClientHandler();
            if (ignoreCert) handler.ServerCertificateCustomValidationCallback = (_, _, _, _) => true;

            using var client = new System.Net.Http.HttpClient(handler) { Timeout = TimeSpan.FromSeconds(10) };
            var apiKey = _managerApiKeyBox.Password?.Trim() ?? string.Empty;
            if (!string.IsNullOrWhiteSpace(apiKey)) client.DefaultRequestHeaders.Add("X-API-Key", apiKey);

            var resp = await client.GetAsync(testUrl);

            if (resp.IsSuccessStatusCode)
            {
                _managerStatusText.Text = $"Connected successfully (HTTP {(int)resp.StatusCode}).";
                _managerStatusText.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(230, 110, 231, 183));
                AppendOutput($"[{DateTime.Now:T}] [manager] Result: Connected (HTTP {(int)resp.StatusCode}).");
            }
            else
            {
                _managerStatusText.Text = $"Manager responded with HTTP {(int)resp.StatusCode}.";
                _managerStatusText.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(230, 251, 191, 36));
                AppendOutput($"[{DateTime.Now:T}] [manager] Result: HTTP {(int)resp.StatusCode}.");
            }
        }
        catch (Exception ex)
        {
            var msg = ex.InnerException?.Message ?? ex.Message;
            AppendOutput($"[{DateTime.Now:T}] [manager] Connection failed: " + msg);
            _managerStatusText.Text = $"Connection failed: {msg}";
            _managerStatusText.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(230, 248, 113, 113));
            AppendOutput($"[{DateTime.Now:T}] [manager] Connection failed: {msg}");
        }
        _statusText.Text = "Ready";
    }

    private static string? CleanManagerError(string? raw)
    {
        if (string.IsNullOrWhiteSpace(raw)) return null;
        var msg = raw.Trim();
        // Strip common CLI prefixes
        foreach (var pfx in new[] { "ERROR: ", "error: ", "[bsafe] error: " })
        {
            if (msg.StartsWith(pfx, StringComparison.OrdinalIgnoreCase))
            { msg = msg[pfx.Length..].TrimStart(); break; }
        }
        // Trim WinHTTP error codes like "(12175)" for cleaner display
        msg = System.Text.RegularExpressions.Regex.Replace(msg, @"\s*\(\d{4,5}\)", "");
        if (msg.Length > 160) msg = msg[..157] + "...";
        return string.IsNullOrWhiteSpace(msg) ? null : msg;
    }

    private async Task ClearManagerSettingsAsync()
    {
        AppendOutput($"[{DateTime.Now:T}] [manager] Clearing manager settings.");
        _statusText.Text = "Clearing manager settings...";
        await ExecuteIpcAsync("run_cli", new() { ["args"] = "unset-server" });
        _managerUrlBox.Text = string.Empty;
        _managerApiKeyBox.Password = string.Empty;
        _managerPairingSecretBox.Password = string.Empty;
        _managerIgnoreCertCheck.IsChecked = false;
        _managerStatusText.Text = "Manager settings cleared.";
        _managerStatusText.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 160, 170, 195));
        AppendOutput($"[{DateTime.Now:T}] [manager] Manager settings cleared.");
        _statusText.Text = "Ready";
        ShowFeedbackOnDispatcher("Manager settings cleared.", false);
        RefreshManagerStatusAsync()
            .FireAndForget("manager settings cleared: refresh manager status");
    }

    private void ApplyLicenseStatusVisual(string state)
    {
        var s = (state ?? "unknown").Trim().ToLowerInvariant();
        _licenseActive = s.Contains("active") && !s.Contains("inactive") && !s.Contains("not active") && !s.Contains("expired") && !s.Contains("revoked");

        void SetBoth(string text, System.Windows.Media.Color fg, System.Windows.Media.Color bg, System.Windows.Media.Color border)
        {
            _licenseStatusText.Text = text;
            _licenseStatusText.Foreground = new SolidColorBrush(fg);
            _licenseStatusBadge.Background = new SolidColorBrush(bg);
            _licenseStatusBadge.BorderBrush = new SolidColorBrush(border);
            _topBarLicenseText.Text = text;
            _topBarLicenseText.Foreground = new SolidColorBrush(fg);
            _topBarLicenseBadge.Background = new SolidColorBrush(bg);
            _topBarLicenseBadge.BorderBrush = new SolidColorBrush(border);
        }

        if (_licenseActive)
            SetBoth("License: ACTIVE", System.Windows.Media.Color.FromArgb(245, 110, 231, 183), System.Windows.Media.Color.FromArgb(255, 20, 32, 38), System.Windows.Media.Color.FromArgb(180, 52, 211, 153));
        else if (s.Contains("expired"))
            SetBoth("License: EXPIRED", System.Windows.Media.Color.FromArgb(245, 251, 191, 36), System.Windows.Media.Color.FromArgb(255, 30, 28, 20), System.Windows.Media.Color.FromArgb(180, 234, 179, 8));
        else if (s.Contains("revoked"))
            SetBoth("License: REVOKED", System.Windows.Media.Color.FromArgb(245, 248, 113, 113), System.Windows.Media.Color.FromArgb(255, 30, 20, 20), System.Windows.Media.Color.FromArgb(180, 220, 38, 38));
        else if (s.Contains("inactive") || s.Contains("not active") || s.Contains("none") || s.Contains("no license"))
            SetBoth("License: NOT ACTIVE", System.Windows.Media.Color.FromArgb(200, 160, 170, 195), System.Windows.Media.Color.FromArgb(255, 22, 26, 46), System.Windows.Media.Color.FromArgb(80, 90, 105, 170));
        else if (s == "unknown" || string.IsNullOrWhiteSpace(s))
            SetBoth("Unlicensed", System.Windows.Media.Color.FromArgb(200, 160, 170, 195), System.Windows.Media.Color.FromArgb(255, 22, 26, 46), System.Windows.Media.Color.FromArgb(60, 90, 105, 170));
        else
            SetBoth($"License: {s.ToUpperInvariant()}", System.Windows.Media.Color.FromArgb(200, 160, 170, 195), System.Windows.Media.Color.FromArgb(255, 22, 26, 46), System.Windows.Media.Color.FromArgb(60, 90, 105, 170));

        UpdateLicenseGateVisuals();
        UpdateTopBarNavBudget();
    }

    private async Task ProbeLicenseOnStartupAsync()
    {
        try
        {
            await RefreshLicenseStatusAsync();
        }
        catch (Exception ex)
        {
            AppendOutput($"[{DateTime.Now:T}] [startup] License probe failed: " + ex.Message);
            ApplyLicenseStatusVisual("unknown");
        }
        try
        {
            await RefreshManagerStatusAsync();
        }
        catch (Exception ex)
        {
            AppendOutput($"[{DateTime.Now:T}] [startup] Manager probe failed: " + ex.Message);
        }
    }

    /// <param name="enrolled">Agent holds a valid Manager fleet enrollment (agent token on file).</param>
    /// <param name="online">A successful Manager heartbeat was seen recently (service-reported).</param>
    private void ApplyManagedStatusVisual(bool enrolled, bool online)
    {
        _managed = enrolled;
        _managedStatusBadge.Visibility = enrolled ? Visibility.Visible : Visibility.Collapsed;
        if (!enrolled)
        {
            _managedStatusBadge.ToolTip = null;
            UpdateTopBarNavBudget();
            return;
        }

        if (online)
        {
            _managedStatusText.Text = "Manager connected";
            _managedStatusText.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(245, 110, 231, 183));
            _managedStatusBadge.Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 20, 32, 38));
            _managedStatusBadge.BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 52, 211, 153));
            _managedStatusBadge.ToolTip = "Agent is connected to the Manager and last heartbeat was successful.";
        }
        else
        {
            _managedStatusText.Text = "Manager: connecting...";
            _managedStatusText.Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(245, 230, 190, 120));
            _managedStatusBadge.Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 28, 24, 18));
            _managedStatusBadge.BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 220, 150, 60));
            _managedStatusBadge.ToolTip = "Agent has a Manager URL configured but has not heartbeated successfully yet.";
        }

        UpdateTopBarNavBudget();
    }

    // Reduce a long Manager error message to a single human-readable
    // word so it always fits in the top-bar status pill. Falls back to
    // a generic "error" so an unmatched message still surfaces a state.
    // The original full error is shown in the badge tooltip and in the
    // Manage tab so this label only has to be glanceable, not detailed.
    private static string SummarizeManagerError(string err)
    {
        if (string.IsNullOrWhiteSpace(err)) return "connecting...";
        var lower = err.ToLowerInvariant();
        // Authentication / enrollment failures: the agent has not been
        // issued a pairing secret or its token is rejected.
        if (lower.Contains("disconnected by administrator"))
        {
            return "disconnected";
        }
        if (lower.Contains("401") || lower.Contains("agent token missing") ||
            lower.Contains("pairing secret") || lower.Contains("unauthorized"))
        {
            return "not enrolled (auth)";
        }
        if (lower.Contains("403") || lower.Contains("forbidden"))
        {
            return "not enrolled (forbidden)";
        }
        if (lower.Contains("404") || lower.Contains("not found"))
        {
            return "endpoint not found";
        }
        if (lower.Contains("certificate") || lower.Contains("tls") || lower.Contains("ssl"))
        {
            return "TLS error";
        }
        if (lower.Contains("timed out") || lower.Contains("timeout"))
        {
            return "timeout";
        }
        if (lower.Contains("name resolution") || lower.Contains("dns") ||
            lower.Contains("no such host") || lower.Contains("could not resolve"))
        {
            return "DNS error";
        }
        if (lower.Contains("connection refused") || lower.Contains("connect failed") ||
            lower.Contains("unreachable") || lower.Contains("network"))
        {
            return "network error";
        }
        if (lower.Contains("5") && (lower.Contains("500") || lower.Contains("502") ||
                                     lower.Contains("503") || lower.Contains("504")))
        {
            return "server error";
        }
        // Fall back to a trimmed version of the message instead of just
        // "error" so the operator still sees something specific in the
        // pill itself when none of the known categories match.
        var trimmed = err.Trim();
        return trimmed.Length > 28 ? trimmed.Substring(0, 25) + "..." : trimmed;
    }

    private static void ApplyManagerSkipCertCheckboxFromRegistry(CheckBox checkBox)
    {
        try
        {
            using var k = Registry.LocalMachine.OpenSubKey(@"SOFTWARE\bsafe\Config", writable: false);
            if (k?.GetValue("ManagerSkipCertVerify") is not { } raw)
            {
                checkBox.IsChecked = false;
                return;
            }
            var on = raw switch
            {
                int i => i != 0,
                uint u => u != 0,
                long l => l != 0,
                byte b => b != 0,
                string s => s is "1" or "#1",
                _ => false
            };
            checkBox.IsChecked = on;
        }
        catch
        {
            // Keep current checkbox state if registry is unreadable
        }
    }

    private async Task RefreshManagerStatusAsync()
    {
        try
        {
            var resp = await LocalIpcClient.RequestAsync(new IpcMessage { Verb = "manager_status" });
            var enrolledField = GetField(resp, "managerEnrolled");
            var hasManager = !string.IsNullOrEmpty(enrolledField)
                ? string.Equals(enrolledField, "1", StringComparison.Ordinal)
                : string.Equals(GetField(resp, "hasManager"), "1", StringComparison.Ordinal);
            var managerOnline = string.Equals(GetField(resp, "managerOnline"), "1", StringComparison.Ordinal);
            var managerLastError = GetField(resp, "managerLastError") ?? string.Empty;
            _lastManagerUrl = GetField(resp, "managerUrl") ?? string.Empty;
            ApplyManagedStatusVisual(hasManager, managerOnline);
            if (hasManager && !managerOnline && !string.IsNullOrWhiteSpace(managerLastError))
            {
                // Keep the visible pill label short so it cannot push
                // the navigation tabs off-screen. Common failure modes
                // get a single-word summary (Auth / Network / Server)
                // that maps to the operator's likely next action; the
                // raw error stays in the tooltip for diagnosis.
                var label = SummarizeManagerError(managerLastError);
                _managedStatusText.Text = "Manager: " + label;
                _managedStatusBadge.ToolTip = managerLastError;
                UpdateTopBarNavBudget();
            }
            if (!string.IsNullOrWhiteSpace(_lastManagerUrl))
                _managerUrlBox.Text = _lastManagerUrl;
            else if (string.IsNullOrWhiteSpace(_managerUrlBox.Text))
                _managerUrlBox.Text = "https://localhost:8443";
            ApplyManagerSkipCertCheckboxFromRegistry(_managerIgnoreCertCheck);
        }
        catch (Exception ex)
        {
            AppendOutput($"[{DateTime.Now:T}] [manager_status] ERROR " + ex.Message);
            _lastManagerUrl = string.Empty;
            ApplyManagedStatusVisual(false, false);
        }
    }

    private async Task RefreshAboutInfoAsync()
    {
        await RefreshManagerStatusAsync();
        await RefreshLicenseStatusAsync();
    }

    /// <summary>Refresh license status for the status bar (timer, startup, About). Does not pass repo so the backup location folder is not recreated.</summary>
    private async Task RefreshLicenseStatusAsync()
    {
        await ExecuteIpcAsync("license_status", null);
    }

    // ═══════════════════════════════════════════════════════════════════
    //  Update methods
    // ═══════════════════════════════════════════════════════════════════

    private Button CreateUpdateNowButton()
    {
        _updateNowBtn = new Button
        {
            Content = "Update now",
            Padding = new Thickness(11, 5, 11, 5),
            MinWidth = 100,
            Margin = new Thickness(0, 4, 0, 0),
            FontSize = 12,
            BorderThickness = new Thickness(1),
            Visibility = Visibility.Collapsed
        };
        _updateNowBtn.Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 230, 140, 50));
        _updateNowBtn.BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 200, 120, 40));
        _updateNowBtn.Foreground = new SolidColorBrush(System.Windows.Media.Colors.Black);
        _updateNowBtn.Click += async (_, _) => await ApplyUpdateAsync();
        return _updateNowBtn;
    }

    private Dictionary<string, string> BuildUpdateFields()
    {
        var server = _licenseServerUrlBox.Text?.Trim();
        if (string.IsNullOrWhiteSpace(server)) server = ManagedApiServerUrl;
        return new Dictionary<string, string>
        {
            ["server"] = server,
            ["licenseKey"] = _apiKeyBox.Password.Trim(),
            ["channel"] = "stable",
            ["currentVersion"] = typeof(MainWindow).Assembly.GetName().Version?.ToString() ?? "0.1.0.0",
            ["managed"] = _managed ? "1" : "0"
        };
    }

    private async Task CheckForUpdatesAsync()
    {
        _updateStatusText.Visibility = Visibility.Collapsed;
        _updateStatusText.Text = "";
        if (_updateNowBtn != null) _updateNowBtn.Visibility = Visibility.Collapsed;

        var fields = BuildUpdateFields();

        try
        {
            var req = new IpcMessage { Verb = "update_check" };
            foreach (var kv in fields) req.Fields[kv.Key] = kv.Value;
            var resp = await LocalIpcClient.RequestAsync(req);
            var ok = string.Equals(GetField(resp, "ok"), "1", StringComparison.Ordinal);
            var output = GetField(resp, "output") ?? "";

            AppendOutput($"[{DateTime.Now:T}] [update_check] {(ok ? "OK" : "ERROR")} {GetField(resp, "message")}");

            if (!ok)
            {
                _updateStatusText.Text = string.IsNullOrWhiteSpace(GetField(resp, "message")) ? "Update check failed." : GetField(resp, "message");
                _updateStatusText.Visibility = Visibility.Visible;
                return;
            }

            var updateAvailable = false;
            var updateVersion = "";
            var updateNotes = "";
            try
            {
                using var doc = JsonDocument.Parse(output);
                var root = doc.RootElement;
                if (root.TryGetProperty("updateAvailable", out var avail))
                    updateAvailable = avail.ValueKind == JsonValueKind.True || (avail.ValueKind == JsonValueKind.String && (avail.GetString() == "true" || avail.GetString() == "1"));
                if (root.TryGetProperty("version", out var versionEl))
                    updateVersion = versionEl.GetString() ?? "";
                if (root.TryGetProperty("notes", out var notesEl))
                    updateNotes = notesEl.GetString() ?? "";
            }
            catch (Exception ex)
            {
                Debug.WriteLine($"[bsafe_ui] Update check JSON parse fallback: {ex.Message}");
                AppendOutput($"[{DateTime.Now:T}] [update_check] Parse fallback: " + ex.Message);
                updateAvailable = output.Contains("\"updateAvailable\":true", StringComparison.Ordinal) || output.Contains("\"updateAvailable\":1", StringComparison.Ordinal);
            }

            if (updateAvailable && _updateNowBtn != null)
            {
                _updateStatusText.Text = string.IsNullOrWhiteSpace(updateVersion)
                    ? "Update available."
                    : $"Update available: {updateVersion}" + (string.IsNullOrWhiteSpace(updateNotes) ? "" : $" - {updateNotes}");
                _updateStatusText.Visibility = Visibility.Visible;
                _updateNowBtn.Visibility = Visibility.Visible;
            }
            else
            {
                _updateStatusText.Text = "No updates available.";
                _updateStatusText.Visibility = Visibility.Visible;
            }
        }
        catch (Exception ex)
        {
            AppendOutput($"[{DateTime.Now:T}] [update_check] ERROR {ex.Message}");
            _updateStatusText.Text = ex.Message.Contains("pipe") ? "Service not available." : ex.Message;
            _updateStatusText.Visibility = Visibility.Visible;
        }
    }

    private async Task ApplyUpdateAsync()
    {
        if (_updateNowBtn != null) _updateNowBtn.Visibility = Visibility.Collapsed;
        _updateStatusText.Text = "Applying update...";
        _updateStatusText.Visibility = Visibility.Visible;

        try
        {
            var req = new IpcMessage { Verb = "update_apply" };
            foreach (var kv in BuildUpdateFields()) req.Fields[kv.Key] = kv.Value;
            var resp = await LocalIpcClient.RequestAsync(req);
            var ok = string.Equals(GetField(resp, "ok"), "1", StringComparison.Ordinal);
            AppendOutput($"[{DateTime.Now:T}] [update_apply] {(ok ? "OK" : "ERROR")} {GetField(resp, "message")}");
            _updateStatusText.Text = ok ? "Update applied. Restart the application." : (GetField(resp, "message") ?? "Update failed.");
        }
        catch (Exception ex)
        {
            AppendOutput($"[{DateTime.Now:T}] [update_apply] ERROR {ex.Message}");
            _updateStatusText.Text = ex.Message.Contains("pipe") ? "Service not available." : ex.Message;
        }
    }

    // ═══════════════════════════════════════════════════════════════════
    //  Reports email
    // ═══════════════════════════════════════════════════════════════════

    private void UpdateOAuthFieldsVisibility()
    {
        bool isOAuth = (_reportSmtpAuth.SelectedItem is ComboBoxItem ci && (string)ci.Tag == "oauth2");
        if (_oauthFieldsPanel != null)
            _oauthFieldsPanel.Visibility = isOAuth ? Visibility.Visible : Visibility.Collapsed;
        if (_passwordFieldRow != null)
            _passwordFieldRow.Visibility = isOAuth ? Visibility.Collapsed : Visibility.Visible;
    }

    private void UpdateOAuthTenantVisibility()
    {
        // Tenant ID is only needed for Microsoft; could hide for Google, but leave visible
        // with a hint since it does no harm and avoids layout thrashing.
    }

    private void SelectComboByTag(ComboBox combo, string? tag)
    {
        if (string.IsNullOrEmpty(tag)) { combo.SelectedIndex = 0; return; }
        for (int i = 0; i < combo.Items.Count; i++)
        {
            if (combo.Items[i] is ComboBoxItem item && string.Equals((string)item.Tag, tag, StringComparison.OrdinalIgnoreCase))
            { combo.SelectedIndex = i; return; }
        }
        combo.SelectedIndex = 0;
    }

    private string GetComboTag(ComboBox combo)
    {
        return combo.SelectedItem is ComboBoxItem ci ? (string)ci.Tag : "";
    }

    private async Task LoadReportEmailConfigAsync()
    {
        try
        {
            var resp = await LocalIpcClient.RequestAsync(new IpcMessage { Verb = "report_email_get" });
            if (string.Equals(GetField(resp, "ok"), "1", StringComparison.Ordinal))
            {
                _reportEmailTo.Text = GetField(resp, "to") ?? "";
                _reportEmailFrom.Text = GetField(resp, "from") ?? "";
                _reportSmtpHost.Text = GetField(resp, "smtpHost") ?? "";
                _reportSmtpPort.Text = GetField(resp, "smtpPort") ?? "587";
                _reportSmtpUseTls.IsChecked = string.Equals(GetField(resp, "useTls"), "1", StringComparison.Ordinal) || string.Equals(GetField(resp, "useTls"), "true", StringComparison.OrdinalIgnoreCase);
                _reportSmtpUser.Text = GetField(resp, "smtpUser") ?? "";
                _reportSmtpPassword.Password = GetField(resp, "smtpPassword") ?? "";

                SelectComboByTag(_reportSmtpAuth, GetField(resp, "smtpAuth") ?? "password");
                SelectComboByTag(_reportSmtpOAuthProvider, GetField(resp, "oauthProvider") ?? "microsoft");
                _reportSmtpOAuthClientId.Text = GetField(resp, "oauthClientId") ?? "";
                _reportSmtpOAuthClientSecret.Password = GetField(resp, "oauthClientSecret") ?? "";
                _reportSmtpOAuthTenantId.Text = GetField(resp, "oauthTenantId") ?? "";
                UpdateOAuthFieldsVisibility();

                var hasFlags = GetField(resp, "notifyOnSuccess") != null;
                _reportOnBackupSuccess.IsChecked = !hasFlags || string.Equals(GetField(resp, "notifyOnSuccess"), "1", StringComparison.Ordinal);
                _reportOnBackupFailure.IsChecked = !hasFlags || string.Equals(GetField(resp, "notifyOnFailure"), "1", StringComparison.Ordinal);
                _reportOnConfigChange.IsChecked = string.Equals(GetField(resp, "notifyOnConfigChange"), "1", StringComparison.Ordinal);
                _reportOnUpdates.IsChecked = string.Equals(GetField(resp, "notifyOnUpdates"), "1", StringComparison.Ordinal);
                _reportOnPlanAdded.IsChecked = string.Equals(GetField(resp, "notifyOnPlanAdded"), "1", StringComparison.Ordinal);
                _reportOnPlanDeleted.IsChecked = string.Equals(GetField(resp, "notifyOnPlanDeleted"), "1", StringComparison.Ordinal);
                _reportOnPlanUpdated.IsChecked = string.Equals(GetField(resp, "notifyOnScheduleChange"), "1", StringComparison.Ordinal);
                _reportOnLicenseExpiry.IsChecked = string.Equals(GetField(resp, "notifyOnLicenseExpiry"), "1", StringComparison.Ordinal);
            }
        }
        catch (Exception ex)
        {
            _ = Dispatcher.BeginInvoke(() => AppendOutput($"[{DateTime.Now:T}] [reports] ERROR {ex.Message}"));
        }
    }

    private async Task LoadSchedulerCatchupMinutesAsync()
    {
        try
        {
            var resp = await LocalIpcClient.RequestAsync(new IpcMessage { Verb = "scheduler_catchup_get" });
            if (string.Equals(GetField(resp, "ok"), "1", StringComparison.Ordinal))
            {
                var value = GetField(resp, "minutes");
                if (!string.IsNullOrWhiteSpace(value))
                    _schedulerCatchupMinutes.Text = value;
            }
        }
        catch (Exception ex)
        {
            _ = Dispatcher.BeginInvoke(() => AppendOutput($"[{DateTime.Now:T}] [scheduler_catchup_get] ERROR {ex.Message}"));
        }
    }

    private async Task SaveReportEmailConfigAsync()
    {
        var to = _reportEmailTo.Text?.Trim() ?? "";
        var host = _reportSmtpHost.Text?.Trim() ?? "";
        if (string.IsNullOrWhiteSpace(to) || string.IsNullOrWhiteSpace(host))
        {
            AppendOutput($"[{DateTime.Now:T}] [Reports] Email To and SMTP server are required for reports. Save skipped.");
            _statusText.Text = "Save skipped: To and SMTP host required";
            ShowFeedbackOnDispatcher("Email To and SMTP server are required to save report settings.", true);
            return;
        }
        var authTag = GetComboTag(_reportSmtpAuth);
        var fields = new Dictionary<string, string>
        {
            ["to"] = to,
            ["from"] = _reportEmailFrom.Text?.Trim() ?? "",
            ["smtpHost"] = host,
            ["smtpPort"] = _reportSmtpPort.Text?.Trim() ?? "587",
            ["useTls"] = _reportSmtpUseTls.IsChecked == true ? "1" : "0",
            ["smtpUser"] = _reportSmtpUser.Text?.Trim() ?? "",
            ["smtpAuth"] = authTag,
            ["notifyOnSuccess"] = _reportOnBackupSuccess.IsChecked == true ? "1" : "0",
            ["notifyOnFailure"] = _reportOnBackupFailure.IsChecked == true ? "1" : "0",
            ["notifyOnConfigChange"] = _reportOnConfigChange.IsChecked == true ? "1" : "0",
            ["notifyOnUpdates"] = _reportOnUpdates.IsChecked == true ? "1" : "0",
            ["notifyOnPlanAdded"] = _reportOnPlanAdded.IsChecked == true ? "1" : "0",
            ["notifyOnPlanDeleted"] = _reportOnPlanDeleted.IsChecked == true ? "1" : "0",
            ["notifyOnScheduleChange"] = _reportOnPlanUpdated.IsChecked == true ? "1" : "0",
            ["notifyOnLicenseExpiry"] = _reportOnLicenseExpiry.IsChecked == true ? "1" : "0"
        };
        if (authTag == "oauth2")
        {
            fields["oauthProvider"] = GetComboTag(_reportSmtpOAuthProvider);
            fields["oauthClientId"] = _reportSmtpOAuthClientId.Text?.Trim() ?? "";
            fields["oauthClientSecret"] = _reportSmtpOAuthClientSecret.Password?.Trim() ?? "";
            fields["oauthTenantId"] = _reportSmtpOAuthTenantId.Text?.Trim() ?? "";
        }
        else
        {
            fields["smtpPassword"] = _reportSmtpPassword.Password?.Trim() ?? "";
        }
        await ExecuteIpcAsync("report_email_set", fields);
    }

    private async Task SaveReportSelectionsAsync()
    {
        var ok = await ExecuteIpcAsync("report_email_set", new Dictionary<string, string>
        {
            ["notifyOnSuccess"] = _reportOnBackupSuccess.IsChecked == true ? "1" : "0",
            ["notifyOnFailure"] = _reportOnBackupFailure.IsChecked == true ? "1" : "0",
            ["notifyOnConfigChange"] = _reportOnConfigChange.IsChecked == true ? "1" : "0",
            ["notifyOnUpdates"] = _reportOnUpdates.IsChecked == true ? "1" : "0",
            ["notifyOnPlanAdded"] = _reportOnPlanAdded.IsChecked == true ? "1" : "0",
            ["notifyOnPlanDeleted"] = _reportOnPlanDeleted.IsChecked == true ? "1" : "0",
            ["notifyOnScheduleChange"] = _reportOnPlanUpdated.IsChecked == true ? "1" : "0",
            ["notifyOnLicenseExpiry"] = _reportOnLicenseExpiry.IsChecked == true ? "1" : "0"
        });
        if (ok)
        {
            _statusText.Text = "Report selections saved.";
            ShowFeedbackOnDispatcher("Report selections saved.", false);
        }
    }

    private async Task ClearReportEmailConfigAsync()
    {
        await ExecuteIpcAsync("report_email_clear");
        _reportEmailTo.Text = "";
        _reportEmailFrom.Text = "";
        _reportSmtpHost.Text = "";
        _reportSmtpPort.Text = "587";
        _reportSmtpUseTls.IsChecked = true;
        _reportSmtpUser.Text = "";
        _reportSmtpPassword.Password = "";
        _reportSmtpAuth.SelectedIndex = 0;
        _reportSmtpOAuthProvider.SelectedIndex = 0;
        _reportSmtpOAuthClientId.Text = "";
        _reportSmtpOAuthClientSecret.Password = "";
        _reportSmtpOAuthTenantId.Text = "";
        UpdateOAuthFieldsVisibility();
        _reportOnBackupSuccess.IsChecked = true;
        _reportOnBackupFailure.IsChecked = true;
        _reportOnConfigChange.IsChecked = false;
        _reportOnUpdates.IsChecked = false;
        _reportOnPlanAdded.IsChecked = false;
        _reportOnPlanDeleted.IsChecked = false;
        _reportOnPlanUpdated.IsChecked = false;
        _reportOnLicenseExpiry.IsChecked = false;
    }

    private async Task TestReportEmailAsync()
    {
        if (string.IsNullOrWhiteSpace(_reportEmailTo.Text) || string.IsNullOrWhiteSpace(_reportSmtpHost.Text))
        {
            AppendOutput($"[{DateTime.Now:T}] [Reports] Enter Email To and SMTP server, then Save, before testing.");
            _statusText.Text = "Error: configure To and SMTP first";
            ShowFeedbackOnDispatcher("Enter Email To and SMTP server, then Save, before testing.", true);
            return;
        }
        await SaveReportEmailConfigAsync();
        await ExecuteIpcAsync("report_email_test");
    }

    private async Task SaveSchedulerCatchupMinutesAsync()
    {
        var text = (_schedulerCatchupMinutes.Text ?? "").Trim();
        if (!int.TryParse(text, out var minutes) || minutes < 0 || minutes > 30)
        {
            AppendOutput($"[{DateTime.Now:T}] [scheduler_catchup_set] Enter a value from 0 to 30.");
            _statusText.Text = "Invalid scheduler catch-up minutes";
            ShowFeedbackOnDispatcher("Enter scheduler catch-up minutes in range 0 to 30.", true);
            return;
        }
        var ok = await ExecuteIpcAsync("scheduler_catchup_set", new Dictionary<string, string>
        {
            ["minutes"] = minutes.ToString()
        });
        if (ok)
        {
            _statusText.Text = "Scheduler catch-up minutes saved.";
            ShowFeedbackOnDispatcher("Scheduler catch-up minutes saved.", false);
        }
    }

    // ═══════════════════════════════════════════════════════════════════
    //  Service control
    // ═══════════════════════════════════════════════════════════════════

    private async Task ExecuteScAsync(string action)
    {
        _busyRing.IsIndeterminate = true;
        _statusText.Text = $"Service {ToProgressVerb(action)}...";
        AppendOutput($"[{DateTime.Now:T}] [service] {ToProgressVerb(action)}...");
        try
        {
            if (action is "query" or "interrogate")
            {
                var psi = new ProcessStartInfo
                {
                    FileName = "sc.exe",
                    Arguments = $"{action} BSAFEService",
                    RedirectStandardOutput = true,
                    RedirectStandardError = true,
                    UseShellExecute = false,
                    CreateNoWindow = true
                };
                using var proc = Process.Start(psi);
                if (proc is null) { AppendOutput($"[{DateTime.Now:T}] [service] ERROR failed to launch sc.exe"); return; }
                var output = await proc.StandardOutput.ReadToEndAsync();
                await proc.WaitForExitAsync();
                AppendOutput($"[{DateTime.Now:T}] [service] {action} exit={proc.ExitCode} {output.Trim()}");
                _statusText.Text = $"Done: {action}";
                _ = await QueryServiceStateAsync();
            }
            else
            {
                var psi = new ProcessStartInfo
                {
                    FileName = "sc.exe",
                    Arguments = $"{action} BSAFEService",
                    UseShellExecute = true,
                    Verb = "runas",
                    WindowStyle = ProcessWindowStyle.Hidden
                };
                using var proc = Process.Start(psi);
                if (proc is null) { AppendOutput($"[{DateTime.Now:T}] [service] ERROR failed to launch sc.exe"); return; }
                await proc.WaitForExitAsync();
                var exitCode = proc.ExitCode;

                await Task.Delay(600);
                var state = await QueryServiceStateAsync();

                AppendOutput($"[{DateTime.Now:T}] [service] {action} exit={exitCode} state={state}");
                _statusText.Text = exitCode == 0 ? $"Done: {action}" : $"Service {action} exit={exitCode}";
            }
        }
        catch (System.ComponentModel.Win32Exception ex) when (ex.NativeErrorCode == 1223)
        {
            AppendOutput($"[{DateTime.Now:T}] [service] {action} cancelled (UAC declined)");
            _statusText.Text = $"Cancelled: {action}";
        }
        catch (Exception ex)
        {
            AppendOutput($"[{DateTime.Now:T}] [service] ERROR {ex.Message}");
            _statusText.Text = "Service command failed";
        }
        finally
        {
            _busyRing.IsIndeterminate = false;
        }
    }

    private async Task<string> QueryServiceStateAsync()
    {
        try
        {
            var psi = new ProcessStartInfo
            {
                FileName = "sc.exe",
                Arguments = "query BSAFEService",
                RedirectStandardOutput = true,
                UseShellExecute = false,
                CreateNoWindow = true
            };
            using var proc = Process.Start(psi);
            if (proc is null) return "unknown";
            var output = await proc.StandardOutput.ReadToEndAsync();
            await proc.WaitForExitAsync();

            if (output.Contains("RUNNING", StringComparison.OrdinalIgnoreCase)) return "running";
            if (output.Contains("STOPPED", StringComparison.OrdinalIgnoreCase)) return "stopped";
            if (output.Contains("STOP_PENDING", StringComparison.OrdinalIgnoreCase)) return "stopping";
            if (output.Contains("START_PENDING", StringComparison.OrdinalIgnoreCase)) return "starting";
            if (proc.ExitCode != 0) return "not installed";
            return "unknown";
        }
        catch (Exception ex)
        {
            _ = Dispatcher.BeginInvoke(() => AppendOutput($"[{DateTime.Now:T}] [service] sc query failed: " + ex.Message));
            return "unknown";
        }
    }

    private async Task RestartServiceAsync()
    {
        _statusText.Text = "Service restarting...";
        AppendOutput($"[{DateTime.Now:T}] [service] restarting...");
        await ExecuteScAsync("stop");
        await Task.Delay(1200);
        await ExecuteScAsync("start");
        await Task.Delay(400);
        _statusText.Text = "Service restart complete";
    }

    private static string ToProgressVerb(string action)
    {
        return action?.Trim().ToLowerInvariant() switch
        {
            "start" => "starting",
            "stop" => "stopping",
            "restart" => "restarting",
            _ => "running"
        };
    }
}
