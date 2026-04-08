using System.IO;
using Microsoft.Win32;

namespace Bsafe.PeBuilder;

/// <summary>Locates Windows ADK WinPE tooling (same heuristics as the BSAFE agent).</summary>
internal static class AdkWinPeProbe
{
    private const string MicrosoftAdkLearnUrl = "https://learn.microsoft.com/en-us/windows-hardware/get-started/adk-install";

    internal static string MicrosoftAdkUrl => MicrosoftAdkLearnUrl;

    private static readonly string[] AdkPeArchFolders = { "amd64", "arm64", "x86" };

    internal static void DetectAdkWinPe(out bool ok, out string userMessage)
    {
        var ocs = FindWinPeOcsDir();
        var ocsHasCabs = ocs != null && WinPeOcsHasAddonCabs(ocs);
        var copype = FindCopypeCmdPath();
        var mk = FindMakeWinPeMediaCmdPath();
        if (ocsHasCabs && copype != null && mk != null)
        {
            ok = true;
            userMessage =
                "Windows ADK: Deployment Tools and WinPE add-on look good. WinPE optional packages (.cab), copype, and MakeWinPEMedia are present.";
            return;
        }

        ok = false;
        var parts = new List<string>();
        if (ocs == null)
            parts.Add("WinPE_OCs folder was not found (install the Windows Preinstallation Environment / WinPE add-on for the ADK)");
        else if (!ocsHasCabs)
            parts.Add(
                "WinPE_OCs exists but has no .cab files; the WinPE add-on payload is missing or incomplete. Re-run ADK setup and enable Windows Preinstallation Environment (Windows PE)");
        if (copype == null) parts.Add("copype.cmd was not found (Deployment Tools feature)");
        if (mk == null) parts.Add("MakeWinPEMedia.cmd was not found (Deployment Tools feature)");
        userMessage = string.Join(". ", parts) +
                      ". In ADK setup choose Deployment Tools and the WinPE add-on, then click Check again.";
    }

    internal static List<(char Letter, string Label)> ListRemovableUsbDrives()
    {
        var list = new List<(char Letter, string Label)>();
        foreach (var di in DriveInfo.GetDrives())
        {
            try
            {
                if (di.DriveType != DriveType.Removable) continue;
                if (!di.IsReady) continue;
                var name = di.Name.TrimEnd('\\');
                if (name.Length < 2 || name[1] != ':') continue;
                var letter = char.ToUpperInvariant(name[0]);
                if (!char.IsLetter(letter)) continue;
                var vol = string.IsNullOrWhiteSpace(di.VolumeLabel) ? "Removable" : di.VolumeLabel.Trim();
                var label = $"{letter}:  {vol}  ({FormatFreeSpace(di.AvailableFreeSpace)})";
                list.Add((letter, label));
            }
            catch
            {
                // skip
            }
        }

        list.Sort((a, b) => a.Letter.CompareTo(b.Letter));
        return list;
    }

    private static string FormatFreeSpace(long bytes)
    {
        if (bytes < 0) return "?";
        var gb = bytes / (1024.0 * 1024.0 * 1024.0);
        if (gb >= 1.0) return $"{gb:0.#} GB free";
        var mb = bytes / (1024.0 * 1024.0);
        return $"{mb:0} MB free";
    }

    private static string? FindCopypeCmdPath()
    {
        foreach (var baseDir in AdkAssessmentRoots())
        {
            foreach (var arch in AdkPeArchFolders)
            {
                var a = Path.Combine(baseDir, "Windows Preinstallation Environment", arch, "Copype.cmd");
                if (File.Exists(a)) return a;
                var b = Path.Combine(baseDir, "Deployment Tools", arch, "Oscdimg", "copype.cmd");
                if (File.Exists(b)) return b;
            }
        }

        return FindAdkCmdByTreeScan("copype.cmd");
    }

    private static string? FindMakeWinPeMediaCmdPath()
    {
        foreach (var baseDir in AdkAssessmentRoots())
        {
            foreach (var arch in AdkPeArchFolders)
            {
                var p = Path.Combine(baseDir, "Deployment Tools", arch, "Oscdimg", "MakeWinPEMedia.cmd");
                if (File.Exists(p)) return p;
            }
        }

        return FindAdkCmdByTreeScan("MakeWinPEMedia.cmd");
    }

    private static string? FindWinPeOcsDir()
    {
        foreach (var baseDir in AdkAssessmentRoots())
        {
            foreach (var arch in AdkPeArchFolders)
            {
                var p = Path.Combine(baseDir, "Windows Preinstallation Environment", arch, "WinPE_OCs");
                if (Directory.Exists(p)) return p;
            }
        }

        return null;
    }

    private static bool WinPeOcsHasAddonCabs(string ocsDir)
    {
        try
        {
            foreach (var _ in Directory.EnumerateFiles(ocsDir, "*.cab", SearchOption.AllDirectories))
                return true;
        }
        catch
        {
            // ignore
        }

        return false;
    }

    private static string? FindAdkCmdByTreeScan(string cmdFileName)
    {
        foreach (var baseDir in AdkAssessmentRoots())
        {
            try
            {
                foreach (var path in Directory.EnumerateFiles(baseDir, cmdFileName, SearchOption.AllDirectories))
                    return path;
            }
            catch (UnauthorizedAccessException) { }
            catch (IOException) { }
        }

        foreach (var verRoot in WindowsKitVersionRootPaths())
        {
            var adk = Path.Combine(verRoot, "Assessment and Deployment Kit");
            if (Directory.Exists(adk)) continue;
            try
            {
                foreach (var path in Directory.EnumerateFiles(verRoot, cmdFileName, SearchOption.AllDirectories))
                    return path;
            }
            catch (UnauthorizedAccessException) { }
            catch (IOException) { }
        }

        return null;
    }

    private static List<string> WindowsKitVersionRootPaths()
    {
        var list = new List<string>();
        var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

        void TryAddVersionRoot(string? candidate)
        {
            if (string.IsNullOrWhiteSpace(candidate)) return;
            try
            {
                var full = Path.GetFullPath(candidate.Trim());
                if (!seen.Add(full)) return;
                if (Directory.Exists(full)) list.Add(full);
            }
            catch
            {
                // ignore
            }
        }

        foreach (var keyPath in new[]
                 {
                     @"SOFTWARE\Microsoft\Windows Kits\Installed Roots",
                     @"SOFTWARE\WOW6432Node\Microsoft\Windows Kits\Installed Roots"
                 })
        {
            try
            {
                using var k = Registry.LocalMachine.OpenSubKey(keyPath);
                if (k == null) continue;
                foreach (var valueName in new[] { "KitsRoot10", "KitsRoot81", "KitsRoot" })
                {
                    var root = k.GetValue(valueName) as string;
                    if (string.IsNullOrWhiteSpace(root)) continue;
                    TryAddVersionRoot(root.TrimEnd('\\', '/'));
                }
            }
            catch
            {
                // ignore
            }
        }

        foreach (var special in new[] { Environment.SpecialFolder.ProgramFilesX86, Environment.SpecialFolder.ProgramFiles })
        {
            var kitsRoot = Path.Combine(Environment.GetFolderPath(special), "Windows Kits");
            if (!Directory.Exists(kitsRoot)) continue;
            string[] verDirs;
            try
            {
                verDirs = Directory.GetDirectories(kitsRoot);
            }
            catch
            {
                continue;
            }

            foreach (var verDir in verDirs)
            {
                var leaf = Path.GetFileName(verDir);
                if (leaf.Length == 0 || !char.IsDigit(leaf[0])) continue;
                TryAddVersionRoot(verDir);
            }
        }

        var pf86 = Environment.GetEnvironmentVariable("ProgramFiles(x86)");
        if (!string.IsNullOrWhiteSpace(pf86))
        {
            var kitsRoot = Path.Combine(pf86.Trim(), "Windows Kits");
            if (Directory.Exists(kitsRoot))
            {
                try
                {
                    foreach (var verDir in Directory.GetDirectories(kitsRoot))
                    {
                        var leaf = Path.GetFileName(verDir);
                        if (leaf.Length == 0 || !char.IsDigit(leaf[0])) continue;
                        TryAddVersionRoot(verDir);
                    }
                }
                catch
                {
                    // ignore
                }
            }
        }

        var pf64 = Environment.GetEnvironmentVariable("ProgramW6432");
        if (!string.IsNullOrWhiteSpace(pf64))
        {
            var kitsRoot = Path.Combine(pf64.Trim(), "Windows Kits");
            if (Directory.Exists(kitsRoot))
            {
                try
                {
                    foreach (var verDir in Directory.GetDirectories(kitsRoot))
                    {
                        var leaf = Path.GetFileName(verDir);
                        if (leaf.Length == 0 || !char.IsDigit(leaf[0])) continue;
                        TryAddVersionRoot(verDir);
                    }
                }
                catch
                {
                    // ignore
                }
            }
        }

        return list;
    }

    private static IEnumerable<string> AdkAssessmentRoots()
    {
        var list = new List<string>();
        var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

        void TryAddAssessmentKitRoot(string? candidate)
        {
            if (string.IsNullOrWhiteSpace(candidate)) return;
            try
            {
                var full = Path.GetFullPath(candidate.Trim());
                if (!seen.Add(full)) return;
                if (Directory.Exists(full)) list.Add(full);
            }
            catch
            {
                // ignore
            }
        }

        foreach (var verRoot in WindowsKitVersionRootPaths())
            TryAddAssessmentKitRoot(Path.Combine(verRoot, "Assessment and Deployment Kit"));

        return list;
    }
}
