namespace Bsafe.PeBuilder.Tests;

public class RepoPathHelperTests
{
    [Fact]
    public void NormalizeRepoPath_TrimsQuotesAndSeparators()
    {
        Assert.Equal(@"C:\work\BSAFE", RepoPathHelper.NormalizeRepoPath(@"  ""C:\work\BSAFE\\""  "));
        Assert.Equal("D:/src", RepoPathHelper.NormalizeRepoPath("D:/src/"));
    }

    [Fact]
    public void FindRepoRootFrom_FindsAncestorWithBuildScript()
    {
        var root = Path.Combine(Path.GetTempPath(), "pebuilder-reproot-" + Guid.NewGuid().ToString("N"));
        var tools = Path.Combine(root, "tools");
        Directory.CreateDirectory(tools);
        var script = Path.Combine(tools, "Build-RecoveryIso.ps1");
        File.WriteAllText(script, "# test");

        try
        {
            var nested = Path.Combine(root, "a", "b");
            Directory.CreateDirectory(nested);

            var found = RepoPathHelper.FindRepoRootFrom(nested);
            Assert.NotNull(found);
            Assert.Equal(Path.GetFullPath(root), Path.GetFullPath(found));
        }
        finally
        {
            try
            {
                Directory.Delete(root, recursive: true);
            }
            catch
            {
                /* best effort */
            }
        }
    }

    [Fact]
    public void HasBundledBuildScript_TrueWhenScriptPresent()
    {
        var root = Path.Combine(Path.GetTempPath(), "pebuilder-bundle-" + Guid.NewGuid().ToString("N"));
        var tools = Path.Combine(root, "tools");
        Directory.CreateDirectory(tools);
        File.WriteAllText(Path.Combine(tools, "Build-RecoveryIso.ps1"), "# test");
        try
        {
            Assert.True(RepoPathHelper.HasBundledBuildScript(root));
        }
        finally
        {
            try
            {
                Directory.Delete(root, recursive: true);
            }
            catch
            {
                /* ignore */
            }
        }
    }
}
