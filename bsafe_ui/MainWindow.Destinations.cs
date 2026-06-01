using System.Collections.Generic;
using System.Linq;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using Button = System.Windows.Controls.Button;
using TextBox = System.Windows.Controls.TextBox;
using Orientation = System.Windows.Controls.Orientation;

namespace bsafe_ui;

// Dedicated top-level "Destinations" tab. Previously the only place to add or
// edit a backup location was step 1 of the Backup wizard, which the operator
// only saw while creating a plan. This tab makes destinations first-class:
// list / add / edit / delete, and - most importantly - a "Test access" button
// that runs IN THE SERVICE ACCOUNT (Local System) via the test_destination IPC.
// That is the truthful test: a scheduled backup runs as the service, so a share
// the interactive desktop user can reach is not proof the backups will work.
// The test also reports encryption status and verifies the stored encryption
// password actually unlocks the repo.
public partial class MainWindow
{
    private readonly StackPanel _dtListHost = new();
    private readonly TextBox _dtNameBox = new();
    private readonly TextBox _dtPathBox = new();
    private readonly TextBox _dtUserBox = new();
    private readonly PasswordBox _dtPasswordBox = new();
    private readonly PasswordBox _dtEncryptBox = new();
    private readonly TextBlock _dtFeedback = new()
    {
        TextWrapping = TextWrapping.Wrap,
        FontSize = 12,
        Margin = new Thickness(2, 8, 2, 0),
        Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 150, 160, 190))
    };
    private string? _dtEditingName;

    private UIElement BuildDestinationsSection()
    {
        var root = new StackPanel { Margin = new Thickness(4) };

        root.Children.Add(new TextBlock
        {
            Text = "Backup Destinations",
            FontSize = 16,
            FontWeight = FontWeights.SemiBold,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(255, 240, 244, 248)),
            Margin = new Thickness(2, 0, 0, 4)
        });
        root.Children.Add(new TextBlock
        {
            Text = "Add the local folders and network (UNC) shares where backups are stored. " +
                   "Use \u201cTest access\u201d to confirm the backup service can reach, write to, and " +
                   "(for encrypted repositories) unlock each location. The test runs as the service " +
                   "account that performs scheduled backups, so it catches problems the desktop app alone would not.",
            FontSize = 12,
            TextWrapping = TextWrapping.Wrap,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(180, 150, 160, 190)),
            Margin = new Thickness(2, 0, 0, 10)
        });

        var listBorder = new Border
        {
            BorderBrush = new SolidColorBrush(System.Windows.Media.Color.FromArgb(50, 70, 82, 150)),
            BorderThickness = new Thickness(1),
            CornerRadius = new CornerRadius(8),
            MinHeight = 80,
            MaxHeight = 220,
            Child = new ScrollViewer { VerticalScrollBarVisibility = ScrollBarVisibility.Auto, Content = _dtListHost }
        };
        root.Children.Add(listBorder);

        var form = new StackPanel { Margin = new Thickness(0, 14, 0, 0) };
        form.Children.Add(new TextBlock
        {
            Text = "Add or edit a destination",
            FontSize = 13,
            FontWeight = FontWeights.SemiBold,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(220, 200, 210, 230))
        });
        form.Children.Add(WithTopMargin(Labeled("Name", StyledInput(_dtNameBox)), 6));
        form.Children.Add(WithTopMargin(Labeled("Path (local folder or \\\\server\\share\\path)", RepoPathWithBrowse(_dtPathBox)), 6));
        form.Children.Add(WithTopMargin(Labeled("Network username (UNC only, e.g. DOMAIN\\user)", StyledInput(_dtUserBox)), 6));
        form.Children.Add(WithTopMargin(Labeled("Network password (UNC only)", PasswordWithReveal(_dtPasswordBox)), 6));

        var saveBtn = CreateBlueAccentButton("Save destination");
        saveBtn.Click += async (_, _) => await SaveDestinationTabAsync();
        form.Children.Add(WithTopMargin(Row(
            BtnSub("Test access", async (_, _) => await TestDestinationFormAsync()),
            saveBtn,
            BtnSub("Clear", (_, _) => ClearDestinationForm())
        ), 10));

        // Encryption password management for the entered path. Storing the repo
        // encryption password here lets scheduled backups, restores and the
        // access test unlock an encrypted repository without prompting.
        form.Children.Add(new TextBlock
        {
            Text = "Encryption (for encrypted repositories)",
            FontSize = 13,
            FontWeight = FontWeights.SemiBold,
            Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(220, 200, 210, 230)),
            Margin = new Thickness(0, 18, 0, 0)
        });
        form.Children.Add(WithTopMargin(Labeled("Encryption password", PasswordWithReveal(_dtEncryptBox)), 6));
        form.Children.Add(WithTopMargin(Row(
            BtnSub("Save encryption password", async (_, _) => await SaveEncryptPasswordTabAsync())
        ), 8));

        form.Children.Add(_dtFeedback);
        root.Children.Add(form);

        var scroll = new ScrollViewer
        {
            VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
            HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled,
            Content = root
        };
        return scroll;
    }

    // Called from RenderDestinationsList so the dedicated tab stays in sync with
    // the wizard's location list whenever destinations are (re)loaded.
    private void RenderDestinationsTabList()
    {
        if (_dtListHost == null) return;
        _dtListHost.Children.Clear();
        if (_destinationsData.Count == 0)
        {
            _dtListHost.Children.Add(new TextBlock
            {
                Text = "No destinations yet. Add one below.",
                FontSize = 12,
                Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(140, 130, 140, 170)),
                Margin = new Thickness(10, 14, 10, 14)
            });
            return;
        }
        for (var i = 0; i < _destinationsData.Count; i++)
        {
            var (name, path) = _destinationsData[i];
            var destName = name;
            var destPath = path;
            // The whole row is clickable so the operator can load a destination into
            // the form (prefilled) without hunting for the edit icon.
            var row = new Grid
            {
                Margin = new Thickness(8, 6, 8, 6),
                Background = System.Windows.Media.Brushes.Transparent,
                Cursor = System.Windows.Input.Cursors.Hand,
                ToolTip = "Click to edit this destination"
            };
            row.MouseLeftButtonUp += (_, _) => BeginEditDestination(destName, destPath);
            row.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
            row.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });

            var textCol = new StackPanel();
            textCol.Children.Add(new TextBlock
            {
                Text = name,
                FontSize = 13,
                FontWeight = FontWeights.SemiBold,
                Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(230, 210, 220, 240))
            });
            textCol.Children.Add(new TextBlock
            {
                Text = path,
                FontSize = 11,
                Foreground = new SolidColorBrush(System.Windows.Media.Color.FromArgb(170, 130, 140, 170)),
                TextTrimming = TextTrimming.CharacterEllipsis
            });
            Grid.SetColumn(textCol, 0);
            row.Children.Add(textCol);

            var actions = new StackPanel { Orientation = Orientation.Horizontal, VerticalAlignment = VerticalAlignment.Center };
            var testBtn = CreateIconButton("\uE9D9", "Test access from the backup service");
            testBtn.Click += async (_, _) => await TestDestinationByPathAsync(destName, destPath);
            actions.Children.Add(testBtn);
            var editBtn = CreateIconButton("\uE70F", "Edit");
            editBtn.Click += (_, _) => BeginEditDestination(destName, destPath);
            actions.Children.Add(editBtn);
            var delBtn = CreateIconButton("\uE74D", "Delete");
            delBtn.Click += async (_, _) =>
            {
                await DeleteDestinationByNameAsync(destName);
                if (string.Equals(_dtEditingName, destName, System.StringComparison.Ordinal)) ClearDestinationForm();
            };
            actions.Children.Add(delBtn);
            Grid.SetColumn(actions, 1);
            row.Children.Add(actions);

            _dtListHost.Children.Add(row);
        }
    }

    // Load an existing destination into the form for editing: name + path are
    // known locally, the UNC username is fetched from the service, and the
    // passwords are intentionally left blank (we never read secrets back).
    private void BeginEditDestination(string name, string path)
    {
        _dtEditingName = name;
        _dtNameBox.Text = name;
        _dtPathBox.Text = path;
        _dtPasswordBox.Password = "";
        _dtEncryptBox.Password = "";
        SetDestFeedback("Editing \"" + name + "\". Change fields and Save. Leave password blank to keep the stored one.", false);
        LoadDestinationTabCredentialsUserAsync(name).FireAndForget("destinations tab: load user");
    }

    private void ClearDestinationForm()
    {
        _dtEditingName = null;
        _dtNameBox.Text = "";
        _dtPathBox.Text = "";
        _dtUserBox.Text = "";
        _dtPasswordBox.Password = "";
        _dtEncryptBox.Password = "";
        SetDestFeedback("", false);
    }

    private async Task LoadDestinationTabCredentialsUserAsync(string name)
    {
        try
        {
            var req = new IpcMessage { Verb = "get_destination_credentials_user" };
            req.Fields["name"] = name;
            var resp = await LocalIpcClient.RequestAsync(req);
            if (string.Equals(GetField(resp, "ok"), "1", System.StringComparison.Ordinal))
                _dtUserBox.Text = GetField(resp, "user") ?? "";
        }
        catch { _dtUserBox.Text = ""; }
    }

    private async Task SaveDestinationTabAsync()
    {
        var ok = await SaveLocationAsync(
            _dtNameBox.Text?.Trim() ?? "",
            _dtPathBox.Text?.Trim() ?? "",
            _dtUserBox.Text?.Trim() ?? "",
            _dtPasswordBox.Password ?? "",
            _dtEditingName);
        if (ok)
        {
            SetDestFeedback("Destination saved.", false);
            // If the operator also typed an encryption password, store it now so
            // encrypted scheduled backups can unlock the repo headlessly.
            if (!string.IsNullOrEmpty(_dtEncryptBox.Password))
                await SaveEncryptPasswordTabAsync(silentOnEmpty: true);
            _dtEditingName = null;
            _dtPasswordBox.Password = "";
        }
    }

    private async Task SaveEncryptPasswordTabAsync(bool silentOnEmpty = false)
    {
        var path = _dtPathBox.Text?.Trim() ?? "";
        var pw = _dtEncryptBox.Password ?? "";
        if (string.IsNullOrWhiteSpace(path))
        {
            SetDestFeedback("Enter the destination path first.", true);
            return;
        }
        if (string.IsNullOrEmpty(pw))
        {
            if (!silentOnEmpty) SetDestFeedback("Enter an encryption password to store.", true);
            return;
        }
        var ok = await ExecuteIpcAsync("set_repo_encrypt_password", new Dictionary<string, string>
        {
            ["repo"] = path,
            ["password"] = pw
        });
        SetDestFeedback(ok
            ? "Encryption password stored for this location."
            : "Could not store the encryption password. Check the Logs tab.", !ok);
        if (ok) _dtEncryptBox.Password = "";
    }

    private async Task TestDestinationFormAsync()
    {
        var path = _dtPathBox.Text?.Trim() ?? "";
        var user = _dtUserBox.Text?.Trim() ?? "";
        var pass = _dtPasswordBox.Password ?? "";
        await RunDestinationTestAsync(path, user, pass);
    }

    private async Task TestDestinationByPathAsync(string name, string path)
    {
        // For a saved row, rely on the destination's stored credentials.
        await RunDestinationTestAsync(path, "", "");
    }

    private async Task RunDestinationTestAsync(string path, string user, string password)
    {
        path = path?.Trim() ?? "";
        if (string.IsNullOrWhiteSpace(path))
        {
            SetDestFeedback("Enter a path first.", true);
            return;
        }
        SetDestFeedback("Testing access from the backup service...", false);
        try
        {
            var req = new IpcMessage { Verb = "test_destination" };
            req.Fields["repo"] = path;
            if (IsUncPath(path) && !string.IsNullOrWhiteSpace(user))
            {
                req.Fields["unc_user"] = user.Trim();
                if (!string.IsNullOrEmpty(password)) req.Fields["unc_password"] = password;
            }
            var resp = await LocalIpcClient.RequestAsync(req);
            var ok = string.Equals(GetField(resp, "ok"), "1", System.StringComparison.Ordinal);
            var summary = GetField(resp, "message");
            var lines = new List<string>
            {
                Check(GetField(resp, "reachable"), "Reachable by the backup service"),
                Check(GetField(resp, "writable"), "Writable (create / write / delete)")
            };
            var existing = string.Equals(GetField(resp, "existing"), "1", System.StringComparison.Ordinal);
            var encrypted = string.Equals(GetField(resp, "encrypted"), "1", System.StringComparison.Ordinal);
            if (existing)
            {
                if (encrypted)
                {
                    lines.Add(Check("1", "Encrypted repository"));
                    lines.Add(Check(GetField(resp, "hasPassword"), "Encryption password stored on this machine"));
                    if (string.Equals(GetField(resp, "hasPassword"), "1", System.StringComparison.Ordinal))
                        lines.Add(Check(GetField(resp, "unlockOk"), "Stored password unlocks the repository"));
                }
                else
                {
                    lines.Add("\u2022 Existing repository (not encrypted)");
                }
            }
            else
            {
                lines.Add("\u2022 No repository here yet (a new one is created on first backup)");
            }
            var text = string.Join("\n", lines);
            if (!string.IsNullOrWhiteSpace(summary)) text += "\n\n" + summary;
            SetDestFeedback(text, !ok);
            AppendOutput($"[{System.DateTime.Now:T}] [dest-test] {path}: {summary}");
        }
        catch (System.Exception ex)
        {
            SetDestFeedback("Test failed: " + ex.Message, true);
            AppendOutput($"[{System.DateTime.Now:T}] [dest-test] ERROR {ex.Message}");
        }
    }

    private static string Check(string? flag, string label)
    {
        var ok = string.Equals(flag, "1", System.StringComparison.Ordinal);
        return (ok ? "\u2713 " : "\u2717 ") + label;
    }

    private void SetDestFeedback(string text, bool isError)
    {
        void Apply()
        {
            _dtFeedback.Text = text;
            _dtFeedback.Foreground = new SolidColorBrush(isError
                ? System.Windows.Media.Color.FromArgb(255, 235, 110, 110)
                : System.Windows.Media.Color.FromArgb(200, 150, 200, 170));
        }
        if (Dispatcher.CheckAccess()) Apply();
        else Dispatcher.BeginInvoke((System.Action)Apply);
    }
}
