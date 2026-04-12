using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;

namespace Bsafe.PeBuilder;

/// <summary>Immutable context written to last-build meta and optional support clipboard export.</summary>
internal sealed record PeBuildDiagnosticsSnapshot(
    string RepoRoot,
    string PowerShellExecutable,
    string PeBuilderVersion,
    string OsDescription,
    string OutputMode,
    string? UsbDriveLetter,
    string? CopypeCmd,
    string? MakeWinPeMediaCmd,
    long? RepoDriveFreeBytesAtStart)
{
    internal static PeBuildDiagnosticsSnapshot CaptureForBuildStart(
        string repoRoot,
        string powerShellExecutable,
        string outputMode,
        string? usbDriveLetter,
        string? copypeCmd,
        string? makeWinPeMediaCmd,
        long? repoDriveFreeBytesAtStart)
    {
        return new PeBuildDiagnosticsSnapshot(
            repoRoot,
            powerShellExecutable,
            ReadPeBuilderVersion(),
            BuildOsSummary(),
            outputMode,
            usbDriveLetter,
            copypeCmd,
            makeWinPeMediaCmd,
            repoDriveFreeBytesAtStart);
    }

    internal static PeBuildDiagnosticsSnapshot CaptureIdle(
        string repoRoot,
        string powerShellExecutable,
        string? copypeCmd,
        string? makeWinPeMediaCmd)
    {
        return new PeBuildDiagnosticsSnapshot(
            string.IsNullOrEmpty(repoRoot) ? "(not resolved)" : repoRoot,
            powerShellExecutable,
            ReadPeBuilderVersion(),
            BuildOsSummary(),
            "Idle",
            null,
            copypeCmd,
            makeWinPeMediaCmd,
            PeDiskSpace.TryGetAvailableFreeBytesForPath(repoRoot));
    }

    internal void AppendMetaLines(StringBuilder meta)
    {
        static void Line(StringBuilder sb, string key, string? value)
            => sb.AppendLine(key + "=" + (value ?? ""));

        Line(meta, "RepoRoot", RepoRoot);
        Line(meta, "PowerShell", PowerShellExecutable);
        Line(meta, "PeBuilderVersion", PeBuilderVersion);
        Line(meta, "OsDescription", OsDescription);
        Line(meta, "OutputMode", OutputMode);
        Line(meta, "UsbDriveLetter", UsbDriveLetter);
        Line(meta, "CopypeCmd", CopypeCmd);
        Line(meta, "MakeWinPeMediaCmd", MakeWinPeMediaCmd);
        if (RepoDriveFreeBytesAtStart is { } b)
            meta.AppendLine("RepoDriveFreeBytesAtStart=" + b);
    }

    internal string ToSupportClipboardText()
    {
        var sb = new StringBuilder();
        sb.AppendLine("BSAFE PE Builder diagnostics");
        sb.AppendLine("---");
        sb.AppendLine("RepoRoot: " + RepoRoot);
        sb.AppendLine("PowerShell: " + PowerShellExecutable);
        sb.AppendLine("Pe Builder: " + PeBuilderVersion);
        sb.AppendLine("OS: " + OsDescription);
        sb.AppendLine("Output mode: " + OutputMode);
        if (!string.IsNullOrEmpty(UsbDriveLetter))
            sb.AppendLine("USB drive letter: " + UsbDriveLetter);
        if (!string.IsNullOrEmpty(CopypeCmd))
            sb.AppendLine("copype: " + CopypeCmd);
        if (!string.IsNullOrEmpty(MakeWinPeMediaCmd))
            sb.AppendLine("MakeWinPEMedia: " + MakeWinPeMediaCmd);
        if (RepoDriveFreeBytesAtStart is { } free)
            sb.AppendLine("Free bytes on repo drive at start: " + free);
        sb.AppendLine("---");
        sb.AppendLine("DISM log (typical): C:\\Windows\\Logs\\DISM\\dism.log");
        sb.AppendLine("Last archived transcript: " + PeBuilderSupportPaths.LastBuildLogPath);
        return sb.ToString();
    }

    private static string ReadPeBuilderVersion()
    {
        try
        {
            var asm = Assembly.GetExecutingAssembly();
            var info = asm.GetCustomAttribute<AssemblyInformationalVersionAttribute>()?.InformationalVersion;
            if (!string.IsNullOrWhiteSpace(info))
                return info.Trim();
            return asm.GetName().Version?.ToString() ?? "0.0.0";
        }
        catch
        {
            return "(unknown)";
        }
    }

    private static string BuildOsSummary()
    {
        try
        {
            return RuntimeInformation.OSDescription.Trim();
        }
        catch
        {
            return Environment.OSVersion.ToString();
        }
    }
}
