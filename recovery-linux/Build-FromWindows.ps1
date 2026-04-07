#Requires -Version 5.1
<#
.SYNOPSIS
  Builds the BSAFE Linux recovery ISO inside WSL and copies the .iso to a Windows folder (default: repo\dist).

.EXAMPLE
  pwsh -File recovery-linux\Build-FromWindows.ps1
  pwsh -File recovery-linux\Build-FromWindows.ps1 -OutputDirectory D:\ISO
#>
[CmdletBinding()]
param(
    [string] $OutputDirectory = "",
    [string] $WslDistribution = ""
)

$ErrorActionPreference = "Stop"
$recoveryDir = $PSScriptRoot
$repoRoot = Split-Path -Parent $recoveryDir

if (-not $OutputDirectory) {
    $OutputDirectory = Join-Path $repoRoot "dist"
}
$null = New-Item -ItemType Directory -Force -Path $OutputDirectory

$winOut = (Resolve-Path $OutputDirectory).Path
$winScript = Join-Path $recoveryDir "build\run-wsl-or-native-build.sh"

function Invoke-WslPath([string] $WindowsPath) {
    $p = (Resolve-Path -LiteralPath $WindowsPath).Path
    $o = & wsl.exe wslpath -a $p 2>$null
    if ($LASTEXITCODE -ne 0 -or [string]::IsNullOrWhiteSpace($o)) {
        throw "wslpath failed for: $WindowsPath (is WSL installed and a distro registered?)"
    }
    return $o.Trim()
}

$wslOut = Invoke-WslPath $winOut
$wslScript = Invoke-WslPath $winScript

$wslPrefix = @()
if (-not [string]::IsNullOrWhiteSpace($WslDistribution)) {
    $wslPrefix = @("-d", $WslDistribution)
}

Write-Host "WSL build: output -> $winOut" -ForegroundColor Cyan
Write-Host "You may be prompted for sudo inside WSL." -ForegroundColor DarkYellow

# Single-quoted inside bash; paths from wslpath are usually safe
$bashLine = "export BSAFE_COPY_ISO_TO_WINDOWS=" + (
    "'" + ($wslOut -replace "'", "'\''") + "'"
) + "; exec bash " + (
    "'" + ($wslScript -replace "'", "'\''") + "'"
)

& wsl.exe @wslPrefix -e bash -lc $bashLine
if ($LASTEXITCODE -ne 0) {
    exit $LASTEXITCODE
}

Write-Host "Done. ISO should be in: $winOut" -ForegroundColor Green
