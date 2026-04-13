using System.Diagnostics;
using System.IO;
using System.Text;
using System.Text.Json;

namespace Bsafe.PeBuilder;

/// <summary>
/// Lists volumes suitable for WinPE USB targets: classic removable drives plus USB-attached fixed disks
/// (many retail sticks report as fixed; DriveType.Removable alone misses them).
/// </summary>
internal static class UsbDriveProbe
{
    private static readonly JsonSerializerOptions JsonOpts = new() { PropertyNameCaseInsensitive = true };

    /// <summary>PowerShell rows: L = drive letter, N = volume label, F = free bytes.</summary>
    private sealed class PsRow
    {
        public string? L { get; set; }
        public string? N { get; set; }
        public long? F { get; set; }
    }

    /// <summary>
    /// Enumerates candidate USB build targets. Falls back to <see cref="DriveType.Removable"/> only if PowerShell fails.
    /// Tuple <c>FreeBytes</c> is volume free space from the OS, or -1 if unknown.
    /// </summary>
    internal static List<(char Letter, string Label, long FreeBytes)> ListUsbBuildTargets(string powershellExe)
    {
        var fromPs = TryListViaPowerShell(powershellExe);
        if (fromPs.Count > 0)
            return fromPs;

        return ListRemovableOnlyFallback();
    }

    /// <summary>Parses JSON from the embedded PowerShell probe (array, single object, or empty array).</summary>
    internal static List<(char Letter, string Label, long FreeBytes)> ParsePowerShellUsbJson(string stdout)
    {
        if (string.IsNullOrWhiteSpace(stdout)) return [];

        var list = new List<(char Letter, string Label, long FreeBytes)>();
        var trimmed = stdout.Trim();
        if (trimmed.StartsWith('['))
        {
            var rows = JsonSerializer.Deserialize<List<PsRow>>(trimmed, JsonOpts);
            if (rows is null) return [];
            foreach (var row in rows)
            {
                if (string.IsNullOrEmpty(row.L) || row.L.Length != 1 || !char.IsLetter(row.L[0])) continue;
                var letter = char.ToUpperInvariant(row.L[0]);
                var free = row.F ?? -1;
                var label = FormatLabel(letter, row.N ?? "USB volume", free);
                list.Add((letter, label, free));
            }
        }
        else
        {
            var row = JsonSerializer.Deserialize<PsRow>(trimmed, JsonOpts);
            if (row is not null && !string.IsNullOrEmpty(row.L) && row.L.Length == 1 && char.IsLetter(row.L[0]))
            {
                var letter = char.ToUpperInvariant(row.L[0]);
                var free = row.F ?? -1;
                list.Add((letter, FormatLabel(letter, row.N ?? "USB volume", free), free));
            }
        }

        list.Sort((a, b) => a.Letter.CompareTo(b.Letter));
        return list;
    }

    private static List<(char Letter, string Label, long FreeBytes)> TryListViaPowerShell(string powershellExe)
    {
        // Get-Disk BusType=Usb covers fixed "USB hard disk" sticks; Get-Volume Removable covers classic thumb drives.
        const string script = """
$ErrorActionPreference = 'Stop'
$rows = New-Object System.Collections.Generic.List[object]
function Add-Row([char]$letter, $name, $free) {
  if (-not [char]::IsLetter($letter)) { return }
  $u = [string][char]::ToUpperInvariant($letter)
  $nm = if ($null -eq $name -or [string]::IsNullOrWhiteSpace([string]$name)) { 'USB volume' } else { [string]$name }
  $fr = 0L
  if ($null -ne $free) { try { $fr = [int64]$free } catch { $fr = 0L } }
  $rows.Add([pscustomobject]@{ L = $u; N = $nm; F = $fr }) | Out-Null
}
try {
  foreach ($d in Get-Volume | Where-Object { $_.DriveLetter -and $_.DriveType -eq 'Removable' }) {
    Add-Row ([char]$d.DriveLetter) $d.FileSystemLabel $d.SizeRemaining
  }
} catch { }
try {
  foreach ($disk in Get-Disk | Where-Object { $_.BusType -eq 'Usb' }) {
    foreach ($p in $disk | Get-Partition | Where-Object { $_.DriveLetter }) {
      $ltr = $p.DriveLetter
      $v = Get-Volume -DriveLetter $ltr -ErrorAction SilentlyContinue
      $nm = if ($v) { $v.FileSystemLabel } else { $null }
      $fr = if ($v) { $v.SizeRemaining } else { $null }
      Add-Row ([char]$ltr) $nm $fr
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

    private static List<(char Letter, string Label, long FreeBytes)> ListRemovableOnlyFallback()
    {
        var list = new List<(char Letter, string Label, long FreeBytes)>();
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
                var vol = string.IsNullOrWhiteSpace(di.VolumeLabel) ? "Removable" : di.VolumeLabel.Trim();
                var free = di.AvailableFreeSpace;
                list.Add((letter, $"{letter}:  {vol}  ({FormatFreeSpace(free)})", free));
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
