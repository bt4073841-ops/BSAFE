using System.IO;
using System.Windows;

namespace BsafeFlashback;

public partial class MainWindow : Window
{
    public MainWindow()
    {
        InitializeComponent();
        PathBox.Text = string.IsNullOrWhiteSpace(App.LaunchPath)
            ? "(no path — right-click a file in Explorer, or pass a path on the command line)"
            : App.LaunchPath;
        Loaded += async (_, _) => await ProbeAsync();
    }

    private async void OnRetryClick(object sender, RoutedEventArgs e) => await ProbeAsync();

    private void OnCloseClick(object sender, RoutedEventArgs e) => Close();

    private async Task ProbeAsync()
    {
        RetryButton.IsEnabled = false;
        StatusText.Text = "Contacting BSAFE service…";
        NtfsText.Text = "—";
        VolumeText.Text = "—";
        ExistsText.Text = "—";
        AccessText.Text = "—";

        var path = App.LaunchPath;
        if (string.IsNullOrWhiteSpace(path))
        {
            StatusText.Text = "No path provided.";
            AccessText.Text = "n/a";
            RetryButton.IsEnabled = true;
            return;
        }

        try
        {
            var req = new IpcMessage { Verb = "recover_self_probe" };
            req.Fields["path"] = path;
            var resp = await LocalIpc.RequestAsync(req);
            var ok = resp.Fields.TryGetValue("ok", out var okv) && okv == "1";
            var msg = resp.Fields.TryGetValue("message", out var m) ? m : "";
            var err = resp.Fields.TryGetValue("errorCode", out var e) ? e : "";

            if (!ok)
            {
                StatusText.Text = string.IsNullOrWhiteSpace(msg) ? "Probe failed." : msg;
                if (!string.IsNullOrWhiteSpace(err))
                    StatusText.Text += $" ({err})";
                AccessText.Text = "denied";
                RetryButton.IsEnabled = true;
                return;
            }

            StatusText.Text = "You can recover this location (write permission verified).";
            AccessText.Text = "allowed";
            if (resp.Fields.TryGetValue("ntfsPath", out var ntfs)) NtfsText.Text = ntfs;
            if (resp.Fields.TryGetValue("volumeRoot", out var vol))
            {
                var guid = resp.Fields.TryGetValue("volumeGuid", out var g) ? g : "";
                VolumeText.Text = string.IsNullOrWhiteSpace(guid) ? vol : $"{vol}  ({guid})";
            }
            if (resp.Fields.TryGetValue("targetExists", out var ex))
                ExistsText.Text = ex == "1" ? "yes" : "no (create-in-parent)";
            if (resp.Fields.TryGetValue("canonicalPath", out var canon) && !string.IsNullOrWhiteSpace(canon))
                PathBox.Text = canon;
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
            RetryButton.IsEnabled = true;
        }
    }
}
