using System.Collections.ObjectModel;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Data;
using System.Windows.Input;
using System.Windows.Forms;

namespace bsafe_ui;

public sealed partial class SnapshotBrowserWindow : Window
{
    public record BrowserItem(string Name, string Path, bool IsDir, string SizeText, string Modified);

    private readonly string _exePath;
    private readonly string _repo;
    private readonly string _manifest;
    private readonly string _destinationArg;
    private readonly string _uncConnectArg;
    private readonly string _passwordArg;
    private readonly string _encryptPassword;
    private readonly ObservableCollection<BrowserItem> _items = new();
    private readonly ICollectionView _listViewSource;
    private string _currentPath = "\\";

    public SnapshotBrowserWindow(string exePath, string repo, string manifest, string? destination = null, string? encryptPassword = null,
        string? uncUser = null, string? uncPassword = null)
    {
        _exePath = exePath;
        _repo = repo;
        _manifest = manifest;
        _destinationArg = string.IsNullOrWhiteSpace(destination) ? "" : $" --destination \"{Escape(destination)}\"";
        _uncConnectArg = "";
        if (!string.IsNullOrWhiteSpace(uncUser) && TryGetUncShareRoot(repo, out var shr))
            _uncConnectArg = $" --connect \"{Escape(shr)}\" --user \"{Escape(uncUser)}\" --pass \"{Escape(uncPassword ?? "")}\"";
        _encryptPassword = encryptPassword ?? "";
        _passwordArg = string.IsNullOrWhiteSpace(_encryptPassword) ? "" : " --password stdin";
        InitializeComponent();
        _listViewSource = CollectionViewSource.GetDefaultView(_items);
        _listViewSource.Filter = o => FilterItem((BrowserItem)o);
        _listView.ItemsSource = _listViewSource;
        _pathBox.Text = _currentPath;
        _filterBox.TextChanged += (_, _) => _listViewSource.Refresh();
        Loaded += (_, _) => _ = LoadDirectoryAsync(_currentPath);
    }

    private bool FilterItem(BrowserItem item)
    {
        var filter = (_filterBox?.Text ?? "").Trim();
        if (string.IsNullOrEmpty(filter)) return true;
        return item.Name.Contains(filter, StringComparison.OrdinalIgnoreCase);
    }

    /// <summary>Normalize path to single backslashes (avoids \\ when browsing deeper).</summary>
    private static string NormalizePath(string path)
    {
        if (string.IsNullOrEmpty(path)) return "\\";
        var sb = new System.Text.StringBuilder(path.Length);
        var lastWasSlash = false;
        for (int i = 0; i < path.Length; i++)
        {
            var c = path[i];
            if (c == '\\' || c == '/')
            {
                if (!lastWasSlash) sb.Append('\\');
                lastWasSlash = true;
            }
            else
            {
                sb.Append(c);
                lastWasSlash = false;
            }
        }
        var s = sb.ToString().TrimEnd('\\');
        return string.IsNullOrEmpty(s) ? "\\" : s;
    }

    private static string Escape(string s)
    {
        return s.Replace("\"", "\\\"");
    }

    private async Task SendRepoPasswordIfNeededAsync(Process proc)
    {
        if (string.IsNullOrWhiteSpace(_encryptPassword)) return;
        await proc.StandardInput.WriteLineAsync(_encryptPassword);
        proc.StandardInput.Close();
    }

    private static bool TryGetUncShareRoot(string repo, out string shareRoot)
    {
        shareRoot = "";
        var t = repo.Trim().TrimEnd('\\', '/');
        if (t.Length < 3 || !t.StartsWith(@"\\", StringComparison.OrdinalIgnoreCase)) return false;
        var slash1 = t.IndexOf('\\', 2);
        if (slash1 < 0) return false;
        var slash2 = t.IndexOf('\\', slash1 + 1);
        if (slash2 < 0)
        {
            shareRoot = t;
            return true;
        }

        shareRoot = t[..slash2];
        return true;
    }

    /// <summary>Escape path for use inside quoted Process arguments so Windows command-line parsing receives the intended value (e.g. one backslash for root).</summary>
    private static string EscapePathForProcess(string path)
    {
        return Escape(path).Replace("\\", "\\\\");
    }

    private async Task LoadDirectoryAsync(string path)
    {
        _statusText.Text = "Loading...";
        _items.Clear();
        try
        {
            var pathArg = string.IsNullOrEmpty(path) || path == "\\" ? "\\" : NormalizePath(path);
            var args = $"browse --repo \"{Escape(_repo)}\"{_destinationArg}{_uncConnectArg} --manifest \"{Escape(_manifest)}\" --path \"{EscapePathForProcess(pathArg)}\" --list-dir";
            var psi = new ProcessStartInfo
            {
                FileName = _exePath,
                Arguments = args,
                UseShellExecute = false,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                CreateNoWindow = true,
                WorkingDirectory = Path.GetDirectoryName(_exePath) ?? Environment.CurrentDirectory
            };
            using var proc = Process.Start(psi);
            if (proc == null)
            {
                _statusText.Text = "Failed to start BSAFE.";
                return;
            }
            var output = await proc.StandardOutput.ReadToEndAsync();
            await proc.WaitForExitAsync();
            if (proc.ExitCode != 0)
            {
                var err = await proc.StandardError.ReadToEndAsync();
                _statusText.Text = "Error: " + (string.IsNullOrWhiteSpace(err) ? "exit " + proc.ExitCode : err.Trim());
                return;
            }
            var lines = output.Replace("\r", "").Split('\n', StringSplitOptions.RemoveEmptyEntries);
            foreach (var line in lines)
            {
                if (!line.StartsWith("DIR\t", StringComparison.Ordinal)) continue;
                var parts = line.Split('\t');
                if (parts.Length < 6) continue;
                var name = parts[1];
                var itemPath = NormalizePath(parts[2]);
                var isDir = parts[3] == "1";
                var sizeText = isDir ? "<DIR>" : FormatSize(long.TryParse(parts[4], out var sz) ? sz : 0);
                var modified = parts[5];
                _items.Add(new BrowserItem(name, itemPath, isDir, sizeText, modified));
            }
            _pathBox.Text = _currentPath;
            _backBtn.IsEnabled = _currentPath.Length > 1;
            _listViewSource.Refresh();
            var filter = _filterBox?.Text?.Trim() ?? "";
            if (string.IsNullOrEmpty(filter))
                _statusText.Text = _items.Count + " items";
            else
            {
                var visible = 0;
                foreach (BrowserItem _ in _listViewSource) visible++;
                _statusText.Text = visible + " of " + _items.Count + " items (filtered)";
            }
        }
        catch (Exception ex)
        {
            _statusText.Text = "Error: " + ex.Message;
        }
    }

    private static string FormatSize(long bytes)
    {
        if (bytes < 1024) return bytes + " B";
        if (bytes < 1024 * 1024) return (bytes / 1024) + " KB";
        if (bytes < 1024L * 1024 * 1024) return (bytes / (1024 * 1024)) + " MB";
        return (bytes / (1024L * 1024 * 1024)) + " GB";
    }

    private void _backBtn_Click(object sender, RoutedEventArgs e)
    {
        if (_currentPath.Length <= 1) return;
        var idx = _currentPath.TrimEnd('\\').LastIndexOf('\\');
        var parent = idx <= 0 ? "\\" : _currentPath[..idx];
        if (parent.Length == 0) parent = "\\";
        _currentPath = NormalizePath(parent);
        LoadDirectoryAsync(_currentPath)
            .FireAndForget("snapshot browser navigate to parent dir");
    }

    private async void _listView_MouseDoubleClick(object sender, MouseButtonEventArgs e)
    {
        if (_listView.SelectedItem is not BrowserItem item) return;
        if (item.IsDir)
        {
            _currentPath = NormalizePath(item.Path);
            await LoadDirectoryAsync(_currentPath);
            return;
        }
        var tempDir = Path.Combine(Path.GetTempPath(), "BSAFE_browser");
        Directory.CreateDirectory(tempDir);
        var safeName = Path.GetFileName(item.Path) ?? "file";
        foreach (var c in Path.GetInvalidFileNameChars())
            safeName = safeName.Replace(c, '_');
        var tempPath = Path.Combine(tempDir, safeName);
        try
        {
            _statusText.Text = "Extracting...";
            var pathArg = EscapePathForProcess(NormalizePath(item.Path));
            var outArg = EscapePathForProcess(tempPath);
            var args = $"get --repo \"{Escape(_repo)}\"{_destinationArg}{_uncConnectArg}{_passwordArg} --manifest \"{Escape(_manifest)}\" --path \"{pathArg}\" --out \"{outArg}\"";
            var psi = new ProcessStartInfo
            {
                FileName = _exePath,
                Arguments = args,
                UseShellExecute = false,
                RedirectStandardInput = !string.IsNullOrWhiteSpace(_encryptPassword),
                RedirectStandardError = true,
                CreateNoWindow = true,
                WorkingDirectory = Path.GetDirectoryName(_exePath) ?? Environment.CurrentDirectory
            };
            using var proc = Process.Start(psi);
            if (proc == null) { _statusText.Text = "Failed to start extract."; return; }
            await SendRepoPasswordIfNeededAsync(proc);
            var stderr = await proc.StandardError.ReadToEndAsync();
            await proc.WaitForExitAsync();
            if (proc.ExitCode != 0)
            {
                var err = (stderr ?? "").Trim();
                var firstLine = string.IsNullOrEmpty(err) ? "Exit code " + proc.ExitCode : err.Split('\n')[0].Trim();
                _statusText.Text = "Extract failed: " + firstLine;
                return;
            }
            Process.Start(new ProcessStartInfo(tempPath) { UseShellExecute = true });
            _statusText.Text = "Opened " + item.Name;
        }
        catch (Exception ex)
        {
            _statusText.Text = "Error: " + ex.Message;
        }
    }

    private async void _saveToFolderBtn_Click(object sender, RoutedEventArgs e)
    {
        var selected = _listView.SelectedItems.Cast<BrowserItem>().ToList();
        if (selected.Count == 0)
        {
            _statusText.Text = "Select files or folders, then click Save.";
            return;
        }

        using var dlg = new FolderBrowserDialog
        {
            Description = "Select folder to save to",
            UseDescriptionForTitle = true
        };
        if (dlg.ShowDialog() != System.Windows.Forms.DialogResult.OK) return;
        var folder = dlg.SelectedPath;
        if (string.IsNullOrEmpty(folder) || !Directory.Exists(folder))
        {
            _statusText.Text = "Invalid folder.";
            return;
        }

        _saveToFolderBtn.IsEnabled = false;

        var filesToSave = new List<(string ntfsPath, string destPath)>();
        foreach (var item in selected)
        {
            if (!item.IsDir)
            {
                var fileName = Path.GetFileName(NormalizePath(item.Path).Replace('/', '\\')) ?? item.Name;
                filesToSave.Add((NormalizePath(item.Path), Path.Combine(folder, fileName)));
            }
            else
            {
                _statusText.Text = $"Listing folder {item.Name}...";
                var children = await ListAllFilesRecursiveAsync(NormalizePath(item.Path));
                var dirPrefix = NormalizePath(item.Path);
                foreach (var child in children)
                {
                    var relative = NormalizePath(child.Path);
                    if (relative.StartsWith(dirPrefix, StringComparison.OrdinalIgnoreCase))
                        relative = relative.Substring(dirPrefix.Length);
                    relative = relative.TrimStart('\\', '/').Replace('/', Path.DirectorySeparatorChar);
                    var destPath = Path.Combine(folder, item.Name, relative);
                    filesToSave.Add((NormalizePath(child.Path), destPath));
                }
            }
        }

        if (filesToSave.Count == 0)
        {
            _statusText.Text = "No files to save (selected folders may be empty).";
            _saveToFolderBtn.IsEnabled = true;
            return;
        }

        _statusText.Text = $"Saving {filesToSave.Count} file(s)...";
        try
        {
            var saved = 0;
            string? lastError = null;
            foreach (var (ntfsPath, destPath) in filesToSave)
            {
                var destDir = Path.GetDirectoryName(destPath);
                if (!string.IsNullOrEmpty(destDir))
                    Directory.CreateDirectory(destDir);
                var pathArg = EscapePathForProcess(ntfsPath);
                var outArg = EscapePathForProcess(destPath.TrimEnd('\\', '/'));
                var args = $"get --repo \"{Escape(_repo)}\"{_destinationArg}{_uncConnectArg}{_passwordArg} --manifest \"{Escape(_manifest)}\" --path \"{pathArg}\" --out \"{outArg}\"";
                var psi = new ProcessStartInfo
                {
                    FileName = _exePath,
                    Arguments = args,
                    UseShellExecute = false,
                    RedirectStandardInput = !string.IsNullOrWhiteSpace(_encryptPassword),
                    RedirectStandardError = true,
                    CreateNoWindow = true,
                    WorkingDirectory = Path.GetDirectoryName(_exePath) ?? Environment.CurrentDirectory
                };
                using var proc = Process.Start(psi);
                if (proc == null) { lastError = "Failed to start process"; continue; }
                await SendRepoPasswordIfNeededAsync(proc);
                var stderr = await proc.StandardError.ReadToEndAsync();
                await proc.WaitForExitAsync();
                if (proc.ExitCode == 0)
                    saved++;
                else
                    lastError = (stderr ?? "").Trim().Split('\n')[0].Trim();
            }
            if (saved == filesToSave.Count)
                _statusText.Text = $"Saved {saved} file(s) to {folder}";
            else if (saved > 0)
                _statusText.Text = $"Saved {saved} of {filesToSave.Count} file(s). Last error: {lastError ?? "unknown"}";
            else
                _statusText.Text = string.IsNullOrEmpty(lastError) ? $"Saved 0 of {filesToSave.Count} file(s)." : $"Save failed: {lastError}";
        }
        catch (Exception ex)
        {
            _statusText.Text = "Error: " + ex.Message;
        }
        finally
        {
            _saveToFolderBtn.IsEnabled = true;
        }
    }

    private async Task<List<BrowserItem>> ListAllFilesRecursiveAsync(string dirPath)
    {
        var result = new List<BrowserItem>();
        var queue = new Queue<string>();
        queue.Enqueue(dirPath);
        while (queue.Count > 0)
        {
            var current = queue.Dequeue();
            var pathArg = string.IsNullOrEmpty(current) || current == "\\" ? "\\" : NormalizePath(current);
            var args = $"browse --repo \"{Escape(_repo)}\"{_destinationArg}{_uncConnectArg} --manifest \"{Escape(_manifest)}\" --path \"{EscapePathForProcess(pathArg)}\" --list-dir";
            var psi = new ProcessStartInfo
            {
                FileName = _exePath,
                Arguments = args,
                UseShellExecute = false,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                CreateNoWindow = true,
                WorkingDirectory = Path.GetDirectoryName(_exePath) ?? Environment.CurrentDirectory
            };
            using var proc = Process.Start(psi);
            if (proc == null) continue;
            var output = await proc.StandardOutput.ReadToEndAsync();
            await proc.WaitForExitAsync();
            if (proc.ExitCode != 0) continue;
            var lines = output.Replace("\r", "").Split('\n', StringSplitOptions.RemoveEmptyEntries);
            foreach (var line in lines)
            {
                if (!line.StartsWith("DIR\t", StringComparison.Ordinal)) continue;
                var parts = line.Split('\t');
                if (parts.Length < 6) continue;
                var name = parts[1];
                var itemPath = NormalizePath(parts[2]);
                var isDir = parts[3] == "1";
                if (isDir)
                    queue.Enqueue(itemPath);
                else
                    result.Add(new BrowserItem(name, itemPath, isDir, "", ""));
            }
        }
        return result;
    }
}
