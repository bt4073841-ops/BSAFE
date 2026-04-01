#Requires -Version 5.1
<#
.SYNOPSIS
  Builds bsafe_recovery.exe, publishes self-contained bsafe_recovery_ui, WinPE ISO and/or USB.

.DESCRIPTION
  Steps: MSBuild Recovery|x64, dotnet publish with BSAFE_RECOVERY_MEDIA, copy CLI next to GUI,
  then copype + DISM mount boot.wim + file copy + commit + MakeWinPEMedia (/iso and/or /ufd).
  Run from an elevated PowerShell. Install Windows ADK (Deployment Tools) so copype, DISM, and MakeWinPEMedia are available.

.PARAMETER WorkDir
  WinPE working directory (default: repo\dist\winpe-work). Removed before copype if present.
  Do not use '.' or '..' (they resolve to the repo root and would be rejected).

.PARAMETER StagingName
  Subfolder under Program Files on WinPE (default: BSAFE)

.PARAMETER SkipIso
  Stop after publishing to dist\recovery-publish (no WinPE / media)

.PARAMETER UsbDrive
  Optional drive letter for a bootable USB stick (e.g. I or I:). Uses MakeWinPEMedia /ufd instead of /iso.
  The tool formats that drive (you will get a confirmation unless -ForceMedia).

.PARAMETER ForceMedia
  Passes /f to MakeWinPEMedia: skip format/overwrite confirmation (USB or ISO).

.EXAMPLE
  Set-Location F:\BSAFE
  .\tools\Build-RecoveryIso.ps1

.EXAMPLE
  .\tools\Build-RecoveryIso.ps1 -UsbDrive I
#>
param(
    [string] $WorkDir = "",
    [string] $StagingName = "BSAFE",
    [switch] $SkipIso,
    [string] $UsbDrive = "",
    [switch] $ForceMedia
)

$ErrorActionPreference = "Stop"
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
Set-Location -LiteralPath $RepoRoot

$PublishDir = Join-Path $RepoRoot "dist\recovery-publish"

# Absolute path under repo. Do not pass -WorkDir '.' or '..' (that would resolve to F:\BSAFE and wipe the repo).
$wd = ([string]$WorkDir).Trim()
if ([string]::IsNullOrWhiteSpace($wd) -or $wd -eq "." -or $wd -eq "..") {
    $WorkDir = Join-Path $RepoRoot "dist\winpe-work"
} elseif (-not [System.IO.Path]::IsPathRooted($wd)) {
    $WorkDir = Join-Path $RepoRoot $wd
} else {
    $WorkDir = $wd
}
$WorkDir = [System.IO.Path]::GetFullPath($WorkDir)
$repoFull = [System.IO.Path]::GetFullPath($RepoRoot.TrimEnd('\', '/'))
if ($WorkDir.TrimEnd('\', '/') -eq $repoFull) {
    throw "WinPE WorkDir resolved to the repo root ($repoFull). Omit -WorkDir or use dist\winpe-work (never '.' or '..')."
}
Write-Host "WinPE work dir: $WorkDir" -ForegroundColor DarkGray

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

# copype creates <WorkDir> itself; it fails if the path already exists.
if (Test-Path -LiteralPath $WorkDir) {
    try {
        Remove-Item -LiteralPath $WorkDir -Recurse -Force -ErrorAction Stop
    } catch {
        throw "Could not remove WinPE work dir: $WorkDir. Close Explorer or apps using it, then retry. ($_)"
    }
}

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
    $LoadDrivers = 'if exist "%ProgramFiles%\' + $StagingName + '\LoadUsbDrivers.cmd" call "%ProgramFiles%\' + $StagingName + '\LoadUsbDrivers.cmd" >nul 2>&1'
    $GuiLine = '"%SystemRoot%\System32\wscript.exe" //Nologo //B "%ProgramFiles%\' + $StagingName + '\LaunchRecoveryUi.vbs"'
    if (Test-Path $StartNet) {
        Add-Content -LiteralPath $StartNet -Value "`r`n$LoadDrivers`r`n$GuiLine`r`nexit`r`n" -Encoding ASCII
    } else {
        Write-Warning "startnet.cmd missing; add: $LoadDrivers then $GuiLine then exit"
    }
}
finally {
    Write-Host "== DISM Unmount-Image (commit) ==" -ForegroundColor Cyan
    dism /Unmount-Image /MountDir:$MountDir /Commit
    if ($LASTEXITCODE -ne 0) { throw "DISM Unmount failed." }
}

function Normalize-UsbDriveLetter([string]$raw) {
    $t = $raw.Trim()
    if ([string]::IsNullOrWhiteSpace($t)) { return $null }
    if ($t.Length -eq 1 -and $t -match '^[A-Za-z]$') { return ($t.ToUpperInvariant() + ':') }
    if ($t.Length -eq 2 -and $t[1] -eq ':' -and ($t[0] -match '[A-Za-z]')) { return ($t[0].ToString().ToUpperInvariant() + ':') }
    throw "UsbDrive must be a letter or drive like I: (got '$raw')."
}

$UsbDest = $null
if (-not [string]::IsNullOrWhiteSpace($UsbDrive)) {
    $UsbDest = Normalize-UsbDriveLetter $UsbDrive
    $usbRoot = $UsbDest + '\'
    if (-not (Test-Path -LiteralPath $usbRoot)) {
        throw "USB path not found: $UsbDest\ (insert the stick and pick the correct letter)."
    }
    Write-Warning "MakeWinPEMedia /ufd will format $UsbDest and erase all data on that volume. Confirm in the prompt unless you used -ForceMedia."
}

if ($UsbDest) {
    Write-Host "== MakeWinPEMedia /ufd $UsbDest ==" -ForegroundColor Cyan
    if ($ForceMedia) {
        & MakeWinPEMedia /ufd /f $WorkDir $UsbDest
    } else {
        & MakeWinPEMedia /ufd $WorkDir $UsbDest
    }
    if ($LASTEXITCODE -ne 0) { throw "MakeWinPEMedia /ufd failed." }
    $UsbDriversDir = Join-Path $UsbDest "BSAFE-PE-Drivers"
    New-Item -ItemType Directory -Path $UsbDriversDir -Force | Out-Null
    $ReadmeSrc = Join-Path $RepoRoot "tools\recovery-pe\BSAFE-PE-Drivers-README.txt"
    if (Test-Path $ReadmeSrc) {
        Copy-Item -LiteralPath $ReadmeSrc (Join-Path $UsbDriversDir "README.txt") -Force
    }
    Write-Host "Drop driver packages under: $UsbDriversDir" -ForegroundColor Green
    Write-Host "Bootable USB: $UsbDest" -ForegroundColor Green
} else {
    $IsoOut = Join-Path $RepoRoot "dist\BSAFE-Recovery.iso"
    $IsoParent = Split-Path $IsoOut -Parent
    if (-not (Test-Path $IsoParent)) { New-Item -ItemType Directory -Path $IsoParent -Force | Out-Null }

    Write-Host "== MakeWinPEMedia /iso ==" -ForegroundColor Cyan
    if ($ForceMedia) {
        & MakeWinPEMedia /iso /f $WorkDir $IsoOut
    } else {
        & MakeWinPEMedia /iso $WorkDir $IsoOut
    }
    if ($LASTEXITCODE -ne 0) { throw "MakeWinPEMedia failed." }

    Write-Host "ISO: $IsoOut" -ForegroundColor Green
}
