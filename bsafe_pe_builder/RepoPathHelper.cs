using System.IO;

namespace Bsafe.PeBuilder;

internal static class RepoPathHelper
{
    internal static string? FindRepoRootFrom(string startDir)
    {
        try
        {
            if (Directory.Exists(startDir))
            {
                var direct = Path.Combine(startDir, "tools", "Build-RecoveryIso.ps1");
                if (File.Exists(direct)) return Path.GetFullPath(startDir);
            }

            var d = new DirectoryInfo(startDir);
            while (d != null)
            {
                var script = Path.Combine(d.FullName, "tools", "Build-RecoveryIso.ps1");
                if (File.Exists(script)) return d.FullName;
                d = d.Parent;
            }
        }
        catch
        {
            // ignore
        }

        return null;
    }

    /// <summary>Directory containing the running PE Builder executable (works with single-file publish).</summary>
    internal static string AppInstallDirectory =>
        Path.GetDirectoryName(Environment.ProcessPath) ?? AppContext.BaseDirectory;

    internal static string NormalizeRepoPath(string? text)
    {
        if (string.IsNullOrWhiteSpace(text)) return "";
        var s = text.Trim().Trim('"');
        return s.TrimEnd('\\', '/');
    }
}
