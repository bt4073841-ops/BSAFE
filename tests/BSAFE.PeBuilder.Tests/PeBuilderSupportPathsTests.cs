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

            var diag = PeBuildDiagnosticsSnapshot.CaptureForBuildStart(
                @"D:\repo",
                @"C:\Windows\System32\WindowsPowerShell\v1.0\powershell.exe",
                "Iso",
                null,
                @"C:\ADK\copype.cmd",
                @"C:\ADK\MakeWinPEMedia.cmd",
                99_999_999_999L);

            var archived = PeBuilderSupportPaths.TryArchiveBuildLog(sessionLog, 7, "failed", diag);

            Assert.Equal(Path.Combine(tmp, "last-build.log"), archived);
            Assert.Equal("build output", File.ReadAllText(Path.Combine(tmp, "last-build.log")));
            var meta = File.ReadAllText(Path.Combine(tmp, "last-build-meta.txt"));
            Assert.Contains("ExitCode=7", meta);
            Assert.Contains("Outcome=failed", meta);
            Assert.Contains("RepoRoot=D:\\repo", meta);
            Assert.Contains("PowerShell=", meta);
            Assert.Contains("OutputMode=Iso", meta);
            Assert.Contains("RepoDriveFreeBytesAtStart=99999999999", meta);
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
