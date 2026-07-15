using System.Windows;

namespace BsafeFlashback;

public partial class App : Application
{
    public static string LaunchPath { get; private set; } = string.Empty;

    protected override void OnStartup(StartupEventArgs e)
    {
        base.OnStartup(e);
        if (e.Args.Length > 0)
        {
            LaunchPath = string.Join(" ", e.Args).Trim().Trim('"');
        }
    }
}
