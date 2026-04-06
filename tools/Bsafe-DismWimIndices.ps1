# Dot-source from Build-RecoveryIso.ps1 and Export-PeWifiResourcesFromWinRe.ps1
# Lists 1-based image indices in a .wim or .esd file (install media, etc.).

function Get-BsafeDismWimIndices {
    param([Parameter(Mandatory = $true)] [string] $WimPath)

    if (-not (Test-Path -LiteralPath $WimPath)) { return @() }

    try {
        Import-Module Dism -ErrorAction Stop | Out-Null
        $imgs = Get-WindowsImage -ImagePath $WimPath -ErrorAction Stop
        if ($imgs) {
            $arr = @($imgs)
            if ($arr.Count -gt 0) {
                return @($arr | ForEach-Object { [int]$_.ImageIndex } | Sort-Object -Unique)
            }
        }
    }
    catch {
        # Fall back to dism.exe (older hosts, module issues).
    }

    $wf = if ($WimPath.Contains(" ")) {
        '/WimFile:"' + ($WimPath.Replace('"', '')) + '"'
    }
    else {
        "/WimFile:$WimPath"
    }

    function Invoke-BsafeDismListOnce {
        param([Parameter(Mandatory = $true)] [string[]] $CmdArgs)
        $so = Join-Path $env:TEMP ("bsafe-dism-o-" + [Guid]::NewGuid().ToString("N") + ".txt")
        $se = Join-Path $env:TEMP ("bsafe-dism-e-" + [Guid]::NewGuid().ToString("N") + ".txt")
        try {
            $p = Start-Process -FilePath "dism.exe" -ArgumentList $CmdArgs -Wait -PassThru -NoNewWindow `
                -RedirectStandardOutput $so -RedirectStandardError $se
            $t = ""
            if (Test-Path -LiteralPath $so) { $t += [System.IO.File]::ReadAllText($so) }
            if (Test-Path -LiteralPath $se) { $t += [System.IO.File]::ReadAllText($se) }
            return @{ ExitCode = $p.ExitCode; Text = $t }
        }
        finally {
            Remove-Item -LiteralPath $so, $se -ErrorAction SilentlyContinue
        }
    }

    $r = Invoke-BsafeDismListOnce -CmdArgs @("/Get-WimInfo", $wf, "/English")
    if ($r.ExitCode -ne 0) {
        $r = Invoke-BsafeDismListOnce -CmdArgs @("/Get-ImageInfo", $wf, "/English")
    }

    if ($r.ExitCode -ne 0) {
        $snippet = if ([string]::IsNullOrEmpty($r.Text)) { "(empty output)" } else { $r.Text.Substring(0, [Math]::Min(800, $r.Text.Length)) }
        Write-Warning "DISM could not list images (exit $($r.ExitCode)) for: $WimPath`n$snippet"
        return @()
    }

    $m = [regex]::Matches($r.Text, '(?mi)^Index\s*:\s*(\d+)\s*$')
    $list = [System.Collections.Generic.List[int]]::new()
    foreach ($x in $m) {
        $n = [int]$x.Groups[1].Value
        if (-not $list.Contains($n)) { $list.Add($n) | Out-Null }
    }
    return @($list.ToArray())
}
