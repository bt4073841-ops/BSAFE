using System;
using System.IO;

namespace Bsafe.PeBuilder;

internal static class RepoPathHelper
{
    /// <summary>True when <paramref name="directory"/> contains <c>tools\Build-RecoveryIso.ps1</c> (shipped MSI / staged bundle).</summary>
    internal static bool HasBundledBuildScript(string directory)
    {
        if (string.IsNullOrWhiteSpace(directory)) return false;
        try
        {
            return File.Exists(Path.Combine(directory, "tools", "Build-RecoveryIso.ps1"));
        }
        catch
        {
            return false;
        }
    }

    internal static string? FindRepoRootFrom(string startDir)
    {
        try
        {
            if (string.IsNullOrWhiteSpace(startDir)) return null;

            if (Directory.Exists(startDir))
            {
                var direct = Path.Combine(startDir, "tools", "Build-RecoveryIso.ps1");
                if (File.Exists(direct)) return Path.GetFullPath(startDir);
            }

            var d = new DirectoryInfo(startDir);
            while (d != null)
            {
                var script = Path.Combine(d.FullName, "tools", "Build-RecoveryIso.ps1");
                if (File.Exists(script))
                {
                    try
                    {
                        return Path.GetFullPath(d.FullName);
                    }
                    catch
                    {
                        return d.FullName;
                    }
                }
                d = d.Parent;
            }
        }
        catch
        {
            // ignore
        }

        return null;
    }

    /// <summary>
    /// Directory used to locate the BSAFE repo next to a shipped exe (single-file or framework-dependent).
    /// When the host is <c>dotnet.exe</c> (<c>dotnet run</c> / F5), <see cref="Environment.ProcessPath"/> points at
    /// the shared runtime, so we use <see cref="AppContext.BaseDirectory"/> (folder with the app DLL) instead.
    /// </summary>
    internal static string AppInstallDirectory
    {
        get
        {
            static string TrimDir(string? d)
            {
                if (string.IsNullOrEmpty(d)) return "";
                return d.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
            }

            var processPath = Environment.ProcessPath;
            if (!string.IsNullOrEmpty(processPath))
            {
                var hostExe = Path.GetFileName(processPath);
                if (hostExe.Equals("dotnet.exe", StringComparison.OrdinalIgnoreCase))
                    return TrimDir(AppContext.BaseDirectory);

                var dir = Path.GetDirectoryName(processPath);
                if (!string.IsNullOrEmpty(dir))
                    return TrimDir(dir);
            }

            return TrimDir(AppContext.BaseDirectory);
        }
    }

    internal static string NormalizeRepoPath(string? text)
    {
        if (string.IsNullOrWhiteSpace(text)) return "";
        var s = text.Trim().Trim('"');
        return s.TrimEnd('\\', '/');
    }
}
