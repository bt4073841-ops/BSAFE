namespace BSAFE.BuildIntegrity.Tests;

internal static class RepoTestPaths
{
    /// <summary>Walks parents from the test output directory until <c>BSAFE.sln</c> is found.</summary>
    public static string FindRepoRoot()
    {
        var dir = new DirectoryInfo(AppContext.BaseDirectory);
        while (dir != null)
        {
            var sln = Path.Combine(dir.FullName, "BSAFE.sln");
            if (File.Exists(sln))
                return dir.FullName;
            dir = dir.Parent;
        }

        throw new InvalidOperationException(
            "Could not find BSAFE.sln above the test output directory. Run tests from the repo (e.g. dotnet test tests/BSAFE.BuildIntegrity.Tests).");
    }
}
