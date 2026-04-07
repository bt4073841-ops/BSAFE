#Requires -Version 5.1
<#
.SYNOPSIS
  Builds bsafe_recovery.exe, publishes self-contained bsafe_recovery_ui, WinPE ISO and/or USB.

.DESCRIPTION
  Steps: MSBuild Recovery|x64, dotnet publish with BSAFE_RECOVERY_MEDIA, copy CLI next to GUI,
  then copype + DISM mount boot.wim + file copy + commit + MakeWinPEMedia (/iso and/or /ufd).
  Run from an elevated PowerShell. Install Windows ADK (Deployment Tools) so copype, DISM, and MakeWinPEMedia are available.
  When optional packages are applied, WLAN support for netsh is merged from WinRE when a source is found: explicit -WifiSourceWinReWim, host %SystemRoot%\System32\Recovery\winre.wim, BSAFE_WINRE_WIM, BSAFE_INSTALL_WIM or any drive\sources\install.wim|install.esd (extracts nested winre.wim), or -WifiWinReDownloadUrl / BSAFE_WIFI_WINRE_URL (https). Omit merge with -SkipWifiMergeFromHostWinRe.
  Alternatively, run tools\Export-PeWifiResourcesFromWinRe.ps1 once to fill tools\PeWifiResources (gitignored DLLs + Microsoft-NetSh.reg); Build-RecoveryIso overlays that folder after packages and WinRE merge when tools\PeWifiResources\System32\wlancfg.dll exists.

  On each run, tools/Verify-PeBootScriptParity.ps1 checks that BootHidden.vbs and BootPeCoreFragment.vbs stay aligned; System32\BsafePeBoot.vbs is built from the same fragment when winpeshl direct launch is enabled.
  When install.wim|install.esd is resolved, the build injects a filtered driver set by default: Ethernet and Wi-Fi (Net), chipset and platform (System), USB, and mass storage (HDC, SCSIAdapter, DiskDrive, MTD). Use -InjectAllDriversFromInstallWim for the entire exportable store (much larger boot.wim). Use -SkipDriverInjectFromInstallMedia to inject nothing from setup media.

.PARAMETER WorkDir
  WinPE working directory (default: repo\dist\winpe-work). Removed before copype if present.
  Do not use '.' or '..' (they resolve to the repo root and would be rejected).

.PARAMETER StagingName
  Single folder name under Program Files on WinPE (default BSAFE). Trimmed; cannot be empty. Must not contain quotes, path separators, or the characters < > : * ? |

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

.PARAMETER SkipWinPePowerShell
  Skip all DISM optional WinPE packages (no PowerShell in PE).

.PARAMETER WinPeMinimalOptionalPackages
  Add only the core PowerShell stack (WMI, NetFx, Scripting, PowerShell) plus the WinPE Wi-Fi optional package when the .cab exists (needed for netsh wlan in Recovery). Omits DISM cmdlets, StorageWMI, RNDIS, BitLocker-related packages, etc., for a smaller boot.wim.

.PARAMETER RequireWinPeWifiPackage
  After optional packages and optional WinRE merge, fail the build if PE still has no Wi-Fi stack (wlancfg.dll missing). That is already the default when optional packages are enabled unless you pass -AllowRecoveryMediaWithoutWifi; use -RequireWinPeWifiPackage to enforce Wi-Fi even when -AllowRecoveryMediaWithoutWifi is set.

.PARAMETER AllowRecoveryMediaWithoutWifi
  Allow the build to succeed without wlancfg.dll when optional WinPE packages are enabled (e.g. CI agents with no WinRE or install media). Prefer supplying a WinRE source so recovery Wi-Fi works.

.PARAMETER SkipAutoPeWifiResourcesExport
  Do not run tools\Export-PeWifiResourcesFromWinRe.ps1 automatically when tools\PeWifiResources is empty but a winre.wim path is available (host or resolved from install media).

.PARAMETER WifiWinReDownloadUrl
  HTTPS URL to download winre.wim for the merge step (your own host or internal mirror; Microsoft does not publish a stable public winre-only URL). Same Windows generation as your ADK WinPE. Overrides env BSAFE_WIFI_WINRE_URL when both are set.

.PARAMETER SkipWinPeBitLockerPackages
  Skip WinPE-SecureStartup and WinPE-PlatformID (smaller image). Keeps WinPE-EnhancedStorage and StorageWMI when not using -WinPeMinimalOptionalPackages.

.PARAMETER WinPeLang
  Language tag for optional language-specific WinPE cabs under WinPE_OCs\<tag> (default en-us). Applied after each neutral cab when a matching *_<tag>.cab exists.

.PARAMETER DisableWinpeshlDirectLaunch
  Keep the stock copype winpeshl.ini (cmd.exe runs startnet.cmd). By default, when optional packages are applied (wscript present), the script replaces winpeshl.ini so WinPE starts wscript.exe directly against System32\BsafePeBoot.vbs, avoiding a visible black console during wpeinit.

.PARAMETER SkipPeBootSplash
  Do not install BsafePeBootSplash.hta (no bottom status strip during wpeinit). The OEM logo before that is still firmware, not WinPE.

.PARAMETER CleanupDismMountpoints
  Before copype, run dism /Cleanup-Mountpoints to clear stale WIM mount registrations (use after a failed or interrupted build when DISM cannot mount boot.wim).

.PARAMETER WifiSourceWinReWim
  Path to a Windows RE image (winre.wim) from the same Windows generation as your ADK WinPE. Microsoft documents WinPE-WiFi-Package as included in winre.wim but often not shipped as a separate .cab in the ADK; merging copies WLAN DLLs and the NetSh registry branch so netsh shows the wlan context.

.PARAMETER WifiSourceWinReIndex
  WIM index when mounting WifiSourceWinReWim (default 1).

.PARAMETER WifiMergeFromHostWinRe
  Shorthand for WifiSourceWinReWim = %SystemRoot%\System32\Recovery\winre.wim on the build machine (elevated build on a full Windows install).

.PARAMETER SkipWifiMergeFromHostWinRe
  Do not merge netsh wlan from WinRE (skips host, env, install-image extraction, and download resolution for this step). tools\PeWifiResources is still applied when System32\wlancfg.dll is present there.

.PARAMETER InjectAllDriversFromInstallWim
  After WLAN merge / PeWifiResources, DISM Export-Driver (entire third-party store) then Add-Driver /Recurse into WinPE. Much larger than the default filtered inject. Omit this switch for Ethernet, Wi-Fi, chipset, USB, and mass-storage classes only.

.PARAMETER SkipDriverInjectFromInstallMedia
  Do not inject drivers from install.wim|install.esd even when that image is found. Does not affect USB folder BSAFE-PE-Drivers or other driver sources.

.PARAMETER DriverInjectInstallWim
  Path to install.wim or install.esd for driver inject (optional if BSAFE_INSTALL_WIM or disc detection finds media).

.PARAMETER DriverInjectInstallWimIndex
  1-based WIM/ESD index to mount for driver export (default 1). Use the same index as the Windows edition you are targeting (e.g. Pro). List indices with: dism /Get-WimInfo /WimFile:path\to\install.wim

.EXAMPLE
  Set-Location F:\BSAFE
  .\tools\Build-RecoveryIso.ps1

.EXAMPLE
  .\tools\Build-RecoveryIso.ps1 -UsbDrive I

.EXAMPLE
  .\tools\Build-RecoveryIso.ps1 -UsbDrive I -DriverInjectInstallWim "E:\sources\install.wim" -DriverInjectInstallWimIndex 6

.EXAMPLE
  .\tools\Build-RecoveryIso.ps1 -SkipDriverInjectFromInstallMedia

.EXAMPLE
  .\tools\Build-RecoveryIso.ps1 -UsbDrive I -InjectAllDriversFromInstallWim -DriverInjectInstallWim "E:\sources\install.wim" -DriverInjectInstallWimIndex 6
#>
param(
    [string] $WorkDir = "",
    [string] $StagingName = "BSAFE",
    [switch] $SkipIso,
    [string] $UsbDrive = "",
    [switch] $ForceMedia,
    [string] $UsbVolumeLabel = "BSAFE Recovery",
    [switch] $SkipWinPePowerShell,
    [switch] $WinPeMinimalOptionalPackages,
    [switch] $SkipWinPeBitLockerPackages,
    [string] $WinPeLang = "en-us",
    [switch] $DisableWinpeshlDirectLaunch,
    [switch] $SkipPeBootSplash,
    [switch] $RequireWinPeWifiPackage,
    [switch] $CleanupDismMountpoints,
    [string] $WifiSourceWinReWim = "",
    [int] $WifiSourceWinReIndex = 1,
    [switch] $WifiMergeFromHostWinRe,
    [switch] $SkipWifiMergeFromHostWinRe,
    [string] $WifiWinReDownloadUrl = "",
    [switch] $AllowRecoveryMediaWithoutWifi,
    [switch] $SkipAutoPeWifiResourcesExport,
    [switch] $InjectAllDriversFromInstallWim,
    [switch] $SkipDriverInjectFromInstallMedia,
    [string] $DriverInjectInstallWim = "",
    [int] $DriverInjectInstallWimIndex = 1
)

$ErrorActionPreference = "Stop"
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
Set-Location -LiteralPath $RepoRoot

& (Join-Path $PSScriptRoot "Verify-PeBootScriptParity.ps1") -RepoRoot $RepoRoot

. (Join-Path $PSScriptRoot "Bsafe-DismWimIndices.ps1")

$StagingName = $StagingName.Trim()
if ([string]::IsNullOrWhiteSpace($StagingName)) {
    throw "StagingName cannot be empty or whitespace."
}
if ($StagingName -match '["\r\n\\/<>:*?|]') {
    throw "StagingName must be a single folder name under Program Files (no quotes, path separators, or wildcard characters). Got: '$StagingName'"
}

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

function Write-BsafeWinPeSolidWallpaper {
    param([string] $OutJpgPath)
    $bmp = $null
    $g = $null
    $tempJpg = $null
    try {
        Add-Type -AssemblyName System.Drawing
        $w, $h = 1920, 1080
        $bmp = New-Object System.Drawing.Bitmap $w, $h, ([System.Drawing.Imaging.PixelFormat]::Format24bppRgb)
        $g = [System.Drawing.Graphics]::FromImage($bmp)
        $g.Clear([System.Drawing.Color]::FromArgb(16, 18, 36))
        $tempJpg = Join-Path ([System.IO.Path]::GetTempPath()) ("bsafe-winpe-solid-" + [Guid]::NewGuid().ToString("N") + ".jpg")
        $bmp.Save($tempJpg, [System.Drawing.Imaging.ImageFormat]::Jpeg)
        if (-not (Install-FileOverMountedImage -SourcePath $tempJpg -DestPath $OutJpgPath)) {
            return $false
        }
        return $true
    }
    catch {
        Write-Warning "Could not write solid winpe.jpg: $_"
        return $false
    }
    finally {
        if ($null -ne $g) { $g.Dispose() }
        if ($null -ne $bmp) { $bmp.Dispose() }
        if ($null -ne $tempJpg -and (Test-Path -LiteralPath $tempJpg)) {
            Remove-Item -LiteralPath $tempJpg -Force -ErrorAction SilentlyContinue
        }
    }
}

function Test-BsafeRunningElevated {
    $id = [Security.Principal.WindowsIdentity]::GetCurrent()
    $p = New-Object Security.Principal.WindowsPrincipal($id)
    return $p.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Get-BsafeDismRegisteredMountDirs {
    $set = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    $lines = @(& dism.exe /Get-MountedImageInfo /English 2>&1)
    foreach ($line in $lines) {
        $t = [string]$line
        if ($t -match '^\s*Mount\s+Dir\s*:\s*(.+?)\s*$') {
            try {
                $p = [System.IO.Path]::GetFullPath($matches[1].Trim().TrimEnd('\', '/'))
                if (-not [string]::IsNullOrWhiteSpace($p)) { [void]$set.Add($p) }
            }
            catch { /* ignore */ }
        }
    }
    return $set
}

function Show-BsafeDismTroubleshootHints {
    Write-Host ""
    Write-Host "DISM / WinPE mount troubleshooting:" -ForegroundColor Yellow
    $logDir = Join-Path $env:SystemRoot "Logs\DISM"
    if (Test-Path -LiteralPath $logDir) {
        $latest = Get-ChildItem -LiteralPath $logDir -File -ErrorAction SilentlyContinue |
            Where-Object { $_.Extension -eq ".log" } |
            Sort-Object LastWriteTime -Descending |
            Select-Object -First 1
        if ($latest) {
            Write-Host "  Latest log: $($latest.FullName)" -ForegroundColor Gray
        }
        else {
            Write-Host "  Log folder: $logDir" -ForegroundColor Gray
        }
    }
    else {
        Write-Host "  Log folder (expected): $logDir" -ForegroundColor Gray
    }
    Write-Host "  - Use an elevated Administrator PowerShell (Run as administrator)." -ForegroundColor Gray
    Write-Host "  - Close File Explorer windows on the WinPE work folder." -ForegroundColor Gray
    Write-Host "  - Run: dism /Cleanup-Mountpoints   in an elevated CMD, or pass -CleanupDismMountpoints to this script." -ForegroundColor Gray
    Write-Host "  - If it still fails, exclude the work folder from real-time antivirus or repair the Windows ADK WinPE files." -ForegroundColor Gray
}

function Clear-BsafeWinPeWorkDirLocks {
    param([Parameter(Mandatory = $true)] [string] $WorkDir)
    $workFull = [System.IO.Path]::GetFullPath($WorkDir.TrimEnd('\', '/'))
    $mountDir = Join-Path $workFull "mount"

    $bootWimFull = ""
    $bw = Join-Path $workFull "media\sources\boot.wim"
    if (Test-Path -LiteralPath $bw) {
        $bootWimFull = [System.IO.Path]::GetFullPath($bw)
    }

    # Unmount-Image on a path that is not a live DISM mount returns error 50 ("not supported").
    $registered = Get-BsafeDismRegisteredMountDirs
    $toUnmount = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)

    $lines = @(& dism.exe /Get-MountedImageInfo /English 2>&1)
    $currentMount = $null
    foreach ($line in $lines) {
        $t = [string]$line
        if ($t -match '^\s*Mount\s+Dir\s*:\s*(.+?)\s*$') {
            $currentMount = $matches[1].Trim()
            continue
        }
        if ($currentMount -and $t -match '^\s*Image\s+File\s*:\s*(.+?)\s*$') {
            $img = $matches[1].Trim()
            try {
                $imgFull = [System.IO.Path]::GetFullPath($img)
            }
            catch {
                $imgFull = $img
            }
            try {
                $mdNorm = [System.IO.Path]::GetFullPath($currentMount.TrimEnd('\', '/'))
            }
            catch {
                $mdNorm = $currentMount
            }
            $underWork = $imgFull.StartsWith($workFull + '\', [StringComparison]::OrdinalIgnoreCase) `
                -or $imgFull.StartsWith($workFull + '/', [StringComparison]::OrdinalIgnoreCase)
            $sameBoot = $bootWimFull -and [string]::Equals($imgFull, $bootWimFull, [StringComparison]::OrdinalIgnoreCase)
            if (($underWork -or $sameBoot) -and $registered.Contains($mdNorm)) {
                [void]$toUnmount.Add($mdNorm)
            }
            $currentMount = $null
        }
    }

    foreach ($md in $toUnmount) {
        if ([string]::IsNullOrWhiteSpace($md)) { continue }
        $lastOut = ""
        for ($u = 0; $u -lt 4; $u++) {
            Write-Host "DISM Unmount-Image /Discard (attempt $($u + 1)): $md" -ForegroundColor DarkGray
            $lastOut = (& dism.exe /Unmount-Image /MountDir:$md /Discard 2>&1 | Out-String).Trim()
            if ($LASTEXITCODE -eq 0) { break }
            Start-Sleep -Seconds 2
        }
        if ($LASTEXITCODE -ne 0 -and -not [string]::IsNullOrWhiteSpace($lastOut)) {
            $snip = if ($lastOut.Length -le 500) { $lastOut } else { $lastOut.Substring(0, 500) + "..." }
            Write-Warning "Unmount-Image last exit $LASTEXITCODE for $md. Output: $snip"
        }
    }

    if ($toUnmount.Count -eq 0 -and (Test-Path -LiteralPath $mountDir)) {
        Write-Host "No registered DISM mount at $mountDir (orphan folder only; will delete with work dir)." -ForegroundColor DarkGray
    }

    # dismhost.exe often holds registry hives (COMPONENTS) briefly after unmount
    if ($toUnmount.Count -gt 0) {
        Start-Sleep -Seconds 8
    }
}

function Resolve-WinPeCabPath {
    param([string] $OcRoot, [string] $PrimaryName, [string[]] $AltNames)
    $candidates = @($PrimaryName) + $AltNames
    foreach ($n in $candidates) {
        if ([string]::IsNullOrWhiteSpace($n)) { continue }
        $p = Join-Path $OcRoot $n
        if (Test-Path -LiteralPath $p) { return $p }
    }
    return $null
}

function Add-DismWinPePackage {
    param([string] $MountDir, [string] $CabPath)
    if (-not $CabPath -or -not (Test-Path -LiteralPath $CabPath)) { return $false }
    $leaf = Split-Path -Leaf $CabPath
    Write-Host "  DISM /Add-Package: $leaf" -ForegroundColor DarkCyan
    & dism.exe /Image:$MountDir /Add-Package /PackagePath:$CabPath
    if ($LASTEXITCODE -ne 0) {
        Write-Warning "DISM Add-Package failed ($LASTEXITCODE) for $leaf; retrying with /IgnoreCheck"
        & dism.exe /Image:$MountDir /Add-Package /PackagePath:$CabPath /IgnoreCheck
    }
    return ($LASTEXITCODE -eq 0)
}

function Add-WinPeLangCabIfPresent {
    param([string] $MountDir, [string] $OcRoot, [string] $LangTag, [string] $NeutralCabPath)
    if ([string]::IsNullOrWhiteSpace($LangTag)) { return }
    $stem = [System.IO.Path]::GetFileNameWithoutExtension($NeutralCabPath)
    $langDir = Join-Path $OcRoot $LangTag
    if (-not (Test-Path -LiteralPath $langDir)) { return }
    $langCab = Join-Path $langDir ($stem + "_" + $LangTag + ".cab")
    if (-not (Test-Path -LiteralPath $langCab)) { return }
    Write-Host "  DISM /Add-Package (lang): $(Split-Path -Leaf $langCab)" -ForegroundColor DarkGray
    & dism.exe /Image:$MountDir /Add-Package /PackagePath:$langCab
    if ($LASTEXITCODE -ne 0) {
        & dism.exe /Image:$MountDir /Add-Package /PackagePath:$langCab /IgnoreCheck | Out-Null
    }
}

function Get-BsafeWinPeWlanDllFileNames {
    return @(
        'wlancfg.dll', 'wlanapi.dll', 'wlanhlp.dll', 'wlanmsm.dll', 'wlanprefs.dll', 'wlansec.dll', 'wlanui.dll', 'wlanutil.dll',
        'onex.dll', 'eappcfg.dll', 'eappprxy.dll', 'eaphost.dll',
        'WcnNetsh.dll',
        'dmcmnutils.dll', 'mdmregistration.dll', 'mdmpostprocessevaluator.dll',
        'wwancfg.dll'
    )
}

# PE often ships neutral WLAN DLLs without en-US\*.mui; netsh/wlan then fails FormatMessage (e.g. "Error 235 in FormatMessages()").
function Copy-BsafeWinPeWlanMuiSatellites {
    param(
        [Parameter(Mandatory = $true)] [string] $SourceSystem32,
        [Parameter(Mandatory = $true)] [string] $DestSystem32,
        [Parameter(Mandatory = $true)] [string[]] $DllAndExeBaseNames,
        [string] $LangTag = 'en-US'
    )
    $srcLang = Join-Path $SourceSystem32 $LangTag
    if (-not (Test-Path -LiteralPath $srcLang)) {
        Write-Warning "WLAN MUI: missing $srcLang (string resources for netsh wlan / Wi-Fi UI). Re-export PeWifiResources or merge from WinRE on media that includes $LangTag."
        return 0
    }
    $dstLang = Join-Path $DestSystem32 $LangTag
    if (-not (Test-Path -LiteralPath $dstLang)) {
        New-Item -ItemType Directory -Path $dstLang -Force | Out-Null
    }
    $n = 0
    foreach ($base in $DllAndExeBaseNames) {
        $muiName = $base + '.mui'
        $src = Join-Path $srcLang $muiName
        $dst = Join-Path $dstLang $muiName
        if (-not (Test-Path -LiteralPath $src)) { continue }
        if (Install-FileOverMountedImage -SourcePath $src -DestPath $dst) {
            $n++
        }
    }
    if ($n -gt 0) {
        Write-Host "  WLAN MUI: installed $n $LangTag satellite file(s) under PE System32\$LangTag." -ForegroundColor DarkGray
    }
    return $n
}

function Get-BsafeWinPeWlanMuiHostBaseNames {
    return @((Get-BsafeWinPeWlanDllFileNames) + @('netsh.exe'))
}

# Offline SYSTEM hive loaded as HKLM\<HiveName> (e.g. BSAFE_WR_SYS). Returns ControlSet001-style name.
function Get-BsafeOfflineSystemControlSetName {
    param([Parameter(Mandatory = $true)] [string] $HiveMountName)
    $tmp = Join-Path $env:TEMP ("bsafe-cs-" + [Guid]::NewGuid().ToString("N") + ".txt")
    $tmpErr = Join-Path $env:TEMP ("bsafe-cserr-" + [Guid]::NewGuid().ToString("N") + ".txt")
    try {
        [void][System.IO.File]::WriteAllText($tmpErr, "")
        $p = Start-Process -FilePath "reg.exe" -ArgumentList @("query", "HKLM\$HiveMountName\Select", "/v", "Current") `
            -Wait -PassThru -NoNewWindow -RedirectStandardOutput $tmp -RedirectStandardError $tmpErr
        if ($p.ExitCode -ne 0 -or -not (Test-Path -LiteralPath $tmp)) {
            return "ControlSet001"
        }
        $t = [System.IO.File]::ReadAllText($tmp)
        $m = [regex]::Match($t, 'REG_DWORD\s+0x([0-9a-fA-F]+)')
        if (-not $m.Success) {
            return "ControlSet001"
        }
        $n = [Convert]::ToInt32($m.Groups[1].Value, 16)
        if ($n -lt 1) { return "ControlSet001" }
        return ('ControlSet{0:d3}' -f $n)
    }
    catch {
        return "ControlSet001"
    }
    finally {
        Remove-Item -LiteralPath $tmp -ErrorAction SilentlyContinue
        Remove-Item -LiteralPath $tmpErr -ErrorAction SilentlyContinue
    }
}

# Runs reg.exe with stdout/stderr redirected. reg.exe often prints "ERROR: ... not found" to the console
# even when a copy succeeds; this keeps the build log readable. Returns ExitCode and captured StdErr (trimmed).
function Invoke-BsafeRegExeQuiet {
    param(
        [Parameter(Mandatory = $true)] [string[]] $Arguments
    )
    $so = Join-Path $env:TEMP ("bsafe-regout-" + [Guid]::NewGuid().ToString("N") + ".txt")
    $se = Join-Path $env:TEMP ("bsafe-regerr-" + [Guid]::NewGuid().ToString("N") + ".txt")
    try {
        [void][System.IO.File]::WriteAllText($so, "")
        [void][System.IO.File]::WriteAllText($se, "")
        $p = Start-Process -FilePath "reg.exe" -ArgumentList $Arguments -Wait -PassThru -NoNewWindow `
            -RedirectStandardOutput $so -RedirectStandardError $se
        $errText = [System.IO.File]::ReadAllText($se).Trim()
        return [PSCustomObject]@{ ExitCode = $p.ExitCode; StdErr = $errText }
    }
    finally {
        Remove-Item -LiteralPath $so -ErrorAction SilentlyContinue
        Remove-Item -LiteralPath $se -ErrorAction SilentlyContinue
    }
}

# DependOnService (REG_MULTI_SZ) from an offline SYSTEM hive loaded at HKLM\<HiveMountName>.
function Get-BsafeOfflineServiceDependOnNames {
    param(
        [Parameter(Mandatory = $true)] [string] $HiveMountName,
        [Parameter(Mandatory = $true)] [string] $ControlSet,
        [Parameter(Mandatory = $true)] [string] $ServiceName
    )
    $regPath = "Registry::HKLM\$HiveMountName\$ControlSet\Services\$ServiceName"
    if (-not (Test-Path -LiteralPath $regPath)) {
        return @()
    }
    try {
        $prop = Get-ItemProperty -LiteralPath $regPath -ErrorAction Stop
    }
    catch {
        return @()
    }
    if ($null -eq $prop.DependOnService) {
        return @()
    }
    $v = $prop.DependOnService
    if ($v -is [System.Array]) {
        return @(
            $v |
                ForEach-Object { if ($null -ne $_) { [string]$_ } } |
                Where-Object { -not [string]::IsNullOrWhiteSpace($_) }
        )
    }
    $s = [string]$v
    if ([string]::IsNullOrWhiteSpace($s)) {
        return @()
    }
    return @($s.Trim())
}

# DependOnGroup (REG_MULTI_SZ): load-order groups that must be satisfied before SCM starts the service (wlansvc often lists e.g. NDIS).
function Get-BsafeOfflineServiceDependOnGroupNames {
    param(
        [Parameter(Mandatory = $true)] [string] $HiveMountName,
        [Parameter(Mandatory = $true)] [string] $ControlSet,
        [Parameter(Mandatory = $true)] [string] $ServiceName
    )
    $regPath = "Registry::HKLM\$HiveMountName\$ControlSet\Services\$ServiceName"
    if (-not (Test-Path -LiteralPath $regPath)) {
        return @()
    }
    try {
        $prop = Get-ItemProperty -LiteralPath $regPath -ErrorAction Stop
    }
    catch {
        return @()
    }
    if ($null -eq $prop.DependOnGroup) {
        return @()
    }
    $v = $prop.DependOnGroup
    if ($v -is [System.Array]) {
        return @(
            $v |
                ForEach-Object { if ($null -ne $_) { [string]$_ } } |
                Where-Object { -not [string]::IsNullOrWhiteSpace($_) }
        )
    }
    $s = [string]$v
    if ([string]::IsNullOrWhiteSpace($s)) {
        return @()
    }
    return @($s.Trim())
}

# Service keys whose Group (REG_SZ) equals the load-order group name on the source hive.
function Get-BsafeOfflineServiceNamesInLoadOrderGroup {
    param(
        [Parameter(Mandatory = $true)] [string] $HiveMountName,
        [Parameter(Mandatory = $true)] [string] $ControlSet,
        [Parameter(Mandatory = $true)] [string] $GroupName
    )
    if ([string]::IsNullOrWhiteSpace($GroupName)) {
        return @()
    }
    $gWant = $GroupName.Trim()
    $servicesRoot = "Registry::HKLM\$HiveMountName\$ControlSet\Services"
    if (-not (Test-Path -LiteralPath $servicesRoot)) {
        return @()
    }
    $out = New-Object System.Collections.Generic.List[string]
    foreach ($sk in Get-ChildItem -LiteralPath $servicesRoot -ErrorAction SilentlyContinue) {
        try {
            $gp = Get-ItemProperty -LiteralPath $sk.PSPath -Name Group -ErrorAction SilentlyContinue
            if ($null -eq $gp) { continue }
            $g = [string]$gp.Group
            if ([string]::IsNullOrWhiteSpace($g)) { continue }
            if ($g.Equals($gWant, [StringComparison]::OrdinalIgnoreCase)) {
                $out.Add($sk.PSChildName)
            }
        }
        catch {
        }
    }
    return @($out)
}

# net start in post-order dependency walk (same order as Merge-BsafeWlansvcDependencyWalk adds services).
# Plain function (no [CmdletBinding]/[Parameter]): advanced-function metadata in the same run as Import-Module Dism
# has triggered AmbiguousParameterSet for Verb-Noun helpers; this name also cannot collide with built-in cmdlets.
function Bsafe_WriteStartWlanStackCmd {
    param(
        [string] $ProgramsBsafeDir,
        [string[]] $ServiceNamesInStartOrder
    )
    if ([string]::IsNullOrWhiteSpace($ProgramsBsafeDir)) {
        Write-Warning "Bsafe_WriteStartWlanStackCmd: ProgramsBsafeDir is empty (skipped)."
        return
    }
    if ($null -eq $ServiceNamesInStartOrder -or $ServiceNamesInStartOrder.Count -eq 0) {
        return
    }
    if (-not (Test-Path -LiteralPath $ProgramsBsafeDir)) {
        New-Item -ItemType Directory -Path $ProgramsBsafeDir -Force | Out-Null
    }
    $cmdPath = Join-Path $ProgramsBsafeDir "BSAFE_StartWlanStack.cmd"
    $filtered = New-Object System.Collections.Generic.List[string]
    foreach ($sn in $ServiceNamesInStartOrder) {
        if (-not [string]::IsNullOrWhiteSpace($sn)) { [void]$filtered.Add($sn) }
    }
    if ($filtered.Count -eq 0) { return }
    # WinPE often omits these from wlansvc's explicit DependOnService in WinRE; without them SCM returns 1068.
    $prologue = @('RpcSs', 'nsi', 'Dhcp', 'NlaSvc')
    $prologueSet = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach ($p in $prologue) { [void]$prologueSet.Add($p) }

    $rest = New-Object System.Collections.Generic.List[string]
    $seenRest = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach ($sn in $filtered) {
        $t = [string]$sn.Trim()
        if ([string]::IsNullOrWhiteSpace($t)) { continue }
        if ($prologueSet.Contains($t)) { continue }
        if ($seenRest.Contains($t)) { continue }
        [void]$seenRest.Add($t)
        [void]$rest.Add($t)
    }

    $lines = New-Object System.Collections.Generic.List[string]
    $lines.Add('@echo off')
    $lines.Add('REM Auto-generated by Build-RecoveryIso.ps1: net start wlansvc closure (DependOnService + DependOnGroup).')
    $lines.Add('REM Prologue: RpcSs/nsi/Dhcp/NlaSvc (WinPE; avoids 1068 when WinRE deps omit them). 2182 = already started.')
    $lines.Add('REM Exit code is from the last net start (wlansvc).')
    foreach ($p in $prologue) {
        $lines.Add(('net start "{0}" >nul 2>&1' -f ($p -replace '"', '""')))
    }
    $n = $rest.Count
    for ($i = 0; $i -lt $n; $i++) {
        $sn = $rest[$i]
        if ($i -lt $n - 1) {
            $lines.Add(('net start "{0}" >nul 2>&1' -f ($sn -replace '"', '""')))
        }
        else {
            $lines.Add(('net start "{0}"' -f ($sn -replace '"', '""')))
        }
    }
    Set-Content -LiteralPath $cmdPath -Value ($lines -join "`r`n") -Encoding ASCII
    # Use [System.IO.Path] instead of Split-Path -Parent/-LiteralPath: some hosts resolve an ambiguous parameter set.
    $programsParent = [System.IO.Path]::GetDirectoryName($ProgramsBsafeDir.TrimEnd('\', '/'))
    $rel = if ($programsParent) { [System.IO.Path]::GetFileName($programsParent) } else { '' }
    Write-Host "  Wrote BSAFE_StartWlanStack.cmd (prologue + $($rest.Count) service(s), post-order) under Program Files\$rel." -ForegroundColor DarkGray
}

# Copies Services\wlansvc and dependency/group closure from WinRE SYSTEM into PE offline SYSTEM. Returns Success and NetStartServiceOrder for BSAFE_StartWlanStack.cmd.
function Invoke-BsafeMergeWlansvcServiceOffline {
    param(
        [Parameter(Mandatory = $true)] [string] $WinReSystemHivePath,
        [Parameter(Mandatory = $true)] [string] $PeSystemHivePath
    )
    $fail = [PSCustomObject]@{ Success = $false; NetStartServiceOrder = [string[]]@() }
    if (-not (Test-Path -LiteralPath $WinReSystemHivePath) -or -not (Test-Path -LiteralPath $PeSystemHivePath)) {
        return $fail
    }
    $hnWr = "BSAFE_WSYS_" + [Guid]::NewGuid().ToString("N").Substring(0, 10)
    $hnPe = "BSAFE_PSYS_" + [Guid]::NewGuid().ToString("N").Substring(0, 10)
    $pw1 = Start-Process -FilePath "reg.exe" -ArgumentList @("load", "HKLM\$hnWr", $WinReSystemHivePath) -Wait -PassThru -NoNewWindow
    if ($pw1.ExitCode -ne 0) {
        Write-Warning "wlansvc merge: reg load WinRE SYSTEM failed (exit $($pw1.ExitCode))."
        return $fail
    }
    $pw2 = Start-Process -FilePath "reg.exe" -ArgumentList @("load", "HKLM\$hnPe", $PeSystemHivePath) -Wait -PassThru -NoNewWindow
    if ($pw2.ExitCode -ne 0) {
        Start-Process -FilePath "reg.exe" -ArgumentList @("unload", "HKLM\$hnWr") -Wait -NoNewWindow | Out-Null
        Write-Warning "wlansvc merge: reg load PE SYSTEM failed (exit $($pw2.ExitCode))."
        return $fail
    }
    try {
        $csWr = Get-BsafeOfflineSystemControlSetName -HiveMountName $hnWr
        $csPe = Get-BsafeOfflineSystemControlSetName -HiveMountName $hnPe

        function Test-BsafeOfflineRegKeyExists {
            param([string] $RegPath)
            $r = Invoke-BsafeRegExeQuiet -Arguments @("query", $RegPath)
            return ($r.ExitCode -eq 0)
        }

        function Copy-BsafeWinReServiceToPeIfNeeded {
            param([string] $Svc)
            $src = "HKLM\$hnWr\$csWr\Services\$Svc"
            $dst = "HKLM\$hnPe\$csPe\Services\$Svc"
            if (-not (Test-BsafeOfflineRegKeyExists -RegPath $src)) {
                Write-Warning "wlansvc merge: WinRE SYSTEM has no Services\$Svc (skipped)."
                return $false
            }
            $overwrite = ($Svc -eq 'wlansvc')
            if (-not $overwrite -and (Test-BsafeOfflineRegKeyExists -RegPath $dst)) {
                return $true
            }
            $rc = Invoke-BsafeRegExeQuiet -Arguments @("copy", $src, $dst, "/s", "/f")
            if ($rc.ExitCode -ne 0) {
                $detail = if ($rc.StdErr) { " $($rc.StdErr)" } else { "" }
                Write-Warning "wlansvc merge: reg copy Services\$Svc failed (exit $($rc.ExitCode)).$detail"
                return $false
            }
            if ($Svc -ne 'wlansvc') {
                Write-Host "    Merged missing dependency service '$Svc' from WinRE SYSTEM into PE." -ForegroundColor DarkGray
            }
            return $true
        }

        $visited = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
        $wlansvcOk = $false

        function Merge-BsafeWlansvcDependencyWalk {
            param([string] $Svc)
            if ($visited.Contains($Svc)) {
                return
            }
            [void]$visited.Add($Svc)
            foreach ($dep in (Get-BsafeOfflineServiceDependOnNames -HiveMountName $hnWr -ControlSet $csWr -ServiceName $Svc)) {
                Merge-BsafeWlansvcDependencyWalk -Svc $dep
            }
            foreach ($grp in (Get-BsafeOfflineServiceDependOnGroupNames -HiveMountName $hnWr -ControlSet $csWr -ServiceName $Svc)) {
                foreach ($mem in (Get-BsafeOfflineServiceNamesInLoadOrderGroup -HiveMountName $hnWr -ControlSet $csWr -GroupName $grp)) {
                    Merge-BsafeWlansvcDependencyWalk -Svc $mem
                }
            }
            [void]$script:wlansvcNetStartOrder.Add($Svc)
            if ($Svc -eq 'wlansvc') {
                if (Copy-BsafeWinReServiceToPeIfNeeded -Svc $Svc) {
                    $script:wlansvcOk = $true
                }
            }
            else {
                $null = Copy-BsafeWinReServiceToPeIfNeeded -Svc $Svc
            }
        }

        $script:wlansvcOk = $false
        $script:wlansvcNetStartOrder = New-Object System.Collections.Generic.List[string]
        Merge-BsafeWlansvcDependencyWalk -Svc 'wlansvc'
        $dgWl = @(Get-BsafeOfflineServiceDependOnGroupNames -HiveMountName $hnWr -ControlSet $csWr -ServiceName 'wlansvc')
        if ($dgWl.Count -gt 0) {
            Write-Host "  wlansvc merge: WinRE DependOnGroup: $($dgWl -join ', '); walked WinRE services in those load-order groups (registry merged where missing on PE)." -ForegroundColor DarkGray
        }

        if (-not $script:wlansvcOk) {
            Write-Warning "wlansvc merge: Services\wlansvc was not copied from WinRE (see messages above)."
            return [PSCustomObject]@{ Success = $false; NetStartServiceOrder = [string[]]@() }
        }
        return [PSCustomObject]@{ Success = $true; NetStartServiceOrder = @($script:wlansvcNetStartOrder) }
    }
    finally {
        Start-Process -FilePath "reg.exe" -ArgumentList @("unload", "HKLM\$hnWr") -Wait -NoNewWindow | Out-Null
        Start-Process -FilePath "reg.exe" -ArgumentList @("unload", "HKLM\$hnPe") -Wait -NoNewWindow | Out-Null
    }
}

<#
.SYNOPSIS
  Merges WLAN netsh support from a mounted WinRE image into an offline WinPE mount (boot.wim).

.NOTES
  Microsoft states WinPE-WiFi-Package is embedded in winre.wim and not shipped as a separate ADK .cab.
  This copies WLAN-related DLLs from WinRE System32 and merges HKLM\...\Microsoft\NetSh into the PE SOFTWARE hive
  so netsh exposes the wlan context. Use WinRE from the same OS generation as the ADK WinPE base. Unmount WinRE with /Discard.
#>
function Merge-BsafeWinPeWlanFromWinRe {
    param(
        [string] $PeMount,
        [string] $WinReWimPath,
        [int] $Index = 1,
        [string] $ScratchMountDir,
        [string] $StagingName = "BSAFE"
    )

    $mergeFail = [PSCustomObject]@{ WlanDllPresent = $false; WlansvcRegistryMerged = $false }
    # Do not mix [Parameter(Mandatory)] on some params and omit [Parameter] on others (e.g. $Index): that splits
    # implicit parameter sets and triggers AmbiguousParameterSet after Import-Module Dism in the same session.
    if ([string]::IsNullOrWhiteSpace($PeMount) -or [string]::IsNullOrWhiteSpace($ScratchMountDir) -or [string]::IsNullOrWhiteSpace($WinReWimPath)) {
        Write-Warning "Merge-BsafeWinPeWlanFromWinRe: PeMount, WinReWimPath, and ScratchMountDir are required."
        return $mergeFail
    }
    if (-not (Test-Path -LiteralPath $WinReWimPath)) {
        Write-Warning "Merge-BsafeWinPeWlanFromWinRe: file not found: $WinReWimPath"
        return $mergeFail
    }

    if (Test-Path -LiteralPath $ScratchMountDir) {
        Remove-Item -LiteralPath $ScratchMountDir -Recurse -Force -ErrorAction Stop
    }
    New-Item -ItemType Directory -Path $ScratchMountDir -Force | Out-Null

    $mounted = $false
    try {
        Write-Host "  DISM Mount-Image (read-only when supported): $(Split-Path -Leaf $WinReWimPath) index $Index" -ForegroundColor DarkCyan
        & dism.exe /Mount-Image /ImageFile:$WinReWimPath /Index:$Index /MountDir:$ScratchMountDir /ReadOnly
        if ($LASTEXITCODE -ne 0) {
            Write-Host "  Retrying Mount-Image without /ReadOnly..." -ForegroundColor DarkGray
            & dism.exe /Mount-Image /ImageFile:$WinReWimPath /Index:$Index /MountDir:$ScratchMountDir
            if ($LASTEXITCODE -ne 0) {
                Write-Warning "DISM could not mount WinRE WIM (exit $LASTEXITCODE). Wi-Fi merge skipped."
                return $mergeFail
            }
        }
        $mounted = $true

        $wrSys = Join-Path $ScratchMountDir "Windows\System32"
        $peSys = Join-Path $PeMount "Windows\System32"
        if (-not (Test-Path -LiteralPath $wrSys) -or -not (Test-Path -LiteralPath $peSys)) {
            Write-Warning "System32 missing under WinRE or PE mount."
            return $mergeFail
        }

        $dlls = Get-BsafeWinPeWlanDllFileNames
        $copied = 0
        foreach ($d in $dlls) {
            $src = Join-Path $wrSys $d
            $dst = Join-Path $peSys $d
            if (Test-Path -LiteralPath $src) {
                if (Install-FileOverMountedImage -SourcePath $src -DestPath $dst) {
                    $copied++
                }
                else {
                    Write-Warning "Merge Wi-Fi: could not replace $d in PE System32 (protected file)."
                }
            }
        }
        Write-Host "  Copied $copied WLAN-related DLLs from WinRE into PE System32." -ForegroundColor DarkGray

        $muiHostNames = Get-BsafeWinPeWlanMuiHostBaseNames
        $wrLangDirs = @(Get-ChildItem -LiteralPath $wrSys -Directory -ErrorAction SilentlyContinue | Where-Object {
            Test-Path -LiteralPath (Join-Path $_.FullName "wlanui.dll.mui")
        })
        $muiTotal = 0
        foreach ($ld in $wrLangDirs) {
            $muiTotal += Copy-BsafeWinPeWlanMuiSatellites -SourceSystem32 $wrSys -DestSystem32 $peSys -DllAndExeBaseNames $muiHostNames -LangTag $ld.Name
        }
        if ($muiTotal -eq 0) {
            Write-Warning "WinRE merge: no WLAN MUI language folders with wlanui.dll.mui found under WinRE System32; expect netsh wlan FormatMessage errors unless PeWifiResources supplies MUI."
        }

        $wrSoft = Join-Path $ScratchMountDir "Windows\System32\config\SOFTWARE"
        $peSoft = Join-Path $PeMount "Windows\System32\config\SOFTWARE"
        if (-not (Test-Path -LiteralPath $wrSoft) -or -not (Test-Path -LiteralPath $peSoft)) {
            Write-Warning "SOFTWARE hive path missing; wlan netsh context may be incomplete."
            return [PSCustomObject]@{ WlanDllPresent = (Test-Path -LiteralPath (Join-Path $peSys "wlancfg.dll")); WlansvcRegistryMerged = $false }
        }

        $hnWre = "BSAFE_WRE_" + [Guid]::NewGuid().ToString("N").Substring(0, 12)
        $hnPe = "BSAFE_PE_" + [Guid]::NewGuid().ToString("N").Substring(0, 12)
        $pw = Start-Process -FilePath "reg.exe" -ArgumentList @("load", "HKLM\$hnWre", $wrSoft) -Wait -PassThru -NoNewWindow
        if ($pw.ExitCode -ne 0) {
            Write-Warning "reg load WinRE SOFTWARE failed (exit $($pw.ExitCode))."
            return [PSCustomObject]@{ WlanDllPresent = (Test-Path -LiteralPath (Join-Path $peSys "wlancfg.dll")); WlansvcRegistryMerged = $false }
        }
        $pw2 = Start-Process -FilePath "reg.exe" -ArgumentList @("load", "HKLM\$hnPe", $peSoft) -Wait -PassThru -NoNewWindow
        if ($pw2.ExitCode -ne 0) {
            Start-Process -FilePath "reg.exe" -ArgumentList @("unload", "HKLM\$hnWre") -Wait -NoNewWindow | Out-Null
            Write-Warning "reg load PE SOFTWARE failed (exit $($pw2.ExitCode))."
            return [PSCustomObject]@{ WlanDllPresent = (Test-Path -LiteralPath (Join-Path $peSys "wlancfg.dll")); WlansvcRegistryMerged = $false }
        }

        try {
            $srcKey = "HKLM\$hnWre\Microsoft\NetSh"
            $pq = Start-Process -FilePath "reg.exe" -ArgumentList @("query", $srcKey) -Wait -PassThru -NoNewWindow
            if ($pq.ExitCode -eq 0) {
                $dstKey = "HKLM\$hnPe\Microsoft\NetSh"
                $pc = Start-Process -FilePath "reg.exe" -ArgumentList @("copy", $srcKey, $dstKey, "/s", "/f") -Wait -PassThru -NoNewWindow
                if ($pc.ExitCode -eq 0) {
                    Write-Host "  Merged Microsoft\NetSh from WinRE into PE offline registry." -ForegroundColor DarkGray
                }
                else {
                    Write-Warning "reg copy NetSh failed (exit $($pc.ExitCode))."
                }
            }
            else {
                Write-Warning "WinRE offline hive has no Microsoft\NetSh (unexpected for full WinRE)."
            }
        }
        finally {
            Start-Process -FilePath "reg.exe" -ArgumentList @("unload", "HKLM\$hnWre") -Wait -NoNewWindow | Out-Null
            Start-Process -FilePath "reg.exe" -ArgumentList @("unload", "HKLM\$hnPe") -Wait -NoNewWindow | Out-Null
        }

        $wrSysHive = Join-Path $ScratchMountDir "Windows\System32\config\SYSTEM"
        $peSysHive = Join-Path $PeMount "Windows\System32\config\SYSTEM"
        $wlRegMerged = $false
        $peProgramsBsafe = Join-Path $PeMount "Program Files\$StagingName"
        if ((Test-Path -LiteralPath $wrSysHive) -and (Test-Path -LiteralPath $peSysHive)) {
            $wlMr = Invoke-BsafeMergeWlansvcServiceOffline -WinReSystemHivePath $wrSysHive -PeSystemHivePath $peSysHive
            if ($wlMr.Success) {
                Write-Host "  Merged Services\wlansvc, DependOnService, and DependOnGroup closure from WinRE SYSTEM into PE." -ForegroundColor DarkGray
                $wlRegMerged = $true
                if ($wlMr.NetStartServiceOrder -and $wlMr.NetStartServiceOrder.Count -gt 0) {
                    $svcOrder = @(
                        foreach ($s in [string[]]@($wlMr.NetStartServiceOrder)) {
                            if (-not [string]::IsNullOrWhiteSpace($s)) { [string]$s.Trim() }
                        }
                    )
                    if ($svcOrder.Count -gt 0) {
                        Bsafe_WriteStartWlanStackCmd -ProgramsBsafeDir $peProgramsBsafe -ServiceNamesInStartOrder $svcOrder
                    }
                }
            }
        }
        else {
            Write-Warning "WinRE/PE SYSTEM hive path missing; wlansvc service was not merged from WinRE."
        }

        $ok = Test-Path -LiteralPath (Join-Path $peSys "wlancfg.dll")
        if ($ok) {
            Write-Host "WinRE Wi-Fi merge: wlancfg.dll is present under PE. Add Wi-Fi drivers (USB folder or DISM) for your hardware." -ForegroundColor Green
        }
        return [PSCustomObject]@{ WlanDllPresent = $ok; WlansvcRegistryMerged = $wlRegMerged }
    }
    finally {
        if ($mounted) {
            & dism.exe /Unmount-Image /MountDir:$ScratchMountDir /Discard 2>&1 | Out-Null
            if ($LASTEXITCODE -ne 0) {
                Write-Warning "DISM Unmount-Image failed for WinRE scratch mount ($LASTEXITCODE): $ScratchMountDir"
            }
        }
        if (Test-Path -LiteralPath $ScratchMountDir) {
            try { Remove-Item -LiteralPath $ScratchMountDir -Recurse -Force -ErrorAction SilentlyContinue } catch { }
        }
    }
}

# Remap only [HKEY\...] lines so value data (hex, paths) is never touched by ControlSet substitution.
function Rewrite-BsafeRegFileControlSetInKeyPathsOnly {
    param(
        [Parameter(Mandatory = $true)] [string] $RegText,
        [Parameter(Mandatory = $true)] [string] $TargetControlSet
    )
    $lines = $RegText -split "`r`n|`r|`n"
    $out = New-Object System.Collections.Generic.List[string]
    foreach ($line in $lines) {
        if ($line -match '^\[(.+)\]\s*$') {
            $p = $matches[1]
            $p2 = [regex]::Replace($p, '\\ControlSet\d{3}\\', '\' + $TargetControlSet + '\', [System.Text.RegularExpressions.RegexOptions]::IgnoreCase)
            $out.Add('[' + $p2 + ']')
        }
        else {
            $out.Add($line)
        }
    }
    return ($out -join "`r`n")
}

<#
.SYNOPSIS
  Overlays WLAN DLLs and Microsoft\NetSh registry from tools\PeWifiResources into an offline WinPE mount.

.NOTES
  Populate the folder with tools\Export-PeWifiResourcesFromWinRe.ps1 (gitignored). Registry files use hive names BSAFE_PE_WIFI_RES (NetSh) and BSAFE_PE_WIFI_SYS (wlansvc plus DependOnService closure) as produced by the export script.
  When -SkipWlansvcServiceRegistryImport is set (WinRE merge already copied wlansvc + dependencies via reg copy), skip Wlansvc-Service.reg: re-importing the merged export often fails with "Error accessing the registry" (Security descriptors / VirtualizationManager vs existing keys).
#>
function Apply-BsafeWinPeWlanFromResourceFolder {
    param(
        [string] $PeMount,
        [string] $ResourceRoot,
        [switch] $SkipWlansvcServiceRegistryImport
    )
    if ([string]::IsNullOrWhiteSpace($PeMount) -or [string]::IsNullOrWhiteSpace($ResourceRoot)) {
        Write-Warning "Apply-BsafeWinPeWlanFromResourceFolder: PeMount and ResourceRoot are required."
        return $false
    }

    $sysSrc = Join-Path $ResourceRoot "System32"
    $wlSrc = Join-Path $sysSrc "wlancfg.dll"
    if (-not (Test-Path -LiteralPath $wlSrc)) {
        return $false
    }

    $peSys = Join-Path $PeMount "Windows\System32"
    if (-not (Test-Path -LiteralPath $peSys)) {
        Write-Warning "Apply-BsafeWinPeWlanFromResourceFolder: PE System32 missing."
        return $false
    }

    $n = 0
    foreach ($f in Get-ChildItem -LiteralPath $sysSrc -Filter "*.dll" -File -ErrorAction SilentlyContinue) {
        $dst = Join-Path $peSys $f.Name
        if (Install-FileOverMountedImage -SourcePath $f.FullName -DestPath $dst) {
            $n++
        }
        else {
            Write-Warning "PeWifiResources: could not install $($f.Name) into PE System32 (protected file)."
        }
    }
    Write-Host "  PeWifiResources: copied $n DLL(s) from $sysSrc into PE System32." -ForegroundColor DarkCyan

    $muiLangDirs = @(Get-ChildItem -LiteralPath $sysSrc -Directory -ErrorAction SilentlyContinue | Where-Object {
        Test-Path -LiteralPath (Join-Path $_.FullName "wlanui.dll.mui")
    })
    if ($muiLangDirs.Count -gt 0) {
        $hostNames = Get-BsafeWinPeWlanMuiHostBaseNames
        foreach ($ld in $muiLangDirs) {
            $muiN = Copy-BsafeWinPeWlanMuiSatellites -SourceSystem32 $sysSrc -DestSystem32 $peSys -DllAndExeBaseNames $hostNames -LangTag $ld.Name
            if ($muiN -eq 0) {
                Write-Warning "PeWifiResources: folder $($ld.Name) had wlanui.dll.mui but no other satellites copied; check export source."
            }
        }
    }
    else {
        $wlanUiMui = Join-Path $peSys "en-US\wlanui.dll.mui"
        if (-not (Test-Path -LiteralPath $wlanUiMui)) {
            Write-Warning "PeWifiResources: bundle has no System32\<lang>\wlanui.dll.mui (older export) and PE still lacks en-US\wlanui.dll.mui. Re-run Export-PeWifiResourcesFromWinRe.ps1 or rely on WinRE merge for satellites."
        }
    }

    $peSoft = Join-Path $PeMount "Windows\System32\config\SOFTWARE"
    $regFile = Join-Path $ResourceRoot "Microsoft-NetSh.reg"
    if (-not (Test-Path -LiteralPath $peSoft)) {
        Write-Warning "PeWifiResources: PE SOFTWARE hive path missing."
        return (Test-Path -LiteralPath (Join-Path $peSys "wlancfg.dll"))
    }

    if (-not (Test-Path -LiteralPath $regFile)) {
        Write-Warning "PeWifiResources: Microsoft-NetSh.reg missing (netsh wlan context may be incomplete). Run tools\Export-PeWifiResourcesFromWinRe.ps1."
        return (Test-Path -LiteralPath (Join-Path $peSys "wlancfg.dll"))
    }

    $hn = "BSAFE_PE_WIFI_RES"
    $pw = Start-Process -FilePath "reg.exe" -ArgumentList @("load", "HKLM\$hn", $peSoft) -Wait -PassThru -NoNewWindow
    if ($pw.ExitCode -ne 0) {
        Write-Warning "PeWifiResources: reg load PE SOFTWARE failed (exit $($pw.ExitCode))."
        return (Test-Path -LiteralPath (Join-Path $peSys "wlancfg.dll"))
    }

    try {
        $ir = Start-Process -FilePath "reg.exe" -ArgumentList @("import", $regFile) -Wait -PassThru -NoNewWindow
        if ($ir.ExitCode -eq 0) {
            Write-Host "  PeWifiResources: imported Microsoft-NetSh.reg into offline PE SOFTWARE." -ForegroundColor DarkGray
        }
        else {
            Write-Warning "PeWifiResources: reg import failed (exit $($ir.ExitCode))."
        }
    }
    finally {
        Start-Process -FilePath "reg.exe" -ArgumentList @("unload", "HKLM\$hn") -Wait -NoNewWindow | Out-Null
    }

    $peSysHive = Join-Path $PeMount "Windows\System32\config\SYSTEM"
    $wlansvcReg = Join-Path $ResourceRoot "Wlansvc-Service.reg"
    if ($SkipWlansvcServiceRegistryImport -and (Test-Path -LiteralPath $wlansvcReg)) {
        Write-Host "  PeWifiResources: skipped Wlansvc-Service.reg import (WinRE merge already applied wlansvc + dependency keys to PE SYSTEM; re-import often fails with 'Error accessing the registry')." -ForegroundColor DarkGray
    }
    elseif ((Test-Path -LiteralPath $peSysHive) -and (Test-Path -LiteralPath $wlansvcReg)) {
        $hnSys = "BSAFE_PE_WIFI_SYS"
        $pws = Start-Process -FilePath "reg.exe" -ArgumentList @("load", "HKLM\$hnSys", $peSysHive) -Wait -PassThru -NoNewWindow
        if ($pws.ExitCode -ne 0) {
            Write-Warning "PeWifiResources: reg load PE SYSTEM for wlansvc failed (exit $($pws.ExitCode))."
        }
        else {
            try {
                # Exported .reg uses WinRE's ControlSet00N; PE offline SYSTEM may use a different current control set.
                $csPe = Get-BsafeOfflineSystemControlSetName -HiveMountName $hnSys
                $bytes = [System.IO.File]::ReadAllBytes($wlansvcReg)
                $regText = if ($bytes.Length -ge 2 -and $bytes[0] -eq 0xFF -and $bytes[1] -eq 0xFE) {
                    [System.Text.Encoding]::Unicode.GetString($bytes, 2, $bytes.Length - 2)
                }
                elseif ($bytes.Length -ge 3 -and $bytes[0] -eq 0xEF -and $bytes[1] -eq 0xBB -and $bytes[2] -eq 0xBF) {
                    [System.Text.Encoding]::UTF8.GetString($bytes, 3, $bytes.Length - 3)
                }
                else {
                    [System.Text.Encoding]::UTF8.GetString($bytes)
                }
                $rewritten = Rewrite-BsafeRegFileControlSetInKeyPathsOnly -RegText $regText -TargetControlSet $csPe
                if (-not [string]::Equals($regText, $rewritten, [StringComparison]::Ordinal)) {
                    Write-Host "  PeWifiResources: remapped Wlansvc-Service.reg key paths to PE current $csPe." -ForegroundColor DarkGray
                }
                $tmpWl = Join-Path $env:TEMP ("bsafe-wlansvcreg-" + [Guid]::NewGuid().ToString("N") + ".reg")
                $utf16Out = New-Object System.Text.UnicodeEncoding $false, $true
                [System.IO.File]::WriteAllText($tmpWl, $rewritten, $utf16Out)
                try {
                    $ir2 = Start-Process -FilePath "reg.exe" -ArgumentList @("import", $tmpWl) -Wait -PassThru -NoNewWindow
                    if ($ir2.ExitCode -eq 0) {
                        Write-Host "  PeWifiResources: imported Wlansvc-Service.reg into offline PE SYSTEM." -ForegroundColor DarkGray
                    }
                    else {
                        Write-Warning "PeWifiResources: Wlansvc-Service.reg import failed (exit $($ir2.ExitCode)); retrying original file without ControlSet remap."
                        $ir3 = Start-Process -FilePath "reg.exe" -ArgumentList @("import", $wlansvcReg) -Wait -PassThru -NoNewWindow
                        if ($ir3.ExitCode -eq 0) {
                            Write-Host "  PeWifiResources: imported original Wlansvc-Service.reg (remap may have been unnecessary)." -ForegroundColor DarkGray
                        }
                        else {
                            Write-Warning "PeWifiResources: Wlansvc-Service.reg import failed again (exit $($ir3.ExitCode)). If WinRE merge ran, you can ignore this; otherwise re-export PeWifiResources."
                        }
                    }
                }
                finally {
                    Remove-Item -LiteralPath $tmpWl -Force -ErrorAction SilentlyContinue
                }
            }
            finally {
                Start-Process -FilePath "reg.exe" -ArgumentList @("unload", "HKLM\$hnSys") -Wait -NoNewWindow | Out-Null
            }
        }
    }
    elseif (-not (Test-Path -LiteralPath $wlansvcReg)) {
        Write-Warning "PeWifiResources: Wlansvc-Service.reg missing; net start wlansvc may fail until you re-run Export-PeWifiResourcesFromWinRe.ps1."
    }

    $ok = Test-Path -LiteralPath (Join-Path $peSys "wlancfg.dll")
    if ($ok) {
        Write-Host "PeWifiResources: overlay complete. Add Wi-Fi drivers for your hardware." -ForegroundColor Green
    }
    return $ok
}

function Find-BsafeSourcesInstallImage {
    foreach ($d in [System.IO.DriveInfo]::GetDrives()) {
        if (-not $d.IsReady) { continue }
        $root = $d.RootDirectory.FullName.TrimEnd('\')
        foreach ($leaf in @('install.wim', 'install.esd')) {
            $p = Join-Path $root "sources\$leaf"
            if (Test-Path -LiteralPath $p) { return $p }
        }
    }
    return $null
}

function Resolve-BsafeDriverInjectInstallWimPath {
    param([string] $DriverInjectInstallWimParam)
    $dip = if ($null -eq $DriverInjectInstallWimParam) { "" } else { $DriverInjectInstallWimParam.Trim() }
    if ([string]::IsNullOrWhiteSpace($dip)) {
        $dip = if (-not [string]::IsNullOrWhiteSpace($env:BSAFE_INSTALL_WIM)) { $env:BSAFE_INSTALL_WIM.Trim() } else { "" }
    }
    if ([string]::IsNullOrWhiteSpace($dip)) {
        $dip = Find-BsafeSourcesInstallImage
    }
    if ([string]::IsNullOrWhiteSpace($dip) -or -not (Test-Path -LiteralPath $dip)) {
        return $null
    }
    try {
        return [System.IO.Path]::GetFullPath($dip)
    }
    catch {
        return $null
    }
}

function Export-BsafeWinReWimFromInstallImage {
    param(
        [Parameter(Mandatory = $true)] [string] $InstallImagePath,
        [Parameter(Mandatory = $true)] [string] $WorkDir
    )
    $indices = Get-BsafeDismWimIndices -WimPath $InstallImagePath
    if (-not $indices -or $indices.Count -eq 0) {
        Write-Warning "Could not read WIM/ESD indices for: $InstallImagePath"
        return $null
    }
    $outRe = Join-Path $WorkDir "bsafe-pulled-winre.wim"
    foreach ($idx in $indices) {
        $guid = [Guid]::NewGuid().ToString("N").Substring(0, 10)
        $mountI = Join-Path $WorkDir "bsafe-install-mount-$guid"
        if (Test-Path -LiteralPath $mountI) {
            Remove-Item -LiteralPath $mountI -Recurse -Force -ErrorAction SilentlyContinue
        }
        New-Item -ItemType Directory -Path $mountI -Force | Out-Null
        $mountedHere = $false
        try {
            Write-Host "  DISM Mount-Image (install, read-only): $(Split-Path -Leaf $InstallImagePath) index ${idx}" -ForegroundColor DarkGray
            & dism.exe /Mount-Image /ImageFile:$InstallImagePath /Index:${idx} /MountDir:$mountI /ReadOnly 2>&1 | Out-Null
            if ($LASTEXITCODE -ne 0) {
                & dism.exe /Mount-Image /ImageFile:$InstallImagePath /Index:${idx} /MountDir:$mountI 2>&1 | Out-Null
            }
            if ($LASTEXITCODE -ne 0) { continue }
            $mountedHere = $true
            $nested = Join-Path $mountI "Windows\System32\Recovery\winre.wim"
            if (Test-Path -LiteralPath $nested) {
                Copy-Item -LiteralPath $nested -Destination $outRe -Force
                Write-Host "  Copied nested winre.wim from install image index ${idx}." -ForegroundColor DarkCyan
                return [System.IO.Path]::GetFullPath($outRe)
            }
            Write-Host "  Install image index ${idx}: no Windows\System32\Recovery\winre.wim; trying next index." -ForegroundColor DarkGray
        }
        finally {
            if ($mountedHere) {
                & dism.exe /Unmount-Image /MountDir:$mountI /Discard 2>&1 | Out-Null
                if ($LASTEXITCODE -ne 0) {
                    Write-Warning "DISM Unmount-Image failed for install mount ($LASTEXITCODE): $mountI"
                }
            }
            if (Test-Path -LiteralPath $mountI) {
                Remove-Item -LiteralPath $mountI -Recurse -Force -ErrorAction SilentlyContinue
            }
        }
    }
    Write-Warning "No nested winre.wim found inside: $InstallImagePath"
    return $null
}

# Setup classes aligned with recovery PE goals: wired and wireless Ethernet (Net), chipset/platform (System), USB, mass storage (HDC, SCSI, disk, MTD).
function Get-BsafePeCoreHardwareDriverSetupClassMap {
    return @{
        'Net'           = '4d36e972-e325-11ce-bfc1-08002be10318'
        'System'        = '4d36e97d-e325-11ce-bfc1-08002be10318'
        'USB'           = '36fc9e60-c465-11cf-8056-444553540000'
        'SCSIAdapter'   = '4d36e97b-e325-11ce-bfc1-08002be10318'
        'HDC'           = '4d36e96a-e325-11ce-bfc1-08002be10318'
        'DiskDrive'     = '4d36e967-e325-11ce-bfc1-08002be10318'
        'MTD'           = '4d36e980-e325-11ce-bfc1-08002be10318'
    }
}

function Get-BsafePeCoreHardwareDriverSetupClassNames {
    return @((Get-BsafePeCoreHardwareDriverSetupClassMap).Keys)
}

function Normalize-BsafeDriverClassGuidToken {
    param([string] $Raw)
    if ([string]::IsNullOrWhiteSpace($Raw)) { return "" }
    $t = $Raw.Trim().Trim([char]0x22, [char]0x27)
    $t = $t.TrimStart('{').TrimEnd('}')
    return $t.ToLowerInvariant()
}

function Test-BsafeInfMatchesPeCoreHardwareDriverFilter {
    param([Parameter(Mandatory = $true)] [string] $InfPath)
    if (-not (Test-Path -LiteralPath $InfPath)) { return $false }
    try {
        $text = [System.IO.File]::ReadAllText($InfPath)
    }
    catch {
        return $false
    }
    $map = Get-BsafePeCoreHardwareDriverSetupClassMap
    $wantNames = @($map.Keys)
    $wantGuids = @($map.Values | ForEach-Object { Normalize-BsafeDriverClassGuidToken $_ })
    $mClass = [regex]::Match($text, '(?im)^\s*Class\s*=\s*(.+)$')
    if ($mClass.Success) {
        $cn = $mClass.Groups[1].Value.Trim().Trim([char]0x22, [char]0x27)
        foreach ($w in $wantNames) {
            if ($cn.Equals($w, [StringComparison]::OrdinalIgnoreCase)) { return $true }
        }
    }
    $mG = [regex]::Match($text, '(?im)^\s*ClassGuid\s*=\s*(.+)$')
    if ($mG.Success) {
        $g = Normalize-BsafeDriverClassGuidToken $mG.Groups[1].Value
        foreach ($w in $wantGuids) {
            if ($g.Equals($w, [StringComparison]::OrdinalIgnoreCase)) { return $true }
        }
    }
    return $false
}

# Exports every package DISM can export from the install image driver store (third-party / staged), then merges into WinPE.
function Invoke-BsafeInjectAllDriversFromInstallWim {
    param(
        [Parameter(Mandatory = $true)] [string] $PeMount,
        [Parameter(Mandatory = $true)] [string] $InstallImagePath,
        [Parameter(Mandatory = $true)] [int] $Index,
        [Parameter(Mandatory = $true)] [string] $WorkDir
    )

    $validIdx = @(Get-BsafeDismWimIndices -WimPath $InstallImagePath)
    if ($validIdx.Count -eq 0) {
        Write-Warning "Full driver inject: could not list indices for: $InstallImagePath"
        return $false
    }
    if ($validIdx -notcontains $Index) {
        Write-Warning "Full driver inject: index $Index is not in that image (available: $($validIdx -join ', '))."
        return $false
    }

    $scratch = Join-Path $WorkDir "bsafe-driver-inject-fullstore-mount"
    $exportFull = Join-Path $WorkDir "bsafe-driver-export-install-fullstore"
    foreach ($p in @($scratch, $exportFull)) {
        if (Test-Path -LiteralPath $p) {
            Remove-Item -LiteralPath $p -Recurse -Force -ErrorAction SilentlyContinue
        }
    }
    New-Item -ItemType Directory -Path $scratch -Force | Out-Null
    New-Item -ItemType Directory -Path $exportFull -Force | Out-Null

    $mounted = $false
    try {
        Write-Host "  DISM Mount-Image (full driver export): $(Split-Path -Leaf $InstallImagePath) index $Index" -ForegroundColor DarkGray
        & dism.exe /Mount-Image /ImageFile:$InstallImagePath /Index:$Index /MountDir:$scratch /ReadOnly 2>&1 | Out-Null
        if ($LASTEXITCODE -ne 0) {
            & dism.exe /Mount-Image /ImageFile:$InstallImagePath /Index:$Index /MountDir:$scratch 2>&1 | Out-Null
        }
        if ($LASTEXITCODE -ne 0) {
            Write-Warning "Full driver inject: could not mount install image (exit $LASTEXITCODE)."
            return $false
        }
        $mounted = $true

        Write-Host "  DISM Export-Driver (entire exportable store; may take several minutes)..." -ForegroundColor DarkGray
        & dism.exe /Image:$scratch /Export-Driver /Destination:$exportFull
        if ($LASTEXITCODE -ne 0) {
            Write-Warning "Full driver inject: DISM Export-Driver failed (exit $LASTEXITCODE)."
            return $false
        }
        $pkgs = @(Get-ChildItem -LiteralPath $exportFull -Directory -ErrorAction SilentlyContinue)
        Write-Host "  Full driver inject: exported $($pkgs.Count) package folder(s) from install image." -ForegroundColor DarkGray
        if ($pkgs.Count -eq 0) {
            Write-Warning "Full driver inject: Export-Driver produced no packages (unusual for a full Windows edition index)."
            return $true
        }

        Write-Host "  DISM Add-Driver /Recurse into WinPE (large merge; may take several minutes)..." -ForegroundColor DarkGray
        & dism.exe /Image:$PeMount /Add-Driver /Driver:$exportFull /Recurse
        if ($LASTEXITCODE -ne 0) {
            Write-Warning "Full driver inject: Add-Driver exited $LASTEXITCODE; retrying with /ForceUnsigned for remaining packages."
            & dism.exe /Image:$PeMount /Add-Driver /Driver:$exportFull /Recurse /ForceUnsigned
            if ($LASTEXITCODE -ne 0) {
                Write-Warning "Full driver inject: Add-Driver still failed (exit $LASTEXITCODE). Some packages may be incompatible with WinPE."
                return $false
            }
        }
        Write-Host "Full driver inject: merged install image index $Index driver store into boot.wim mount." -ForegroundColor Green
        return $true
    }
    finally {
        if ($mounted) {
            & dism.exe /Unmount-Image /MountDir:$scratch /Discard 2>&1 | Out-Null
            if ($LASTEXITCODE -ne 0) {
                Write-Warning "Full driver inject: Unmount-Image failed ($LASTEXITCODE): $scratch"
            }
        }
        if (Test-Path -LiteralPath $scratch) {
            Remove-Item -LiteralPath $scratch -Recurse -Force -ErrorAction SilentlyContinue
        }
        if (Test-Path -LiteralPath $exportFull) {
            Remove-Item -LiteralPath $exportFull -Recurse -Force -ErrorAction SilentlyContinue
        }
    }
}

function Invoke-BsafeInjectPeCoreHardwareDriversFromInstallWim {
    param(
        [Parameter(Mandatory = $true)] [string] $PeMount,
        [Parameter(Mandatory = $true)] [string] $InstallImagePath,
        [Parameter(Mandatory = $true)] [int] $Index,
        [Parameter(Mandatory = $true)] [string] $WorkDir
    )

    $validIdx = @(Get-BsafeDismWimIndices -WimPath $InstallImagePath)
    if ($validIdx.Count -eq 0) {
        Write-Warning "Core hardware driver inject: could not list indices for: $InstallImagePath"
        return $false
    }
    if ($validIdx -notcontains $Index) {
        Write-Warning "Core hardware driver inject: index $Index is not in that image (available: $($validIdx -join ', '))."
        return $false
    }

    $scratch = Join-Path $WorkDir "bsafe-driver-inject-install-mount"
    $exportFilt = Join-Path $WorkDir "bsafe-driver-export-pecore-hw"
    foreach ($p in @($scratch, $exportFilt)) {
        if (Test-Path -LiteralPath $p) {
            Remove-Item -LiteralPath $p -Recurse -Force -ErrorAction SilentlyContinue
        }
    }
    New-Item -ItemType Directory -Path $scratch -Force | Out-Null
    New-Item -ItemType Directory -Path $exportFilt -Force | Out-Null

    $mounted = $false
    $usedCmdletPath = $false
    $exported = 0
    try {
        Write-Host "  DISM Mount-Image (driver source): $(Split-Path -Leaf $InstallImagePath) index $Index" -ForegroundColor DarkGray
        & dism.exe /Mount-Image /ImageFile:$InstallImagePath /Index:$Index /MountDir:$scratch /ReadOnly 2>&1 | Out-Null
        if ($LASTEXITCODE -ne 0) {
            & dism.exe /Mount-Image /ImageFile:$InstallImagePath /Index:$Index /MountDir:$scratch 2>&1 | Out-Null
        }
        if ($LASTEXITCODE -ne 0) {
            Write-Warning "Core hardware driver inject: could not mount install image (exit $LASTEXITCODE)."
            return $false
        }
        $mounted = $true

        $wantClasses = @(Get-BsafePeCoreHardwareDriverSetupClassNames)
        $exportedInfs = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)

        $gw = Get-Command Get-WindowsDriver -ErrorAction SilentlyContinue
        $exCmd = Get-Command Export-WindowsDriver -ErrorAction SilentlyContinue
        if ($gw -and $exCmd) {
            try {
                Import-Module Dism -ErrorAction Stop | Out-Null
                $all = @(Get-WindowsDriver -Path $scratch -ErrorAction Stop)
                $pick = @(
                    foreach ($dr in $all) {
                        $cn = [string]$dr.ClassName
                        if ([string]::IsNullOrWhiteSpace($cn)) { continue }
                        $hit = $false
                        foreach ($w in $wantClasses) {
                            if ($cn.Equals($w, [StringComparison]::OrdinalIgnoreCase)) {
                                $hit = $true
                                break
                            }
                        }
                        if ($hit) { $dr }
                    }
                )
                Write-Host "  Core hardware driver inject: $($pick.Count) of $($all.Count) packages match Net/System/USB/HDC/SCSI/DiskDrive/MTD (by ClassName)." -ForegroundColor DarkGray
                $n = 0
                foreach ($d in $pick) {
                    $inf = [string]$d.Driver
                    if ([string]::IsNullOrWhiteSpace($inf) -or -not (Test-Path -LiteralPath $inf)) { continue }
                    if ($exportedInfs.Contains($inf)) { continue }
                    $n++
                    $pkg = Join-Path $exportFilt ('pkg{0:d5}' -f $n)
                    New-Item -ItemType Directory -Path $pkg -Force | Out-Null
                    try {
                        Export-WindowsDriver -Path $scratch -Destination $pkg -Driver $inf -ErrorAction Stop
                        $null = $exportedInfs.Add($inf)
                        $exported++
                    }
                    catch {
                        Write-Warning "Core hardware driver inject: Export-WindowsDriver failed for $inf : $_"
                    }
                }
                if ($exported -gt 0) { $usedCmdletPath = $true }
            }
            catch {
                Write-Warning "Core hardware driver inject: Get-WindowsDriver / Export-WindowsDriver failed ($($_.Exception.Message)); falling back to DISM Export-Driver + INF filter."
            }
        }

        if (-not $usedCmdletPath) {
            $exportAll = Join-Path $WorkDir "bsafe-driver-export-all"
            if (Test-Path -LiteralPath $exportAll) {
                Remove-Item -LiteralPath $exportAll -Recurse -Force -ErrorAction SilentlyContinue
            }
            New-Item -ItemType Directory -Path $exportAll -Force | Out-Null
            Write-Host "  DISM Export-Driver (full store, then INF class filter)..." -ForegroundColor DarkGray
            & dism.exe /Image:$scratch /Export-Driver /Destination:$exportAll
            if ($LASTEXITCODE -ne 0) {
                Write-Warning "Core hardware driver inject: DISM Export-Driver failed (exit $LASTEXITCODE)."
                return $false
            }
            $subdirs = @(Get-ChildItem -LiteralPath $exportAll -Directory -ErrorAction SilentlyContinue)
            $k = 0
            foreach ($dir in $subdirs) {
                $infs = @(Get-ChildItem -LiteralPath $dir.FullName -Filter "*.inf" -File -ErrorAction SilentlyContinue)
                if ($infs.Count -eq 0) { continue }
                $match = $false
                foreach ($inf in $infs) {
                    if (Test-BsafeInfMatchesPeCoreHardwareDriverFilter -InfPath $inf.FullName) {
                        $match = $true
                        break
                    }
                }
                if (-not $match) { continue }
                $k++
                $dest = Join-Path $exportFilt ('pkg{0:d5}' -f $k)
                Copy-Item -LiteralPath $dir.FullName -Destination $dest -Recurse -Force
                $exported++
            }
            Write-Host "  Core hardware driver inject: kept $exported package folder(s) after INF filter." -ForegroundColor DarkGray
            Remove-Item -LiteralPath $exportAll -Recurse -Force -ErrorAction SilentlyContinue
        }

        if ($exported -eq 0) {
            Write-Warning "Core hardware driver inject: no matching packages for install index $Index (edition may differ or store is inbox-only)."
            return $true
        }

        Write-Host "  DISM Add-Driver /Driver (Recurse) into WinPE: $exportFilt" -ForegroundColor DarkGray
        & dism.exe /Image:$PeMount /Add-Driver /Driver:$exportFilt /Recurse
        if ($LASTEXITCODE -ne 0) {
            Write-Warning "Core hardware driver inject: Add-Driver exited $LASTEXITCODE; retrying with /ForceUnsigned."
            & dism.exe /Image:$PeMount /Add-Driver /Driver:$exportFilt /Recurse /ForceUnsigned
            if ($LASTEXITCODE -ne 0) {
                Write-Warning "Core hardware driver inject: Add-Driver still failed (exit $LASTEXITCODE); some packages may be incompatible with WinPE."
                return $false
            }
        }
        Write-Host "Core hardware driver inject: merged drivers from install image index $Index into boot.wim mount." -ForegroundColor Green
        return $true
    }
    finally {
        if ($mounted) {
            & dism.exe /Unmount-Image /MountDir:$scratch /Discard 2>&1 | Out-Null
            if ($LASTEXITCODE -ne 0) {
                Write-Warning "Core hardware driver inject: Unmount-Image failed ($LASTEXITCODE): $scratch"
            }
        }
        if (Test-Path -LiteralPath $scratch) {
            Remove-Item -LiteralPath $scratch -Recurse -Force -ErrorAction SilentlyContinue
        }
        if (Test-Path -LiteralPath $exportFilt) {
            Remove-Item -LiteralPath $exportFilt -Recurse -Force -ErrorAction SilentlyContinue
        }
    }
}

function Invoke-BsafeWinReWifiDownload {
    param(
        [Parameter(Mandatory = $true)] [string] $HttpsUrl,
        [Parameter(Mandatory = $true)] [string] $DestPath
    )
    $u = $HttpsUrl.Trim()
    $uri = $null
    try {
        $uri = [Uri]$u
    }
    catch {
        throw "Wifi download URL is not a valid URI: $HttpsUrl"
    }
    if ($uri.Scheme -ne 'https') {
        throw "WifiWinReDownloadUrl / BSAFE_WIFI_WINRE_URL must use https (got $($uri.Scheme))."
    }
    Write-Host "== Download winre.wim for Wi-Fi merge (HTTPS) ==" -ForegroundColor Cyan
    $dir = Split-Path -Parent $DestPath
    if (-not (Test-Path -LiteralPath $dir)) {
        New-Item -ItemType Directory -Path $dir -Force | Out-Null
    }
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
    $prevProg = $ProgressPreference
    $ProgressPreference = 'SilentlyContinue'
    try {
        Invoke-WebRequest -Uri $u -OutFile $DestPath -UseBasicParsing
    }
    finally {
        $ProgressPreference = $prevProg
    }
    if (-not (Test-Path -LiteralPath $DestPath)) {
        throw "Download failed: file not created ($DestPath)."
    }
    $len = (Get-Item -LiteralPath $DestPath).Length
    if ($len -lt 2MB) {
        throw "Downloaded file is too small to be winre.wim ($len bytes). Check the URL."
    }
    Write-Host "  Saved $(Split-Path -Leaf $DestPath) ($([math]::Round($len / 1MB, 1)) MB)." -ForegroundColor Green
}

<#
.SYNOPSIS
  Adds WinPE optional components from the locally installed ADK (not redistributable via this repo).
  Order follows Microsoft prerequisites: Scripting before PowerShell; PowerShell before DismCmdlets / StorageWMI / SecureBoot cmdlets.
  See https://learn.microsoft.com/en-us/windows-hardware/manufacture/desktop/winpe-add-packages--optional-components-reference

  Wi-Fi: Tries WinPE-WiFi-Package.cab when present; Microsoft often does not ship it in the ADK (it is embedded in winre.wim). The main script resolves winre.wim (host, env, install media, HTTPS) and calls Merge-BsafeWinPeWlanFromWinRe; add wireless drivers for hardware.
#>
function Add-BsafeWinPeOptionalPackages {
    param(
        [string] $MountDir,
        [switch] $Minimal,
        [switch] $SkipBitLockerStack,
        [string] $LangTag = "en-us",
        [switch] $WifiMergePlanned
    )
    if ([string]::IsNullOrWhiteSpace($MountDir)) {
        Write-Warning "Add-BsafeWinPeOptionalPackages: MountDir is required."
        return @{ AnyOk = $false; WifiCabInstalled = $false }
    }
    $kitRoots = @(
        (Join-Path ${env:ProgramFiles(x86)} "Windows Kits\10\Assessment and Deployment Kit\Windows Preinstallation Environment\amd64\WinPE_OCs"),
        (Join-Path $env:ProgramFiles "Windows Kits\10\Assessment and Deployment Kit\Windows Preinstallation Environment\amd64\WinPE_OCs")
    )
    $ocRoot = $kitRoots | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
    if (-not $ocRoot) {
        $msg = "WinPE_OCs not found under Windows Kits\10. Install the Windows ADK with WinPE add-on (Deployment Tools). Nothing was added. Use -SkipWinPePowerShell to silence this when you customize images manually."
        Write-Warning $msg
        return @{ AnyOk = $false; WifiCabInstalled = $false }
    }

    # Core: required order per Microsoft (Scripting before WinPE-PowerShell).
    $core = @(
        @{ P = "WinPE-WMI.cab"; A = @() },
        @{ P = "WinPE-NetFx.cab"; A = @("WinPE-NetFX.cab") },
        @{ P = "WinPE-Scripting.cab"; A = @() },
        @{ P = "WinPE-PowerShell.cab"; A = @() }
    )

    # Wireless: Recovery UI uses netsh wlan; install right after core (WMI/NetFX/Scripting/PowerShell) on every non-stock image.
    # Alt names cover ADK variations; some SKUs omit this cab (see Microsoft WinPE OC reference).
    $wifiPe = @(
        @{ P = "WinPE-WiFi-Package.cab"; A = @("WinPE-WiFi.cab", "WinPE-WirelessNetworking.cab"); BsafeWifiTrack = $true }
    )

    # Extended: DISM + storage (SMAPI / disk-partition-volume) + network helpers + Secure Boot cmdlets.
    $extended = @(
        @{ P = "WinPE-DismCmdlets.cab"; A = @() },
        @{ P = "WinPE-StorageWMI.cab"; A = @() },
        @{ P = "WinPE-SecureBootCmdlets.cab"; A = @() },
        @{ P = "WinPE-RNDIS.cab"; A = @() },
        @{ P = "WinPE-Dot3Svc.cab"; A = @() },
        @{ P = "WinPE-PPPoE.cab"; A = @() },
        @{ P = "WinPE-EnhancedStorage.cab"; A = @() }
    )

    # BitLocker / TPM stack (larger). PlatformID requires SecureStartup per Microsoft docs.
    $bitLocker = @(
        @{ P = "WinPE-SecureStartup.cab"; A = @() },
        @{ P = "WinPE-PlatformID.cab"; A = @() }
    )

    $toAdd = [System.Collections.Generic.List[object]]::new()
    foreach ($e in $core) { $toAdd.Add($e) | Out-Null }
    foreach ($e in $wifiPe) { $toAdd.Add($e) | Out-Null }
    if (-not $Minimal) {
        foreach ($e in $extended) { $toAdd.Add($e) | Out-Null }
        if (-not $SkipBitLockerStack) {
            foreach ($e in $bitLocker) { $toAdd.Add($e) | Out-Null }
        }
    }

    $anyOk = $false
    $wifiInstalled = $false
    foreach ($entry in $toAdd) {
        $cab = Resolve-WinPeCabPath -OcRoot $ocRoot -PrimaryName $entry.P -AltNames $entry.A
        if (-not $cab) {
            if ($entry.BsafeWifiTrack) {
                if ($WifiMergePlanned) {
                    Write-Host "  No WinPE-WiFi .cab under ADK WinPE_OCs (normal for current ADK; Microsoft ships it inside winre.wim). This build will apply netsh wlan from WinRE merge and/or tools\PeWifiResources next." -ForegroundColor DarkGray
                }
                else {
                    Write-Warning "WinPE Wi-Fi package not found under $ocRoot (tried $($entry.P) and alternates). Microsoft often omits this .cab in the ADK. Supply winre.wim (host, BSAFE_WINRE_WIM, install media, or HTTPS; see Build-RecoveryIso.ps1 help), or see https://learn.microsoft.com/en-us/windows-hardware/manufacture/desktop/winpe-add-packages--optional-components-reference"
                }
            }
            else {
                Write-Warning "WinPE OC missing (skipped): $($entry.P) under $ocRoot"
            }
            continue
        }
        if (Add-DismWinPePackage -MountDir $MountDir -CabPath $cab) {
            $anyOk = $true
            if ($entry.BsafeWifiTrack) { $wifiInstalled = $true }
            Add-WinPeLangCabIfPresent -MountDir $MountDir -OcRoot $ocRoot -LangTag $LangTag -NeutralCabPath $cab
        }
        else {
            Write-Warning "DISM could not add $(Split-Path -Leaf $cab)."
        }
    }

    if (-not $wifiInstalled) {
        if ($WifiMergePlanned) {
            Write-Host "  No Wi-Fi optional component from DISM (expected). WinRE merge and/or PeWifiResources overlay supplies netsh wlan for this build." -ForegroundColor DarkGray
        }
        else {
            Write-Warning "No WinPE-WiFi .cab was installed from the ADK (Microsoft often omits it; it ships inside winre.wim). Ensure a WinRE source is available for merge (see Build-RecoveryIso.ps1), then inject Wi-Fi drivers. See PE_RECOVERY.html."
        }
    }

    if ($anyOk) {
        Write-Host "WinPE optional packages applied from: $ocRoot" -ForegroundColor Green
        if ($Minimal) {
            Write-Host "  (minimal: core + Wi-Fi package when the .cab exists; extended OCs omitted)" -ForegroundColor DarkGray
        }
        else {
            Write-Host "  Includes Wi-Fi (if cab present), StorageWMI, DismCmdlets, RNDIS, Dot3Svc, and related OCs when cabs exist." -ForegroundColor DarkGray
            if ($SkipBitLockerStack) {
                Write-Host "  BitLocker stack (SecureStartup / PlatformID) was skipped (-SkipWinPeBitLockerPackages)." -ForegroundColor DarkGray
            }
        }
    }
    return @{ AnyOk = $anyOk; WifiCabInstalled = $wifiInstalled }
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

if (-not (Test-BsafeRunningElevated)) {
    Show-BsafeDismTroubleshootHints
    throw "Build-RecoveryIso requires an elevated Administrator shell for copype and DISM (mounting boot.wim). Right-click PowerShell or Terminal, choose Run as administrator, then retry."
}

if ($CleanupDismMountpoints) {
    Write-Host "== DISM Cleanup-Mountpoints ==" -ForegroundColor Cyan
    & dism.exe /Cleanup-Mountpoints
    if ($LASTEXITCODE -ne 0) {
        Write-Warning "dism /Cleanup-Mountpoints exited $LASTEXITCODE; you can still try copype."
    }
}

# copype creates <WorkDir> itself; it fails if the path already exists.
if (Test-Path -LiteralPath $WorkDir) {
    $workRemoved = $false
    for ($ri = 1; $ri -le 8; $ri++) {
        if ($ri -eq 3 -or $ri -eq 6) {
            Write-Host "DISM Cleanup-Mountpoints (retry $ri)..." -ForegroundColor DarkGray
            & dism.exe /Cleanup-Mountpoints 2>&1 | Out-Null
        }
        Clear-BsafeWinPeWorkDirLocks -WorkDir $WorkDir
        try {
            Remove-Item -LiteralPath $WorkDir -Recurse -Force -ErrorAction Stop
            $workRemoved = $true
            break
        }
        catch {
            Write-Host "Remove-Item attempt $ri/8 failed (locks on offline hive files are common). Waiting..." -ForegroundColor DarkYellow
            Start-Sleep -Seconds 4
        }
    }
    if (-not $workRemoved -and (Test-Path -LiteralPath $WorkDir)) {
        Write-Host "Trying cmd rd /s /q (can clear stubborn WinPE mount folders)..." -ForegroundColor DarkYellow
        $rdCmd = 'cmd.exe'
        $rdArgs = @('/c', 'rd', '/s', '/q', $WorkDir)
        $rdProc = Start-Process -FilePath $rdCmd -ArgumentList $rdArgs -Wait -PassThru -NoNewWindow
        if (-not (Test-Path -LiteralPath $WorkDir)) {
            $workRemoved = $true
        }
        elseif ($rdProc.ExitCode -ne 0) {
            Write-Warning "cmd rd /s /q exited $($rdProc.ExitCode)."
        }
    }
    if (-not $workRemoved -and (Test-Path -LiteralPath $WorkDir)) {
        throw @"
Could not remove WinPE work dir: $WorkDir
(Usually COMPONENTS or boot.wim is still locked by DISM/dismhost.exe, Explorer, or antivirus.)

Try:
  - Close all Explorer windows under that path; wait 30s; run this script again.
  - Elevated CMD:  dism /Cleanup-Mountpoints
  - Reboot if a dismhost.exe handle is stuck.
  - Use a fresh folder without deleting the old one:  -WorkDir dist\winpe-work2
"@
    }
}

Write-Host "== copype amd64 ==" -ForegroundColor Cyan
& copype amd64 $WorkDir
if ($LASTEXITCODE -ne 0) {
    Show-BsafeDismTroubleshootHints
    throw "copype failed (it mounts boot.wim via DISM). Typical causes: not running as Administrator, or a stale DISM mount. Try -CleanupDismMountpoints or dism /Cleanup-Mountpoints, then retry."
}

$BootWim = Join-Path $WorkDir "media\sources\boot.wim"
if (-not (Test-Path $BootWim)) { throw "boot.wim not found: $BootWim" }

$MountDir = Join-Path $WorkDir "mount"
New-Item -ItemType Directory -Path $MountDir -Force | Out-Null

Write-Host "== DISM Mount-Image ==" -ForegroundColor Cyan
dism /Mount-Image /ImageFile:$BootWim /Index:1 /MountDir:$MountDir
if ($LASTEXITCODE -ne 0) {
    Show-BsafeDismTroubleshootHints
    throw "DISM Mount-Image failed for $BootWim."
}

try {
    $Dest = Join-Path $MountDir "Program Files\$StagingName"
    New-Item -ItemType Directory -Path $Dest -Force | Out-Null
    Copy-Item -Recurse -Force (Join-Path $PublishDir "*") $Dest

    $hostWinReDefault = Join-Path $env:SystemRoot "System32\Recovery\winre.wim"
    $wifiResRoot = Join-Path $RepoRoot "tools\PeWifiResources"
    $wifiResSystem32 = Join-Path $wifiResRoot "System32"
    $wifiResHasBundle = (Test-Path -LiteralPath (Join-Path $wifiResSystem32 "wlancfg.dll"))
    $mustHaveWifi = (-not $SkipWinPePowerShell) -and ($RequireWinPeWifiPackage -or (-not $AllowRecoveryMediaWithoutWifi))

    $winReWifiPath = $null
    $wifiMergeSourceLabel = $null
    if ((-not $SkipWinPePowerShell) -and (-not $SkipWifiMergeFromHostWinRe)) {
        if (-not [string]::IsNullOrWhiteSpace($WifiSourceWinReWim)) {
            $winReWifiPath = [System.IO.Path]::GetFullPath($WifiSourceWinReWim.Trim())
            if (-not (Test-Path -LiteralPath $winReWifiPath)) {
                throw "WifiSourceWinReWim not found: $winReWifiPath"
            }
            $wifiMergeSourceLabel = "-WifiSourceWinReWim"
        }
        elseif ($WifiMergeFromHostWinRe) {
            $winReWifiPath = $hostWinReDefault
            if (-not (Test-Path -LiteralPath $winReWifiPath)) {
                throw "-WifiMergeFromHostWinRe requires winre.wim at $hostWinReDefault (file missing)."
            }
            $wifiMergeSourceLabel = "-WifiMergeFromHostWinRe"
        }
        elseif (Test-Path -LiteralPath $hostWinReDefault) {
            $winReWifiPath = $hostWinReDefault
            $wifiMergeSourceLabel = "host %SystemRoot%\System32\Recovery\winre.wim"
        }
        elseif (-not [string]::IsNullOrWhiteSpace($env:BSAFE_WINRE_WIM)) {
            $p = $env:BSAFE_WINRE_WIM.Trim()
            try {
                $p = [System.IO.Path]::GetFullPath($p)
            }
            catch {
                # keep raw path for Test-Path
            }
            if (Test-Path -LiteralPath $p) {
                $winReWifiPath = $p
                $wifiMergeSourceLabel = "environment BSAFE_WINRE_WIM"
            }
        }

        if (-not $winReWifiPath -and -not [string]::IsNullOrWhiteSpace($env:BSAFE_INSTALL_WIM)) {
            $inst = $env:BSAFE_INSTALL_WIM.Trim()
            try {
                $inst = [System.IO.Path]::GetFullPath($inst)
            }
            catch {
                $inst = $env:BSAFE_INSTALL_WIM.Trim()
            }
            if (Test-Path -LiteralPath $inst) {
                Write-Host "== Resolve winre.wim from BSAFE_INSTALL_WIM ==" -ForegroundColor Cyan
                $winReWifiPath = Export-BsafeWinReWimFromInstallImage -InstallImagePath $inst -WorkDir $WorkDir
                if ($winReWifiPath) { $wifiMergeSourceLabel = "environment BSAFE_INSTALL_WIM" }
            }
        }

        if (-not $winReWifiPath) {
            $disc = Find-BsafeSourcesInstallImage
            if ($disc) {
                Write-Host "== Resolve winre.wim from install media ==" -ForegroundColor Cyan
                Write-Host "  Using: $disc" -ForegroundColor DarkGray
                $winReWifiPath = Export-BsafeWinReWimFromInstallImage -InstallImagePath $disc -WorkDir $WorkDir
                if ($winReWifiPath) { $wifiMergeSourceLabel = "discovered install image" }
            }
        }

        $dl = ([string]$WifiWinReDownloadUrl).Trim()
        if ([string]::IsNullOrWhiteSpace($dl)) { $dl = $env:BSAFE_WIFI_WINRE_URL }
        if (-not $winReWifiPath -and -not [string]::IsNullOrWhiteSpace($dl)) {
            $destDl = Join-Path $WorkDir "bsafe-downloaded-winre.wim"
            Invoke-BsafeWinReWifiDownload -HttpsUrl $dl -DestPath $destDl
            $winReWifiPath = $destDl
            $wifiMergeSourceLabel = "HTTPS download"
        }

        if ($winReWifiPath) {
            Write-Host "WinRE WLAN merge: source $wifiMergeSourceLabel -> $winReWifiPath" -ForegroundColor DarkCyan
        }
        elseif ($wifiResHasBundle) {
            Write-Host "WinRE WLAN merge: skipped (no winre.wim for this step). tools\PeWifiResources already has the WLAN stack (e.g. from Export-PeWifiResourcesFromWinRe.ps1 using your install disk); that overlay runs after DISM packages." -ForegroundColor DarkCyan
        }
        else {
            Write-Host "WinRE WLAN merge: no winre.wim path resolved for merge (host file missing; BSAFE_WINRE_WIM / BSAFE_INSTALL_WIM unset; no \sources\install.wim|.esd on ready drives; no HTTPS URL). Fill tools\PeWifiResources with the export script, or ADK Wi-Fi .cab if present." -ForegroundColor DarkYellow
        }
    }

    if ((-not $SkipWinPePowerShell) -and (-not $SkipAutoPeWifiResourcesExport) -and -not $wifiResHasBundle) {
        $exportWinReSource = $null
        if (Test-Path -LiteralPath $hostWinReDefault) {
            $exportWinReSource = $hostWinReDefault
        }
        elseif ($winReWifiPath -and (Test-Path -LiteralPath $winReWifiPath)) {
            $exportWinReSource = $winReWifiPath
        }
        if ($exportWinReSource) {
            Write-Host "== Auto-fill tools\PeWifiResources from winre.wim (WLAN DLLs + NetSh for this and future builds) ==" -ForegroundColor Cyan
            $expScript = Join-Path $RepoRoot "tools\Export-PeWifiResourcesFromWinRe.ps1"
            if (-not (Test-Path -LiteralPath $expScript)) {
                throw "Missing $expScript (required for auto-fill PeWifiResources)."
            }
            & $expScript -WinReWim $exportWinReSource -Index $WifiSourceWinReIndex -OutDir $wifiResRoot
            $wifiResHasBundle = (Test-Path -LiteralPath (Join-Path $wifiResSystem32 "wlancfg.dll"))
        }
    }

    $wifiMergePlanned = (-not $SkipWinPePowerShell) -and ((-not $SkipWifiMergeFromHostWinRe) -or $wifiResHasBundle)
    if ($wifiResHasBundle) {
        Write-Host "PeWifiResources: tools\PeWifiResources\System32\wlancfg.dll present; WLAN overlay runs after DISM packages and WinRE merge." -ForegroundColor DarkCyan
    }

    $wifiCabInstalled = $false
    if (-not $SkipWinPePowerShell) {
        Write-Host "== DISM Add-Package: WinPE optional components (ADK WinPE_OCs; not bundled in repo) ==" -ForegroundColor Cyan
        $pkgResult = Add-BsafeWinPeOptionalPackages -MountDir $MountDir `
            -Minimal:$WinPeMinimalOptionalPackages `
            -SkipBitLockerStack:$SkipWinPeBitLockerPackages `
            -LangTag $WinPeLang `
            -WifiMergePlanned:$wifiMergePlanned
        $wifiCabInstalled = $pkgResult.WifiCabInstalled
    }
    else {
        Write-Host "SkipWinPePowerShell: leaving stock WinPE (no optional DISM packages)." -ForegroundColor DarkGray
    }

    if (-not $SkipWinPePowerShell -and -not $wifiCabInstalled -and -not $wifiMergePlanned) {
        Write-Host "Tip: No WinPE-WiFi .cab from the ADK is normal. For netsh wlan, use WinRE merge (default), tools\PeWifiResources (Export-PeWifiResourcesFromWinRe.ps1), or winre.wim (see PE_RECOVERY.html)." -ForegroundColor DarkCyan
    }

    $wifiMergedOk = $false
    $winReWlansvcRegistryMerged = $false
    if ($winReWifiPath) {
        if (-not (Test-Path -LiteralPath $winReWifiPath)) {
            throw "Wi-Fi WinRE merge: file not found: $winReWifiPath"
        }
        $winReScratch = Join-Path $WorkDir "winre-wifi-merge-mount"
        Write-Host "== Merge netsh wlan from WinRE ==" -ForegroundColor Cyan
        $wifiMergeOutcome = Merge-BsafeWinPeWlanFromWinRe -PeMount $MountDir -WinReWimPath $winReWifiPath -Index $WifiSourceWinReIndex -ScratchMountDir $winReScratch -StagingName $StagingName
        $wifiMergedOk = [bool]$wifiMergeOutcome.WlanDllPresent
        $winReWlansvcRegistryMerged = [bool]$wifiMergeOutcome.WlansvcRegistryMerged
        if (-not $wifiMergedOk) {
            Write-Warning "WinRE Wi-Fi merge did not complete successfully (check messages above)."
        }
    }

    if (-not $SkipWinPePowerShell -and $wifiResHasBundle) {
        Write-Host "== PeWifiResources overlay (repo\tools\PeWifiResources) ==" -ForegroundColor Cyan
        $null = Apply-BsafeWinPeWlanFromResourceFolder -PeMount $MountDir -ResourceRoot $wifiResRoot -SkipWlansvcServiceRegistryImport:$winReWlansvcRegistryMerged
    }

    $dipDriver = Resolve-BsafeDriverInjectInstallWimPath -DriverInjectInstallWimParam $DriverInjectInstallWim
    $doFullDriverInject = $InjectAllDriversFromInstallWim.IsPresent -and [bool]$InjectAllDriversFromInstallWim
    $doFilteredDriverInject = (-not $SkipDriverInjectFromInstallMedia) -and (-not [string]::IsNullOrWhiteSpace($dipDriver)) -and (-not $doFullDriverInject)


    if ($doFullDriverInject) {
        if ([string]::IsNullOrWhiteSpace($dipDriver)) {
            throw @"
Full driver inject from install image: could not find install.wim or install.esd.
  Pass -DriverInjectInstallWim `"E:\sources\install.wim`", set BSAFE_INSTALL_WIM, or mount Windows setup media so a drive has \sources\install.wim|install.esd.
"@
        }
        Write-Host "== Inject ALL exportable drivers from Windows install image (large boot.wim) ==" -ForegroundColor Cyan
        Write-Host "  Source: $dipDriver  Index: $DriverInjectInstallWimIndex" -ForegroundColor DarkGray
        $injAll = Invoke-BsafeInjectAllDriversFromInstallWim -PeMount $MountDir -InstallImagePath $dipDriver -Index $DriverInjectInstallWimIndex -WorkDir $WorkDir
        if (-not $injAll) {
            Write-Warning "Full install-image driver inject did not complete successfully (see messages above)."
        }
    }
    elseif ($doFilteredDriverInject) {
        Write-Host "Install image resolved: $dipDriver (index $DriverInjectInstallWimIndex). Injecting core hardware drivers (Ethernet, Wi-Fi, chipset, USB, mass storage classes)." -ForegroundColor DarkCyan
        Write-Host "== Inject core hardware drivers from Windows install image ==" -ForegroundColor Cyan
        Write-Host "  Classes: Net, System, USB, HDC, SCSIAdapter, DiskDrive, MTD. For entire store: -InjectAllDriversFromInstallWim. For none: -SkipDriverInjectFromInstallMedia." -ForegroundColor DarkGray
        $inj = Invoke-BsafeInjectPeCoreHardwareDriversFromInstallWim -PeMount $MountDir -InstallImagePath $dipDriver -Index $DriverInjectInstallWimIndex -WorkDir $WorkDir
        if (-not $inj) {
            Write-Warning "Core hardware driver inject did not complete successfully (see messages above)."
        }
    }

    if ($mustHaveWifi) {
        $wlancfgPe = Join-Path $MountDir "Windows\System32\wlancfg.dll"
        if (-not (Test-Path -LiteralPath $wlancfgPe)) {
            $hostHasWinRe = Test-Path -LiteralPath $hostWinReDefault
            $bundlePath = Join-Path $wifiResSystem32 "wlancfg.dll"
            $tail = @"

Supply WinRE from the same generation as your ADK WinPE (amd64), for example:
  - Mount Windows install media so a drive has \sources\install.wim (or set BSAFE_INSTALL_WIM), then rebuild; the script extracts nested winre.wim and can auto-fill tools\PeWifiResources
  - Set BSAFE_WINRE_WIM to a winre.wim path, or pass -WifiSourceWinReWim, or -WifiWinReDownloadUrl / BSAFE_WIFI_WINRE_URL (https)
  - On any PC that has winre.wim, run: .\tools\Export-PeWifiResourcesFromWinRe.ps1 then copy the whole tools\PeWifiResources folder into this repo (DLLs are gitignored)

CI or minimal build agents: -AllowRecoveryMediaWithoutWifi

If merge was skipped on purpose, omit -SkipWifiMergeFromHostWinRe. If merge ran but failed, review DISM and reg messages above.
"@
            if (-not $hostHasWinRe -and -not (Test-Path -LiteralPath $bundlePath)) {
                throw @"
Wi-Fi is required for this recovery media (wlancfg.dll still missing after packages, WinRE merge, and PeWifiResources overlay).

This PC has no $hostWinReDefault and tools\PeWifiResources\System32\wlancfg.dll is missing, so there was no WLAN source to merge or overlay.
$tail
"@
            }
            throw @"
Wi-Fi is required for this recovery media (wlancfg.dll missing after DISM packages, WinRE merge, and PeWifiResources overlay).
$tail
"@
        }
    }

    # WinPE desktop wallpaper: solid brand color (no hero image). Splash HTA is full-screen (covers netcfg/cmd flashes) through wpeinit + driver load until the UI exe launches.
    $Sys32 = Join-Path $MountDir "Windows\System32"
    $WinpeJpg = Join-Path $Sys32 "winpe.jpg"
    $SplashSrc = Join-Path $RepoRoot "bsafe_ui\RecoveryMedia\BsafePeBootSplash.hta"
    if (-not $SkipPeBootSplash -and (Test-Path -LiteralPath $SplashSrc)) {
        Copy-Item -LiteralPath $SplashSrc (Join-Path $Sys32 "BsafePeBootSplash.hta") -Force
        Write-Host "BsafePeBootSplash.hta: bottom status bar while wpeinit runs (OEM logo phase is still firmware)." -ForegroundColor DarkGray
    }
    elseif (-not $SkipPeBootSplash) {
        Write-Warning "BsafePeBootSplash.hta not found at $SplashSrc (splash skipped)."
    }

    if (Write-BsafeWinPeSolidWallpaper -OutJpgPath $WinpeJpg) {
        Write-Host "winpe.jpg: solid brand backdrop (16,18,36)." -ForegroundColor DarkGray
    }
    else {
        Write-Warning "winpe.jpg: left as stock image (solid wallpaper failed; run Build-RecoveryIso from an elevated Administrator PowerShell if you need brand color)."
    }

    # Optional: replace winpeshl.ini so WinPE never shows the stock cmd window for startnet (wpeinit still runs hidden via VBS).
    # Requires wscript (WinPE-Scripting). If -SkipWinPePowerShell or -DisableWinpeshlDirectLaunch, keep copype winpeshl.ini.
    $useWinpeshlDirect = (-not $SkipWinPePowerShell) -and (-not $DisableWinpeshlDirectLaunch)
    if ($useWinpeshlDirect) {
        $bootVbsPath = Join-Path $Sys32 "BsafePeBoot.vbs"
        $stageSeg = '\' + $StagingName
        $fragPath = Join-Path $RepoRoot "bsafe_ui\RecoveryMedia\BootPeCoreFragment.vbs"
        if (-not (Test-Path -LiteralPath $fragPath)) {
            throw "BootPeCoreFragment.vbs missing at $fragPath (required for BsafePeBoot.vbs)."
        }
        $frag = [System.IO.File]::ReadAllText($fragPath)
        if ($frag -notmatch "\r\n") { $frag = $frag -replace "`n", "`r`n" }
        if (-not $frag.EndsWith("`r`n")) { $frag = $frag.TrimEnd("`r", "`n") + "`r`n" }
        $vbsHead = @(
            'Option Explicit'
            ''' Auto-generated: head matches BootHidden.vbs; tail from BootPeCoreFragment.vbs (see tools/Verify-PeBootScriptParity.ps1).'
            'Dim sh, fso, base, exe, drvBat, drvVbs, ws, doneFlag, splashHta, tmpDir, df, netcfgExe, comspec, wpeExe, netExe, stackCmd'
            'Const Hidden = 0'
            'Const ShowNormal = 1'
            ''
            'Set sh = CreateObject("Wscript.Shell")'
            'Set fso = CreateObject("Scripting.FileSystemObject")'
            ('base = sh.ExpandEnvironmentStrings("%ProgramFiles%") & "{0}"' -f $stageSeg)
            ''
        ) -join "`r`n"
        Set-Content -LiteralPath $bootVbsPath -Value ($vbsHead + $frag) -Encoding ASCII -NoNewline
        $winpeshlPath = Join-Path $Sys32 "winpeshl.ini"
        $winpeshlLines = @(
            '[LaunchApps]'
            '%SystemRoot%\System32\wscript.exe,//Nologo //B %SystemRoot%\System32\BsafePeBoot.vbs'
        )
        Set-Content -LiteralPath $winpeshlPath -Value ($winpeshlLines -join "`r`n") -Encoding ASCII
        Write-Host "winpeshl.ini: direct wscript -> BsafePeBoot.vbs (no visible cmd at boot)." -ForegroundColor DarkGray
    }
    else {
        if ($SkipWinPePowerShell) {
            Write-Host "winpeshl.ini: stock copype (optional WinPE packages skipped; startnet.cmd is the shell entry)." -ForegroundColor DarkGray
        }
        else {
            Write-Host "winpeshl.ini: stock copype (startnet.cmd) because -DisableWinpeshlDirectLaunch was set." -ForegroundColor DarkGray
        }
    }

    $StartNetPath = Join-Path $Sys32 "startnet.cmd"
    $pfBsafe = '%ProgramFiles%\' + $StagingName
    $startNetLines = @(
        '@echo off'
        'REM BSAFE Recovery (Build-RecoveryIso.ps1). Use wscript+BootHidden.vbs if present; else wpeinit + LoadUsbDrivers + UI exe.'
        ('set "BSAFEPE={0}"' -f $pfBsafe)
        'if exist "%SystemRoot%\System32\wscript.exe" ('
        '  "%SystemRoot%\System32\wscript.exe" //Nologo //B "%BSAFEPE%\BootHidden.vbs"'
        ') else ('
        '  if exist "%SystemRoot%\System32\BsafePeBootSplash.hta" if exist "%SystemRoot%\System32\mshta.exe" ('
        '    if exist "%SystemRoot%\Temp\BSAFE_wpeinit.done" del /f /q "%SystemRoot%\Temp\BSAFE_wpeinit.done" 2>nul'
        '    start /b "" "%SystemRoot%\System32\mshta.exe" "%SystemRoot%\System32\BsafePeBootSplash.hta"'
        '  )'
        '  wpeinit >nul 2>&1'
        '  if not exist "%SystemRoot%\Temp" mkdir "%SystemRoot%\Temp" 2>nul'
        '  REM No wscript in this image: cannot run LoadUsbDrivers.vbs; use .cmd only.'
        '  if exist "%BSAFEPE%\LoadUsbDrivers.cmd" call "%BSAFEPE%\LoadUsbDrivers.cmd" >nul 2>&1'
        '  if exist "%BSAFEPE%\BSAFE_StartWlanStack.cmd" (call "%BSAFEPE%\BSAFE_StartWlanStack.cmd" >nul 2>&1) else ('
        '    if exist "%SystemRoot%\System32\net.exe" ("%SystemRoot%\System32\net.exe" start RpcSs >nul 2>&1)'
        '    if exist "%SystemRoot%\System32\net.exe" ("%SystemRoot%\System32\net.exe" start nsi >nul 2>&1)'
        '    if exist "%SystemRoot%\System32\net.exe" ("%SystemRoot%\System32\net.exe" start wlansvc >nul 2>&1)'
        '  )'
        '  if exist "%SystemRoot%\System32\BsafePeBootSplash.hta" type nul >"%SystemRoot%\Temp\BSAFE_wpeinit.done" 2>nul'
        '  "%BSAFEPE%\bsafe_recovery_ui.exe"'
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
