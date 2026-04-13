namespace Bsafe.PeBuilder.Tests;

public class UsbDriveProbeJsonTests
{
    [Fact]
    public void ParsePowerShellUsbJson_EmptyArray_ReturnsEmpty()
    {
        var list = UsbDriveProbe.ParsePowerShellUsbJson("[]");
        Assert.Empty(list);
    }

    [Fact]
    public void ParsePowerShellUsbJson_SingleObject_Parses()
    {
        const string json = """{"L":"e","N":"MyStick","F":1073741824}""";
        var list = UsbDriveProbe.ParsePowerShellUsbJson(json);
        Assert.Single(list);
        Assert.Equal('E', list[0].Letter);
        Assert.Contains("MyStick", list[0].Label);
        Assert.Contains("GB free", list[0].Label);
        Assert.Equal(1073741824L, list[0].FreeBytes);
    }

    [Fact]
    public void ParsePowerShellUsbJson_Array_SortsByLetter()
    {
        const string json = """[{"L":"F","N":"B","F":0},{"L":"D","N":"A","F":0}]""";
        var list = UsbDriveProbe.ParsePowerShellUsbJson(json);
        Assert.Equal(2, list.Count);
        Assert.Equal('D', list[0].Letter);
        Assert.Equal('F', list[1].Letter);
        Assert.Equal(0L, list[0].FreeBytes);
        Assert.Equal(0L, list[1].FreeBytes);
    }

    [Fact]
    public void ParsePowerShellUsbJson_Whitespace_ReturnsEmpty()
    {
        Assert.Empty(UsbDriveProbe.ParsePowerShellUsbJson("   "));
    }
}
