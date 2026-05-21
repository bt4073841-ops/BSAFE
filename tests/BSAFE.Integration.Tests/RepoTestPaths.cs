namespace BSAFE.Integration.Tests;

/// <summary>
/// Walks up from the test assembly's bin folder until it finds
/// <c>BSAFE.sln</c>. Shared with the other test projects (a copy here
/// keeps the integration suite self-contained so it can be moved into a
/// separate CI job without dragging the other test assemblies along).
/// </summary>
internal static class RepoTestPaths
{
    public static string FindRepoRoot()
    {
        var dir = AppContext.BaseDirectory;
        for (var i = 0; i < 12; i++)
        {
            if (File.Exists(Path.Combine(dir, "BSAFE.sln")))
            {
                return dir;
            }
            var parent = Directory.GetParent(dir);
            if (parent is null) break;
            dir = parent.FullName;
        }
        throw new InvalidOperationException(
            "Could not find BSAFE.sln while walking up from " + AppContext.BaseDirectory);
    }

    /// <summary>
    /// Returns the path to the freshly-built service binary if it exists.
    /// Tests that depend on spawning the service should use
    /// <see cref="TryFindServiceExe"/> and call <c>Skip.IfNot</c> when
    /// the binary is absent, rather than throwing here.
    /// </summary>
    public static bool TryFindServiceExe(out string path)
    {
        var root = FindRepoRoot();
        path = Path.Combine(root, "artifacts", "native", "x64", "Release", "bsafe_service.exe");
        return File.Exists(path);
    }
}
