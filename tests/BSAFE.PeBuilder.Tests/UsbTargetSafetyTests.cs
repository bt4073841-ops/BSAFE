namespace Bsafe.PeBuilder.Tests;

public class UsbTargetSafetyTests
{
    [Fact]
    public void IsWindowsSystemDriveLetter_matches_injected_letter()
    {
        Assert.True(UsbTargetSafety.IsWindowsSystemDriveLetter('c', 'C'));
        Assert.False(UsbTargetSafety.IsWindowsSystemDriveLetter('E', 'C'));
    }

    [Fact]
    public void IsAllowedUsbBus_accepts_usb_sd_mmc_and_blank()
    {
        Assert.True(UsbTargetSafety.IsAllowedUsbBus(null));
        Assert.True(UsbTargetSafety.IsAllowedUsbBus(""));
        Assert.True(UsbTargetSafety.IsAllowedUsbBus("USB"));
        Assert.True(UsbTargetSafety.IsAllowedUsbBus("sd"));
        Assert.True(UsbTargetSafety.IsAllowedUsbBus("MMC"));
        Assert.True(UsbTargetSafety.IsAllowedUsbBus("Removable"));
        Assert.False(UsbTargetSafety.IsAllowedUsbBus("NVMe"));
        Assert.False(UsbTargetSafety.IsAllowedUsbBus("SATA"));
    }

    [Fact]
    public void TryGetBlockReason_refuses_system_drive()
    {
        var reason = UsbTargetSafety.TryGetBlockReason('C', row: null, systemLetter: 'C', typedDriveType: DriveType.Fixed);
        Assert.NotNull(reason);
        Assert.Contains("system drive", reason, StringComparison.OrdinalIgnoreCase);
    }

    [Fact]
    public void TryGetBlockReason_refuses_boot_row()
    {
        var row = new UsbDriveRow('E', "E:  Stick", "Stick", 1, 2, "USB", IsSystemDisk: false, IsBootDisk: true);
        var reason = UsbTargetSafety.TryGetBlockReason('E', row, 'C', typedDriveType: null);
        Assert.NotNull(reason);
        Assert.Contains("boot", reason, StringComparison.OrdinalIgnoreCase);
    }

    [Fact]
    public void TryGetBlockReason_refuses_non_usb_bus_in_list()
    {
        var row = new UsbDriveRow('D', "D:  Data", "Data", 1, 2, "NVMe", false, false);
        var reason = UsbTargetSafety.TryGetBlockReason('D', row, 'C', typedDriveType: null);
        Assert.NotNull(reason);
        Assert.Contains("NVMe", reason, StringComparison.Ordinal);
    }

    [Fact]
    public void TryGetBlockReason_allows_listed_row_with_empty_or_removable_bus()
    {
        var emptyBus = new UsbDriveRow('E', "E:  Stick", "Stick", 1, 2, "", false, false);
        Assert.Null(UsbTargetSafety.TryGetBlockReason('E', emptyBus, 'C', typedDriveType: null));
        var rem = new UsbDriveRow('F', "F:  Stick", "Stick", 1, 2, "Removable", false, false);
        Assert.Null(UsbTargetSafety.TryGetBlockReason('F', rem, 'C', typedDriveType: null));
    }

    [Fact]
    public void TryGetBlockReason_allows_usb_row()
    {
        var row = new UsbDriveRow('E', "E:  Stick", "Stick", 1, 2, "USB", false, false);
        Assert.Null(UsbTargetSafety.TryGetBlockReason('E', row, 'C', typedDriveType: null));
    }

    [Fact]
    public void TryGetBlockReason_allows_typed_removable_not_in_list()
    {
        Assert.Null(UsbTargetSafety.TryGetBlockReason('F', row: null, systemLetter: 'C', typedDriveType: DriveType.Removable));
    }

    [Fact]
    public void TryGetBlockReason_refuses_typed_fixed_not_in_list()
    {
        var reason = UsbTargetSafety.TryGetBlockReason('D', row: null, systemLetter: 'C', typedDriveType: DriveType.Fixed);
        Assert.NotNull(reason);
        Assert.Contains("not in the USB list", reason, StringComparison.Ordinal);
    }

    [Fact]
    public void BuildEraseConfirmBody_includes_erase_label_and_force_note()
    {
        var body = UsbTargetSafety.BuildEraseConfirmBody('e', "KINGSTON", 16L * 1024 * 1024 * 1024, 8L * 1024 * 1024 * 1024,
            "USB", inUsbList: true, skipMicrosoftPrompt: true);
        Assert.Contains("Drive letter: E:", body, StringComparison.Ordinal);
        Assert.Contains("KINGSTON", body, StringComparison.Ordinal);
        Assert.Contains("ERASE", UsbTargetSafety.BuildEraseConfirmHeadline('e'), StringComparison.Ordinal);
        Assert.Contains("-ForceMedia", body, StringComparison.Ordinal);
        Assert.Contains("Erase E: and continue?", body, StringComparison.Ordinal);
    }

    [Fact]
    public void BuildEraseConfirmBody_omits_force_note_when_unchecked()
    {
        var body = UsbTargetSafety.BuildEraseConfirmBody('E', "Stick", 1000, 500, "USB", true, skipMicrosoftPrompt: false);
        Assert.DoesNotContain("-ForceMedia", body, StringComparison.Ordinal);
    }
}
