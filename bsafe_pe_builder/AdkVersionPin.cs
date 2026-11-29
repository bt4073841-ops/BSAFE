using System.Diagnostics;
using System.IO;
using System.Text.RegularExpressions;

namespace Bsafe.PeBuilder;

/// <summary>
/// BSAFE-tested Windows ADK Oscdimg versions. Keep the regexes in sync with
/// <c>$script:BsafeAdkVersionAllowlist</c> in <c>tools/Build-RecoveryIso.ps1</c>.
/// </summary>
internal static class AdkVersionPin
{
    internal static readonly string[] AllowlistPatterns =
    {
        @"^10\.0\.26100\.",
        @"^10\.0\.22621\.",
        @"^10\.0\.22000\.",
        @"^10\.0\.19041\.",
    };

    internal const string AllowlistSummary = "10.0.26100, 10.0.22621, 10.0.22000, 10.0.19041";

    internal static bool IsAllowed(string? productVersion)
    {
        if (string.IsNullOrWhiteSpace(productVersion))
            return false;
        foreach (var p in AllowlistPatterns)
        {
            if (Regex.IsMatch(productVersion, p, RegexOptions.IgnoreCase | RegexOptions.CultureInvariant))
                return true;
        }

        return false;
    }

    /// <summary>
    /// Reads ProductVersion (or FileVersion) from oscdimg.exe next to copype or MakeWinPEMedia.
    /// </summary>
    internal static string? TryReadOscdimgProductVersion(string? copypeCmd, string? makeWinPeMediaCmd = null)
    {
        foreach (var tool in new[] { copypeCmd, makeWinPeMediaCmd })
        {
            if (string.IsNullOrWhiteSpace(tool))
                continue;
            string? dir;
            try
            {
                dir = Path.GetDirectoryName(tool);
            }
            catch
            {
                continue;
            }

            if (string.IsNullOrWhiteSpace(dir))
                continue;
            foreach (var leaf in new[] { "oscdimg.exe", "Oscdimg.exe", "OSCDIMG.EXE" })
            {
                var exe = Path.Combine(dir, leaf);
                if (!File.Exists(exe))
                    continue;
                try
                {
                    var vi = FileVersionInfo.GetVersionInfo(exe);
                    var pv = vi.ProductVersion?.Trim();
                    if (!string.IsNullOrWhiteSpace(pv))
                        return pv;
                    var fv = vi.FileVersion?.Trim();
                    if (!string.IsNullOrWhiteSpace(fv))
                        return fv;
                }
                catch
                {
                    /* ignore unreadable version resource */
                }
            }
        }

        return null;
    }
}
