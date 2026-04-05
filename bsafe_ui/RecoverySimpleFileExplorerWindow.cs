#if BSAFE_RECOVERY_MEDIA
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using Button = System.Windows.Controls.Button;
using ComboBox = System.Windows.Controls.ComboBox;
using ListBox = System.Windows.Controls.ListBox;
using Orientation = System.Windows.Controls.Orientation;
using TextBox = System.Windows.Controls.TextBox;

namespace bsafe_ui;

/// <summary>
/// Minimal folder browser for WinPE: standard Windows Explorer is usually missing or non-functional.
/// </summary>
public sealed class RecoverySimpleFileExplorerWindow : Window
{
    private readonly TextBox _pathBox;
    private readonly ListBox _list;
    private readonly TextBlock _status;
    private readonly ComboBox _driveCombo;
    private bool _suppressDriveChange;
    private string _current = "";

    public RecoverySimpleFileExplorerWindow(string? initialDirectory)
    {
        Title = "Browse files & folders";
        Width = 720;
        Height = 520;
        MinWidth = 480;
        MinHeight = 360;
        Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 16, 18, 36));
        WindowStartupLocation = WindowStartupLocation.CenterOwner;

        var root = new DockPanel { Margin = new Thickness(12) };

        var toolRow = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 0, 0, 8) };
        toolRow.Children.Add(MkBtn("Up", (_, _) => GoUp()));
        toolRow.Children.Add(MkBtn("Refresh", (_, _) => RefreshList()));
        toolRow.Children.Add(MkBtn("Copy path", (_, _) => CopyPath()));
        toolRow.Children.Add(MkBtn("Open in Command Prompt", (_, _) => OpenCmdHere()));
        toolRow.Children.Add(MkBtn("Try Windows Explorer", (_, _) => TryWindowsShellExplorer()));
        toolRow.Children.Add(MkBtn("Close", (_, _) => Close()));

        var driveRow = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 0, 0, 8) };
        driveRow.Children.Add(new TextBlock
        {
            Text = "Drive:",
            VerticalAlignment = VerticalAlignment.Center,
            Margin = new Thickness(0, 0, 8, 0),
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(200, 180, 190, 215)),
            FontSize = 12
        });
        _driveCombo = new ComboBox { MinWidth = 220, IsEditable = false };
        foreach (var d in DriveInfo.GetDrives().OrderBy(x => x.Name))
        {
            try
            {
                if (!d.IsReady) continue;
                _driveCombo.Items.Add(d.RootDirectory.FullName.TrimEnd('\\'));
            }
            catch
            {
                /* ignore */
            }
        }

        _driveCombo.SelectionChanged += (_, _) =>
        {
            if (_suppressDriveChange) return;
            if (_driveCombo.SelectedItem is string s && Directory.Exists(s))
                NavigateTo(s, saveHistory: true);
        };
        driveRow.Children.Add(_driveCombo);

        _pathBox = new TextBox
        {
            FontSize = 13,
            Margin = new Thickness(0, 0, 0, 8),
            Padding = new Thickness(8, 6, 8, 6),
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 240, 244, 248)),
            Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 18, 20, 40)),
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(50, 70, 82, 150))
        };
        var goRow = new StackPanel { Orientation = Orientation.Horizontal, Margin = new Thickness(0, 0, 0, 8) };
        goRow.Children.Add(_pathBox);
        var goBtn = MkBtn("Go", (_, _) => TryNavigateToTypedPath());
        goBtn.Margin = new Thickness(8, 0, 0, 0);
        goRow.Children.Add(goBtn);

        _list = new ListBox
        {
            Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 14, 16, 32)),
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(60, 60, 80, 140)),
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 220, 225, 240)),
            FontSize = 13
        };
        _list.MouseDoubleClick += (_, e) =>
        {
            if (TryGetFsRow(e.OriginalSource as DependencyObject, out var row) && row != null)
                ActivateRow(row);
        };
        _list.KeyDown += (_, e) =>
        {
            if (e.Key == Key.Enter && _list.SelectedItem is FsRow row)
                ActivateRow(row);
        };

        _status = new TextBlock
        {
            Margin = new Thickness(0, 8, 0, 0),
            FontSize = 11,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(160, 140, 150, 175)),
            TextWrapping = TextWrapping.Wrap
        };

        var topStack = new StackPanel();
        topStack.Children.Add(toolRow);
        topStack.Children.Add(driveRow);
        topStack.Children.Add(goRow);
        DockPanel.SetDock(topStack, Dock.Top);
        root.Children.Add(topStack);

        DockPanel.SetDock(_status, Dock.Bottom);
        root.Children.Add(_status);

        root.Children.Add(_list);

        Content = root;

        Loaded += (_, _) =>
        {
            var start = PickStartPath(initialDirectory);
            _suppressDriveChange = true;
            try
            {
                if (_driveCombo.Items.Count > 0)
                {
                    var picked = -1;
                    var startRoot = Path.GetPathRoot(start)?.TrimEnd('\\') ?? "";
                    for (var i = 0; i < _driveCombo.Items.Count; i++)
                    {
                        var root = ((string)_driveCombo.Items[i]!).TrimEnd('\\');
                        if (string.Equals(root, startRoot, StringComparison.OrdinalIgnoreCase)
                            || start.StartsWith(root + "\\", StringComparison.OrdinalIgnoreCase)
                            || string.Equals(root, start.TrimEnd('\\'), StringComparison.OrdinalIgnoreCase))
                        {
                            picked = i;
                            break;
                        }
                    }

                    _driveCombo.SelectedIndex = picked >= 0 ? picked : 0;
                }
            }
            finally
            {
                _suppressDriveChange = false;
            }

            NavigateTo(start, saveHistory: false);
        };
    }

    private static string PickStartPath(string? initialDirectory)
    {
        try
        {
            if (!string.IsNullOrWhiteSpace(initialDirectory) && Directory.Exists(initialDirectory))
                return Path.GetFullPath(initialDirectory);
        }
        catch
        {
            /* fall through */
        }

        foreach (var d in DriveInfo.GetDrives())
        {
            try
            {
                if (d.IsReady && Directory.Exists(d.RootDirectory.FullName))
                    return Path.GetFullPath(d.RootDirectory.FullName);
            }
            catch
            {
                /* next */
            }
        }

        return Environment.GetFolderPath(Environment.SpecialFolder.System);
    }

    private static Button MkBtn(string text, RoutedEventHandler click)
    {
        var b = new Button
        {
            Content = text,
            Padding = new Thickness(10, 5, 10, 5),
            Margin = new Thickness(0, 0, 6, 0),
            FontSize = 12,
            Background = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 30, 34, 60)),
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(48, 75, 88, 155)),
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(230, 195, 205, 225)),
            BorderThickness = new Thickness(1),
            Cursor = System.Windows.Input.Cursors.Hand
        };
        b.Click += click;
        return b;
    }

    private void TryNavigateToTypedPath()
    {
        var raw = _pathBox.Text?.Trim() ?? "";
        if (raw.Length == 0) return;
        try
        {
            var full = Path.GetFullPath(raw);
            if (Directory.Exists(full))
                NavigateTo(full, saveHistory: true);
            else if (File.Exists(full))
                NavigateTo(Path.GetDirectoryName(full) ?? full, saveHistory: true);
            else
                _status.Text = "Path does not exist.";
        }
        catch (Exception ex)
        {
            _status.Text = ex.Message;
        }
    }

    private void GoUp()
    {
        try
        {
            var parent = Directory.GetParent(_current);
            if (parent != null)
                NavigateTo(parent.FullName, saveHistory: true);
            else
                _status.Text = "Already at a drive root.";
        }
        catch (Exception ex)
        {
            _status.Text = ex.Message;
        }
    }

    private void NavigateTo(string path, bool saveHistory)
    {
        _ = saveHistory; // reserved for future back-stack
        try
        {
            var full = Path.GetFullPath(path);
            if (!Directory.Exists(full))
            {
                _status.Text = "Not a folder: " + full;
                return;
            }

            _current = full;
            _pathBox.Text = full;
            RefreshList();
            _status.Text = "Double-click a folder to open. WinPE has no full Windows Explorer; this window lists disks and paths.";
        }
        catch (Exception ex)
        {
            _status.Text = ex.Message;
        }
    }

    private void RefreshList()
    {
        _list.Items.Clear();
        if (string.IsNullOrEmpty(_current) || !Directory.Exists(_current))
        {
            _status.Text = "Invalid folder.";
            return;
        }

        var rows = new List<FsRow>();
        try
        {
            foreach (var d in Directory.EnumerateDirectories(_current))
            {
                try
                {
                    var name = Path.GetFileName(d.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar));
                    if (string.IsNullOrEmpty(name)) name = d;
                    rows.Add(new FsRow(name + "\\", d, true));
                }
                catch
                {
                    /* skip */
                }
            }

            foreach (var f in Directory.EnumerateFiles(_current))
            {
                try
                {
                    rows.Add(new FsRow(Path.GetFileName(f), f, false));
                }
                catch
                {
                    /* skip */
                }
            }
        }
        catch (Exception ex)
        {
            _status.Text = "Could not list folder: " + ex.Message;
            return;
        }

        rows.Sort((a, b) =>
        {
            if (a.IsDirectory != b.IsDirectory)
                return a.IsDirectory ? -1 : 1;
            return string.Compare(a.Name, b.Name, StringComparison.OrdinalIgnoreCase);
        });

        foreach (var r in rows)
            _list.Items.Add(r);

        _list.DisplayMemberPath = "Name";
    }

    private static bool TryGetFsRow(DependencyObject? src, out FsRow? row)
    {
        while (src != null)
        {
            if (src is FrameworkElement fe && fe.DataContext is FsRow r)
            {
                row = r;
                return true;
            }

            src = VisualTreeHelper.GetParent(src);
        }

        row = null;
        return false;
    }

    private void ActivateRow(FsRow row)
    {
        if (row.IsDirectory)
            NavigateTo(row.FullPath, saveHistory: true);
    }

    private void CopyPath()
    {
        try
        {
            System.Windows.Clipboard.SetText(_current);
            _status.Text = "Current folder path copied to clipboard.";
        }
        catch (Exception ex)
        {
            _status.Text = "Copy failed: " + ex.Message;
        }
    }

    private void OpenCmdHere()
    {
        try
        {
            var systemDir = Environment.GetFolderPath(Environment.SpecialFolder.System);
            var cmdExe = Path.Combine(systemDir, "cmd.exe");
            Process.Start(new ProcessStartInfo
            {
                FileName = File.Exists(cmdExe) ? cmdExe : "cmd.exe",
                Arguments = "/k",
                WorkingDirectory = Directory.Exists(_current) ? _current : GetRecoveryToolsDirectory(),
                UseShellExecute = true
            });
        }
        catch (Exception ex)
        {
            _status.Text = "Could not open cmd: " + ex.Message;
        }
    }

    /// <summary>Most WinPE images do not run shell <c>explorer.exe</c>; try anyway for custom images.</summary>
    private void TryWindowsShellExplorer()
    {
        var dir = Directory.Exists(_current) ? _current : GetRecoveryToolsDirectory();
        var windir = Environment.GetFolderPath(Environment.SpecialFolder.Windows);
        var sys = Environment.GetFolderPath(Environment.SpecialFolder.System);
        foreach (var ex in new[] { Path.Combine(windir, "explorer.exe"), Path.Combine(sys, "explorer.exe") })
        {
            if (!File.Exists(ex))
                continue;
            try
            {
                Process.Start(new ProcessStartInfo
                {
                    FileName = ex,
                    Arguments = "\"" + dir + "\"",
                    WorkingDirectory = dir,
                    UseShellExecute = true
                });
                _status.Text = "Launched explorer.exe. If nothing appears, WinPE does not support it; use the list or Command Prompt.";
                return;
            }
            catch (Exception e)
            {
                _status.Text = "explorer.exe failed: " + e.Message;
                return;
            }
        }

        _status.Text = "explorer.exe not found on this image.";
    }

    private static string GetRecoveryToolsDirectory()
    {
        var dir = Path.GetDirectoryName(RecoveryEnvironment.CliPath);
        return string.IsNullOrEmpty(dir) ? AppContext.BaseDirectory : dir;
    }

    private sealed class FsRow
    {
        public string Name { get; }
        public string FullPath { get; }
        public bool IsDirectory { get; }

        public FsRow(string name, string fullPath, bool isDirectory)
        {
            Name = name;
            FullPath = fullPath;
            IsDirectory = isDirectory;
        }
    }
}
#endif
