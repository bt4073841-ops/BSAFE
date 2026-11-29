using System.Globalization;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text;
using Microsoft.Win32.SafeHandles;

namespace bsafe_ui;

/// <summary>
/// Enumerates fixed disks without WMI (WinPE often has no working Win32_DiskDrive provider).
/// </summary>
internal static class PhysicalDiskNative
{
    internal readonly record struct BareMetalDiskRow(int DiskIndex, ulong SizeBytes, string Model, string Partitions, string Status);

    private const uint GenericRead = 0x80000000;
    private const uint FileShareRead = 1;
    private const uint FileShareWrite = 2;
    private const uint OpenExisting = 3;
    private const uint FileAttributeNormal = 0x80;
    private static readonly IntPtr InvalidHandleValue = new(-1);

    private const uint IoctlDiskGetLengthInfo = 0x0007405C;
    private const uint IoctlDiskGetDriveLayoutEx = 0x00070050;
    private const uint IoctlStorageQueryProperty = 0x002D1400;

    /// <summary>sizeof(STORAGE_PROPERTY_QUERY): standard device query (all zero).</summary>
    private const int StoragePropertyQuerySize = 12;

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern IntPtr CreateFileW(
        string lpFileName,
        uint dwDesiredAccess,
        uint dwShareMode,
        IntPtr lpSecurityAttributes,
        uint dwCreationDisposition,
        uint dwFlagsAndAttributes,
        IntPtr hTemplateFile);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool DeviceIoControl(
        SafeFileHandle hDevice,
        uint dwIoControlCode,
        IntPtr lpInBuffer,
        int nInBufferSize,
        IntPtr lpOutBuffer,
        int nOutBufferSize,
        out int lpBytesReturned,
        IntPtr lpOverlapped);

    internal static List<BareMetalDiskRow> EnumerateBareMetalDisks()
    {
        var list = new List<BareMetalDiskRow>();
        var consecutiveFailures = 0u;
        const uint maxConsecutiveFailures = 4;
        for (var i = 0; i < 64 && consecutiveFailures < maxConsecutiveFailures; i++)
        {
            using var h = OpenPhysicalDrive(i);
            if (h == null || h.IsInvalid)
            {
                consecutiveFailures++;
                continue;
            }

            consecutiveFailures = 0;
            if (!TryGetDiskLengthBytes(h, out var sizeBytes))
                sizeBytes = 0;
            var partitions = TryGetPartitionCountString(h);
            var model = TryGetStorageDescription(h) ?? "Physical disk";
            list.Add(new BareMetalDiskRow(i, sizeBytes, model, partitions, ""));
        }

        return list;
    }

    private static SafeFileHandle? OpenPhysicalDrive(int index)
    {
        var path = $@"\\.\PhysicalDrive{index}";
        var p = CreateFileW(path, GenericRead, FileShareRead | FileShareWrite, IntPtr.Zero, OpenExisting,
            FileAttributeNormal, IntPtr.Zero);
        if (p == InvalidHandleValue || p == IntPtr.Zero)
            return null;
        return new SafeFileHandle(p, ownsHandle: true);
    }

    private static bool TryGetDiskLengthBytes(SafeFileHandle h, out ulong lengthBytes)
    {
        lengthBytes = 0;
        var buf = new byte[8];
        var gch = GCHandle.Alloc(buf, GCHandleType.Pinned);
        try
        {
            if (!DeviceIoControl(h, IoctlDiskGetLengthInfo, IntPtr.Zero, 0, gch.AddrOfPinnedObject(), buf.Length,
                    out var br, IntPtr.Zero) || br < 8)
                return false;
        }
        finally
        {
            gch.Free();
        }

        var len = BitConverter.ToInt64(buf, 0);
        if (len < 0)
            return false;
        lengthBytes = (ulong)len;
        return true;
    }

    private static string TryGetPartitionCountString(SafeFileHandle h)
    {
        var buf = new byte[1024 * 1024];
        var gch = GCHandle.Alloc(buf, GCHandleType.Pinned);
        try
        {
            if (!DeviceIoControl(h, IoctlDiskGetDriveLayoutEx, IntPtr.Zero, 0, gch.AddrOfPinnedObject(), buf.Length,
                    out var br, IntPtr.Zero) || br < 8)
                return "?";
        }
        finally
        {
            gch.Free();
        }

        var count = BitConverter.ToUInt32(buf, 4);
        return count.ToString(CultureInfo.InvariantCulture);
    }

    private static string? TryGetStorageDescription(SafeFileHandle h)
    {
        var inBuf = new byte[StoragePropertyQuerySize];
        var outBuf = new byte[4096];
        var ich = GCHandle.Alloc(inBuf, GCHandleType.Pinned);
        var och = GCHandle.Alloc(outBuf, GCHandleType.Pinned);
        try
        {
            if (!DeviceIoControl(h, IoctlStorageQueryProperty, ich.AddrOfPinnedObject(), StoragePropertyQuerySize,
                    och.AddrOfPinnedObject(), outBuf.Length, out var br, IntPtr.Zero) || br < 32)
                return null;
        }
        finally
        {
            ich.Free();
            och.Free();
        }

        var vendorOff = (int)BitConverter.ToUInt32(outBuf, 12);
        var productOff = (int)BitConverter.ToUInt32(outBuf, 16);
        var vendor = ReadAsciiNullTerminated(outBuf, vendorOff);
        var product = ReadAsciiNullTerminated(outBuf, productOff);
        var combined = string.Join(" ", new[] { vendor, product }.Where(s => !string.IsNullOrWhiteSpace(s)));
        return string.IsNullOrWhiteSpace(combined) ? null : combined.Trim();
    }

    private static string ReadAsciiNullTerminated(byte[] buf, int offset)
    {
        if (offset <= 0 || offset >= buf.Length)
            return "";
        var end = offset;
        while (end < buf.Length && buf[end] != 0)
            end++;
        if (end == offset)
            return "";
        return Encoding.ASCII.GetString(buf, offset, end - offset).Trim();
    }
}
