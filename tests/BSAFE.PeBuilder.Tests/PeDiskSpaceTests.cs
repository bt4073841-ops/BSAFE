namespace Bsafe.PeBuilder.Tests;

public class PeDiskSpaceTests
{
    [Fact]
    public void TryGetAvailableFreeBytesForPath_returns_positive_for_temp()
    {
        var tmp = Path.GetTempPath();
        var free = PeDiskSpace.TryGetAvailableFreeBytesForPath(tmp);
        Assert.NotNull(free);
        Assert.True(free > 1024, "Temp drive should report some free space.");
    }

    [Fact]
    public void TryGetAvailableFreeBytesForPath_null_for_empty()
    {
        Assert.Null(PeDiskSpace.TryGetAvailableFreeBytesForPath(""));
    }
}
