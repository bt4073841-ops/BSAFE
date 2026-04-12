using System.IO;

namespace Bsafe.PeBuilder;

/// <summary>Verifies files expected next to a shipped PE Builder install.</summary>
internal static class PeBundleLayoutGuard
{
    /// <summary>Returns human-readable missing items; empty when the bundle layout looks usable.</summary>
    internal static IReadOnlyList<string> CollectMissingLayoutIssues(string installRoot)
    {
        if (string.IsNullOrWhiteSpace(installRoot)) return ["Install folder is empty."];

        string full;
        try
        {
            full = Path.GetFullPath(installRoot.Trim());
        }
        catch
        {
            return ["Install folder path is invalid."];
        }

        var missing = new List<string>();

        void NeedFile(string relative, string label)
        {
            var p = Path.Combine(full, relative);
            if (!File.Exists(p)) missing.Add(label + " (" + relative + ")");
        }

        NeedFile(Path.Combine("tools", "Build-RecoveryIso.ps1"), "Build script");
        NeedFile(Path.Combine("tools", "Run-BuildRecoveryIso-Ui.ps1"), "Elevated launcher script");

        var mediaDir = ResolveRecoveryMediaDir(full);
        if (mediaDir is null)
        {
            missing.Add("Recovery media folder (bsafe_ui\\RecoveryMedia or RecoveryMedia with BootHidden.vbs)");
        }
        else
        {
            if (!File.Exists(Path.Combine(mediaDir, "BootHidden.vbs"))) missing.Add("BootHidden.vbs under RecoveryMedia");
            if (!File.Exists(Path.Combine(mediaDir, "BootPeCoreFragment.vbs")))
                missing.Add("BootPeCoreFragment.vbs under RecoveryMedia");
        }

        return missing;
    }

    private static string? ResolveRecoveryMediaDir(string installRoot)
    {
        foreach (var rel in new[] { Path.Combine("bsafe_ui", "RecoveryMedia"), "RecoveryMedia" })
        {
            var dir = Path.Combine(installRoot, rel);
            if (Directory.Exists(dir)) return dir;
        }

        return null;
    }
}
