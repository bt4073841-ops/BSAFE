using System.Diagnostics;
using System.IO;
using System.Text;
using System.Text.Json;

namespace Bsafe.PeBuilder;

/// <summary>
/// Lists volumes suitable for WinPE USB targets: classic removable drives plus USB-attached fixed disks
/// (many retail sticks report as fixed; DriveType.Removable alone misses them).
/// System, boot, and non-USB/SD/MMC bus volumes are omitted.
/// </summary>
internal static class UsbDriveProbe
{
    private static readonly JsonSerializerOptions JsonOpts = new() { PropertyNameCaseInsensitive = true };

    /// <summary>PowerShell rows: L = drive letter, N = volume label, F = free bytes, S = size, Bus, Sys, Boot.</summary>
    private sealed class PsRow
    {
        public string? L { get; set; }
        public string? N { get; set; }
        public long? F { get; set; }
        public long? S { get; set; }
        public string? Bus { get; set; }
        public bool? Sys { get; set; }
        public bool? Boot { get; set; }
    }

    /// <summary>
    /// Enumerates candidate USB build targets. Falls back to <see cref="DriveType.Removable"/> only if PowerShell fails.
    /// </summary>
    internal static List<UsbDriveRow> ListUsbBuildTargets(string powershellExe)
    {
        var fromPs = TryListViaPowerShell(powershellExe);
        if (fromPs.Count > 0)
            return fromPs;

        return ListRemovableOnlyFallback();
    }

    /// <summary>Parses JSON from the embedded PowerShell probe (array, single object, or empty array).</summary>
    internal static List<UsbDriveRow> ParsePowerShellUsbJson(string stdout)
    {
        if (string.IsNullOrWhiteSpace(stdout)) return [];

        var list = new List<UsbDriveRow>();
        var trimmed = stdout.Trim();
        if (trimmed.StartsWith('['))
        {
            var rows = JsonSerializer.Deserialize<List<PsRow>>(trimmed, JsonOpts);
            if (rows is null) return [];
            foreach (var row in rows)
                TryAddParsedRow(list, row);
        }
        else
        {
            var row = JsonSerializer.Deserialize<PsRow>(trimmed, JsonOpts);
            if (row is not null)
                TryAddParsedRow(list, row);
        }

        list.Sort((a, b) => a.Letter.CompareTo(b.Letter));
        return list;
    }

    private static void TryAddParsedRow(List<UsbDriveRow> list, PsRow row)
    {
        if (string.IsNullOrEmpty(row.L) || row.L.Length != 1 || !char.IsLetter(row.L[0])) return;
        var letter = char.ToUpperInvariant(row.L[0]);
        if (UsbTargetSafety.IsWindowsSystemDriveLetter(letter)) return;
        if (row.Sys == true || row.Boot == true) return;
        if (!UsbTargetSafety.IsAllowedUsbBus(row.Bus)) return;

        var free = row.F ?? -1;
        var size = row.S ?? -1;
        var vol = string.IsNullOrWhiteSpace(row.N) ? "USB volume" : row.N.Trim();
        var bus = row.Bus?.Trim() ?? "";
        list.Add(new UsbDriveRow(
            letter,
            FormatLabel(letter, vol, free),
            vol,
            free,
            size,
            bus,
            IsSystemDisk: false,
            IsBootDisk: false));
    }

    private static List<UsbDriveRow> TryListViaPowerShell(string powershellExe)
    {
        // Get-Disk BusType=Usb covers fixed "USB hard disk" sticks; Get-Volume Removable covers classic thumb drives.
        const string script = """
$ErrorActionPreference = 'Stop'
$rows = New-Object System.Collections.Generic.List[object]
function Add-Row([char]$letter, $name, $free, $size, $bus, $sys, $boot) {
  if (-not [char]::IsLetter($letter)) { return }
  $u = [string][char]::ToUpperInvariant($letter)
  $nm = if ($null -eq $name -or [string]::IsNullOrWhiteSpace([string]$name)) { 'USB volume' } else { [string]$name }
  $fr = 0L
  if ($null -ne $free) { try { $fr = [int64]$free } catch { $fr = 0L } }
  $sz = 0L
  if ($null -ne $size) { try { $sz = [int64]$size } catch { $sz = 0L } }
  $busStr = if ($null -eq $bus) { '' } else { [string]$bus }
  $sysB = $false
  $bootB = $false
  if ($null -ne $sys) { try { $sysB = [bool]$sys } catch { $sysB = $false } }
  if ($null -ne $boot) { try { $bootB = [bool]$boot } catch { $bootB = $false } }
  $rows.Add([pscustomobject]@{ L = $u; N = $nm; F = $fr; S = $sz; Bus = $busStr; Sys = $sysB; Boot = $bootB }) | Out-Null
}
function Get-DiskMeta([char]$letter) {
  $meta = [pscustomobject]@{ Bus = ''; Sys = $false; Boot = $false }
  try {
    $part = Get-Partition -DriveLetter $letter -ErrorAction Stop
    $disk = Get-Disk -Number $part.DiskNumber -ErrorAction Stop
    $meta.Bus = [string]$disk.BusType
    $meta.Sys = [bool]$disk.IsSystem
    $meta.Boot = [bool]$disk.IsBoot
  } catch { }
  return $meta
}
try {
  foreach ($d in Get-Volume | Where-Object { $_.DriveLetter -and $_.DriveType -eq 'Removable' }) {
    $ltr = [char]$d.DriveLetter
    $m = Get-DiskMeta $ltr
    Add-Row $ltr $d.FileSystemLabel $d.SizeRemaining $d.Size $m.Bus $m.Sys $m.Boot
  }
} catch { }
try {
  foreach ($disk in Get-Disk | Where-Object { $_.BusType -eq 'Usb' }) {
    foreach ($p in $disk | Get-Partition | Where-Object { $_.DriveLetter }) {
      $ltr = $p.DriveLetter
      $v = Get-Volume -DriveLetter $ltr -ErrorAction SilentlyContinue
      $nm = if ($v) { $v.FileSystemLabel } else { $null }
      $fr = if ($v) { $v.SizeRemaining } else { $null }
      $sz = if ($v) { $v.Size } else { $null }
      Add-Row ([char]$ltr) $nm $fr $sz ([string]$disk.BusType) ([bool]$disk.IsSystem) ([bool]$disk.IsBoot)
    }
  }
} catch { }
$uniq = @{}
foreach ($r in $rows) { $uniq[$r.L] = $r }
if ($uniq.Count -eq 0) { '[]' } else { ($uniq.Values | Sort-Object L | ForEach-Object { $_ }) | ConvertTo-Json -Compress -Depth 4 }
""";

        try
        {
            var encoded = Convert.ToBase64String(Encoding.Unicode.GetBytes(script));
            using var p = Process.Start(new ProcessStartInfo
            {
                FileName = powershellExe,
                Arguments = $"-NoProfile -NonInteractive -EncodedCommand {encoded}",
                UseShellExecute = false,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                CreateNoWindow = true
            });
            if (p is null) return [];
            var stdoutTask = p.StandardOutput.ReadToEndAsync();
            var stderrTask = p.StandardError.ReadToEndAsync();
            if (!p.WaitForExit(15000))
            {
                try
                {
                    if (!p.HasExited) p.Kill(entireProcessTree: true);
                }
                catch
                {
                    /* ignore */
                }

                return [];
            }

            string stdout;
            try
            {
                stdout = stdoutTask.GetAwaiter().GetResult().Trim();
                _ = stderrTask.GetAwaiter().GetResult();
            }
            catch
            {
                return [];
            }

            if (p.ExitCode != 0) return [];
            return ParsePowerShellUsbJson(stdout);
        }
        catch
        {
            return [];
        }
    }

    private static string FormatLabel(char letter, string vol, long freeBytes)
    {
        var free = freeBytes < 0 ? "?" : FormatFreeSpace(freeBytes);
        return $"{letter}:  {vol}  ({free})";
    }

    private static string FormatFreeSpace(long bytes)
    {
        if (bytes < 0) return "?";
        var gb = bytes / (1024.0 * 1024.0 * 1024.0);
        if (gb >= 1.0) return $"{gb:0.#} GB free";
        var mb = bytes / (1024.0 * 1024.0);
        return $"{mb:0} MB free";
    }

    private static List<UsbDriveRow> ListRemovableOnlyFallback()
    {
        var list = new List<UsbDriveRow>();
        foreach (var di in DriveInfo.GetDrives())
        {
            try
            {
                if (di.DriveType != DriveType.Removable) continue;
                if (!di.IsReady) continue;
                var name = di.Name.TrimEnd('\\');
                if (name.Length < 2 || name[1] != ':') continue;
                var letter = char.ToUpperInvariant(name[0]);
                if (!char.IsLetter(letter)) continue;
                if (UsbTargetSafety.IsWindowsSystemDriveLetter(letter)) continue;
                var vol = string.IsNullOrWhiteSpace(di.VolumeLabel) ? "Removable" : di.VolumeLabel.Trim();
                var free = di.AvailableFreeSpace;
                long size;
                try
                {
                    size = di.TotalSize;
                }
                catch
                {
                    size = -1;
                }

                list.Add(new UsbDriveRow(
                    letter,
                    $"{letter}:  {vol}  ({FormatFreeSpace(free)})",
                    vol,
                    free,
                    size,
                    "",
                    IsSystemDisk: false,
                    IsBootDisk: false));
            }
            catch
            {
                // skip
            }
        }

        list.Sort((a, b) => a.Letter.CompareTo(b.Letter));
        return list;
    }
}
