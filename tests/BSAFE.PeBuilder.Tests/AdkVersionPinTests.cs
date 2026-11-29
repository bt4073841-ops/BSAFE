namespace Bsafe.PeBuilder.Tests;

public class AdkVersionPinTests
{
    [Theory]
    [InlineData("10.0.26100.1")]
    [InlineData("10.0.22621.2428")]
    [InlineData("10.0.22000.1")]
    [InlineData("10.0.19041.1")]
    public void IsAllowed_accepts_allowlist_builds(string version)
    {
        Assert.True(AdkVersionPin.IsAllowed(version));
    }

    [Theory]
    [InlineData(null)]
    [InlineData("")]
    [InlineData("10.0.99999.1")]
    [InlineData("10.0.26200.1")]
    [InlineData("unversioned")]
    public void IsAllowed_rejects_unknown_builds(string? version)
    {
        Assert.False(AdkVersionPin.IsAllowed(version));
    }

    [Fact]
    public void TryReadOscdimgProductVersion_null_when_missing()
    {
        Assert.Null(AdkVersionPin.TryReadOscdimgProductVersion(null, null));
        Assert.Null(AdkVersionPin.TryReadOscdimgProductVersion(@"C:\no-such-dir\copype.cmd"));
    }
}
