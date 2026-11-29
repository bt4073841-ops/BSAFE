using System.Globalization;
using System.Windows;

namespace BsafeLiveGuard;

public partial class App : Application
{
    public static string LaunchPath { get; private set; } = string.Empty;

    // Set by "--restore <staging|ads> <index> <path>", used by the Explorer
    // submenu so a restore point can be applied without opening the window.
    public static string RestoreKind { get; private set; } = string.Empty;
    public static int RestoreIndex { get; private set; }

    protected override void OnStartup(StartupEventArgs e)
    {
        base.OnStartup(e);
        ParseArgs(e.Args);

        if (RestoreKind.Length > 0 && LaunchPath.Length > 0)
        {
            ShutdownMode = ShutdownMode.OnExplicitShutdown;
            _ = RunRestoreAsync();
            return;
        }

        new MainWindow().Show();
    }

    private static void ParseArgs(string[] args)
    {
        if (args.Length == 0) return;

        if (string.Equals(args[0], "--restore", StringComparison.OrdinalIgnoreCase))
        {
            if (args.Length < 4) return;
            var kind = args[1];
            if (!string.Equals(kind, "staging", StringComparison.Ordinal) &&
                !string.Equals(kind, "ads", StringComparison.Ordinal))
                return;
            if (!int.TryParse(args[2], NumberStyles.Integer, CultureInfo.InvariantCulture, out var index) ||
                index < 1)
                return;

            RestoreKind = kind;
            RestoreIndex = index;
            LaunchPath = string.Join(" ", args.Skip(3)).Trim().Trim('"');
            return;
        }

        LaunchPath = string.Join(" ", args).Trim().Trim('"');
    }

    private async Task RunRestoreAsync()
    {
        try
        {
            var confirm = MessageBox.Show(
                $"Restore this saved copy over the live file?\n\n{LaunchPath}\n\n" +
                "The current content is kept in the :BSAFE.LiveGuard alternate data stream.",
                "BSAFE LiveGuard",
                MessageBoxButton.YesNo,
                MessageBoxImage.Warning);
            if (confirm != MessageBoxResult.Yes) return;

            var req = new IpcMessage { Verb = "liveguard_restore" };
            req.Fields["path"] = LaunchPath;
            req.Fields["kind"] = RestoreKind;
            req.Fields["index"] = RestoreIndex.ToString(CultureInfo.InvariantCulture);

            var resp = await LocalIpc.RequestAsync(req);
            var ok = resp.Fields.TryGetValue("ok", out var okv) && okv == "1";
            if (ok)
            {
                MessageBox.Show(
                    $"Restored.\n\n{LaunchPath}\n\nThe previous content is in :BSAFE.LiveGuard.",
                    "BSAFE LiveGuard",
                    MessageBoxButton.OK,
                    MessageBoxImage.Information);
                return;
            }

            var msg = resp.Fields.TryGetValue("message", out var m) && m.Length > 0
                ? m
                : "Restore failed.";
            if (resp.Fields.TryGetValue("errorCode", out var code) && code.Length > 0)
                msg += $"\n\n({code})";
            MessageBox.Show(msg, "BSAFE LiveGuard", MessageBoxButton.OK, MessageBoxImage.Error);
        }
        catch (Exception ex)
        {
            MessageBox.Show(
                "Could not reach the BSAFE agent service.\n\n" + ex.Message,
                "BSAFE LiveGuard",
                MessageBoxButton.OK,
                MessageBoxImage.Error);
        }
        finally
        {
            Shutdown();
        }
    }
}
