namespace Bsafe.PeBuilder.Tests;

public sealed class AdkWinPeProbeTests : IDisposable
{
    private readonly List<string> _tmpDirs = new();

    public void Dispose()
    {
        AdkWinPeProbe.TestOnlyAssessmentKitRootsOverride = null;
        foreach (var d in _tmpDirs)
        {
            try
            {
                Directory.Delete(d, recursive: true);
            }
            catch
            {
                /* best effort */
            }
        }
    }

    private string CreateTempAssessmentKitRoot()
    {
        var root = Path.Combine(Path.GetTempPath(), "pebuilder-adk-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(root);
        _tmpDirs.Add(root);
        return root;
    }

    private static void WriteOscdimgPair(string assessmentKitRoot, string arch = "amd64", bool includeCopype = true)
    {
        var osc = Path.Combine(assessmentKitRoot, "Deployment Tools", arch, "Oscdimg");
        Directory.CreateDirectory(osc);
        File.WriteAllText(Path.Combine(osc, "MakeWinPEMedia.cmd"), "@echo off\n");
        if (includeCopype)
            File.WriteAllText(Path.Combine(osc, "copype.cmd"), "@echo off\n");
    }

    private static void WriteWinPeOcsWithCab(string assessmentKitRoot, string arch = "amd64")
    {
        var ocs = Path.Combine(assessmentKitRoot, "Windows Preinstallation Environment", arch, "WinPE_OCs");
        Directory.CreateDirectory(ocs);
        File.WriteAllText(Path.Combine(ocs, "stub.cab"), "x");
    }

    private static void WriteWinPeBaseWim(string assessmentKitRoot, string arch = "amd64")
    {
        var enUs = Path.Combine(assessmentKitRoot, "Windows Preinstallation Environment", arch, "en-us");
        Directory.CreateDirectory(enUs);
        File.WriteAllText(Path.Combine(enUs, "winpe.wim"), "stub");
    }

    private static void WriteLegacyWpeCopypeOnly(string assessmentKitRoot, string arch = "amd64")
    {
        var dir = Path.Combine(assessmentKitRoot, "Windows Preinstallation Environment", arch);
        Directory.CreateDirectory(dir);
        File.WriteAllText(Path.Combine(dir, "Copype.cmd"), "@echo off\n");
    }

    private static void WriteWpeMakeWinPeMediaOnly(string assessmentKitRoot, string arch = "amd64")
    {
        var dir = Path.Combine(assessmentKitRoot, "Windows Preinstallation Environment", arch);
        Directory.CreateDirectory(dir);
        File.WriteAllText(Path.Combine(dir, "MakeWinPEMedia.cmd"), "@echo off\n");
    }

    private static void WriteOscdimgCopypeOnly(string assessmentKitRoot, string arch = "amd64")
    {
        var osc = Path.Combine(assessmentKitRoot, "Deployment Tools", arch, "Oscdimg");
        Directory.CreateDirectory(osc);
        File.WriteAllText(Path.Combine(osc, "copype.cmd"), "@echo off\n");
    }

    private static void WriteWpeMakeWinPeMediaAtWpeRoot(string assessmentKitRoot)
    {
        var wpe = Path.Combine(assessmentKitRoot, "Windows Preinstallation Environment");
        Directory.CreateDirectory(wpe);
        File.WriteAllText(Path.Combine(wpe, "MakeWinPEMedia.cmd"), "@echo off\n");
    }

    [Fact]
    public void TryGetAdkToolPaths_uses_Oscdimg_copype_next_to_MakeWinPEMedia()
    {
        var kit = CreateTempAssessmentKitRoot();
        WriteOscdimgPair(kit);
        AdkWinPeProbe.TestOnlyAssessmentKitRootsOverride = new[] { kit };

        var ok = AdkWinPeProbe.TryGetAdkToolPaths(out var copype, out var mk);

        Assert.True(ok);
        Assert.True(File.Exists(mk));
        Assert.Equal(Path.Combine(kit, "Deployment Tools", "amd64", "Oscdimg", "MakeWinPEMedia.cmd"), mk);
        Assert.Equal(Path.Combine(kit, "Deployment Tools", "amd64", "Oscdimg", "copype.cmd"), copype);
    }

    [Fact]
    public void TryGetAdkToolPaths_finds_copype_and_MakeWinPEMedia_in_same_WindowsPE_folder_without_Oscdimg()
    {
        var kit = CreateTempAssessmentKitRoot();
        var wpe = Path.Combine(kit, "Windows Preinstallation Environment");
        Directory.CreateDirectory(wpe);
        File.WriteAllText(Path.Combine(wpe, "Copype.cmd"), "@echo off\n");
        File.WriteAllText(Path.Combine(wpe, "MakeWinPEMedia.cmd"), "@echo off\n");
        WriteWinPeBaseWim(kit);
        AdkWinPeProbe.TestOnlyAssessmentKitRootsOverride = new[] { kit };

        var ok = AdkWinPeProbe.TryGetAdkToolPaths(out var copype, out var mk);

        Assert.True(ok);
        Assert.Equal(Path.Combine(wpe, "Copype.cmd"), copype);
        Assert.Equal(Path.Combine(wpe, "MakeWinPEMedia.cmd"), mk);
    }

    [Fact]
    public void DetectAdkWinPe_ok_when_copype_and_MakeWinPEMedia_share_WindowsPE_folder_with_winpe_wim()
    {
        var kit = CreateTempAssessmentKitRoot();
        var wpe = Path.Combine(kit, "Windows Preinstallation Environment");
        Directory.CreateDirectory(wpe);
        File.WriteAllText(Path.Combine(wpe, "copype.cmd"), "@echo off\n");
        File.WriteAllText(Path.Combine(wpe, "MakeWinPEMedia.cmd"), "@echo off\n");
        WriteWinPeBaseWim(kit);
        AdkWinPeProbe.TestOnlyAssessmentKitRootsOverride = new[] { kit };

        AdkWinPeProbe.DetectAdkWinPe(out var ok, out var msg);

        Assert.True(ok);
        Assert.Contains("Windows Preinstallation Environment folder", msg, StringComparison.Ordinal);
    }

    [Fact]
    public void TryGetAdkToolPaths_pairs_Oscdimg_copype_with_MakeWinPEMedia_at_WindowsPE_folder_root()
    {
        var kit = CreateTempAssessmentKitRoot();
        WriteOscdimgCopypeOnly(kit);
        WriteWpeMakeWinPeMediaAtWpeRoot(kit);
        AdkWinPeProbe.TestOnlyAssessmentKitRootsOverride = new[] { kit };

        var ok = AdkWinPeProbe.TryGetAdkToolPaths(out var copype, out var mk);

        Assert.True(ok);
        Assert.Equal(Path.Combine(kit, "Deployment Tools", "amd64", "Oscdimg", "copype.cmd"), copype);
        Assert.Equal(Path.Combine(kit, "Windows Preinstallation Environment", "MakeWinPEMedia.cmd"), mk);
    }

    [Fact]
    public void TryGetAdkToolPaths_prefers_kit_with_winpe_wim_when_multiple_kits_have_Oscdimg_pair()
    {
        var kitNoWim = CreateTempAssessmentKitRoot();
        WriteOscdimgPair(kitNoWim);
        var kitWithWim = CreateTempAssessmentKitRoot();
        WriteOscdimgPair(kitWithWim);
        WriteWinPeBaseWim(kitWithWim);
        AdkWinPeProbe.TestOnlyAssessmentKitRootsOverride = new[] { kitNoWim, kitWithWim };

        var ok = AdkWinPeProbe.TryGetAdkToolPaths(out var copype, out var mk);

        Assert.True(ok);
        Assert.Equal(Path.Combine(kitWithWim, "Deployment Tools", "amd64", "Oscdimg", "copype.cmd"), copype);
        Assert.Equal(Path.Combine(kitWithWim, "Deployment Tools", "amd64", "Oscdimg", "MakeWinPEMedia.cmd"), mk);
    }

    [Fact]
    public void TryGetAdkToolPaths_prefers_same_Oscdimg_folder_when_WPE_root_also_has_MakeWinPEMedia()
    {
        var kit = CreateTempAssessmentKitRoot();
        WriteOscdimgPair(kit);
        WriteWpeMakeWinPeMediaAtWpeRoot(kit);
        AdkWinPeProbe.TestOnlyAssessmentKitRootsOverride = new[] { kit };

        var ok = AdkWinPeProbe.TryGetAdkToolPaths(out var copype, out var mk);

        Assert.True(ok);
        Assert.Equal(Path.Combine(kit, "Deployment Tools", "amd64", "Oscdimg", "MakeWinPEMedia.cmd"), mk);
        Assert.Equal(Path.Combine(kit, "Deployment Tools", "amd64", "Oscdimg", "copype.cmd"), copype);
    }

    [Fact]
    public void TryGetAdkToolPaths_false_when_paired_copype_missing_even_if_legacy_WPE_Copype_exists()
    {
        var kit = CreateTempAssessmentKitRoot();
        WriteOscdimgPair(kit, includeCopype: false);
        WriteLegacyWpeCopypeOnly(kit);
        AdkWinPeProbe.TestOnlyAssessmentKitRootsOverride = new[] { kit };

        var ok = AdkWinPeProbe.TryGetAdkToolPaths(out var copype, out var mk);

        Assert.False(ok);
        Assert.Equal("", copype);
        Assert.Equal("", mk);
        Assert.True(File.Exists(Path.Combine(kit, "Deployment Tools", "amd64", "Oscdimg", "MakeWinPEMedia.cmd")));
    }

    [Fact]
    public void TryGetAdkToolPaths_ignores_MakeWinPEMedia_under_WindowsPE_without_Oscdimg_pair()
    {
        var kit = CreateTempAssessmentKitRoot();
        Directory.CreateDirectory(Path.Combine(kit, "Windows Preinstallation Environment"));
        File.WriteAllText(Path.Combine(kit, "Windows Preinstallation Environment", "MakeWinPEMedia.cmd"), "@echo legacy\n");
        // Non-standard subtree still includes an arch segment so CPU architecture can be inferred.
        var osc = Path.Combine(kit, "nested", "amd64", "Oscdimg");
        Directory.CreateDirectory(osc);
        File.WriteAllText(Path.Combine(osc, "MakeWinPEMedia.cmd"), "@echo off\n");
        File.WriteAllText(Path.Combine(osc, "copype.cmd"), "@echo off\n");
        AdkWinPeProbe.TestOnlyAssessmentKitRootsOverride = new[] { kit };

        var ok = AdkWinPeProbe.TryGetAdkToolPaths(out var copype, out var mk);

        Assert.True(ok);
        Assert.Equal(Path.Combine(kit, "nested", "amd64", "Oscdimg", "MakeWinPEMedia.cmd"), mk);
        Assert.Equal(Path.Combine(kit, "nested", "amd64", "Oscdimg", "copype.cmd"), copype);
    }

    [Fact]
    public void TryGetAdkToolPaths_skips_incomplete_kit_when_later_root_has_full_Oscdimg()
    {
        var emptyKit = CreateTempAssessmentKitRoot();
        var fullKit = CreateTempAssessmentKitRoot();
        WriteOscdimgPair(fullKit);
        AdkWinPeProbe.TestOnlyAssessmentKitRootsOverride = new[] { emptyKit, fullKit };

        var ok = AdkWinPeProbe.TryGetAdkToolPaths(out var copype, out var mk);

        Assert.True(ok);
        Assert.Equal(Path.Combine(fullKit, "Deployment Tools", "amd64", "Oscdimg", "MakeWinPEMedia.cmd"), mk);
        Assert.Equal(Path.Combine(fullKit, "Deployment Tools", "amd64", "Oscdimg", "copype.cmd"), copype);
    }

    [Fact]
    public void DetectAdkWinPe_ok_when_Oscdimg_pair_and_WinPE_OCs_with_cab()
    {
        var kit = CreateTempAssessmentKitRoot();
        WriteOscdimgPair(kit);
        WriteWinPeBaseWim(kit);
        WriteWinPeOcsWithCab(kit);
        AdkWinPeProbe.TestOnlyAssessmentKitRootsOverride = new[] { kit };

        AdkWinPeProbe.DetectAdkWinPe(out var ok, out var msg);

        Assert.True(ok);
        Assert.Contains("winpe.wim", msg, StringComparison.OrdinalIgnoreCase);
    }

    [Fact]
    public void DetectAdkWinPe_not_ok_when_only_legacy_Copype_without_Oscdimg_pair()
    {
        var kit = CreateTempAssessmentKitRoot();
        WriteLegacyWpeCopypeOnly(kit);
        WriteWinPeOcsWithCab(kit);
        AdkWinPeProbe.TestOnlyAssessmentKitRootsOverride = new[] { kit };

        AdkWinPeProbe.DetectAdkWinPe(out var ok, out var msg);

        Assert.False(ok);
        Assert.Contains("Could not pair", msg, StringComparison.Ordinal);
    }

    [Fact]
    public void DetectAdkWinPe_not_ok_when_MakeWinPEMedia_only_under_WPE_explains_Oscdimg_requirement()
    {
        var kit = CreateTempAssessmentKitRoot();
        WriteWpeMakeWinPeMediaOnly(kit);
        WriteWinPeBaseWim(kit);
        AdkWinPeProbe.TestOnlyAssessmentKitRootsOverride = new[] { kit };

        AdkWinPeProbe.DetectAdkWinPe(out var ok, out var msg);

        Assert.False(ok);
        Assert.Contains("Oscdimg", msg, StringComparison.Ordinal);
        Assert.Contains("Windows Preinstallation Environment", msg, StringComparison.Ordinal);
        Assert.Contains("Deployment Tools", msg, StringComparison.Ordinal);
    }

    [Fact]
    public void DetectAdkWinPe_ok_when_Oscdimg_copype_and_MakeWinPEMedia_at_WPE_root_with_winpe_wim()
    {
        var kit = CreateTempAssessmentKitRoot();
        WriteOscdimgCopypeOnly(kit);
        WriteWpeMakeWinPeMediaAtWpeRoot(kit);
        WriteWinPeBaseWim(kit);
        AdkWinPeProbe.TestOnlyAssessmentKitRootsOverride = new[] { kit };

        AdkWinPeProbe.DetectAdkWinPe(out var ok, out var msg);

        Assert.True(ok);
        Assert.Contains("winpe.wim", msg, StringComparison.OrdinalIgnoreCase);
    }

    [Fact]
    public void DetectAdkWinPe_ok_with_warning_when_WinPE_OCs_has_no_cabs_but_winpe_wim_exists()
    {
        var kit = CreateTempAssessmentKitRoot();
        WriteOscdimgPair(kit);
        WriteWinPeBaseWim(kit);
        var ocs = Path.Combine(kit, "Windows Preinstallation Environment", "amd64", "WinPE_OCs");
        Directory.CreateDirectory(ocs);
        AdkWinPeProbe.TestOnlyAssessmentKitRootsOverride = new[] { kit };

        AdkWinPeProbe.DetectAdkWinPe(out var ok, out var msg);

        Assert.True(ok);
        Assert.Contains("WinPE_OCs has no", msg, StringComparison.Ordinal);
    }

    [Fact]
    public void DetectAdkWinPe_not_ok_when_winpe_wim_missing_even_if_WinPE_OCs_has_cabs()
    {
        var kit = CreateTempAssessmentKitRoot();
        WriteOscdimgPair(kit);
        WriteWinPeOcsWithCab(kit);
        AdkWinPeProbe.TestOnlyAssessmentKitRootsOverride = new[] { kit };

        AdkWinPeProbe.DetectAdkWinPe(out var ok, out var msg);

        Assert.False(ok);
        Assert.Contains("winpe.wim", msg, StringComparison.OrdinalIgnoreCase);
    }

    [Fact]
    public void DetectAdkWinPe_not_ok_when_MakeWinPEMedia_present_but_copype_missing_in_Oscdimg()
    {
        var kit = CreateTempAssessmentKitRoot();
        WriteOscdimgPair(kit, includeCopype: false);
        WriteWinPeBaseWim(kit);
        WriteWinPeOcsWithCab(kit);
        AdkWinPeProbe.TestOnlyAssessmentKitRootsOverride = new[] { kit };

        AdkWinPeProbe.DetectAdkWinPe(out var ok, out var msg);

        Assert.False(ok);
        Assert.Contains("Oscdimg", msg, StringComparison.Ordinal);
    }
}
