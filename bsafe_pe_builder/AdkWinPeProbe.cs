using System.Globalization;
using System.IO;
using System.Linq;
using Microsoft.Win32;

namespace Bsafe.PeBuilder;

/// <summary>Locates Windows ADK WinPE tooling (same heuristics as the BSAFE agent).</summary>
internal static class AdkWinPeProbe
{
    /// <summary>
    /// Breadth-first cap so kit trees with junction cycles or extreme depth cannot blow the stack (unbounded
    /// <see cref="SearchOption.AllDirectories"/> can).
    /// </summary>
    private const int AdkTreeScanMaxDepth = 48;

    /// <summary>
    /// When non-null, <see cref="EnumerateAssessmentKitRootsOrdered"/> (and thus <see cref="AdkAssessmentRoots"/>) returns
    /// only these directories (each should be an "Assessment and Deployment Kit" root), even when the list is empty.
    /// Used by unit tests; set back to null after.
    /// </summary>
    internal static IReadOnlyList<string>? TestOnlyAssessmentKitRootsOverride { get; set; }

    /// <summary>Official ADK install page (download links and WinPE add-on are on the same page).</summary>
    private const string MicrosoftAdkLearnUrl =
        "https://learn.microsoft.com/en-us/windows-hardware/get-started/adk-install";

    internal static string MicrosoftAdkUrl => MicrosoftAdkLearnUrl;

    private static readonly string[] AdkPeArchFolders = { "amd64", "arm64", "x86" };

    /// <summary>Subfolders named Oscdimg under an Assessment kit, breadth-first, excluding Windows PE subtrees.</summary>
    private static IEnumerable<string> EnumerateOscdimgFolderPathsUnderKit(string assessmentKitRoot)
    {
        if (string.IsNullOrWhiteSpace(assessmentKitRoot) || !Directory.Exists(assessmentKitRoot))
            yield break;

        string rootFull;
        try
        {
            rootFull = Path.GetFullPath(assessmentKitRoot.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar));
        }
        catch
        {
            yield break;
        }

        var visited = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        var queue = new Queue<(string Dir, int Depth)>();
        queue.Enqueue((rootFull, 0));

        while (queue.Count > 0)
        {
            var (current, depth) = queue.Dequeue();
            string cf;
            try
            {
                cf = Path.GetFullPath(current);
            }
            catch
            {
                continue;
            }

            if (!visited.Add(cf))
                continue;

            string[] children;
            try
            {
                children = Directory.GetDirectories(cf);
            }
            catch
            {
                continue;
            }

            foreach (var child in children)
            {
                if (child.IndexOf("Windows Preinstallation Environment", StringComparison.OrdinalIgnoreCase) >= 0)
                    continue;

                var leaf = Path.GetFileName(child.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar));
                if (leaf.Equals("Oscdimg", StringComparison.OrdinalIgnoreCase))
                    yield return child;

                if (depth < AdkTreeScanMaxDepth)
                    queue.Enqueue((child, depth + 1));
            }
        }
    }

    /// <summary>Breadth-first search for a file name under <paramref name="rootDir"/> (immediate children only per folder).</summary>
    private static bool DirectoryTreeContainsFileName(string rootDir, string fileName, int maxDepthFromRoot)
    {
        if (string.IsNullOrWhiteSpace(rootDir) || !Directory.Exists(rootDir))
            return false;

        string rootFull;
        try
        {
            rootFull = Path.GetFullPath(rootDir.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar));
        }
        catch
        {
            return false;
        }

        var visited = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        var queue = new Queue<(string Dir, int Depth)>();
        queue.Enqueue((rootFull, 0));

        while (queue.Count > 0)
        {
            var (dir, depth) = queue.Dequeue();
            string df;
            try
            {
                df = Path.GetFullPath(dir);
            }
            catch
            {
                continue;
            }

            if (!visited.Add(df))
                continue;

            try
            {
                if (Directory.EnumerateFiles(df, fileName, SearchOption.TopDirectoryOnly).Any())
                    return true;
            }
            catch
            {
                /* ignore */
            }

            if (depth >= maxDepthFromRoot)
                continue;

            string[] subs;
            try
            {
                subs = Directory.GetDirectories(df);
            }
            catch
            {
                continue;
            }

            foreach (var sub in subs)
                queue.Enqueue((sub, depth + 1));
        }

        return false;
    }

    private static bool DirectoryTreeContainsCabFile(string rootDir, int maxDepthFromRoot)
    {
        if (string.IsNullOrWhiteSpace(rootDir) || !Directory.Exists(rootDir))
            return false;

        string rootFull;
        try
        {
            rootFull = Path.GetFullPath(rootDir.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar));
        }
        catch
        {
            return false;
        }

        var visited = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        var queue = new Queue<(string Dir, int Depth)>();
        queue.Enqueue((rootFull, 0));

        while (queue.Count > 0)
        {
            var (dir, depth) = queue.Dequeue();
            string df;
            try
            {
                df = Path.GetFullPath(dir);
            }
            catch
            {
                continue;
            }

            if (!visited.Add(df))
                continue;

            try
            {
                if (Directory.EnumerateFiles(df, "*.cab", SearchOption.TopDirectoryOnly).Any())
                    return true;
            }
            catch
            {
                /* ignore */
            }

            if (depth >= maxDepthFromRoot)
                continue;

            string[] subs;
            try
            {
                subs = Directory.GetDirectories(df);
            }
            catch
            {
                continue;
            }

            foreach (var sub in subs)
                queue.Enqueue((sub, depth + 1));
        }

        return false;
    }

    /// <summary>
    /// Full paths to ADK batch tools for <c>Build-RecoveryIso.ps1</c>. Prefers <c>Deployment Tools\…\Oscdimg</c> (any CPU
    /// subfolder, case-insensitive script names). If Oscdimg has <c>copype.cmd</c> but not <c>MakeWinPEMedia.cmd</c>, pairs
    /// with <c>MakeWinPEMedia.cmd</c> under <c>Windows Preinstallation Environment</c>. If there is still no Oscdimg
    /// <c>copype.cmd</c>, uses <c>copype.cmd</c> and <c>MakeWinPEMedia.cmd</c> in the same folder under Windows
    /// Preinstallation Environment (some ADK layouts place both at the WPE tree root).
    /// </summary>
    internal static bool TryGetAdkToolPaths(out string copypeCmd, out string makeWinPeMediaCmd)
    {
        copypeCmd = "";
        makeWinPeMediaCmd = "";
        var best = SelectBestAdkToolPair(CollectAllAdkToolPairCandidates());
        if (best == null) return false;
        copypeCmd = best.Value.CopypeCmd;
        makeWinPeMediaCmd = best.Value.MakeWinPeMediaCmd;
        return true;
    }

    private readonly struct AdkToolPairCandidate(
        string copypeCmd,
        string makeWinPeMediaCmd,
        bool sameOscdimgFolder,
        string assessmentKitRoot,
        bool copypeAndMediaInSameWpeFolder)
    {
        public string CopypeCmd { get; } = copypeCmd;
        public string MakeWinPeMediaCmd { get; } = makeWinPeMediaCmd;
        public bool SameOscdimgFolder { get; } = sameOscdimgFolder;
        public string AssessmentKitRoot { get; } = assessmentKitRoot;
        /// <summary>Both scripts live in the same directory under Windows Preinstallation Environment (not Oscdimg).</summary>
        public bool CopypeAndMediaInSameWpeFolder { get; } = copypeAndMediaInSameWpeFolder;
    }

    /// <summary>Every usable copype + MakeWinPEMedia pair (Oscdimg, split Oscdimg/WPE, same-folder WPE, or extra Oscdimg trees).</summary>
    private static List<AdkToolPairCandidate> CollectAllAdkToolPairCandidates()
    {
        var list = new List<AdkToolPairCandidate>();
        var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

        void TryAdd(string copype, string mk, bool sameOsc, string kitRoot, bool wpeSameFolder = false)
        {
            if (string.IsNullOrEmpty(copype) || string.IsNullOrEmpty(mk)) return;
            var key = copype + "\0" + mk;
            if (!seen.Add(key)) return;
            list.Add(new AdkToolPairCandidate(copype, mk, sameOsc, kitRoot, wpeSameFolder));
        }

        foreach (var root in EnumerateAssessmentKitRootsOrdered())
        {
            var deployTools = Path.Combine(root, "Deployment Tools");
            if (Directory.Exists(deployTools))
            {
                string[] archDirs;
                try
                {
                    archDirs = Directory.GetDirectories(deployTools);
                }
                catch
                {
                    archDirs = Array.Empty<string>();
                }

                foreach (var archDir in archDirs)
                {
                    var osc = Path.Combine(archDir, "Oscdimg");
                    var c = FindCopypeCmdPathInDirectory(osc);
                    if (string.IsNullOrEmpty(c)) continue;
                    var oscMk = FindMakeWinPeMediaCmdPathInDirectory(osc);
                    if (!string.IsNullOrEmpty(oscMk))
                    {
                        TryAdd(c, oscMk, true, root);
                        continue;
                    }

                    var archName = Path.GetFileName(archDir.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar));
                    var wpe = Path.Combine(root, "Windows Preinstallation Environment");
                    var atWpeRoot = Path.Combine(wpe, "MakeWinPEMedia.cmd");
                    if (File.Exists(atWpeRoot))
                    {
                        TryAdd(c, atWpeRoot, false, root);
                        continue;
                    }

                    var underArch = Path.Combine(wpe, archName, "MakeWinPEMedia.cmd");
                    if (File.Exists(underArch))
                        TryAdd(c, underArch, false, root);
                }
            }

            // Extra Oscdimg trees (nested or unusual). Skip Windows Preinstallation Environment so legacy Copype.cmd
            // under WPE is never used as Oscdimg copype.
            try
            {
                foreach (var oscDir in EnumerateOscdimgFolderPathsUnderKit(root))
                {
                    var c = FindCopypeCmdPathInDirectory(oscDir);
                    if (string.IsNullOrEmpty(c)) continue;
                    var mkPath = FindMakeWinPeMediaCmdPathInDirectory(oscDir);
                    if (string.IsNullOrEmpty(mkPath)) continue;
                    TryAdd(c, mkPath, true, root);
                }
            }
            catch (UnauthorizedAccessException) { }
            catch (IOException) { }

            // Some kits place copype.cmd and MakeWinPEMedia.cmd together under Windows Preinstallation Environment
            // (root or per-arch subfolder) with no Oscdimg copype on disk.
            var wpeRoot = Path.Combine(root, "Windows Preinstallation Environment");
            if (Directory.Exists(wpeRoot))
            {
                void TryAddWpeSameDir(string dir)
                {
                    var mk = FindMakeWinPeMediaCmdPathInDirectory(dir);
                    var c = FindCopypeCmdPathInDirectory(dir);
                    if (string.IsNullOrEmpty(mk) || string.IsNullOrEmpty(c)) return;
                    TryAdd(c, mk, true, root, wpeSameFolder: true);
                }

                TryAddWpeSameDir(wpeRoot);
                try
                {
                    foreach (var sub in Directory.GetDirectories(wpeRoot))
                        TryAddWpeSameDir(sub);
                }
                catch (UnauthorizedAccessException) { }
                catch (IOException) { }
            }
        }

        return list;
    }

    private static string? FindCopypeCmdPathInDirectory(string oscDir)
    {
        if (string.IsNullOrEmpty(oscDir) || !Directory.Exists(oscDir)) return null;
        try
        {
            foreach (var f in Directory.EnumerateFiles(oscDir))
            {
                if (string.Equals(Path.GetFileName(f), "copype.cmd", StringComparison.OrdinalIgnoreCase))
                    return Path.GetFullPath(f);
            }
        }
        catch
        {
            /* ignore */
        }

        return null;
    }

    private static string? FindMakeWinPeMediaCmdPathInDirectory(string dir)
    {
        if (string.IsNullOrEmpty(dir) || !Directory.Exists(dir)) return null;
        try
        {
            foreach (var f in Directory.EnumerateFiles(dir))
            {
                if (string.Equals(Path.GetFileName(f), "MakeWinPEMedia.cmd", StringComparison.OrdinalIgnoreCase))
                    return Path.GetFullPath(f);
            }
        }
        catch
        {
            /* ignore */
        }

        return null;
    }

    private static AdkToolPairCandidate? SelectBestAdkToolPair(List<AdkToolPairCandidate> candidates)
    {
        AdkToolPairCandidate? best = null;
        var bestScore = int.MinValue;
        foreach (var cand in candidates)
        {
            var arch = InferPeArchFromMakeWinPeMediaPath(cand.CopypeCmd) ??
                       InferPeArchFromMakeWinPeMediaPath(cand.MakeWinPeMediaCmd) ??
                       InferArchFolderAfterDeploymentTools(cand.CopypeCmd);
            if (string.IsNullOrEmpty(arch) && cand.CopypeAndMediaInSameWpeFolder)
                arch = InferArchFromWinPeSourcesBesideWpeTools(cand.AssessmentKitRoot);
            if (string.IsNullOrEmpty(arch)) continue;

            var score = VersionScoreFromAssessmentKitRoot(cand.AssessmentKitRoot);
            if (cand.SameOscdimgFolder) score += 1_000;
            if (WinPeBaseWimPresentForKitAndArchOrAlias(cand.AssessmentKitRoot, arch)) score += 10_000;
            if (cand.CopypeAndMediaInSameWpeFolder) score -= 5_000;

            if (score > bestScore)
            {
                bestScore = score;
                best = cand;
            }
        }

        return best;
    }

    /// <summary>Prefer newer Windows Kits version folders (parent of Assessment and Deployment Kit).</summary>
    private static int VersionScoreFromAssessmentKitRoot(string assessmentKitRoot)
    {
        try
        {
            var kitsVer = Path.GetDirectoryName(assessmentKitRoot.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar));
            if (string.IsNullOrEmpty(kitsVer)) return 0;
            var name = Path.GetFileName(kitsVer.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar));
            return ParseLeadingIntFromKitVersionFolder(name);
        }
        catch
        {
            return 0;
        }
    }

    private static int ParseLeadingIntFromKitVersionFolder(string folderName)
    {
        if (string.IsNullOrEmpty(folderName)) return 0;
        var i = 0;
        while (i < folderName.Length && !char.IsDigit(folderName[i])) i++;
        if (i >= folderName.Length) return 0;
        var j = i;
        while (j < folderName.Length && char.IsDigit(folderName[j])) j++;
        return int.TryParse(folderName.AsSpan(i, j - i), NumberStyles.None, CultureInfo.InvariantCulture, out var v) ? v : 0;
    }

    internal static void DetectAdkWinPe(out bool ok, out string userMessage)
    {
        // copype stages from winpe.wim under Windows Preinstallation Environment\<arch>. WinPE_OCs alone is not enough
        // and still produces "processor architecture was not found" at runtime.
        var ocs = FindWinPeOcsDir();
        var ocsHasCabs = ocs != null && WinPeOcsHasAddonCabs(ocs);
        TryGetAdkToolPaths(out var pairedCopypeOut, out var mk);
        string? pairedCopype = string.IsNullOrEmpty(pairedCopypeOut) ? null : pairedCopypeOut;

        var kitRoot = GetAssessmentKitRootContainingPath(pairedCopype) ?? GetAssessmentKitRootContainingPath(mk);
        var arch = InferPeArchFromMakeWinPeMediaPath(pairedCopype) ??
                   InferPeArchFromMakeWinPeMediaPath(mk) ??
                   InferArchFolderAfterDeploymentTools(pairedCopype);
        if (string.IsNullOrEmpty(arch) && !string.IsNullOrEmpty(kitRoot) &&
            SameFolderUnderWindowsPreinstallationEnvironment(pairedCopype, mk))
            arch = InferArchFromWinPeSourcesBesideWpeTools(kitRoot);
        var baseWimOk = !string.IsNullOrEmpty(kitRoot) && !string.IsNullOrEmpty(arch) &&
                         WinPeBaseWimPresentForKitAndArchOrAlias(kitRoot, arch);

        if (pairedCopype != null && !string.IsNullOrEmpty(mk) && baseWimOk)
        {
            ok = true;
            userMessage =
                "Windows ADK: copype, MakeWinPEMedia, and base winpe.wim are present (copype staging should work).";
            if (SameFolderUnderWindowsPreinstallationEnvironment(pairedCopype, mk))
                userMessage +=
                    " Both scripts are in the Windows Preinstallation Environment folder (no Oscdimg copype under Deployment Tools on this PC).";
            if (ocs == null)
                userMessage +=
                    " Optional WinPE_OCs folder was not detected; DISM optional packages may be limited until the add-on is complete.";
            else if (!ocsHasCabs)
                userMessage +=
                    " WinPE_OCs has no .cab files yet; optional DISM packages may be limited. Repair the WinPE add-on if packages are missing in recovery media.";
            return;
        }

        ok = false;
        var parts = new List<string>();
        if (string.IsNullOrEmpty(mk))
        {
            if (StrayMakeWinPeMediaCmdExistsUnderWindowsPreinstallationEnvironment() &&
                !OscdimgCopypeExistsUnderAnyAssessmentRoot() &&
                !CopypeBesideMakeWinPeMediaSomewhereUnderWpe())
                parts.Add(
                    "MakeWinPEMedia.cmd exists under Windows Preinstallation Environment, but copype.cmd was not found beside it in the same folder, " +
                    "and copype.cmd was not found under any Deployment Tools\\…\\Oscdimg folder on discovered ADK kits. " +
                    "Install or repair Deployment Tools (Oscdimg), or ensure copype.cmd and MakeWinPEMedia.cmd sit together under Windows Preinstallation Environment.");
            else
                parts.Add(
                    "Could not pair copype.cmd with MakeWinPEMedia.cmd on any discovered Assessment and Deployment Kit. " +
                    "Confirm Deployment Tools and the WinPE add-on are installed for the same kit version.");
        }
        else if (pairedCopype == null)
            parts.Add("copype.cmd was not found next to MakeWinPEMedia in the Oscdimg folder (Deployment Tools may be incomplete)");

        if (!string.IsNullOrEmpty(mk) && pairedCopype != null)
        {
            if (string.IsNullOrEmpty(kitRoot) || string.IsNullOrEmpty(arch))
            {
                parts.Add(
                    "Oscdimg tools were found, but the path could not be tied to an Assessment and Deployment Kit root or CPU architecture (unexpected layout). " +
                    "MakeWinPEMedia path: " + mk);
            }
            else if (!baseWimOk)
            {
                parts.Add(
                    "winpe.wim was not found under Windows Preinstallation Environment\\" + arch +
                    " (copype needs the base WinPE image, usually en-us\\winpe.wim). Install or repair the Windows PE add-on for the same ADK version");
            }
        }

        if (ocs == null && !string.IsNullOrEmpty(mk) && pairedCopype != null)
            parts.Add("WinPE_OCs folder was not found under Windows Preinstallation Environment (optional packages path)");
        else if (ocs != null && !ocsHasCabs)
            parts.Add(
                "WinPE_OCs exists but has no .cab files; the WinPE add-on may be incomplete. Re-run ADK setup and enable Windows Preinstallation Environment (Windows PE)");

        var detail = string.Join(". ", parts.Where(s => !string.IsNullOrWhiteSpace(s)));
        userMessage = (detail.Length > 0 ? detail + ". " : "") +
                      "In ADK setup enable Deployment Tools (includes Oscdimg) and the Windows PE add-on, then click Check ADK again.";
    }

    /// <summary>True if a MakeWinPEMedia.cmd exists under WPE without a usable paired copype resolution.</summary>
    private static bool StrayMakeWinPeMediaCmdExistsUnderWindowsPreinstallationEnvironment()
    {
        foreach (var baseDir in EnumerateAssessmentKitRootsOrdered())
        {
            var wpeRoot = Path.Combine(baseDir, "Windows Preinstallation Environment");
            if (!Directory.Exists(wpeRoot)) continue;
            try
            {
                if (DirectoryTreeContainsFileName(wpeRoot, "MakeWinPEMedia.cmd", AdkTreeScanMaxDepth))
                    return true;
            }
            catch (UnauthorizedAccessException) { }
            catch (IOException) { }
        }

        return false;
    }

    private static string? InferPeArchFromMakeWinPeMediaPath(string? makeWinPeMediaCmd)
    {
        if (string.IsNullOrEmpty(makeWinPeMediaCmd)) return null;
        try
        {
            var norm = makeWinPeMediaCmd.Replace(Path.AltDirectorySeparatorChar, Path.DirectorySeparatorChar);
            foreach (var a in AdkPeArchFolders)
            {
                var dt = Path.DirectorySeparatorChar + "Deployment Tools" + Path.DirectorySeparatorChar + a +
                         Path.DirectorySeparatorChar;
                var osc = Path.DirectorySeparatorChar + a + Path.DirectorySeparatorChar + "Oscdimg";
                var wpeArch = Path.DirectorySeparatorChar + "Windows Preinstallation Environment" + Path.DirectorySeparatorChar + a +
                              Path.DirectorySeparatorChar;
                if (norm.IndexOf(dt, StringComparison.OrdinalIgnoreCase) >= 0 ||
                    norm.IndexOf(osc, StringComparison.OrdinalIgnoreCase) >= 0 ||
                    norm.IndexOf(wpeArch, StringComparison.OrdinalIgnoreCase) >= 0)
                    return a;
            }

            foreach (var a in AdkPeArchFolders)
            {
                if (norm.IndexOf(Path.DirectorySeparatorChar + a + Path.DirectorySeparatorChar, StringComparison.OrdinalIgnoreCase) >= 0)
                    return a;
            }

            var oscDir = Path.GetDirectoryName(makeWinPeMediaCmd);
            if (string.IsNullOrEmpty(oscDir)) return null;
            var archDir = Path.GetDirectoryName(oscDir.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar));
            if (string.IsNullOrEmpty(archDir)) return null;
            var arch = Path.GetFileName(archDir);
            return AdkPeArchFolders.Any(x => x.Equals(arch, StringComparison.OrdinalIgnoreCase)) ? arch : null;
        }
        catch
        {
            return null;
        }
    }

    private static string? GetAssessmentKitRootContainingPath(string? toolPath)
    {
        if (string.IsNullOrEmpty(toolPath)) return null;
        try
        {
            var fullTool = Path.GetFullPath(toolPath);
            foreach (var root in EnumerateAssessmentKitRootsOrdered())
            {
                var r = Path.GetFullPath(root.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar));
                if (fullTool.StartsWith(r + Path.DirectorySeparatorChar, StringComparison.OrdinalIgnoreCase) ||
                    fullTool.StartsWith(r + Path.AltDirectorySeparatorChar, StringComparison.OrdinalIgnoreCase))
                    return r;
            }

            // Registry / scan order can miss the kit root that actually contains this tool (junctions, duplicate kits).
            var d = fullTool;
            while (!string.IsNullOrEmpty(d))
            {
                if (string.Equals(Path.GetFileName(d), "Assessment and Deployment Kit", StringComparison.OrdinalIgnoreCase))
                    return d;
                var parent = Path.GetDirectoryName(d);
                if (string.IsNullOrEmpty(parent) || string.Equals(parent, d, StringComparison.OrdinalIgnoreCase))
                    break;
                d = parent;
            }
        }
        catch
        {
            /* ignore */
        }

        return null;
    }

    private static bool WinPeBaseWimPresentForKitAndArch(string assessmentKitRoot, string arch)
    {
        var wpe = Path.Combine(assessmentKitRoot, "Windows Preinstallation Environment", arch);
        if (!Directory.Exists(wpe)) return false;

        foreach (var rel in new[] { Path.Combine("en-us", "winpe.wim"), Path.Combine("en-us", "WinPE.wim"), "winpe.wim" })
        {
            var p = Path.Combine(wpe, rel);
            if (File.Exists(p)) return true;
        }

        try
        {
            return DirectoryTreeContainsFileName(wpe, "winpe.wim", AdkTreeScanMaxDepth);
        }
        catch
        {
            return false;
        }
    }

    private static bool WinPeBaseWimPresentForKitAndArchOrAlias(string assessmentKitRoot, string arch)
    {
        if (WinPeBaseWimPresentForKitAndArch(assessmentKitRoot, arch)) return true;
        if (string.Equals(arch, "x64", StringComparison.OrdinalIgnoreCase))
            return WinPeBaseWimPresentForKitAndArch(assessmentKitRoot, "amd64");
        if (string.Equals(arch, "amd64", StringComparison.OrdinalIgnoreCase))
            return WinPeBaseWimPresentForKitAndArch(assessmentKitRoot, "x64");
        return false;
    }

    /// <summary>First path segment after …\Deployment Tools\ (for example amd64 from …\Deployment Tools\amd64\Oscdimg\…).</summary>
    private static string? InferArchFolderAfterDeploymentTools(string? toolPath)
    {
        if (string.IsNullOrEmpty(toolPath)) return null;
        try
        {
            var norm = toolPath.Replace(Path.AltDirectorySeparatorChar, Path.DirectorySeparatorChar);
            var needle = Path.DirectorySeparatorChar + "Deployment Tools" + Path.DirectorySeparatorChar;
            var i = norm.IndexOf(needle, StringComparison.OrdinalIgnoreCase);
            if (i < 0) return null;
            i += needle.Length;
            if (i >= norm.Length) return null;
            var rest = norm.AsSpan(i);
            var end = rest.IndexOf(Path.DirectorySeparatorChar);
            if (end <= 0) return null;
            var seg = rest.Slice(0, end).ToString();
            return string.IsNullOrWhiteSpace(seg) ? null : seg;
        }
        catch
        {
            return null;
        }
    }

    private static bool OscdimgCopypeExistsUnderAnyAssessmentRoot()
    {
        foreach (var root in EnumerateAssessmentKitRootsOrdered())
        {
            try
            {
                foreach (var oscDir in EnumerateOscdimgFolderPathsUnderKit(root))
                {
                    if (FindCopypeCmdPathInDirectory(oscDir) != null) return true;
                }
            }
            catch (UnauthorizedAccessException) { }
            catch (IOException) { }
        }

        return false;
    }

    /// <summary>True if some folder under Windows Preinstallation Environment contains both copype and MakeWinPEMedia.</summary>
    private static bool CopypeBesideMakeWinPeMediaSomewhereUnderWpe()
    {
        foreach (var root in EnumerateAssessmentKitRootsOrdered())
        {
            var wpeRoot = Path.Combine(root, "Windows Preinstallation Environment");
            if (!Directory.Exists(wpeRoot)) continue;
            if (DirectoryHasCopypeAndMakeWinPeMediaPair(wpeRoot)) return true;
            try
            {
                foreach (var sub in Directory.GetDirectories(wpeRoot))
                {
                    if (DirectoryHasCopypeAndMakeWinPeMediaPair(sub)) return true;
                }
            }
            catch (UnauthorizedAccessException) { }
            catch (IOException) { }
        }

        return false;
    }

    private static bool DirectoryHasCopypeAndMakeWinPeMediaPair(string dir) =>
        FindCopypeCmdPathInDirectory(dir) != null && FindMakeWinPeMediaCmdPathInDirectory(dir) != null;

    private static string InferArchFromWinPeSourcesBesideWpeTools(string assessmentKitRoot)
    {
        foreach (var a in AdkPeArchFolders)
        {
            if (WinPeBaseWimPresentForKitAndArchOrAlias(assessmentKitRoot, a))
                return a;
        }

        return "amd64";
    }

    private static bool SameFolderUnderWindowsPreinstallationEnvironment(string? copypePath, string? makeWinPeMediaPath)
    {
        if (string.IsNullOrEmpty(copypePath) || string.IsNullOrEmpty(makeWinPeMediaPath)) return false;
        try
        {
            var dc = Path.GetDirectoryName(Path.GetFullPath(copypePath));
            var dm = Path.GetDirectoryName(Path.GetFullPath(makeWinPeMediaPath));
            if (string.IsNullOrEmpty(dc) || !string.Equals(dc, dm, StringComparison.OrdinalIgnoreCase)) return false;
            return dc.IndexOf("Windows Preinstallation Environment", StringComparison.OrdinalIgnoreCase) >= 0;
        }
        catch
        {
            return false;
        }
    }

    private static string? FindWinPeOcsDir()
    {
        foreach (var baseDir in EnumerateAssessmentKitRootsOrdered())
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
            if (DirectoryTreeContainsCabFile(ocsDir, AdkTreeScanMaxDepth))
                return true;
        }
        catch
        {
            // ignore
        }

        return false;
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
                foreach (var valueName in k.GetValueNames())
                {
                    if (k.GetValueKind(valueName) != RegistryValueKind.String) continue;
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
            var basePf = Environment.GetFolderPath(special);
            if (string.IsNullOrEmpty(basePf)) continue;
            var kitsRoot = Path.Combine(basePf, "Windows Kits");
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

        foreach (var di in DriveInfo.GetDrives())
        {
            if (di.DriveType != DriveType.Fixed && di.DriveType != DriveType.Network) continue;
            try
            {
                if (!di.IsReady) continue;
                var dr = di.RootDirectory.FullName.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
                foreach (var rel in new[]
                         {
                             "Windows Kits",
                             Path.Combine("Program Files", "Windows Kits"),
                             Path.Combine("Program Files (x86)", "Windows Kits")
                         })
                {
                    var kitsRoot = Path.Combine(dr, rel);
                    if (!Directory.Exists(kitsRoot)) continue;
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
            catch
            {
                // ignore
            }
        }

        list.Sort(static (a, b) =>
        {
            var va = ParseLeadingIntFromKitVersionFolder(Path.GetFileName(a));
            var vb = ParseLeadingIntFromKitVersionFolder(Path.GetFileName(b));
            var c = vb.CompareTo(va);
            return c != 0 ? c : string.CompareOrdinal(a, b);
        });

        return list;
    }

    /// <summary>
    /// Unique Assessment and Deployment Kit roots (newer Windows Kits version first), plus optional
    /// <c>BSAFE_ADK_ASSESSMENT_KIT_ROOT</c> when set. When <see cref="TestOnlyAssessmentKitRootsOverride"/> is set,
    /// returns only those paths.
    /// </summary>
    private static IEnumerable<string> EnumerateAssessmentKitRootsOrdered()
    {
        if (TestOnlyAssessmentKitRootsOverride != null)
        {
            foreach (var r in TestOnlyAssessmentKitRootsOverride)
            {
                var full = TryGetExistingDirectoryFullPath(r);
                if (full != null)
                    yield return full;
            }

            yield break;
        }

        var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (var verRoot in WindowsKitVersionRootPaths())
        {
            var adk = TryGetExistingDirectoryFullPath(Path.Combine(verRoot, "Assessment and Deployment Kit"));
            if (adk == null) continue;
            if (!seen.Add(adk)) continue;
            yield return adk;
        }

        var envRoot = Environment.GetEnvironmentVariable("BSAFE_ADK_ASSESSMENT_KIT_ROOT");
        var envFull = TryGetExistingDirectoryFullPath(envRoot);
        if (envFull != null && seen.Add(envFull))
            yield return envFull;
    }

    private static string? TryGetExistingDirectoryFullPath(string? path)
    {
        if (string.IsNullOrWhiteSpace(path)) return null;
        try
        {
            var full = Path.GetFullPath(path.Trim());
            return Directory.Exists(full) ? full : null;
        }
        catch
        {
            return null;
        }
    }

    private static IEnumerable<string> AdkAssessmentRoots() => EnumerateAssessmentKitRootsOrdered();
}
