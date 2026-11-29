namespace Bsafe.PeBuilder;

/// <summary>One candidate volume from <see cref="UsbDriveProbe"/> (USB/SD list used by PE Builder).</summary>
internal readonly record struct UsbDriveRow(
    char Letter,
    string DisplayLabel,
    string VolumeName,
    long FreeBytes,
    long SizeBytes,
    string BusType,
    bool IsSystemDisk,
    bool IsBootDisk);
