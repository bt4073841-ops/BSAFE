using System.IO;
using System.Text.Json;
using System.Windows;
using System.Windows.Controls;
using Microsoft.Win32;

namespace BsafeFlashback;

public partial class MainWindow : Window
{
    private sealed class SnapshotRow
    {
        public string Repo { get; init; } = "";
        public string Manifest { get; init; } = "";
        public string Ts { get; init; } = "";
        public string When { get; init; } = "";
        public ulong Size { get; init; }
        public string SizeLabel { get; init; } = "";
        public string NtfsPath { get; init; } = "";
    }

    private string _canonicalPath = "";
    private string _ntfsPath = "";
    private bool _isFile = false;
    private bool _busy;

    public MainWindow()
    {
        InitializeComponent();
        PathBox.Text = string.IsNullOrWhiteSpace(App.LaunchPath)
            ? "(no path — right-click a file in Explorer, or pass a path on the command line)"
            : App.LaunchPath;
        Loaded += async (_, _) => await LoadAsync();
    }

    private async void OnRefreshClick(object sender, RoutedEventArgs e) => await LoadAsync();

    private void OnCloseClick(object sender, RoutedEventArgs e) => Close();

    private void OnSnapshotSelectionChanged(object sender, SelectionChangedEventArgs e)
        => UpdateActionButtons();

    private async void OnRestoreClick(object sender, RoutedEventArgs e)
    {
        if (SnapshotList.SelectedItem is not SnapshotRow row) return;
        var dest = string.IsNullOrWhiteSpace(_canonicalPath) ? App.LaunchPath : _canonicalPath;
        var confirm = MessageBox.Show(
            this,
            "Overwrite the live file with the selected backup version?\n\n" + dest,
            "BSAFE Flashback",
            MessageBoxButton.YesNo,
            MessageBoxImage.Warning);
        if (confirm != MessageBoxResult.Yes) return;
        await RunGetAsync(row, dest, overwrite: true);
    }

    private async void OnSaveAsClick(object sender, RoutedEventArgs e)
    {
        if (SnapshotList.SelectedItem is not SnapshotRow row) return;
        var dlg = new SaveFileDialog
        {
            Title = "Save recovered file as",
            FileName = Path.GetFileName(string.IsNullOrWhiteSpace(_canonicalPath) ? App.LaunchPath : _canonicalPath),
            OverwritePrompt = true
        };
        if (dlg.ShowDialog(this) != true) return;
        await RunGetAsync(row, dlg.FileName, overwrite: true);
    }

    private void SetBusy(bool busy)
    {
        _busy = busy;
        RefreshButton.IsEnabled = !busy && !string.IsNullOrWhiteSpace(App.LaunchPath);
        UpdateActionButtons();
    }

    private void UpdateActionButtons()
    {
        var hasSel = !_busy && _isFile && SnapshotList.SelectedItem is SnapshotRow;
        RestoreButton.IsEnabled = hasSel;
        SaveAsButton.IsEnabled = hasSel;
    }

    private async Task LoadAsync()
    {
        SetBusy(true);
        SnapshotList.ItemsSource = null;
        StatusText.Text = "Contacting BSAFE service…";
        NtfsText.Text = "—";
        ExistsText.Text = "—";
        AccessText.Text = "—";
        _isFile = false;
        _canonicalPath = "";
        _ntfsPath = "";

        var path = App.LaunchPath;
        if (string.IsNullOrWhiteSpace(path))
        {
            StatusText.Text = "No path provided.";
            AccessText.Text = "n/a";
            SetBusy(false);
            return;
        }

        try
        {
            var probe = new IpcMessage { Verb = "recover_self_probe" };
            probe.Fields["path"] = path;
            var resp = await LocalIpc.RequestAsync(probe);
            var ok = resp.Fields.TryGetValue("ok", out var okv) && okv == "1";
            var msg = resp.Fields.TryGetValue("message", out var m) ? m : "";
            var err = resp.Fields.TryGetValue("errorCode", out var e) ? e : "";

            if (!ok)
            {
                StatusText.Text = string.IsNullOrWhiteSpace(msg) ? "Probe failed." : msg;
                if (!string.IsNullOrWhiteSpace(err)) StatusText.Text += $" ({err})";
                AccessText.Text = "denied";
                SetBusy(false);
                return;
            }

            AccessText.Text = "allowed";
            if (resp.Fields.TryGetValue("ntfsPath", out var ntfs))
            {
                NtfsText.Text = ntfs;
                _ntfsPath = ntfs;
            }
            if (resp.Fields.TryGetValue("targetExists", out var ex))
                ExistsText.Text = ex == "1" ? "yes" : "no (create-in-parent)";
            if (resp.Fields.TryGetValue("canonicalPath", out var canon) && !string.IsNullOrWhiteSpace(canon))
            {
                PathBox.Text = canon;
                _canonicalPath = canon;
            }

            var live = string.IsNullOrWhiteSpace(_canonicalPath) ? path : _canonicalPath;
            _isFile = !(Directory.Exists(live));
            if (!_isFile && File.Exists(live)) _isFile = true;
            if (Directory.Exists(live))
            {
                _isFile = false;
                StatusText.Text =
                    "Folder recover is not supported in this Flashback release. Right-click a file, or use Agent Recover.";
                SetBusy(false);
                return;
            }

            StatusText.Text = "Loading previous versions from the BSAFE service…";
            await LoadSnapshotsAsync(live);
        }
        catch (IOException ex)
        {
            StatusText.Text =
                "Could not reach the BSAFE agent service. Install and start the BSAFE Agent, then try again.\n" +
                ex.Message;
            AccessText.Text = "unavailable";
        }
        catch (Exception ex)
        {
            StatusText.Text = "Unexpected error: " + ex.Message;
            AccessText.Text = "error";
        }
        finally
        {
            SetBusy(false);
        }
    }

    private async Task LoadSnapshotsAsync(string livePath)
    {
        var req = new IpcMessage { Verb = "recover_self_list" };
        req.Fields["path"] = livePath;
        var resp = await LocalIpc.RequestAsync(req, TimeSpan.FromSeconds(90));
        var ok = resp.Fields.TryGetValue("ok", out var okv) && okv == "1";
        var msg = resp.Fields.TryGetValue("message", out var m) ? m : "";
        var err = resp.Fields.TryGetValue("errorCode", out var e) ? e : "";

        if (!ok)
        {
            if (err == "error.recover.not_in_backup")
                StatusText.Text = "No backed-up versions of this file were found.";
            else if (err == "error.repo.busy")
                StatusText.Text = "Backup is in progress. Try Refresh in a moment.";
            else if (err == "error.recover.not_a_file")
                StatusText.Text = msg;
            else
                StatusText.Text = string.IsNullOrWhiteSpace(msg) ? "Could not list versions." : msg;
            if (!string.IsNullOrWhiteSpace(err) && err != "error.recover.not_in_backup")
                StatusText.Text += $" ({err})";
            return;
        }

        var rows = ParseSnapshotBody(resp.Fields.TryGetValue("output", out var body) ? body : "");
        SnapshotList.ItemsSource = rows;
        if (rows.Count == 0)
            StatusText.Text = "No backed-up versions of this file were found.";
        else
        {
            StatusText.Text = $"Found {rows.Count} version(s). Select one to restore or save as.";
            SnapshotList.SelectedIndex = 0;
        }
    }

    private static List<SnapshotRow> ParseSnapshotBody(string body)
    {
        var list = new List<SnapshotRow>();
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
                var ts = root.TryGetProperty("ts", out var tsEl) ? tsEl.GetString() ?? "" : "";
                var size = root.TryGetProperty("size", out var szEl) && szEl.TryGetUInt64(out var u) ? u : 0UL;
                list.Add(new SnapshotRow
                {
                    Repo = root.TryGetProperty("repo", out var r) ? r.GetString() ?? "" : "",
                    Manifest = root.TryGetProperty("manifest", out var m) ? m.GetString() ?? "" : "",
                    Ts = ts,
                    When = PrettyTs(ts),
                    Size = size,
                    SizeLabel = FormatSize(size),
                    NtfsPath = root.TryGetProperty("ntfsPath", out var n) ? n.GetString() ?? "" : ""
                });
            }
            catch (JsonException)
            {
                // skip malformed line
            }
        }
        return list;
    }

    private static string PrettyTs(string ts)
    {
        if (ts.Length >= 19 && ts[10] == 'T')
        {
            // 2026-02-16T22-49-32Z → 2026-02-16 22:49:32
            return ts.Substring(0, 10) + " " + ts[11] + ts[12] + ":" + ts[14] + ts[15] + ":" + ts[17] + ts[18];
        }
        return string.IsNullOrWhiteSpace(ts) ? "(unknown time)" : ts;
    }

    private static string FormatSize(ulong bytes)
    {
        if (bytes < 1024) return bytes + " B";
        if (bytes < 1024UL * 1024) return (bytes / 1024) + " KB";
        if (bytes < 1024UL * 1024 * 1024) return $"{bytes / (1024.0 * 1024.0):0.0} MB";
        return $"{bytes / (1024.0 * 1024.0 * 1024.0):0.00} GB";
    }

    private async Task RunGetAsync(SnapshotRow row, string dest, bool overwrite)
    {
        SetBusy(true);
        StatusText.Text = "Restoring…";
        try
        {
            var live = string.IsNullOrWhiteSpace(_canonicalPath) ? App.LaunchPath : _canonicalPath;
            var req = new IpcMessage { Verb = "recover_self_get" };
            req.Fields["path"] = live;
            req.Fields["repo"] = row.Repo;
            req.Fields["manifest"] = row.Manifest;
            req.Fields["dest"] = dest;
            req.Fields["overwrite"] = overwrite ? "1" : "0";
            var resp = await LocalIpc.RequestAsync(req, TimeSpan.FromSeconds(30));
            var ok = resp.Fields.TryGetValue("ok", out var okv) && okv == "1";
            if (!ok)
            {
                var msg = resp.Fields.TryGetValue("message", out var m) ? m : "Restore failed.";
                var err = resp.Fields.TryGetValue("errorCode", out var e) ? e : "";
                StatusText.Text = msg + (string.IsNullOrWhiteSpace(err) ? "" : $" ({err})");
                return;
            }
            if (!resp.Fields.TryGetValue("jobId", out var jobId) || string.IsNullOrWhiteSpace(jobId))
            {
                StatusText.Text = "Service did not return a job id.";
                return;
            }

            for (var i = 0; i < 600; i++)
            {
                await Task.Delay(500);
                var st = new IpcMessage { Verb = "recover_self_job_status" };
                st.Fields["jobId"] = jobId;
                var jr = await LocalIpc.RequestAsync(st);
                if (!(jr.Fields.TryGetValue("ok", out var jok) && jok == "1"))
                {
                    StatusText.Text = jr.Fields.TryGetValue("message", out var jm) ? jm : "Job status failed.";
                    return;
                }
                var state = jr.Fields.TryGetValue("state", out var s) ? s : "";
                if (state == "succeeded")
                {
                    StatusText.Text = "Restored successfully to:\n" + dest;
                    MessageBox.Show(this, "File restored.\n\n" + dest, "BSAFE Flashback",
                        MessageBoxButton.OK, MessageBoxImage.Information);
                    return;
                }
                if (state == "failed" || state == "cancelled")
                {
                    var jmsg = jr.Fields.TryGetValue("message", out var jm2) ? jm2 : state;
                    var jerr = jr.Fields.TryGetValue("errorCode", out var je) ? je : "";
                    StatusText.Text = jmsg + (string.IsNullOrWhiteSpace(jerr) ? "" : $" ({jerr})");
                    return;
                }
                StatusText.Text = "Restoring… (" + state + ")";
            }
            StatusText.Text = "Restore is still running; check again later.";
        }
        catch (Exception ex)
        {
            StatusText.Text = "Restore error: " + ex.Message;
        }
        finally
        {
            SetBusy(false);
        }
    }
}
