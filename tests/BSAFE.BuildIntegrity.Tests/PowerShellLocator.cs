namespace BSAFE.BuildIntegrity.Tests;

internal static class PowerShellLocator
{
    internal static string? ResolveExecutable()
    {
        if (TryPathExecutable("pwsh", out var pwsh))
            return pwsh;
        if (OperatingSystem.IsWindows())
        {
            var winPs = Path.Combine(
                Environment.GetFolderPath(Environment.SpecialFolder.System),
                "WindowsPowerShell",
                "v1.0",
                "powershell.exe");
            if (File.Exists(winPs))
                return winPs;
        }

        if (TryPathExecutable("powershell", out var ps))
            return ps;

        return null;
    }

    private static bool TryPathExecutable(string name, out string fullPath)
    {
        fullPath = "";
        var pathVar = Environment.GetEnvironmentVariable("PATH");
        if (string.IsNullOrEmpty(pathVar))
            return false;

        var ext = OperatingSystem.IsWindows() ? ".exe" : "";
        foreach (var raw in pathVar.Split(Path.PathSeparator, StringSplitOptions.RemoveEmptyEntries))
        {
            var dir = raw.Trim('"');
            if (string.IsNullOrEmpty(dir))
                continue;
            var candidate = Path.Combine(dir, name + ext);
            if (File.Exists(candidate))
            {
                fullPath = candidate;
                return true;
            }
        }

        return false;
    }
}
