#Requires -Version 5.1
<#
.SYNOPSIS
  Builds the BSAFE Linux recovery ISO inside WSL and copies the .iso to a Windows folder (default: repo\dist).
  Requires a full repo checkout (includes bsafe_recovery_linux/ for the embedded bsafe-recovery binary).

.DESCRIPTION
  This produces a Debian/Ubuntu *live* hybrid ISO (Linux), not WinPE. There is no WPF recovery UI on the stick:
  at boot you get a text dialog menu plus bsafe-recovery on PATH. To make a bootable USB on Windows, flash
  the resulting .iso with Rufus (see recovery-linux/README.md).

.EXAMPLE
  pwsh -File recovery-linux\Build-FromWindows.ps1
  pwsh -File recovery-linux\Build-FromWindows.ps1 -OutputDirectory D:\ISO
#>
[CmdletBinding()]
param(
    [string] $OutputDirectory = "",
    [string] $WslDistribution = ""
)

# Continue: native tools (wsl, lb) write to stderr; Stop would abort long builds.
$ErrorActionPreference = "Continue"
$recoveryDir = $PSScriptRoot
$repoRoot = Split-Path -Parent $recoveryDir

if (-not $OutputDirectory) {
    $OutputDirectory = Join-Path $repoRoot "dist"
}
$null = New-Item -ItemType Directory -Force -Path $OutputDirectory

$winOut = (Resolve-Path $OutputDirectory).Path
$winScript = Join-Path $recoveryDir "build-live-iso.sh"

function Test-WslBash {
    param([string] $Distro = "")
    # WSL prints to stderr even for benign cases; Stop would abort before we try other distros.
    $oldEa = $ErrorActionPreference
    $ErrorActionPreference = 'SilentlyContinue'
    try {
        if ([string]::IsNullOrWhiteSpace($Distro)) {
            $null = & wsl.exe -e /bin/bash -lc "exit 0" 2>&1
        }
        else {
            $null = & wsl.exe -d $Distro -e /bin/bash -lc "exit 0" 2>&1
        }
        return ($LASTEXITCODE -eq 0)
    }
    finally {
        $ErrorActionPreference = $oldEa
    }
}

# docker-desktop (often the default *) has no userland bash; pick Ubuntu/Debian if needed.
if ([string]::IsNullOrWhiteSpace($WslDistribution)) {
    if (-not (Test-WslBash)) {
        $picked = $false
        foreach ($c in @('Ubuntu-24.04', 'Ubuntu-22.04', 'Ubuntu', 'Debian')) {
            if (Test-WslBash $c) {
                $WslDistribution = $c
                $picked = $true
                Write-Host "Using WSL distro: $c (default distro has no /bin/bash, e.g. docker-desktop)." -ForegroundColor Yellow
                break
            }
        }
        if (-not $picked) {
            throw @"
No WSL distro with /bin/bash found. Your default is often docker-desktop.
Install Ubuntu (Store) or run:  wsl --set-default Ubuntu-24.04
Then re-run, or pass:  -WslDistribution Ubuntu-24.04
"@
        }
    }
}
elseif (-not (Test-WslBash $WslDistribution)) {
    throw "WSL distro '$WslDistribution' does not run /bin/bash. Try: wsl -d $WslDistribution -e /bin/bash -lc 'echo ok'"
}

function Invoke-WslPath {
    param(
        [Parameter(Mandatory = $true)] [string] $WindowsPath,
        [string] $Distribution = ""
    )
    $p = (Resolve-Path -LiteralPath $WindowsPath).Path
    # wsl.exe + wslpath eat backslashes if passed raw (D:\foo becomes D:foo...). Use forward slashes.
    $pArg = $p -replace '\\', '/'
    if (-not [string]::IsNullOrWhiteSpace($Distribution)) {
        $o = & wsl.exe -d $Distribution wslpath -a $pArg 2>$null
    }
    else {
        $o = & wsl.exe wslpath -a $pArg 2>$null
    }
    if ($LASTEXITCODE -ne 0 -or [string]::IsNullOrWhiteSpace($o)) {
        if (-not [string]::IsNullOrWhiteSpace($Distribution)) {
            $detail = & wsl.exe -d $Distribution wslpath -a $pArg 2>&1 | Out-String
        }
        else {
            $detail = & wsl.exe wslpath -a $pArg 2>&1 | Out-String
        }
        throw "wslpath failed for: $WindowsPath -> $pArg (exit $LASTEXITCODE). $detail`nIs WSL installed and a distro registered?"
    }
    return ([string]$o).Trim()
}

$wslOut = Invoke-WslPath -WindowsPath $winOut -Distribution $WslDistribution
$wslScript = Invoke-WslPath -WindowsPath $winScript -Distribution $WslDistribution

$wslPrefix = @()
if (-not [string]::IsNullOrWhiteSpace($WslDistribution)) {
    $wslPrefix = @("-d", $WslDistribution)
}

Write-Host "WSL build: output -> $winOut" -ForegroundColor Cyan
Write-Host "You may be prompted for sudo inside WSL." -ForegroundColor DarkYellow

# Single-quoted inside bash; paths from wslpath are usually safe
$bashLine = "export BSAFE_COPY_ISO_TO_WINDOWS=" + (
    "'" + ($wslOut -replace "'", "'\''") + "'"
) + "; exec /bin/bash " + (
    "'" + ($wslScript -replace "'", "'\''") + "'"
)

# Use /bin/bash: default distro PATH may omit bash (execvpe(bash) failed).
if ($wslPrefix.Count -gt 0) {
    & wsl.exe @wslPrefix -e /bin/bash -lc $bashLine
}
else {
    & wsl.exe -e /bin/bash -lc $bashLine
}
if ($LASTEXITCODE -ne 0) {
    exit $LASTEXITCODE
}

Write-Host ""
Write-Host "================================================================" -ForegroundColor Green
Write-Host "  BSAFE recovery ISO — Windows summary" -ForegroundColor Green
Write-Host "================================================================" -ForegroundColor Green
Write-Host "Folder: $winOut" -ForegroundColor Cyan

$metaFile = Join-Path $winOut "bsafe-build-report.meta"
if (Test-Path -LiteralPath $metaFile) {
    Write-Host ""
    Write-Host "Build metadata (from WSL):" -ForegroundColor Cyan
    Get-Content -LiteralPath $metaFile | ForEach-Object { Write-Host "  $_" }
}
else {
    Write-Host ""
    Write-Host "Note: bsafe-build-report.meta not found in dist (see full report in the WSL output above)." -ForegroundColor DarkYellow
}

$isoFiles = Get-ChildItem -LiteralPath $winOut -Filter "*.iso" -File -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending
if ($isoFiles.Count -gt 0) {
    $latest = $isoFiles[0]
    Write-Host ""
    Write-Host "Newest ISO in dist: $($latest.Name)  ($([math]::Round($latest.Length / 1MB, 2)) MB)" -ForegroundColor Cyan
    Write-Host "SHA256 (compare to BSAFE_ISO_SHA256 in meta if present):" -ForegroundColor DarkGray
    $hashOut = & certutil.exe -hashfile $latest.FullName SHA256 2>&1
    $hashOut | ForEach-Object { Write-Host "  $_" }
}

Write-Host ""
Write-Host "Do you need to do anything?" -ForegroundColor Yellow
Write-Host "  YES: Flash that .iso with Rufus to your USB, then boot it." -ForegroundColor White
Write-Host "  After Rufus, leftover space becomes a writable BSAFE folder on first boot (or run tools\Ensure-RecoveryUsbDataFolder.ps1)." -ForegroundColor White
Write-Host "  On the live system run:  cat /etc/bsafe-recovery-manifest.txt" -ForegroundColor White
Write-Host "  NO:  Only if the WSL build printed ERROR above (fix build) or USB still wrong after a good flash (boot menu / device)." -ForegroundColor White
Write-Host ""
Write-Host "This is Linux live + bsafe-recovery + web UI, not WinPE / bsafe_recovery_ui.exe (WPF)." -ForegroundColor DarkGray
