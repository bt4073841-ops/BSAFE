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

.PARAMETER UsbVolumeLabel
  File system label applied to the USB volume after MakeWinPEMedia (default: BSAFE Recovery).
  FAT32 allows at most 11 characters; the script truncates automatically and uses BSAFE Recov if needed.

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
    [switch] $ForceMedia,
    [string] $UsbVolumeLabel = "BSAFE Recovery"
)

$ErrorActionPreference = "Stop"
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
Set-Location -LiteralPath $RepoRoot

function Install-FileOverMountedImage {
    param(
        [Parameter(Mandatory = $true)] [string] $SourcePath,
        [Parameter(Mandatory = $true)] [string] $DestPath
    )
    if (-not (Test-Path -LiteralPath $SourcePath)) {
        throw "Install-FileOverMountedImage: source missing: $SourcePath"
    }
    $destParent = Split-Path -Parent $DestPath
    if (-not (Test-Path -LiteralPath $destParent)) {
        throw "Install-FileOverMountedImage: parent missing: $destParent"
    }

    $takeown = Join-Path $env:SystemRoot "System32\takeown.exe"
    $icacls = Join-Path $env:SystemRoot "System32\icacls.exe"

    function Grant-AndStripProtectedFile {
        param([string] $Path)
        if (-not (Test-Path -LiteralPath $Path)) { return }
        cmd.exe /c "attrib -R -S -H ""$Path""" | Out-Null
        if (Test-Path -LiteralPath $takeown) {
            & $takeown /F $Path /A 2>&1 | Out-Null
            & $takeown /F $Path 2>&1 | Out-Null
        }
        if (Test-Path -LiteralPath $icacls) {
            & $icacls $Path /grant:r "*S-1-5-32-544:(F)" 2>&1 | Out-Null
            try {
                $who = [System.Security.Principal.WindowsIdentity]::GetCurrent().Name
                if ($who) { & $icacls $Path /grant:r "${who}:(F)" 2>&1 | Out-Null }
            }
            catch { /* ignore */ }
        }
    }

    if (Test-Path -LiteralPath $DestPath) {
        Grant-AndStripProtectedFile -Path $DestPath
        Remove-Item -LiteralPath $DestPath -Force -ErrorAction SilentlyContinue

        if (-not (Test-Path -LiteralPath $DestPath)) {
            try {
                Copy-Item -LiteralPath $SourcePath -Destination $DestPath -Force -ErrorAction Stop
                return $true
            }
            catch {
                Write-Warning "Install-FileOverMountedImage: copy after remove failed: $_"
                return $false
            }
        }

        Grant-AndStripProtectedFile -Path $DestPath
        try {
            [System.IO.File]::Copy($SourcePath, $DestPath, $true)
            return $true
        }
        catch { }

        cmd.exe /c "copy /Y ""$SourcePath"" ""$DestPath""" | Out-Null
        if ((Test-Path -LiteralPath $DestPath) -and ((Get-Item -LiteralPath $SourcePath).Length -eq (Get-Item -LiteralPath $DestPath).Length)) {
            return $true
        }

        Write-Warning "Install-FileOverMountedImage: could not replace protected file: $DestPath (run elevated; PE still builds with stock wallpaper)."
        return $false
    }

    try {
        Copy-Item -LiteralPath $SourcePath -Destination $DestPath -Force -ErrorAction Stop
        return $true
    }
    catch {
        Write-Warning "Install-FileOverMountedImage: $_"
        return $false
    }
}

function Write-BsafeWinPeWallpaper {
    param(
        [string] $HeroPath,
        [string] $BannerPath,
        [string] $OutJpgPath
    )
    if (-not (Test-Path -LiteralPath $HeroPath)) { return $false }
    $tile = $null
    $bmp = $null
    $g = $null
    $ban = $null
    $tempJpg = $null
    try {
        Add-Type -AssemblyName System.Drawing
        $tile = [System.Drawing.Image]::FromFile((Resolve-Path -LiteralPath $HeroPath).Path)
        $w, $h = 1920, 1080
        $bmp = New-Object System.Drawing.Bitmap $w, $h, ([System.Drawing.Imaging.PixelFormat]::Format24bppRgb)
        $g = [System.Drawing.Graphics]::FromImage($bmp)
        $g.Clear([System.Drawing.Color]::FromArgb(16, 18, 36))
        for ($x = 0; $x -lt $w; $x += $tile.Width) {
            for ($y = 0; $y -lt $h; $y += $tile.Height) {
                $g.DrawImage($tile, $x, $y)
            }
        }
        if (Test-Path -LiteralPath $BannerPath) {
            $ban = [System.Drawing.Image]::FromFile((Resolve-Path -LiteralPath $BannerPath).Path)
            $bh = 72
            $bw = [int][Math]::Round($ban.Width * ($bh / [double]$ban.Height))
            $g.DrawImage($ban, 40, 28, $bw, $bh)
        }
        # GDI+ often fails saving JPEG directly onto a DISM-mounted path; write to %TEMP% then copy.
        $tempJpg = Join-Path ([System.IO.Path]::GetTempPath()) ("bsafe-winpe-" + [Guid]::NewGuid().ToString("N") + ".jpg")
        $bmp.Save($tempJpg, [System.Drawing.Imaging.ImageFormat]::Jpeg)
        if (-not (Install-FileOverMountedImage -SourcePath $tempJpg -DestPath $OutJpgPath)) {
            return $false
        }
        return $true
    }
    catch {
        Write-Warning "Could not composite winpe.jpg (falling back to hero copy if possible): $_"
        return $false
    }
    finally {
        if ($null -ne $g) { $g.Dispose() }
        if ($null -ne $bmp) { $bmp.Dispose() }
        if ($null -ne $ban) { $ban.Dispose() }
        if ($null -ne $tile) { $tile.Dispose() }
        if ($null -ne $tempJpg -and (Test-Path -LiteralPath $tempJpg)) {
            Remove-Item -LiteralPath $tempJpg -Force -ErrorAction SilentlyContinue
        }
    }
}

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

    # Branded WinPE desktop wallpaper (hero tile + banner) for the gap before WPF appears.
    $Sys32 = Join-Path $MountDir "Windows\System32"
    $WinpeJpg = Join-Path $Sys32 "winpe.jpg"
    $HeroSrc = Join-Path $PublishDir "Assets\hero-bg-tile.jpg"
    $BannerSrc = Join-Path $PublishDir "Assets\banner-main.png"
    if (Write-BsafeWinPeWallpaper -HeroPath $HeroSrc -BannerPath $BannerSrc -OutJpgPath $WinpeJpg) {
        Write-Host "winpe.jpg: wrote composite hero + banner." -ForegroundColor DarkGray
    }
    elseif (Test-Path -LiteralPath $HeroSrc) {
        if (Install-FileOverMountedImage -SourcePath $HeroSrc -DestPath $WinpeJpg) {
            Write-Host "winpe.jpg: copied hero only (composite failed or banner missing)." -ForegroundColor DarkGray
        }
        else {
            Write-Warning "winpe.jpg: left as stock image (could not take ownership or replace file; run Build-RecoveryIso from an elevated Administrator PowerShell)."
        }
    }

    # Do not replace winpeshl.ini: LaunchApps syntax varies by ADK and is easy to break (black screen:
    # "no commands were successfully launched"). Keep copype's default winpeshl.ini and replace startnet.cmd instead.
    # Many copype WinPE images do not include wscript.exe; fall back to plain cmd + exe when it is missing.
    $StartNetPath = Join-Path $Sys32 "startnet.cmd"
    $pfBsafe = '%ProgramFiles%\' + $StagingName
    $startNetLines = @(
        '@echo off'
        'REM BSAFE Recovery (Build-RecoveryIso.ps1). Use wscript+BootHidden.vbs if present; else wpeinit + LoadUsbDrivers + UI exe.'
        ('set "BSAFEPE={0}"' -f $pfBsafe)
        'if exist "%SystemRoot%\System32\wscript.exe" ('
        '  start "" /wait "%SystemRoot%\System32\wscript.exe" //Nologo //B "%BSAFEPE%\BootHidden.vbs"'
        ') else ('
        '  wpeinit >nul 2>&1'
        '  if exist "%BSAFEPE%\LoadUsbDrivers.cmd" call "%BSAFEPE%\LoadUsbDrivers.cmd" >nul 2>&1'
        '  start "" /wait "%BSAFEPE%\bsafe_recovery_ui.exe"'
        ')'
        'exit'
    )
    Set-Content -LiteralPath $StartNetPath -Value ($startNetLines -join "`r`n") -Encoding ASCII
    Write-Host "startnet.cmd -> wscript BootHidden.vbs if wscript exists, else direct bsafe_recovery_ui.exe." -ForegroundColor DarkGray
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

function Set-RecoveryUsbVolumeLabel {
    param(
        [Parameter(Mandatory = $true)] [string] $DriveLetterColon,
        [Parameter(Mandatory = $true)] [string] $Label
    )
    $letterPart = $DriveLetterColon.TrimEnd('\').TrimEnd(':').ToUpperInvariant()
    if ($letterPart.Length -ne 1 -or ($letterPart -notmatch '^[A-Z]$')) {
        Write-Warning "Set-RecoveryUsbVolumeLabel: invalid drive '$DriveLetterColon' (label not changed)."
        return
    }
    $driveChar = [char]$letterPart

    $clean = ($Label -replace '[\\*:/<>?|"]+', '').Trim()
    if ([string]::IsNullOrWhiteSpace($clean)) { $clean = "BSAFE" }

    $vol = Get-Volume -DriveLetter $driveChar -ErrorAction SilentlyContinue
    if (-not $vol) {
        Write-Warning "Could not read volume for drive ${letterPart}: (label not changed)."
        return
    }

    $max = 32
    $fs = $vol.FileSystemType
    if ($fs -eq 'FAT32' -or $fs -eq 'FAT') { $max = 11 }
    elseif ($fs -eq 'NTFS') { $max = 32 }
    elseif ($fs -eq 'exFAT') { $max = 32 }

    $use = $clean
    if ($use.Length -gt $max) {
        $use = $use.Substring(0, $max).TrimEnd()
        Write-Host "USB volume label truncated to $max characters for $fs filesystem: ""$use""" -ForegroundColor DarkGray
    }

    try {
        Set-Volume -DriveLetter $driveChar -NewFileSystemLabel $use -ErrorAction Stop
        Write-Host "USB volume label: $use" -ForegroundColor Green
    }
    catch {
        Write-Warning "Could not set USB volume label to '$use': $_"
    }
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
    Set-RecoveryUsbVolumeLabel -DriveLetterColon $UsbDest -Label $UsbVolumeLabel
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
