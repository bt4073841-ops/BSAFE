using System.Globalization;
using System.IO;
using System.Text.Json;
using System.Windows;
using System.Windows.Controls;

namespace BsafeLiveGuard;

public partial class MainWindow : Window
{
    private string _canonicalPath = "";
    private bool _busy;
    private bool _loadingUi;
    private int _machineAdsKeep = 1;

    public MainWindow()
    {
        InitializeComponent();
        PathBox.Text = string.IsNullOrWhiteSpace(App.LaunchPath)
            ? "(no path. Right-click a file in Explorer, or pass a path on the command line)"
            : App.LaunchPath;
        Loaded += async (_, _) => await LoadAsync();
    }

    private void OnCloseClick(object sender, RoutedEventArgs e) => Close();

    private void OnSettingChanged(object sender, RoutedEventArgs e)
    {
        if (_loadingUi || _busy) return;
        ApplyButton.IsEnabled = CanEdit();
        AdsKeepBox.IsEnabled = EnableBox.IsChecked == true && !_busy;
    }

    private void OnVersionSelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_busy) return;
        RestoreButton.IsEnabled = VersionList.SelectedItem is VersionRow && CanEdit();
    }

    private bool CanEdit() => !_busy && !string.IsNullOrWhiteSpace(App.LaunchPath);

    private void SetBusy(bool busy)
    {
        _busy = busy;
        ApplyButton.IsEnabled = !busy && CanEdit();
        RefreshVersionsButton.IsEnabled = !busy && CanEdit();
        RestoreButton.IsEnabled = !busy && VersionList.SelectedItem is VersionRow && CanEdit();
        EnableBox.IsEnabled = !busy && CanEdit();
        OnSettingChanged(this, new RoutedEventArgs());
    }

    private async Task LoadAsync()
    {
        SetBusy(true);
        StatusText.Text = "Contacting BSAFE service…";
        MachineText.Text = "—";
        VersionsText.Text = "—";
        BytesText.Text = "—";
        VersionList.ItemsSource = null;

        var path = App.LaunchPath;
        if (string.IsNullOrWhiteSpace(path))
        {
            StatusText.Text = "No path provided.";
            SetBusy(false);
            return;
        }

        if (Directory.Exists(path))
        {
            StatusText.Text = "LiveGuard is for files, not folders.";
            SetBusy(false);
            return;
        }

        try
        {
            var status = await LocalIpc.RequestAsync(new IpcMessage { Verb = "liveguard_status" });
            if (status.Fields.TryGetValue("adsKeepDefault", out var ak) &&
                int.TryParse(ak, out var ma))
                _machineAdsKeep = ma;

            var machineOn = status.Fields.TryGetValue("enabled", out var en) && en == "1";
            MachineText.Text = machineOn
                ? $"enabled (default keep {_machineAdsKeep})"
                : "disabled. Install BSAFE LiveGuard or set LiveGuardEnabled=1";

            var cfg = new IpcMessage { Verb = "liveguard_get_config" };
            cfg.Fields["path"] = path;
            var resp = await LocalIpc.RequestAsync(cfg);
            var ok = resp.Fields.TryGetValue("ok", out var okv) && okv == "1";
            var msg = resp.Fields.TryGetValue("message", out var m) ? m : "";
            var err = resp.Fields.TryGetValue("errorCode", out var e) ? e : "";

            if (!ok)
            {
                StatusText.Text = string.IsNullOrWhiteSpace(msg) ? "Could not load settings." : msg;
                if (!string.IsNullOrWhiteSpace(err)) StatusText.Text += $" ({err})";
                SetBusy(false);
                return;
            }

            if (resp.Fields.TryGetValue("livePath", out var live) && !string.IsNullOrWhiteSpace(live))
            {
                PathBox.Text = live;
                _canonicalPath = live;
            }

            _loadingUi = true;
            EnableBox.IsChecked = resp.Fields.TryGetValue("tracked", out var tr) && tr == "1";
            AdsKeepBox.Text = AdsOverrideOrDefault(resp);

            VersionsText.Text = resp.Fields.TryGetValue("versionCount", out var vc) ? vc : "0";
            BytesText.Text = FormatSize(resp.Fields.TryGetValue("totalBytes", out var tb) ? tb : "0");
            _loadingUi = false;

            await LoadVersionsAsync(showBusy: false);

            if (machineOn && StatusText.Text.StartsWith("Found ", StringComparison.Ordinal) == false &&
                !StatusText.Text.StartsWith("No local", StringComparison.Ordinal))
            {
                StatusText.Text = "Ready. Change settings and click Apply, or restore a local copy below.";
            }
        }
        catch (IOException ex)
        {
            StatusText.Text =
                "Could not reach the BSAFE agent service. Install and start the BSAFE Agent, then try again.\n" +
                ex.Message;
        }
        catch (Exception ex)
        {
            StatusText.Text = "Unexpected error: " + ex.Message;
        }
        finally
        {
            _loadingUi = false;
            SetBusy(false);
        }
    }

    private async Task LoadVersionsAsync(bool showBusy = true)
    {
        if (!CanEdit()) return;
        if (showBusy) SetBusy(true);
        try
        {
            var path = string.IsNullOrWhiteSpace(_canonicalPath) ? App.LaunchPath : _canonicalPath;
            var req = new IpcMessage { Verb = "liveguard_list_versions" };
            req.Fields["path"] = path;
            var resp = await LocalIpc.RequestAsync(req);
            var ok = resp.Fields.TryGetValue("ok", out var okv) && okv == "1";
            if (!ok)
            {
                var msg = resp.Fields.TryGetValue("message", out var m) ? m : "Could not list copies.";
                var err = resp.Fields.TryGetValue("errorCode", out var e) ? e : "";
                StatusText.Text = msg + (string.IsNullOrWhiteSpace(err) ? "" : $" ({err})");
                VersionList.ItemsSource = null;
                return;
            }

            var rows = ParseVersionBody(resp.Fields.TryGetValue("output", out var body) ? body : "");
            VersionList.ItemsSource = rows;
            if (rows.Count == 0)
                StatusText.Text =
                    "No copies on this file yet. The next time this file is written to disk, LiveGuard will keep the previous save and stamp it with that write's time.";
            else
            {
                StatusText.Text =
                    $"Found {rows.Count} cop{(rows.Count == 1 ? "y" : "ies")} on this file. Restore overwrites the file; the previous content stays in :BSAFE.LiveGuard.";
                VersionList.SelectedIndex = 0;
            }
        }
        catch (Exception ex)
        {
            StatusText.Text = "Could not list copies: " + ex.Message;
        }
        finally
        {
            if (showBusy) SetBusy(false);
        }
    }

    private async void OnRefreshVersionsClick(object sender, RoutedEventArgs e) => await LoadVersionsAsync();

    private async void OnRestoreClick(object sender, RoutedEventArgs e)
    {
        if (VersionList.SelectedItem is not VersionRow row) return;
        var path = string.IsNullOrWhiteSpace(_canonicalPath) ? App.LaunchPath : _canonicalPath;
        var confirm = MessageBox.Show(
            $"Restore {row.Label} ({row.SourceLabel}) over the live file?\n\n{path}\n\nThe current file content will be saved to :BSAFE.LiveGuard.",
            "BSAFE LiveGuard",
            MessageBoxButton.YesNo,
            MessageBoxImage.Warning);
        if (confirm != MessageBoxResult.Yes) return;

        SetBusy(true);
        StatusText.Text = "Restoring…";
        try
        {
            var req = new IpcMessage { Verb = "liveguard_restore" };
            req.Fields["path"] = path;
            req.Fields["kind"] = row.Kind;
            req.Fields["index"] = row.Index.ToString(CultureInfo.InvariantCulture);
            var resp = await LocalIpc.RequestAsync(req);
            var ok = resp.Fields.TryGetValue("ok", out var okv) && okv == "1";
            var msg = resp.Fields.TryGetValue("message", out var m) ? m : "";
            var err = resp.Fields.TryGetValue("errorCode", out var ec) ? ec : "";
            if (!ok)
            {
                StatusText.Text = string.IsNullOrWhiteSpace(msg) ? "Restore failed." : msg;
                if (!string.IsNullOrWhiteSpace(err)) StatusText.Text += $" ({err})";
                return;
            }

            StatusText.Text = $"Restored {row.Label}. Previous content is in :BSAFE.LiveGuard.";
            await LoadAsync();
        }
        catch (Exception ex)
        {
            StatusText.Text = "Restore error: " + ex.Message;
            SetBusy(false);
        }
    }

    private static List<VersionRow> ParseVersionBody(string body)
    {
        var list = new List<VersionRow>();
        if (string.IsNullOrWhiteSpace(body)) return list;
        using var reader = new StringReader(body);
        string? line;
        while ((line = reader.ReadLine()) is not null)
        {
            line = line.Trim();
            if (line.Length == 0) continue;
            try
            {
                using var doc = JsonDocument.Parse(line);
                var root = doc.RootElement;
                var kind = root.TryGetProperty("kind", out var k) ? k.GetString() ?? "staging" : "staging";
                var index = root.TryGetProperty("index", out var ix) && ix.TryGetInt32(out var n) ? n : 0;
                var label = root.TryGetProperty("label", out var lb) ? lb.GetString() ?? "" : "";
                var bytes = root.TryGetProperty("bytes", out var b) && b.TryGetUInt64(out var u) ? u : 0UL;
                var mtimeFt = root.TryGetProperty("mtimeFt", out var mt) && mt.TryGetUInt64(out var ft) ? ft : 0UL;
                list.Add(new VersionRow
                {
                    Kind = kind,
                    Index = index,
                    Label = string.IsNullOrWhiteSpace(label) ? kind + " " + index : label,
                    SourceLabel = kind == "ads" ? "On file" : "Working copy",
                    When = FileTimeToLocalString(mtimeFt),
                    SizeLabel = FormatSize(bytes.ToString(CultureInfo.InvariantCulture))
                });
            }
            catch (JsonException)
            {
                // skip malformed line
            }
        }
        return list;
    }

    private static string FileTimeToLocalString(ulong fileTime)
    {
        if (fileTime == 0) return "(unknown time)";
        try
        {
            var dt = DateTime.FromFileTimeUtc((long)fileTime).ToLocalTime();
            return dt.ToString("yyyy-MM-dd HH:mm:ss", CultureInfo.CurrentCulture);
        }
        catch
        {
            return "(unknown time)";
        }
    }

    private string AdsOverrideOrDefault(IpcMessage resp)
    {
        if (resp.Fields.TryGetValue("adsKeepOverride", out var ov) &&
            int.TryParse(ov, out var o))
        {
            if (o == -1) return "0";
            if (o > 0) return o.ToString(CultureInfo.InvariantCulture);
        }
        if (resp.Fields.TryGetValue("adsKeep", out var ef) &&
            int.TryParse(ef, out var e))
            return e.ToString(CultureInfo.InvariantCulture);
        return _machineAdsKeep.ToString(CultureInfo.InvariantCulture);
    }

    private static string FormatSize(string raw)
    {
        if (!ulong.TryParse(raw, out var bytes)) return raw;
        if (bytes < 1024) return bytes + " B";
        if (bytes < 1024UL * 1024) return (bytes / 1024) + " KB";
        if (bytes < 1024UL * 1024 * 1024) return $"{bytes / (1024.0 * 1024.0):0.0} MB";
        return $"{bytes / (1024.0 * 1024.0 * 1024.0):0.00} GB";
    }

    private async void OnApplyClick(object sender, RoutedEventArgs e)
    {
        if (!TryReadSettings(out var tracked, out var adsKeep, out var parseErr))
        {
            StatusText.Text = parseErr;
            return;
        }

        SetBusy(true);
        StatusText.Text = "Saving…";
        try
        {
            var path = string.IsNullOrWhiteSpace(_canonicalPath) ? App.LaunchPath : _canonicalPath;
            var req = new IpcMessage { Verb = "liveguard_configure" };
            req.Fields["path"] = path;
            req.Fields["tracked"] = tracked ? "1" : "0";
            req.Fields["adsKeep"] = adsKeep.ToString(CultureInfo.InvariantCulture);
            req.Fields["seed"] = tracked ? "1" : "0";
            req.Fields["purge"] = tracked ? "0" : "1";

            var resp = await LocalIpc.RequestAsync(req);
            var ok = resp.Fields.TryGetValue("ok", out var okv) && okv == "1";
            var msg = resp.Fields.TryGetValue("message", out var m) ? m : "";
            var err = resp.Fields.TryGetValue("errorCode", out var ec) ? ec : "";
            if (!ok)
            {
                StatusText.Text = string.IsNullOrWhiteSpace(msg) ? "Apply failed." : msg;
                if (!string.IsNullOrWhiteSpace(err)) StatusText.Text += $" ({err})";
                return;
            }

            StatusText.Text = tracked
                ? "LiveGuard enabled for this file."
                : "LiveGuard disabled for this file (local copies purged).";
            if (resp.Fields.TryGetValue("versionCount", out var vc)) VersionsText.Text = vc;
            if (resp.Fields.TryGetValue("totalBytes", out var tb)) BytesText.Text = FormatSize(tb);
            await LoadVersionsAsync(showBusy: false);
        }
        catch (Exception ex)
        {
            StatusText.Text = "Apply error: " + ex.Message;
        }
        finally
        {
            SetBusy(false);
        }
    }

    private bool TryReadSettings(out bool tracked, out int adsKeep, out string err)
    {
        tracked = EnableBox.IsChecked == true;
        adsKeep = 0;
        err = "";
        if (!int.TryParse(AdsKeepBox.Text.Trim(), NumberStyles.Integer, CultureInfo.InvariantCulture, out adsKeep) ||
            adsKeep < 0 || adsKeep > 5)
        {
            err = "Keep previous versions must be 0-5 (0 = machine default).";
            return false;
        }
        return true;
    }

    private sealed class VersionRow
    {
        public string Kind { get; init; } = "";
        public int Index { get; init; }
        public string Label { get; init; } = "";
        public string SourceLabel { get; init; } = "";
        public string When { get; init; } = "";
        public string SizeLabel { get; init; } = "";
    }
}

