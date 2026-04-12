using System.IO;

namespace Bsafe.PeBuilder;

/// <summary>Free-space checks for repo / WinPE staging drives.</summary>
internal static class PeDiskSpace
{
    /// <summary>Recommended minimum free space for a full WinPE ISO or USB staging run on the repo volume.</summary>
    internal const long WinPeBuildRecommendedFreeBytes = 10L * 1024 * 1024 * 1024;

    internal static long? TryGetAvailableFreeBytesForPath(string fullPath)
    {
        if (string.IsNullOrWhiteSpace(fullPath)) return null;
        try
        {
            var normalized = Path.GetFullPath(fullPath);
            var root = Path.GetPathRoot(normalized);
            if (string.IsNullOrEmpty(root)) return null;
            foreach (var di in DriveInfo.GetDrives())
            {
                if (!di.Name.Equals(root, StringComparison.OrdinalIgnoreCase)) continue;
                return di.AvailableFreeSpace;
            }
        }
        catch
        {
            /* ignore */
        }

        return null;
    }
}
