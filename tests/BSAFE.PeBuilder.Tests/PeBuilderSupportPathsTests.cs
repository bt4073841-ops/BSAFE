namespace Bsafe.PeBuilder.Tests;

public class PeBuilderSupportPathsTests
{
    [Fact]
    public void TryArchiveBuildLog_CopiesLogAndWritesMeta()
    {
        var tmp = Path.Combine(Path.GetTempPath(), "pebuilder-sup-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(tmp);
        PeBuilderSupportPaths.TestOnlyDataDirectoryOverride = tmp;
        try
        {
            var sessionLog = Path.Combine(tmp, "session.log");
            File.WriteAllText(sessionLog, "build output");

            var archived = PeBuilderSupportPaths.TryArchiveBuildLog(sessionLog, 7, "failed");

            Assert.Equal(Path.Combine(tmp, "last-build.log"), archived);
            Assert.Equal("build output", File.ReadAllText(Path.Combine(tmp, "last-build.log")));
            var meta = File.ReadAllText(Path.Combine(tmp, "last-build-meta.txt"));
            Assert.Contains("ExitCode=7", meta);
            Assert.Contains("Outcome=failed", meta);
            Assert.Contains("ArchivedLastBuildLog=" + Path.Combine(tmp, "last-build.log"), meta);
        }
        finally
        {
            PeBuilderSupportPaths.TestOnlyDataDirectoryOverride = null;
            try
            {
                Directory.Delete(tmp, recursive: true);
            }
            catch
            {
                /* ignore */
            }
        }
    }
}
