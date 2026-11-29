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
        Assert.Contains("MyStick", list[0].DisplayLabel);
        Assert.Contains("GB free", list[0].DisplayLabel);
        Assert.Equal(1073741824L, list[0].FreeBytes);
        Assert.Equal("MyStick", list[0].VolumeName);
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
    public void ParsePowerShellUsbJson_skips_system_boot_and_non_usb_bus()
    {
        const string json =
            """[{"L":"C","N":"Windows","F":1,"Sys":true,"Boot":true,"Bus":"NVMe"},{"L":"D","N":"Data","F":1,"Bus":"SATA"},{"L":"Z","N":"Stick","F":2,"S":4,"Bus":"USB"}]""";
        var list = UsbDriveProbe.ParsePowerShellUsbJson(json);
        Assert.Single(list);
        Assert.Equal('Z', list[0].Letter);
        Assert.Equal(4L, list[0].SizeBytes);
        Assert.Equal("USB", list[0].BusType);
    }

    [Fact]
    public void ParsePowerShellUsbJson_skips_windows_system_drive_letter()
    {
        var sys = UsbTargetSafety.GetWindowsSystemDriveLetter();
        var json = "{\"L\":\"" + sys + "\",\"N\":\"Windows\",\"F\":1}";
        Assert.Empty(UsbDriveProbe.ParsePowerShellUsbJson(json));
    }

    [Fact]
    public void ParsePowerShellUsbJson_keeps_removable_bus_when_disk_meta_missing()
    {
        const string json = """{"L":"Z","N":"Stick","F":1,"Bus":"Removable"}""";
        var list = UsbDriveProbe.ParsePowerShellUsbJson(json);
        Assert.Single(list);
        Assert.Equal('Z', list[0].Letter);
        Assert.Equal("Removable", list[0].BusType);
    }

    [Fact]
    public void ParsePowerShellUsbJson_Whitespace_ReturnsEmpty()
    {
        Assert.Empty(UsbDriveProbe.ParsePowerShellUsbJson("   "));
    }
}
