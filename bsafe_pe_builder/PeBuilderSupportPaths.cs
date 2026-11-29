using System.IO;
using System.Text;

namespace Bsafe.PeBuilder;

/// <summary>Per-user support artifacts under LocalAppData (full transcript retention for the last build).</summary>
internal static class PeBuilderSupportPaths
{
    /// <summary>Unit tests only. When set, <see cref="DataDirectory"/> uses this path instead of LocalAppData.</summary>
    internal static string? TestOnlyDataDirectoryOverride { get; set; }

    internal static string DataDirectory =>
        TestOnlyDataDirectoryOverride ??
        Path.Combine(
            Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
            "BSAFE",
            "PeBuilder");

    internal static string LastBuildLogPath => Path.Combine(DataDirectory, "last-build.log");

    internal static string LastBuildMetaPath => Path.Combine(DataDirectory, "last-build-meta.txt");

    /// <summary>
    /// Copies the elevated session transcript to <see cref="LastBuildLogPath"/> when it exists, and always writes
    /// <see cref="LastBuildMetaPath"/> with exit code and outcome for support.
    /// </summary>
    /// <returns>The path to last-build.log if the file was written; otherwise null.</returns>
    internal static string? TryArchiveBuildLog(
        string? sessionLogPath,
        int exitCode,
        string outcome,
        PeBuildDiagnosticsSnapshot? diagnostics = null)
    {
        try
        {
            Directory.CreateDirectory(DataDirectory);
        }
        catch
        {
            return null;
        }

        var archived = false;
        if (!string.IsNullOrEmpty(sessionLogPath) && File.Exists(sessionLogPath))
        {
            try
            {
                File.Copy(sessionLogPath, LastBuildLogPath, overwrite: true);
                archived = true;
            }
            catch
            {
                /* ignore */
            }
        }

        try
        {
            var meta = new StringBuilder();
            meta.AppendLine("UtcIso=" + DateTime.UtcNow.ToString("O"));
            meta.AppendLine("ExitCode=" + exitCode);
            meta.AppendLine("Outcome=" + outcome);
            if (diagnostics != null)
                diagnostics.AppendMetaLines(meta);
            meta.AppendLine("SessionLog=" + (sessionLogPath ?? ""));
            meta.AppendLine("ArchivedLastBuildLog=" + (archived ? LastBuildLogPath : "(not written)"));
            File.WriteAllText(LastBuildMetaPath, meta.ToString());
        }
        catch
        {
            /* ignore */
        }

        return archived ? LastBuildLogPath : null;
    }

    internal static string SupportDataDirectoryHint()
        => "Support folder (last build log and meta): " + DataDirectory;
}
