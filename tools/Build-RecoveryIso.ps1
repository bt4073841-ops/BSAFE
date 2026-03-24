#Requires -Version 5.1
<#
.SYNOPSIS
  Builds bsafe_recovery.exe, publishes self-contained bsafe_recovery_ui, optional WinPE ISO.

.DESCRIPTION
  Steps: MSBuild Recovery|x64, dotnet publish with BSAFE_RECOVERY_MEDIA, copy CLI next to GUI,
  then copype + DISM mount boot.wim + file copy + commit + MakeWinPEMedia /iso.
  Run from an elevated PowerShell. Install Windows ADK (Deployment Tools) so copype, DISM, and MakeWinPEMedia are available.

.PARAMETER WorkDir
  WinPE working directory (default: repo\dist\winpe-work). Deleted and recreated if present.

.PARAMETER StagingName
  Subfolder under Program Files on WinPE (default: BSAFE)

.PARAMETER SkipIso
  Stop after publishing to dist\recovery-publish (no WinPE / ISO)

.EXAMPLE
  Set-Location F:\BSAFE
  .\tools\Build-RecoveryIso.ps1
#>
param(
    [string] $WorkDir = "",
    [string] $StagingName = "BSAFE",
    [switch] $SkipIso
)

$ErrorActionPreference = "Stop"
$RepoRoot = Resolve-Path (Join-Path $PSScriptRoot "..")
Set-Location $RepoRoot

$PublishDir = Join-Path $RepoRoot "dist\recovery-publish"
if ([string]::IsNullOrWhiteSpace($WorkDir)) {
    $WorkDir = Join-Path $RepoRoot "dist\winpe-work"
}
$WorkDir = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($WorkDir)

$MsBuild = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -requires Microsoft.Component.MSBuild -find "MSBuild\**\Bin\MSBuild.exe" 2>$null | Select-Object -First 1
if (-not $MsBuild -or -not (Test-Path $MsBuild)) {
    throw "MSBuild not found. Install Visual Studio Build Tools or use a Developer PowerShell."
}

Write-Host "== MSBuild: bsafe (Recovery|x64) ==" -ForegroundColor Cyan
& $MsBuild "$RepoRoot\BSAFE.sln" /t:bsafe /p:Configuration=Recovery /p:Platform=x64 /v:m
if ($LASTEXITCODE -ne 0) { throw "Native recovery build failed." }

$RecoveryExe = Join-Path $RepoRoot "x64\Recovery\bsafe_recovery.exe"
if (-not (Test-Path $RecoveryExe)) { throw "Missing $RecoveryExe" }

Write-Host "== dotnet publish bsafe_recovery_ui ==" -ForegroundColor Cyan
dotnet publish "$RepoRoot\bsafe_ui\bsafe_ui.csproj" -c Release -r win-x64 --self-contained true `
    -p:BSAFE_RECOVERY_MEDIA=true -o $PublishDir -v minimal
if ($LASTEXITCODE -ne 0) { throw "dotnet publish failed." }

Copy-Item -Force $RecoveryExe $PublishDir

$ShellLauncher = Join-Path $PublishDir "BSAFE_Recovery_Shell.cmd"
@'
@echo off
set PATH=%~dp0;%PATH%
title BSAFE Recovery
echo BSAFE Recovery   GUI: bsafe_recovery_ui.exe   CLI: bsafe_recovery.exe
echo.
cmd /k
'@ | Set-Content -LiteralPath $ShellLauncher -Encoding ASCII

Write-Host "Published: $PublishDir" -ForegroundColor Green

if ($SkipIso) {
    Write-Host "SkipIso: copy the publish folder into WinPE after mounting boot.wim (see docs/developer/bsafe/PE_RECOVERY.html)." -ForegroundColor Yellow
    exit 0
}

foreach ($tool in @("copype", "MakeWinPEMedia")) {
    if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) {
        throw "ADK tool '$tool' not on PATH. Open 'Deployment and Imaging Tools Environment' or add ADK Deployment Tools to PATH."
    }
}

if (Test-Path $WorkDir) { Remove-Item -Recurse -Force $WorkDir }
New-Item -ItemType Directory -Path $WorkDir -Force | Out-Null

Write-Host "== copype amd64 ==" -ForegroundColor Cyan
& copype amd64 $WorkDir
if ($LASTEXITCODE -ne 0) { throw "copype failed." }

$BootWim = Join-Path $WorkDir "media\sources\boot.wim"
if (-not (Test-Path $BootWim)) { throw "boot.wim not found: $BootWim" }

$MountDir = Join-Path $WorkDir "mount"
New-Item -ItemType Directory -Path $MountDir -Force | Out-Null

Write-Host "== DISM Mount-Image ==" -ForegroundColor Cyan
dism /Mount-Image /ImageFile:$BootWim /Index:1 /MountDir:$MountDir
if ($LASTEXITCODE -ne 0) { throw "DISM Mount-Image failed." }

try {
    $Dest = Join-Path $MountDir "Program Files\$StagingName"
    New-Item -ItemType Directory -Path $Dest -Force | Out-Null
    Copy-Item -Recurse -Force (Join-Path $PublishDir "*") $Dest

    $StartNet = Join-Path $MountDir "Windows\System32\startnet.cmd"
    $Line = 'start "BSAFE Recovery" "%ProgramFiles%\' + $StagingName + '\bsafe_recovery_ui.exe"'
    if (Test-Path $StartNet) {
        Add-Content -LiteralPath $StartNet -Value "`r`n$Line`r`n" -Encoding ASCII
    } else {
        Write-Warning "startnet.cmd missing; add: $Line"
    }
}
finally {
    Write-Host "== DISM Unmount-Image (commit) ==" -ForegroundColor Cyan
    dism /Unmount-Image /MountDir:$MountDir /Commit
    if ($LASTEXITCODE -ne 0) { throw "DISM Unmount failed." }
}

$IsoOut = Join-Path $RepoRoot "dist\BSAFE-Recovery.iso"
$IsoParent = Split-Path $IsoOut -Parent
if (-not (Test-Path $IsoParent)) { New-Item -ItemType Directory -Path $IsoParent -Force | Out-Null }

Write-Host "== MakeWinPEMedia /iso ==" -ForegroundColor Cyan
& MakeWinPEMedia /iso $WorkDir $IsoOut
if ($LASTEXITCODE -ne 0) { throw "MakeWinPEMedia failed." }

Write-Host "ISO: $IsoOut" -ForegroundColor Green
