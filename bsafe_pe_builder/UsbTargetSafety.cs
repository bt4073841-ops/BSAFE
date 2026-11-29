using System.IO;

namespace Bsafe.PeBuilder;

/// <summary>USB wipe guards shared by the PE Builder confirm dialog (unit-tested).</summary>
internal static class UsbTargetSafety
{
    internal static readonly string[] AllowedBusTypes = { "USB", "SD", "MMC" };

    internal static char GetWindowsSystemDriveLetter()
    {
        var sd = Environment.GetEnvironmentVariable("SystemDrive");
        if (!string.IsNullOrWhiteSpace(sd) && char.IsLetter(sd[0]))
            return char.ToUpperInvariant(sd[0]);
        try
        {
            var root = Path.GetPathRoot(Environment.SystemDirectory);
            if (!string.IsNullOrEmpty(root) && char.IsLetter(root[0]))
                return char.ToUpperInvariant(root[0]);
        }
        catch
        {
            /* fall through */
        }

        return 'C';
    }

    internal static bool IsWindowsSystemDriveLetter(char letter, char? systemLetter = null)
    {
        var sys = systemLetter ?? GetWindowsSystemDriveLetter();
        return char.ToUpperInvariant(letter) == char.ToUpperInvariant(sys);
    }

    internal static bool IsAllowedUsbBus(string? bus)
    {
        if (string.IsNullOrWhiteSpace(bus))
            return true;
        if (string.Equals(bus, "Removable", StringComparison.OrdinalIgnoreCase))
            return true;
        foreach (var a in AllowedBusTypes)
        {
            if (string.Equals(bus, a, StringComparison.OrdinalIgnoreCase))
                return true;
        }

        return false;
    }

    /// <summary>
    /// Why this letter must not be formatted. Null means the UI may show the erase confirm.
    /// <paramref name="typedDriveType"/> is used only when <paramref name="row"/> is null (letter not in the USB list).
    /// </summary>
    internal static string? TryGetBlockReason(char letter, UsbDriveRow? row, char systemLetter, DriveType? typedDriveType)
    {
        letter = char.ToUpperInvariant(letter);
        if (IsWindowsSystemDriveLetter(letter, systemLetter))
            return "BSAFE will not erase " + letter +
                   ": because that is the Windows system drive. Plug in a USB stick and pick it from the list.";

        if (row is { } r)
        {
            if (r.IsSystemDisk || r.IsBootDisk)
                return "BSAFE will not erase " + letter +
                       ": because Windows reports that volume is on a system or boot disk.";
            if (!string.IsNullOrWhiteSpace(r.BusType) && !IsAllowedUsbBus(r.BusType))
                return "BSAFE will not erase " + letter + ": (bus type " + r.BusType +
                       "). Choose a USB or SD stick.";
            return null;
        }

        if (typedDriveType == DriveType.Removable)
            return null;

        if (typedDriveType is DriveType.Fixed or DriveType.Ram or DriveType.Network or DriveType.CDRom)
            return "Drive " + letter +
                   ": is not in the USB list and Windows does not report it as a removable disk. " +
                   "Plug in the stick, click Refresh USB list, and pick it from the list.";

        return "Drive " + letter +
               ": is not in the USB list. Plug in the stick, click Refresh USB list, and pick it from the list.";
    }

    internal static string BuildEraseConfirmHeadline(char letter) =>
        "This will ERASE ALL DATA on " + char.ToUpperInvariant(letter) + ":";

    internal static string BuildEraseConfirmBody(
        char letter,
        string volumeName,
        long sizeBytes,
        long freeBytes,
        string busType,
        bool inUsbList,
        bool skipMicrosoftPrompt)
    {
        letter = char.ToUpperInvariant(letter);
        var vol = string.IsNullOrWhiteSpace(volumeName) ? "(no label)" : volumeName.Trim();
        var size = FormatCapacity(sizeBytes);
        var free = freeBytes < 0 ? "unknown" : FormatCapacity(freeBytes) + " free";
        var bus = string.IsNullOrWhiteSpace(busType)
            ? (inUsbList ? "USB candidate (from the list)" : "Windows reports removable; not in the USB list")
            : busType.Trim();

        var body =
            "Drive letter: " + letter + ":\n" +
            "Volume label: " + vol + "\n" +
            "Size: " + size + " (" + free + ")\n" +
            "Bus: " + bus + "\n\n" +
            "MakeWinPEMedia will format this volume. That cannot be undone.\n";
        if (skipMicrosoftPrompt)
            body += "\nMicrosoft's extra format prompt will also be skipped (-ForceMedia).\n";
        body += "\nErase " + letter + ": and continue?";
        return body;
    }

    internal static string FormatCapacity(long bytes)
    {
        if (bytes < 0) return "unknown";
        var gb = bytes / (1024.0 * 1024.0 * 1024.0);
        if (gb >= 1.0) return $"{gb:0.#} GB";
        var mb = bytes / (1024.0 * 1024.0);
        if (mb >= 1.0) return $"{mb:0} MB";
        return bytes + " bytes";
    }
}
