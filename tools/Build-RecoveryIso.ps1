#Requires -Version 5.1
<#
.SYNOPSIS
  Builds bsafe_recovery.exe, publishes self-contained bsafe_recovery_ui, WinPE ISO and/or USB.

.DESCRIPTION
  Steps: unless -SkipSourceBuild, MSBuild Recovery|x64, dotnet publish with BSAFE_RECOVERY_MEDIA, copy CLI next to GUI;
  then copype + DISM mount boot.wim + file copy + commit + MakeWinPEMedia (/iso and/or /ufd).
  Run from an elevated PowerShell. Install Windows ADK (Deployment Tools + WinPE add-on). BSAFE PE Builder passes -BsafeAdkCopypeCmd and -BsafeAdkMakeWinPeMediaCmd (full paths from the same probe as the green ADK line) so the build does not rely on PATH alone. Without those switches, the script prepends Oscdimg from registry and standard locations.

  On each run, tools/Verify-PeBootScriptParity.ps1 checks that BootHidden.vbs and BootPeCoreFragment.vbs stay aligned; System32\BsafePeBoot.vbs is built from the same fragment when winpeshl direct launch is enabled.
  The build does not extract drivers from Windows setup media (install.wim/install.esd). Use the BSAFE-PE-Drivers folder on the USB volume (when building to USB) and the recovery app Drivers tab to load .inf packages at boot or on demand.
  ISO and USB media also get a BSAFE operator folder (notes and extra files). On USB that folder is writable; on a mounted ISO it is read-only until you write the ISO to a stick.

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
  The script refuses the Windows system drive and any disk Windows marks as boot/system, and requires USB, SD, or MMC bus.

.PARAMETER RecoveryIsoPath
  When building an ISO (no -UsbDrive), full path or path relative to the repo root for the output .iso file (default: dist\BSAFE-Recovery.iso).

.PARAMETER ForceMedia
  Passes /f to MakeWinPEMedia: skip format/overwrite confirmation (USB or ISO).

.PARAMETER UsbVolumeLabel
  File system label applied to the USB volume after MakeWinPEMedia (default: BSAFE Recovery).
  FAT32 allows at most 11 characters; the script truncates automatically and uses BSAFE Recov if needed.

.PARAMETER SkipWinPePowerShell
  Skip all DISM optional WinPE packages (no PowerShell in PE).

.PARAMETER WinPeMinimalOptionalPackages
  Add only the core PowerShell stack (WMI, NetFx, Scripting, PowerShell). Omits DISM cmdlets, StorageWMI, BitLocker-related packages, etc., for a smaller boot.wim.

.PARAMETER SkipWinPeBitLockerPackages
  Skip WinPE-SecureStartup and WinPE-PlatformID (smaller image). Keeps WinPE-EnhancedStorage and StorageWMI when not using -WinPeMinimalOptionalPackages.

.PARAMETER WinPeLang
  Language tag for optional language-specific WinPE cabs under WinPE_OCs\<tag> (default en-us). Applied after each neutral cab when a matching *_<tag>.cab exists.

.PARAMETER DisableWinpeshlDirectLaunch
  Keep the stock copype winpeshl.ini (cmd.exe runs startnet.cmd). By default, when optional packages are applied (wscript present), the script replaces winpeshl.ini so WinPE starts wscript.exe directly against System32\BsafePeBoot.vbs, avoiding a visible black console during wpeinit.

.PARAMETER SkipPeBootSplash
  Do not install BsafePeBootSplash.hta (no bottom status strip during wpeinit). The OEM logo before that is still firmware, not WinPE.

.PARAMETER SkipPeNetcfgNdisuio
  Drops an empty PeBootSkipNetcfg.flag next to the recovery payload so boot skips "netcfg -e -c p -i MS_NDISUIO" (saves a second or two). Use only if you do not need that component for your networking scenario; wired SMB recovery often works without it.

.PARAMETER CleanupDismMountpoints
  Before copype, run dism /Cleanup-Mountpoints to clear stale WIM mount registrations (use after a failed or interrupted build when DISM cannot mount boot.wim).

.PARAMETER SkipSourceBuild
  Do not run MSBuild (bsafe Recovery) or dotnet publish. Use the pre-staged folder dist\recovery-publish (must contain bsafe_recovery.exe and bsafe_recovery_ui.exe). Used by the shipped BSAFE PE Builder bundle next to tools\.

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
    [string] $RecoveryIsoPath = "",
    [switch] $ForceMedia,
    [string] $UsbVolumeLabel = "BSAFE Recovery",
    [switch] $SkipWinPePowerShell,
    [switch] $WinPeMinimalOptionalPackages,
    [switch] $SkipWinPeBitLockerPackages,
    [string] $WinPeLang = "en-us",
    [switch] $DisableWinpeshlDirectLaunch,
    [switch] $SkipPeBootSplash,
    [switch] $SkipPeNetcfgNdisuio,
    [switch] $CleanupDismMountpoints,
    [switch] $SkipSourceBuild,
    [string] $BsafeAdkCopypeCmd = "",
    [string] $BsafeAdkMakeWinPeMediaCmd = "",
    # Audit W4.19: Pin the WinPE ADK build the recovery image is produced from
    # so the same maintainer machine cannot silently start shipping a new ADK
    # release that no one has tested. Pass a regex that the resolved
    # oscdimg.exe ProductVersion must match (for example
    # '^10\.0\.26100\.'), or 'any' / 'none' to disable the check entirely.
    # Default value comes from $env:BSAFE_REQUIRED_ADK_VERSION or, if that
    # is unset, from a built-in allowlist of recent Microsoft Windows 10/11
    # ADK builds (see Test-BsafeAdkVersionAllowed).
    [string] $RequiredAdkVersion = ""
)

$script:BsafeResolvedCopypePath = $null
$script:BsafeResolvedMakeWinPePath = $null

$ErrorActionPreference = "Stop"
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
Set-Location -LiteralPath $RepoRoot

function Resolve-BsafeRecoveryMediaDir {
    param([Parameter(Mandatory = $true)] [string] $Root)
    foreach ($rel in @('bsafe_ui\RecoveryMedia', 'RecoveryMedia')) {
        $c = Join-Path $Root $rel
        $boot = Join-Path $c 'BootHidden.vbs'
        $frag = Join-Path $c 'BootPeCoreFragment.vbs'
        if ((Test-Path -LiteralPath $boot) -and (Test-Path -LiteralPath $frag)) {
            return (Resolve-Path -LiteralPath $c).Path
        }
    }
    $hint = @(
        "Recovery media scripts (BootHidden.vbs and BootPeCoreFragment.vbs) were not found.",
        "Looked under: $(Join-Path $Root 'bsafe_ui\RecoveryMedia') and $(Join-Path $Root 'RecoveryMedia').",
        "Reinstall BSAFE PE Builder so bsafe_ui\RecoveryMedia ships next to this application, or use a full repo checkout."
    ) -join ' '
    throw $hint
}
$BsafeRecoveryMediaDir = Resolve-BsafeRecoveryMediaDir $RepoRoot

& (Join-Path $PSScriptRoot "Verify-PeBootScriptParity.ps1") -RepoRoot $RepoRoot -RecoveryMediaDir $BsafeRecoveryMediaDir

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

function Get-BsafeWindowsKitsVersionRootDirs {
    <#
    .SYNOPSIS
      Paths like ...\Windows Kits\10 (numeric version folder), from registry and Program Files.
    #>
    $seen = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    $out = [System.Collections.Generic.List[string]]::new()

    function Add-VerRoot([string] $candidate) {
        if ([string]::IsNullOrWhiteSpace($candidate)) { return }
        try {
            $full = [System.IO.Path]::GetFullPath($candidate.Trim().TrimEnd('\', '/'))
            if (-not $seen.Add($full)) { return }
            if (Test-Path -LiteralPath $full -PathType Container) { [void]$out.Add($full) }
        }
        catch { /* ignore */ }
    }

    foreach ($rkPath in @(
            'SOFTWARE\Microsoft\Windows Kits\Installed Roots',
            'SOFTWARE\WOW6432Node\Microsoft\Windows Kits\Installed Roots'
        )) {
        $regKey = $null
        try {
            $regKey = [Microsoft.Win32.Registry]::LocalMachine.OpenSubKey($rkPath, $false)
            if ($null -eq $regKey) { continue }
            foreach ($vn in $regKey.GetValueNames()) {
                $rawObj = $regKey.GetValue($vn)
                $raw = if ($null -eq $rawObj) { "" } else { [string]$rawObj }
                if ([string]::IsNullOrWhiteSpace($raw)) { continue }
                $root = $raw.Trim().TrimEnd('\', '/')
                if (-not (Test-Path -LiteralPath $root -PathType Container)) { continue }
                Add-VerRoot $root
                $leaf = Split-Path -Leaf $root
                if ($leaf -match '^[0-9]') { continue }
                Get-ChildItem -LiteralPath $root -Directory -ErrorAction SilentlyContinue | ForEach-Object {
                    if ($_.Name.Length -gt 0 -and $_.Name[0] -match '^[0-9]') { Add-VerRoot $_.FullName }
                }
            }
        }
        catch {
            # ignore
        }
        finally {
            if ($null -ne $regKey) { $regKey.Dispose() }
        }
    }

    foreach ($special in @(
            [Environment]::GetFolderPath([Environment+SpecialFolder]::ProgramFilesX86),
            [Environment]::GetFolderPath([Environment+SpecialFolder]::ProgramFiles)
        )) {
        if ([string]::IsNullOrWhiteSpace($special)) { continue }
        $kits = Join-Path $special 'Windows Kits'
        if (-not (Test-Path -LiteralPath $kits -PathType Container)) { continue }
        try {
            Get-ChildItem -LiteralPath $kits -Directory -ErrorAction SilentlyContinue | ForEach-Object {
                if ($_.Name.Length -eq 0) { return }
                if ($_.Name[0] -match '^[0-9]') { Add-VerRoot $_.FullName }
            }
        }
        catch {
            # ignore
        }
    }

    $pf64 = $env:ProgramW6432
    if (-not [string]::IsNullOrWhiteSpace($pf64)) {
        $kits = Join-Path $pf64.Trim() 'Windows Kits'
        if (Test-Path -LiteralPath $kits -PathType Container) {
            try {
                Get-ChildItem -LiteralPath $kits -Directory -ErrorAction SilentlyContinue | ForEach-Object {
                    if ($_.Name.Length -gt 0 -and $_.Name[0] -match '^[0-9]') { Add-VerRoot $_.FullName }
                }
            }
            catch { /* ignore */ }
        }
    }

    return [string[]]$out.ToArray()
}

function Get-BsafeAdkAssessmentKitRoots {
    $seen = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    $out = [System.Collections.Generic.List[string]]::new()

    function Add-BsafeKitRoot([string] $candidate) {
        if ([string]::IsNullOrWhiteSpace($candidate)) { return }
        try {
            $full = [System.IO.Path]::GetFullPath($candidate.Trim())
            if (-not $seen.Add($full)) { return }
            if (Test-Path -LiteralPath $full -PathType Container) {
                [void]$out.Add($full)
            }
        }
        catch {
            # ignore invalid paths
        }
    }

    foreach ($vr in @(Get-BsafeWindowsKitsVersionRootDirs)) {
        Add-BsafeKitRoot (Join-Path $vr 'Assessment and Deployment Kit')
    }

    return [string[]]$out.ToArray()
}

function Test-BsafeCopypeAndMakeWinPeMediaOnPath {
    foreach ($seg in ($env:PATH -split [IO.Path]::PathSeparator)) {
        if ([string]::IsNullOrWhiteSpace($seg)) { continue }
        try {
            $d = $seg.Trim('"')
            if (-not (Test-Path -LiteralPath $d -PathType Container)) { continue }
            $c = Join-Path $d 'copype.cmd'
            if (-not (Test-Path -LiteralPath $c)) { $c = Join-Path $d 'Copype.cmd' }
            $m = Join-Path $d 'MakeWinPEMedia.cmd'
            if ((Test-Path -LiteralPath $c) -and (Test-Path -LiteralPath $m)) { return $true }
        }
        catch { /* ignore */ }
    }
    if (((Get-Command copype -ErrorAction SilentlyContinue) -or (Get-Command copype.cmd -ErrorAction SilentlyContinue)) -and
        ((Get-Command MakeWinPEMedia -ErrorAction SilentlyContinue) -or (Get-Command MakeWinPEMedia.cmd -ErrorAction SilentlyContinue))) {
        return $true
    }
    return $false
}

function Search-BsafeAdkOscdimgExtensive {
    <#
    .SYNOPSIS
      Search full Windows Kits\<version> trees for copype.cmd + MakeWinPEMedia.cmd under Deployment Tools\*\Oscdimg with WinPE sources present.
    #>
    $searched = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach ($vr in @(Get-BsafeWindowsKitsVersionRootDirs)) {
        if (-not (Test-Path -LiteralPath $vr -PathType Container)) { continue }
        $key = $vr.ToLowerInvariant()
        if (-not $searched.Add("kitsfull:" + $key)) { continue }
        try {
            foreach ($co in [System.IO.Directory]::EnumerateFiles($vr, 'copype.cmd', [System.IO.SearchOption]::AllDirectories)) {
                $dir = [System.IO.Path]::GetDirectoryName($co)
                if ([string]::IsNullOrWhiteSpace($dir)) { continue }
                $dn = $dir.TrimEnd('\', '/')
                if (-not $dn.EndsWith('Oscdimg', [StringComparison]::OrdinalIgnoreCase)) { continue }
                $mkPath = Join-Path $dir 'MakeWinPEMedia.cmd'
                if (-not (Test-Path -LiteralPath $mkPath)) { continue }
                $arch = Get-BsafeWinPeArchFromOscdimgDir -OscdimgDir $dir
                if (-not $arch) { continue }
                $kitRoot = Get-BsafeAssessmentKitRootFromPath -Path $dir
                if (-not $kitRoot) { continue }
                if (-not (Test-BsafeAdkWinPeArchSourcePresent -AssessmentKitRoot $kitRoot -Arch $arch)) { continue }
                return $dir
            }
        }
        catch [UnauthorizedAccessException] { }
        catch [IOException] { }
    }

    return $null
}

function Search-BsafeAdkSplitToolDirs {
    <#
    .SYNOPSIS
      Last resort: find copype.cmd and MakeWinPEMedia.cmd under ADK or full Windows Kits version trees (may be different folders).
    #>
    $searchRoots = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach ($a in @(Get-BsafeAdkAssessmentKitRoots)) {
        if (-not [string]::IsNullOrWhiteSpace($a)) { [void]$searchRoots.Add($a) }
    }
    foreach ($v in @(Get-BsafeWindowsKitsVersionRootDirs)) {
        if (-not [string]::IsNullOrWhiteSpace($v)) { [void]$searchRoots.Add($v) }
    }

    $copypeDir = $null
    foreach ($anchor in $searchRoots) {
        if ([string]::IsNullOrWhiteSpace($anchor)) { continue }
        if (-not (Test-Path -LiteralPath $anchor -PathType Container)) { continue }
        try {
            foreach ($co in [System.IO.Directory]::EnumerateFiles($anchor, 'copype.cmd', [System.IO.SearchOption]::AllDirectories)) {
                $dir = [System.IO.Path]::GetDirectoryName($co)
                if ([string]::IsNullOrWhiteSpace($dir)) { continue }
                $dn = $dir.TrimEnd('\', '/')
                if (-not $dn.EndsWith('Oscdimg', [StringComparison]::OrdinalIgnoreCase)) { continue }
                $arch = Get-BsafeWinPeArchFromOscdimgDir -OscdimgDir $dir
                if (-not $arch) { continue }
                $kitRoot = Get-BsafeAssessmentKitRootFromPath -Path $dir
                if (-not $kitRoot) { continue }
                if (-not (Test-BsafeAdkWinPeArchSourcePresent -AssessmentKitRoot $kitRoot -Arch $arch)) { continue }
                $copypeDir = $dir
                break
            }
        }
        catch { }
        if ($null -ne $copypeDir) { break }
    }

    $mkDir = $null
    foreach ($anchor in $searchRoots) {
        if ([string]::IsNullOrWhiteSpace($anchor)) { continue }
        if (-not (Test-Path -LiteralPath $anchor -PathType Container)) { continue }
        try {
            foreach ($mk in [System.IO.Directory]::EnumerateFiles($anchor, 'MakeWinPEMedia.cmd', [System.IO.SearchOption]::AllDirectories)) {
                $dir = [System.IO.Path]::GetDirectoryName($mk)
                if ([string]::IsNullOrWhiteSpace($dir)) { continue }
                $dn = $dir.TrimEnd('\', '/')
                if (-not $dn.EndsWith('Oscdimg', [StringComparison]::OrdinalIgnoreCase)) { continue }
                $coPath = Join-Path $dir 'copype.cmd'
                if (-not (Test-Path -LiteralPath $coPath)) { continue }
                $mkDir = $dir
                break
            }
        }
        catch { }
        if ($null -ne $mkDir) { break }
    }

    if ($null -ne $copypeDir -and $null -ne $mkDir) {
        return [PSCustomObject]@{ CopypeDir = $copypeDir; MakeWinPeMediaDir = $mkDir }
    }
    return $null
}

function Get-BsafeAssessmentKitRootFromPath {
    param([Parameter(Mandatory = $true)] [string] $Path)
    $d = $Path.TrimEnd('\', '/')
    while (-not [string]::IsNullOrWhiteSpace($d)) {
        try {
            if ([string]::Equals([System.IO.Path]::GetFileName($d), 'Assessment and Deployment Kit', [StringComparison]::OrdinalIgnoreCase)) {
                return $d
            }
        }
        catch { /* ignore */ }
        $parent = [System.IO.Path]::GetDirectoryName($d)
        if ([string]::IsNullOrWhiteSpace($parent) -or [string]::Equals($parent, $d, [StringComparison]::OrdinalIgnoreCase)) {
            break
        }
        $d = $parent
    }
    return $null
}

function Set-BsafeAdkDandIEnvironmentFromAssessmentKitRoot {
    param([Parameter(Mandatory = $true)] [string] $AssessmentKitRoot)
    try {
        $adk = [System.IO.Path]::GetFullPath($AssessmentKitRoot.TrimEnd('\', '/'))
        if ($script:BsafeDandIEnvLastAdkRoot -eq $adk) {
            return
        }

        $kitsParent = [System.IO.Path]::GetDirectoryName($adk)
        if ([string]::IsNullOrWhiteSpace($kitsParent)) { return }
        $kitsRoot = $kitsParent.TrimEnd('\', '/') + '\'
        $env:KitsRoot = $kitsRoot

        $wpeRoot = Join-Path $adk 'Windows Preinstallation Environment'
        $env:WinPERoot = $wpeRoot
        $env:WinPERootNoArch = $wpeRoot

        $dandI = Join-Path $adk 'Deployment Tools'
        $env:DandIRoot = $dandI

        $pa = if ($null -ne $env:PROCESSOR_ARCHITECTURE) { $env:PROCESSOR_ARCHITECTURE } else { 'AMD64' }
        $hostToolArch = switch -Regex ($pa.ToLowerInvariant()) {
            '^amd64$' { 'amd64'; break }
            '^arm64$' { 'arm64'; break }
            '^x86$' { 'x86'; break }
            default { 'amd64' }
        }

        $env:OSCDImgRoot = Join-Path $dandI (Join-Path $hostToolArch 'Oscdimg')
        $env:DISMRoot = Join-Path $dandI (Join-Path $hostToolArch 'DISM')
        $env:ImagingRoot = Join-Path $dandI (Join-Path $hostToolArch 'Imaging')
        $env:BCDBootRoot = Join-Path $dandI (Join-Path $hostToolArch 'BCDBoot')
        $env:WdsmcastRoot = Join-Path $dandI (Join-Path $hostToolArch 'Wdsmcast')

        $env:WindowsSetupRootNoArch = Join-Path $adk 'Windows Setup'
        $env:USMTRootNoArch = Join-Path $adk 'User State Migration Tool'
        $env:HelpIndexerRoot = Join-Path $dandI 'HelpIndexer'
        $env:WSIMRoot = Join-Path $dandI 'WSIM'

        $icd = Join-Path $adk (Join-Path 'Imaging and Configuration Designer' 'x86')
        if (Test-Path -LiteralPath $icd -PathType Container) {
            $env:ICDRoot = $icd
        }

        Write-Host 'ADK: session env aligned with Deployment and Imaging Tools (KitsRoot, WinPERoot, OSCDImgRoot).' -ForegroundColor DarkGray
        Write-Host "ADK:  KitsRoot=$($env:KitsRoot)" -ForegroundColor DarkGray
        Write-Host "ADK:  WinPERoot=$($env:WinPERoot)" -ForegroundColor DarkGray
        Write-Host "ADK:  OSCDImgRoot=$($env:OSCDImgRoot)" -ForegroundColor DarkGray

        $script:BsafeDandIEnvLastAdkRoot = $adk
    }
    catch {
        # non-fatal: copype may still work from a fully configured shell
    }
}

function Get-BsafeWinPeArchFromOscdimgDir {
    param([Parameter(Mandatory = $true)] [string] $OscdimgDir)
    try {
        $parent = [System.IO.Path]::GetDirectoryName($OscdimgDir.TrimEnd('\', '/'))
        if ([string]::IsNullOrWhiteSpace($parent)) { return $null }
        $arch = [System.IO.Path]::GetFileName($parent)
        if ($arch -in @('amd64', 'arm64', 'x86')) { return $arch }
    }
    catch { /* ignore */ }
    return $null
}

function Test-BsafeAdkWinPeArchSourcePresent {
    param(
        [Parameter(Mandatory = $true)] [string] $AssessmentKitRoot,
        [Parameter(Mandatory = $true)] [string] $Arch
    )
    $wpe = Join-Path $AssessmentKitRoot "Windows Preinstallation Environment\$Arch"
    # copype uses architecture name amd64; some kit trees use a folder named x64 instead.
    if (-not (Test-Path -LiteralPath $wpe -PathType Container) -and ($Arch -eq 'amd64')) {
        $wpe = Join-Path $AssessmentKitRoot 'Windows Preinstallation Environment\x64'
    }
    if (-not (Test-Path -LiteralPath $wpe -PathType Container)) { return $false }

    $quick = @(
        (Join-Path $wpe 'en-us\winpe.wim'),
        (Join-Path $wpe 'en-us\WinPE.wim'),
        (Join-Path $wpe 'winpe.wim')
    )
    foreach ($p in $quick) {
        if (Test-Path -LiteralPath $p) { return $true }
    }

    try {
        foreach ($_wim in [System.IO.Directory]::EnumerateFiles($wpe, 'winpe.wim', [System.IO.SearchOption]::AllDirectories)) {
            if (-not [string]::IsNullOrWhiteSpace($_wim)) { return $true }
        }
    }
    catch { /* ignore */ }

    # WinPE_OCs with .cab files alone is not sufficient for copype: it still fails with "processor architecture was not found"
    # when the base winpe.wim payload is missing. Require winpe.wim above; optional cabs are discovered later by DISM.
    return $false
}

function Get-BsafeFirstWinPeArchWithSources {
    param([Parameter(Mandatory = $true)] [string] $AssessmentKitRoot)
    foreach ($a in @(Get-BsafePreferredWinPeCopypeArches)) {
        if (Test-BsafeAdkWinPeArchSourcePresent -AssessmentKitRoot $AssessmentKitRoot -Arch $a) { return $a }
    }
    $wpe = Join-Path $AssessmentKitRoot 'Windows Preinstallation Environment'
    if (-not (Test-Path -LiteralPath $wpe -PathType Container)) { return $null }
    try {
        $skipSubdirs = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
        foreach ($s in @('en-us', 'en-gb', 'neutral', 'common', 'xml', 'skus', 'langpacks', 'fwfiles')) { [void]$skipSubdirs.Add($s) }
        foreach ($sub in [System.IO.Directory]::EnumerateDirectories($wpe)) {
            $name = [System.IO.Path]::GetFileName($sub.TrimEnd('\', '/'))
            if ([string]::IsNullOrWhiteSpace($name)) { continue }
            if ($skipSubdirs.Contains($name)) { continue }
            if (Test-BsafeAdkWinPeArchSourcePresent -AssessmentKitRoot $AssessmentKitRoot -Arch $name) { return $name }
        }
    }
    catch { /* ignore */ }
    return $null
}

function Get-BsafePreferredWinPeCopypeArches {
    $os = [System.Runtime.InteropServices.RuntimeInformation]::OSArchitecture
    if ($os -eq [System.Runtime.InteropServices.Architecture]::Arm64) {
        return @('arm64', 'amd64', 'x86')
    }
    return @('amd64', 'arm64', 'x86')
}

function Set-BsafeChosenWinPeArchFromCopypePath {
    param([string] $CopypeCmdPath)
    if ([string]::IsNullOrWhiteSpace($CopypeCmdPath)) { return }
    try {
        $dir = [System.IO.Path]::GetDirectoryName($CopypeCmdPath)
        if ([string]::IsNullOrWhiteSpace($dir)) { return }
        $leaf = [System.IO.Path]::GetFileName($dir.TrimEnd('\', '/'))
        if ([string]::Equals($leaf, 'Oscdimg', [StringComparison]::OrdinalIgnoreCase)) {
            $a = Get-BsafeWinPeArchFromOscdimgDir -OscdimgDir $dir
            if ($a) { $script:BsafeChosenWinPeArch = $a }
            return
        }
        $kitRoot = Get-BsafeAssessmentKitRootFromPath -Path $CopypeCmdPath
        if (-not [string]::IsNullOrWhiteSpace($kitRoot)) {
            $picked = Get-BsafeFirstWinPeArchWithSources -AssessmentKitRoot $kitRoot
            if (-not [string]::IsNullOrWhiteSpace($picked)) { $script:BsafeChosenWinPeArch = $picked }
        }
    }
    catch { /* ignore */ }
}

function Add-BsafeAdkDeploymentToolsToSessionPath {
    $script:BsafeChosenWinPeArch = 'amd64'

    if (Test-BsafeCopypeAndMakeWinPeMediaOnPath) {
        $cp = $null
        foreach ($seg in ($env:PATH -split [IO.Path]::PathSeparator)) {
            if ([string]::IsNullOrWhiteSpace($seg)) { continue }
            try {
                $d = $seg.Trim('"')
                if (-not (Test-Path -LiteralPath $d -PathType Container)) { continue }
                $c = Join-Path $d 'copype.cmd'
                if (-not (Test-Path -LiteralPath $c)) { $c = Join-Path $d 'Copype.cmd' }
                $m = Join-Path $d 'MakeWinPEMedia.cmd'
                if ((Test-Path -LiteralPath $c) -and (Test-Path -LiteralPath $m)) { $cp = $c; break }
            }
            catch { /* ignore */ }
        }
        if ([string]::IsNullOrWhiteSpace($cp)) {
            try {
                $cmd = Get-Command copype -ErrorAction SilentlyContinue
                if ($null -ne $cmd -and $cmd.Source) { $cp = $cmd.Source }
                if ([string]::IsNullOrWhiteSpace($cp)) {
                    $cmd2 = Get-Command copype.cmd -ErrorAction SilentlyContinue
                    if ($null -ne $cmd2 -and $cmd2.Source) { $cp = $cmd2.Source }
                }
            }
            catch { /* ignore */ }
        }
        Set-BsafeChosenWinPeArchFromCopypePath -CopypeCmdPath $cp
        return
    }

    $roots = @(Get-BsafeAdkAssessmentKitRoots)
    $arches = @(Get-BsafePreferredWinPeCopypeArches)
    $sep = [IO.Path]::PathSeparator

    $manualOscdimg = [string]$env:BSAFE_ADK_OSCDIMG
    if (-not [string]::IsNullOrWhiteSpace($manualOscdimg)) {
        $boot = $manualOscdimg.Trim().TrimEnd('\', '/')
        $cM = Join-Path $boot 'copype.cmd'
        $mM = Join-Path $boot 'MakeWinPEMedia.cmd'
        if ((Test-Path -LiteralPath $cM) -and (Test-Path -LiteralPath $mM)) {
            $env:PATH = $boot + $sep + $env:PATH
            Set-BsafeChosenWinPeArchFromCopypePath -CopypeCmdPath $cM
            Write-Host "ADK: BSAFE_ADK_OSCDIMG override: $boot" -ForegroundColor DarkGray
            if (Test-BsafeCopypeAndMakeWinPeMediaOnPath) { return }
        }
    }

    foreach ($rk in @(
            'HKLM:\SOFTWARE\Microsoft\Windows Kits\Installed Roots',
            'HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows Kits\Installed Roots'
        )) {
        if (-not (Test-Path -LiteralPath $rk)) { continue }
        $p = Get-ItemProperty -LiteralPath $rk -ErrorAction SilentlyContinue
        if ($null -eq $p) { continue }
        foreach ($vn in @('KitsRoot10', 'KitsRoot81', 'KitsRoot')) {
            $kitsVerRoot = [string]$p.$vn
            if ([string]::IsNullOrWhiteSpace($kitsVerRoot)) { continue }
            $kitsVerRoot = $kitsVerRoot.Trim().TrimEnd('\', '/')
            if (-not (Test-Path -LiteralPath $kitsVerRoot -PathType Container)) { continue }
            foreach ($arch in $arches) {
                $oscdReg = Join-Path $kitsVerRoot "Assessment and Deployment Kit\Deployment Tools\$arch\Oscdimg"
                $cR = Join-Path $oscdReg 'copype.cmd'
                $mR = Join-Path $oscdReg 'MakeWinPEMedia.cmd'
                if (-not ((Test-Path -LiteralPath $cR) -and (Test-Path -LiteralPath $mR))) { continue }
                $env:PATH = $oscdReg + $sep + $env:PATH
                $script:BsafeChosenWinPeArch = $arch
                Write-Host "ADK from registry $vn ($arch): $oscdReg" -ForegroundColor DarkGray
                if (Test-BsafeCopypeAndMakeWinPeMediaOnPath) { return }
            }
        }
    }

    foreach ($base in $roots) {
        foreach ($arch in $arches) {
            $oscd = Join-Path $base "Deployment Tools\$arch\Oscdimg"
            $c = Join-Path $oscd 'copype.cmd'
            $m = Join-Path $oscd 'MakeWinPEMedia.cmd'
            if (-not ((Test-Path -LiteralPath $c) -and (Test-Path -LiteralPath $m))) { continue }
            if (-not (Test-BsafeAdkWinPeArchSourcePresent -AssessmentKitRoot $base -Arch $arch)) { continue }
            $env:PATH = $oscd + $sep + $env:PATH
            $script:BsafeChosenWinPeArch = $arch
            Write-Host "ADK Deployment Tools: added to PATH for this session: $oscd" -ForegroundColor DarkGray
            return
        }
    }

    # If winpe.wim is in an unexpected locale path but Oscdimg tools exist, still add PATH (same files PE Builder UI checks).
    foreach ($base in $roots) {
        foreach ($arch in $arches) {
            $oscd = Join-Path $base "Deployment Tools\$arch\Oscdimg"
            $c = Join-Path $oscd 'copype.cmd'
            $m = Join-Path $oscd 'MakeWinPEMedia.cmd'
            if (-not ((Test-Path -LiteralPath $c) -and (Test-Path -LiteralPath $m))) { continue }
            $env:PATH = $oscd + $sep + $env:PATH
            $script:BsafeChosenWinPeArch = $arch
            Write-Warning "ADK: added $oscd to PATH without the usual winpe.wim staging probe. If copype fails, repair the WinPE add-on for $arch."
            if (Test-BsafeCopypeAndMakeWinPeMediaOnPath) { return }
        }
    }

    # Legacy layout: Copype.cmd under Windows Preinstallation Environment — still run Oscdimg\copype.cmd first on PATH.
    foreach ($base in $roots) {
        foreach ($arch in $arches) {
            $wpeCopype = Join-Path $base "Windows Preinstallation Environment\$arch\Copype.cmd"
            $oscd = Join-Path $base "Deployment Tools\$arch\Oscdimg"
            $c = Join-Path $oscd 'copype.cmd'
            $mk = Join-Path $oscd 'MakeWinPEMedia.cmd'
            if (-not ((Test-Path -LiteralPath $wpeCopype) -and (Test-Path -LiteralPath $c) -and (Test-Path -LiteralPath $mk))) { continue }
            if (-not (Test-BsafeAdkWinPeArchSourcePresent -AssessmentKitRoot $base -Arch $arch)) { continue }
            $wpeDir = Split-Path -Parent $wpeCopype
            $env:PATH = $oscd + $sep + $wpeDir + $sep + $env:PATH
            $script:BsafeChosenWinPeArch = $arch
            Write-Host "ADK tools: added to PATH (Oscdimg first, then WinPE folder): $oscd ; $wpeDir" -ForegroundColor DarkGray
            return
        }
    }

    foreach ($base in $roots) {
        foreach ($arch in $arches) {
            $wpeCopype = Join-Path $base "Windows Preinstallation Environment\$arch\Copype.cmd"
            $oscd = Join-Path $base "Deployment Tools\$arch\Oscdimg"
            $c = Join-Path $oscd 'copype.cmd'
            $mk = Join-Path $oscd 'MakeWinPEMedia.cmd'
            if (-not ((Test-Path -LiteralPath $wpeCopype) -and (Test-Path -LiteralPath $c) -and (Test-Path -LiteralPath $mk))) { continue }
            $wpeDir = Split-Path -Parent $wpeCopype
            $env:PATH = $oscd + $sep + $wpeDir + $sep + $env:PATH
            $script:BsafeChosenWinPeArch = $arch
            Write-Warning "ADK: legacy layout (Oscdimg + WinPE folder) without full winpe.wim probe. If copype fails, repair the WinPE add-on."
            if (Test-BsafeCopypeAndMakeWinPeMediaOnPath) { return }
        }
    }

    foreach ($base in $roots) {
        try {
            foreach ($co in [System.IO.Directory]::EnumerateFiles($base, 'copype.cmd', [System.IO.SearchOption]::AllDirectories)) {
                $dir = [System.IO.Path]::GetDirectoryName($co)
                if ([string]::IsNullOrWhiteSpace($dir)) { continue }
                $dn = $dir.TrimEnd('\', '/')
                if (-not $dn.EndsWith('Oscdimg', [StringComparison]::OrdinalIgnoreCase)) { continue }
                $mkPath = Join-Path $dir 'MakeWinPEMedia.cmd'
                if (-not (Test-Path -LiteralPath $mkPath)) { continue }
                $arch = Get-BsafeWinPeArchFromOscdimgDir -OscdimgDir $dir
                if (-not $arch) { continue }
                if (-not (Test-BsafeAdkWinPeArchSourcePresent -AssessmentKitRoot $base -Arch $arch)) { continue }
                $env:PATH = $dir + $sep + $env:PATH
                $script:BsafeChosenWinPeArch = $arch
                Write-Host "ADK Deployment Tools (tree search, Oscdimg only): $dir" -ForegroundColor DarkGray
                return
            }
        }
        catch {
            # ignore
        }
    }

    if (Test-BsafeCopypeAndMakeWinPeMediaOnPath) { return }

    $osc = Search-BsafeAdkOscdimgExtensive
    if ($null -ne $osc) {
        $env:PATH = $osc + $sep + $env:PATH
        $a = Get-BsafeWinPeArchFromOscdimgDir -OscdimgDir $osc
        if ($a) { $script:BsafeChosenWinPeArch = $a }
        Write-Host "ADK Deployment Tools (extended search): $osc" -ForegroundColor DarkGray
        if (Test-BsafeCopypeAndMakeWinPeMediaOnPath) { return }
    }

    $split = Search-BsafeAdkSplitToolDirs
    if ($null -ne $split) {
        $env:PATH = $split.CopypeDir + $sep + $split.MakeWinPeMediaDir + $sep + $env:PATH
        $a = Get-BsafeWinPeArchFromOscdimgDir -OscdimgDir $split.CopypeDir
        if ($a) { $script:BsafeChosenWinPeArch = $a }
        Write-Host "ADK tools (split locations): copype in $($split.CopypeDir); MakeWinPEMedia in $($split.MakeWinPeMediaDir)" -ForegroundColor DarkGray
        if (Test-BsafeCopypeAndMakeWinPeMediaOnPath) { return }
    }
}

function Initialize-BsafeAdkForMediaBuild {
    $script:BsafeResolvedCopypePath = $null
    $script:BsafeResolvedMakeWinPePath = $null
    $script:BsafeChosenWinPeArch = 'amd64'

    $cpIn = ([string]$BsafeAdkCopypeCmd).Trim().Trim('"')
    $mkIn = ([string]$BsafeAdkMakeWinPeMediaCmd).Trim().Trim('"')
    if (-not [string]::IsNullOrWhiteSpace($cpIn) -and -not [string]::IsNullOrWhiteSpace($mkIn) -and
        (Test-Path -LiteralPath $cpIn) -and (Test-Path -LiteralPath $mkIn)) {
        $pathTail = $env:PATH
        $script:BsafeResolvedCopypePath = $cpIn
        $script:BsafeResolvedMakeWinPePath = $mkIn
        $mkParent = [System.IO.Path]::GetDirectoryName($mkIn)
        $sep = [IO.Path]::PathSeparator
        $kitRoot = Get-BsafeAssessmentKitRootFromPath -Path $cpIn
        if ([string]::IsNullOrWhiteSpace($kitRoot)) { $kitRoot = Get-BsafeAssessmentKitRootFromPath -Path $mkIn }
        $picked = $null
        if (-not [string]::IsNullOrWhiteSpace($kitRoot)) {
            $picked = Get-BsafeFirstWinPeArchWithSources -AssessmentKitRoot $kitRoot
            if (-not [string]::IsNullOrWhiteSpace($picked)) {
                $script:BsafeChosenWinPeArch = $picked
                Write-Host "ADK: WinPE architecture for copype (from kit sources): $picked" -ForegroundColor DarkGray
                $oscdCo = Join-Path $kitRoot "Deployment Tools\$picked\Oscdimg\copype.cmd"
                if ((Test-Path -LiteralPath $oscdCo) -and ($cpIn -like '*\Windows Preinstallation Environment*')) {
                    $script:BsafeResolvedCopypePath = $oscdCo
                    Write-Host "ADK: using Deployment Tools Oscdimg copype.cmd for staging (PE had pointed at WPE copype)." -ForegroundColor DarkGray
                }
            }
        }
        else {
            $copypeParentHint = [System.IO.Path]::GetDirectoryName($cpIn)
            $archHint = Get-BsafeWinPeArchFromOscdimgDir -OscdimgDir $copypeParentHint
            if (-not $archHint) { $archHint = Get-BsafeWinPeArchFromOscdimgDir -OscdimgDir $mkParent }
            if ($archHint) { $script:BsafeChosenWinPeArch = $archHint }
        }
        $copypeParent = [System.IO.Path]::GetDirectoryName($script:BsafeResolvedCopypePath)
        if ([string]::IsNullOrWhiteSpace($copypeParent)) {
            $copypeParent = [System.IO.Path]::GetDirectoryName($cpIn)
        }
        $env:PATH = $copypeParent + $sep + $mkParent + $sep + $pathTail
        if (-not [string]::IsNullOrWhiteSpace($kitRoot) -and -not [string]::IsNullOrWhiteSpace($picked)) {
            $oscdTry = Join-Path $kitRoot "Deployment Tools\$picked\Oscdimg"
            if ((Test-Path -LiteralPath (Join-Path $oscdTry 'copype.cmd')) -and
                -not [string]::Equals($copypeParent, $oscdTry, [StringComparison]::OrdinalIgnoreCase)) {
                $env:PATH = $oscdTry + $sep + $env:PATH
                Write-Host "ADK: prepended Oscdimg for helper tools (copype runs from WPE folder): $oscdTry" -ForegroundColor DarkGray
            }
        }
        Write-Host "ADK tools (explicit paths from PE Builder): copype=$cpIn" -ForegroundColor DarkGray
        Write-Host "ADK tools (explicit paths from PE Builder): MakeWinPEMedia=$mkIn" -ForegroundColor DarkGray
        $krForEnv = $kitRoot
        if ([string]::IsNullOrWhiteSpace($krForEnv)) { $krForEnv = Get-BsafeAssessmentKitRootFromPath -Path $script:BsafeResolvedCopypePath }
        if ([string]::IsNullOrWhiteSpace($krForEnv)) { $krForEnv = Get-BsafeAssessmentKitRootFromPath -Path $script:BsafeResolvedMakeWinPePath }
        if (-not [string]::IsNullOrWhiteSpace($krForEnv)) {
            Set-BsafeAdkDandIEnvironmentFromAssessmentKitRoot -AssessmentKitRoot $krForEnv
        }
        return
    }

    Add-BsafeAdkDeploymentToolsToSessionPath
    $krForEnv2 = Get-BsafeAssessmentKitRootFromPath -Path (Get-BsafeCopypeCmdPathForProbe)
    if ([string]::IsNullOrWhiteSpace($krForEnv2) -and -not [string]::IsNullOrWhiteSpace($script:BsafeResolvedMakeWinPePath)) {
        $krForEnv2 = Get-BsafeAssessmentKitRootFromPath -Path $script:BsafeResolvedMakeWinPePath
    }
    if (-not [string]::IsNullOrWhiteSpace($krForEnv2)) {
        Set-BsafeAdkDandIEnvironmentFromAssessmentKitRoot -AssessmentKitRoot $krForEnv2
    }
}

function Test-BsafeAdkReadyForCopype {
    if (-not [string]::IsNullOrWhiteSpace($script:BsafeResolvedCopypePath) -and
        -not [string]::IsNullOrWhiteSpace($script:BsafeResolvedMakeWinPePath)) {
        return $true
    }
    return Test-BsafeCopypeAndMakeWinPeMediaOnPath
}

# Audit W4.19: ADK version pinning. Returns the ProductVersion (or
# FileVersion if ProductVersion is missing) stamped on the oscdimg.exe
# binary that lives next to the resolved copype.cmd. That value is the most
# accurate proxy for the ADK build because Microsoft increments it for
# every ADK / WinPE add-on release.
function Get-BsafeAdkOscdimgVersion {
    $cp = $null
    if (-not [string]::IsNullOrWhiteSpace($script:BsafeResolvedCopypePath) -and
        (Test-Path -LiteralPath $script:BsafeResolvedCopypePath)) {
        $cp = $script:BsafeResolvedCopypePath
    }
    if ([string]::IsNullOrWhiteSpace($cp)) {
        try {
            $cmd = Get-Command copype.cmd -ErrorAction SilentlyContinue
            if ($null -ne $cmd -and $cmd.Source) { $cp = $cmd.Source }
        }
        catch { /* ignore */ }
    }
    if ([string]::IsNullOrWhiteSpace($cp)) { return $null }
    $dir = [System.IO.Path]::GetDirectoryName($cp)
    if ([string]::IsNullOrWhiteSpace($dir)) { return $null }
    foreach ($leaf in @('oscdimg.exe', 'Oscdimg.exe', 'OSCDIMG.EXE')) {
        $exe = Join-Path $dir $leaf
        if (Test-Path -LiteralPath $exe -PathType Leaf) {
            try {
                $vi = (Get-Item -LiteralPath $exe).VersionInfo
                if ($null -ne $vi) {
                    $pv = [string]$vi.ProductVersion
                    if (-not [string]::IsNullOrWhiteSpace($pv)) { return $pv.Trim() }
                    $fv = [string]$vi.FileVersion
                    if (-not [string]::IsNullOrWhiteSpace($fv)) { return $fv.Trim() }
                }
            }
            catch { /* ignore */ }
        }
    }
    return $null
}

# Default allowlist of well-tested ADK builds. Each entry is a .NET regex
# matched (case-insensitively) against the oscdimg.exe ProductVersion.
# Update when a new ADK release has passed BSAFE recovery smoke tests.
$script:BsafeAdkVersionAllowlist = @(
    '^10\.0\.26100\.',  # Windows 11 24H2 ADK (October 2024)
    '^10\.0\.22621\.',  # Windows 11 22H2 ADK
    '^10\.0\.22000\.',  # Windows 11 21H2 ADK
    '^10\.0\.19041\.'   # Windows 10 22H2 ADK (last Win10 ADK)
)

function Test-BsafeAdkVersionAllowed {
    param(
        [Parameter(Mandatory = $true)] [string] $Version,
        [Parameter(Mandatory = $false)] [string] $Pattern = ""
    )
    if ([string]::IsNullOrWhiteSpace($Version)) { return $false }
    $patSource = "default-allowlist"
    if (-not [string]::IsNullOrWhiteSpace($Pattern)) { $patSource = "explicit" }
    if ($Pattern -in @('any', 'none', 'off', 'disable', '*')) { return $true }
    if (-not [string]::IsNullOrWhiteSpace($Pattern)) {
        try {
            return [System.Text.RegularExpressions.Regex]::IsMatch($Version, $Pattern, [System.Text.RegularExpressions.RegexOptions]::IgnoreCase)
        }
        catch {
            Write-Warning "ADK version pin: invalid -RequiredAdkVersion regex '$Pattern' ($($_.Exception.Message)); falling back to built-in allowlist."
        }
    }
    foreach ($p in $script:BsafeAdkVersionAllowlist) {
        try {
            if ([System.Text.RegularExpressions.Regex]::IsMatch($Version, $p, [System.Text.RegularExpressions.RegexOptions]::IgnoreCase)) {
                return $true
            }
        }
        catch { /* ignore */ }
    }
    return $false
}

function Assert-BsafeAdkVersionPinned {
    $ver = Get-BsafeAdkOscdimgVersion
    if ([string]::IsNullOrWhiteSpace($ver)) {
        Write-Warning "ADK version pin: could not read oscdimg.exe ProductVersion; skipping version check (build may use an untested ADK)."
        return
    }
    $pin = $RequiredAdkVersion
    if ([string]::IsNullOrWhiteSpace($pin)) { $pin = [string]$env:BSAFE_REQUIRED_ADK_VERSION }
    if ($pin -in @('any', 'none', 'off', 'disable', '*')) {
        Write-Host "ADK version pin: oscdimg=$ver (check disabled by '$pin')" -ForegroundColor DarkYellow
        return
    }
    if (Test-BsafeAdkVersionAllowed -Version $ver -Pattern $pin) {
        $how = if ([string]::IsNullOrWhiteSpace($pin)) { "default allowlist" } else { "regex '$pin'" }
        Write-Host "ADK version pin: oscdimg=$ver (matches $how)" -ForegroundColor DarkGreen
        return
    }
    $allowText = ($script:BsafeAdkVersionAllowlist -join ', ')
    $msg = @"
ADK version pin failed: this machine's WinPE Oscdimg reports version '$ver',
which does not match the BSAFE-tested ADK allowlist:

    $allowText

BSAFE recovery images are only smoke-tested against the ADK builds in that
list. Shipping with an untested ADK can produce a WinPE that boots on the
maintainer's machine but fails on customer hardware (driver injection,
ramdisk, secure boot signing, etc.).

To proceed anyway, choose one of:

  -RequiredAdkVersion any
      (per-invocation override; logs the version but does not pin it)

  setx BSAFE_REQUIRED_ADK_VERSION any
      (global override on this build host)

  -RequiredAdkVersion '^10\.0\.<your-build>\.'
      (pin to a different specific ADK build you have tested)

Or install a Microsoft ADK build that matches the allowlist:
  https://learn.microsoft.com/en-us/windows-hardware/get-started/adk-install
"@
    throw $msg
}

function Normalize-UsbDriveLetter([string]$raw) {
    $t = $raw.Trim()
    if ([string]::IsNullOrWhiteSpace($t)) { return $null }
    if ($t.Length -eq 1 -and $t -match '^[A-Za-z]$') { return ($t.ToUpperInvariant() + ':') }
    if ($t.Length -eq 2 -and $t[1] -eq ':' -and ($t[0] -match '[A-Za-z]')) { return ($t[0].ToString().ToUpperInvariant() + ':') }
    throw "UsbDrive must be a letter or drive like I: (got '$raw')."
}

function Assert-BsafeUsbTargetSafe {
    param([Parameter(Mandatory = $true)] [string] $DriveLetterColon)

    $letter = $DriveLetterColon.TrimEnd('\').TrimEnd(':').ToUpperInvariant()
    if ($letter.Length -ne 1 -or ($letter -notmatch '^[A-Z]$')) {
        throw "UsbDrive must be a single drive letter (got '$DriveLetterColon')."
    }

    $sysRaw = [string]$env:SystemDrive
    $sys = $sysRaw.TrimEnd('\').TrimEnd(':').ToUpperInvariant()
    if ($letter -eq $sys) {
        throw "Refusing to format the Windows system drive ${letter}:. Choose a USB stick."
    }

    $driveChar = [char]$letter
    $disk = $null
    try {
        $part = Get-Partition -DriveLetter $driveChar -ErrorAction Stop
        $disk = Get-Disk -Number $part.DiskNumber -ErrorAction Stop
    }
    catch {
        $driveType = $null
        try {
            $vol = Get-Volume -DriveLetter $driveChar -ErrorAction SilentlyContinue
            if ($vol) { $driveType = [string]$vol.DriveType }
        }
        catch { }

        if ($driveType -eq 'Removable') {
            Write-Warning "Could not read disk metadata for ${letter}: ($($_.Exception.Message)). Volume is Removable, so continuing."
            return
        }

        throw "Refusing to format ${letter}:. Could not confirm it is a USB or SD disk ($($_.Exception.Message))."
    }

    if ($disk.IsBoot -or $disk.IsSystem) {
        throw "Refusing to format ${letter}: because disk $($disk.Number) ($($disk.FriendlyName)) is a system or boot disk."
    }

    $bus = [string]$disk.BusType
    if ($bus -notin @('USB', 'SD', 'MMC')) {
        throw "Refusing to format ${letter}:. Bus type is $bus (USB, SD, or MMC only)."
    }
}

function Get-BsafeCopypeCmdPathForProbe {
    if (-not [string]::IsNullOrWhiteSpace($script:BsafeResolvedCopypePath) -and
        (Test-Path -LiteralPath $script:BsafeResolvedCopypePath)) {
        return $script:BsafeResolvedCopypePath
    }
    try {
        $cmd = Get-Command copype.cmd -ErrorAction SilentlyContinue
        if ($null -ne $cmd -and $cmd.Source) { return $cmd.Source }
        $cmd2 = Get-Command copype -ErrorAction SilentlyContinue
        if ($null -ne $cmd2 -and $cmd2.Source) { return $cmd2.Source }
    }
    catch { /* ignore */ }
    return $null
}

function Assert-BsafeWinPeSourcesOrThrow {
    param(
        [Parameter(Mandatory = $true)] [string] $Arch
    )
    $cp = Get-BsafeCopypeCmdPathForProbe
    if ([string]::IsNullOrWhiteSpace($cp)) { return }
    try {
        if (Test-Path -LiteralPath $cp) {
            $cp = [string](Resolve-Path -LiteralPath $cp).Path
        }
    }
    catch { /* keep original */ }

    $kitRoot = Get-BsafeAssessmentKitRootFromPath -Path $cp
    if ([string]::IsNullOrWhiteSpace($kitRoot)) { return }
    if (Test-BsafeAdkWinPeArchSourcePresent -AssessmentKitRoot $kitRoot -Arch $Arch) { return }

    $wpe = Join-Path $kitRoot "Windows Preinstallation Environment\$Arch"
    throw @"
BSAFE: Windows PE staging files for architecture '$Arch' were not found under your ADK installation.

Expected WinPE content (for example winpe.wim) under:
  $wpe

If the file exists elsewhere on disk, your Oscdimg tools may point at a different Windows Kits layout than the WinPE payload (junctions, multiple kit versions, or split Program Files paths). Re-run from Deployment and Imaging Tools Environment, or set BSAFE_ADK_OSCDIMG to the Oscdimg folder that sits next to the matching ...\Windows Preinstallation Environment\$Arch\ tree.

See: https://learn.microsoft.com/en-us/windows-hardware/get-started/adk-install
"@
}

function Add-BsafeOscdimgFolderToSessionPath {
    param([string] $OscdimgCandidate)
    if ([string]::IsNullOrWhiteSpace($OscdimgCandidate)) { return }
    try {
        $dir = [System.IO.Path]::GetFullPath($OscdimgCandidate.Trim().TrimEnd('\', '/'))
    }
    catch {
        return
    }
    if (-not (Test-Path -LiteralPath $dir -PathType Container)) { return }
    $oscExe = Join-Path $dir 'oscdimg.exe'
    if (-not (Test-Path -LiteralPath $oscExe)) { return }
    $sep = [IO.Path]::PathSeparator
    $tail = [string]$env:PATH
    if ($tail.StartsWith($dir + $sep, [StringComparison]::OrdinalIgnoreCase)) { return }
    if ([string]::Equals($tail, $dir, [StringComparison]::OrdinalIgnoreCase)) { return }
    $env:PATH = $dir + $sep + $tail
    Write-Host "ADK: prepended Oscdimg to PATH for MakeWinPEMedia (oscdimg): $dir" -ForegroundColor DarkGray
}

function Invoke-BsafeCopype {
    param(
        [Parameter(Mandatory = $true)] [string] $Arch,
        [Parameter(Mandatory = $true)] [string] $WorkDirPath
    )
    $kre = Get-BsafeAssessmentKitRootFromPath -Path (Get-BsafeCopypeCmdPathForProbe)
    if (-not [string]::IsNullOrWhiteSpace($kre)) {
        Set-BsafeAdkDandIEnvironmentFromAssessmentKitRoot -AssessmentKitRoot $kre
    }
    Assert-BsafeWinPeSourcesOrThrow -Arch $Arch
    if (-not [string]::IsNullOrWhiteSpace($script:BsafeResolvedCopypePath)) {
        $oscDir = [System.IO.Path]::GetDirectoryName($script:BsafeResolvedCopypePath)
        if ([string]::IsNullOrWhiteSpace($oscDir)) {
            & $script:BsafeResolvedCopypePath $Arch $WorkDirPath
            return
        }
        Push-Location -LiteralPath $oscDir
        try {
            # copype.cmd expects to resolve payloads relative to Oscdimg; running from repo root breaks some layouts.
            & $script:BsafeResolvedCopypePath $Arch $WorkDirPath
        }
        finally {
            Pop-Location
        }
    }
    else {
        $cpProbe = Get-BsafeCopypeCmdPathForProbe
        $oscFromPath = if (-not [string]::IsNullOrWhiteSpace($cpProbe)) { [System.IO.Path]::GetDirectoryName($cpProbe) } else { $null }
        if (-not [string]::IsNullOrWhiteSpace($oscFromPath) -and (Test-Path -LiteralPath $oscFromPath -PathType Container)) {
            Push-Location -LiteralPath $oscFromPath
            try {
                & copype $Arch $WorkDirPath
            }
            finally {
                Pop-Location
            }
        }
        else {
            & copype $Arch $WorkDirPath
        }
    }
}

function Invoke-BsafeMakeWinPeMedia {
    param([Parameter(Mandatory = $true)] [string[]] $ArgList)
    $mkProbeForKit = $script:BsafeResolvedMakeWinPePath
    if ([string]::IsNullOrWhiteSpace($mkProbeForKit)) {
        try {
            $cmdMk = Get-Command MakeWinPEMedia.cmd -ErrorAction SilentlyContinue
            if ($null -ne $cmdMk -and $cmdMk.Source) { $mkProbeForKit = $cmdMk.Source }
            if ([string]::IsNullOrWhiteSpace($mkProbeForKit)) {
                $cmdMk2 = Get-Command MakeWinPEMedia -ErrorAction SilentlyContinue
                if ($null -ne $cmdMk2 -and $cmdMk2.Source) { $mkProbeForKit = $cmdMk2.Source }
            }
        }
        catch { /* ignore */ }
    }
    $kreMk = Get-BsafeAssessmentKitRootFromPath -Path $mkProbeForKit
    if ([string]::IsNullOrWhiteSpace($kreMk)) { $kreMk = Get-BsafeAssessmentKitRootFromPath -Path (Get-BsafeCopypeCmdPathForProbe) }
    if (-not [string]::IsNullOrWhiteSpace($kreMk)) {
        Set-BsafeAdkDandIEnvironmentFromAssessmentKitRoot -AssessmentKitRoot $kreMk
    }

    # MakeWinPEMedia /iso invokes oscdimg.exe; PATH must include Deployment Tools\...\Oscdimg even when
    # MakeWinPEMedia.cmd lives under Windows Preinstallation Environment (split ADK layout).
    try {
        if (-not [string]::IsNullOrWhiteSpace($env:OSCDImgRoot)) {
            Add-BsafeOscdimgFolderToSessionPath -OscdimgCandidate $env:OSCDImgRoot
        }
    }
    catch { /* ignore */ }
    if (-not [string]::IsNullOrWhiteSpace($script:BsafeResolvedCopypePath)) {
        try {
            $coDir = [System.IO.Path]::GetDirectoryName($script:BsafeResolvedCopypePath)
            Add-BsafeOscdimgFolderToSessionPath -OscdimgCandidate $coDir
        }
        catch { /* ignore */ }
    }
    try {
        $probeMk = if (-not [string]::IsNullOrWhiteSpace($script:BsafeResolvedMakeWinPePath)) {
            $script:BsafeResolvedMakeWinPePath
        }
        else {
            $mkProbeForKit
        }
        $kitFromMk = if (-not [string]::IsNullOrWhiteSpace($probeMk)) {
            Get-BsafeAssessmentKitRootFromPath -Path $probeMk
        }
        else {
            $null
        }
        if (-not [string]::IsNullOrWhiteSpace($kitFromMk)) {
            $archOsc = if (-not [string]::IsNullOrWhiteSpace($script:BsafeChosenWinPeArch)) {
                $script:BsafeChosenWinPeArch
            }
            else {
                'amd64'
            }
            Add-BsafeOscdimgFolderToSessionPath -OscdimgCandidate (Join-Path $kitFromMk (Join-Path 'Deployment Tools' (Join-Path $archOsc 'Oscdimg')))
            if ($archOsc -eq 'amd64') {
                Add-BsafeOscdimgFolderToSessionPath -OscdimgCandidate (Join-Path $kitFromMk 'Deployment Tools\x64\Oscdimg')
            }
        }
    }
    catch { /* ignore */ }

    if (-not [string]::IsNullOrWhiteSpace($script:BsafeResolvedMakeWinPePath)) {
        $mkDir = [System.IO.Path]::GetDirectoryName($script:BsafeResolvedMakeWinPePath)
        if ([string]::IsNullOrWhiteSpace($mkDir)) {
            & $script:BsafeResolvedMakeWinPePath @ArgList
            return
        }
        Push-Location -LiteralPath $mkDir
        try {
            & $script:BsafeResolvedMakeWinPePath @ArgList
        }
        finally {
            Pop-Location
        }
    }
    else {
        $mkProbe = $null
        try {
            $cmd = Get-Command MakeWinPEMedia.cmd -ErrorAction SilentlyContinue
            if ($null -ne $cmd -and $cmd.Source) { $mkProbe = $cmd.Source }
            if ([string]::IsNullOrWhiteSpace($mkProbe)) {
                $cmd2 = Get-Command MakeWinPEMedia -ErrorAction SilentlyContinue
                if ($null -ne $cmd2 -and $cmd2.Source) { $mkProbe = $cmd2.Source }
            }
        }
        catch { /* ignore */ }
        $mkDir = if (-not [string]::IsNullOrWhiteSpace($mkProbe)) { [System.IO.Path]::GetDirectoryName($mkProbe) } else { $null }
        if (-not [string]::IsNullOrWhiteSpace($mkDir) -and (Test-Path -LiteralPath $mkDir -PathType Container)) {
            Push-Location -LiteralPath $mkDir
            try {
                & MakeWinPEMedia @ArgList
            }
            finally {
                Pop-Location
            }
        }
        else {
            & MakeWinPEMedia @ArgList
        }
    }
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

<#
.SYNOPSIS
  Adds WinPE optional components from the locally installed ADK (not redistributable via this repo).
  Order follows Microsoft prerequisites: Scripting before PowerShell; PowerShell before DismCmdlets / StorageWMI / SecureBoot cmdlets.
  See https://learn.microsoft.com/en-us/windows-hardware/manufacture/desktop/winpe-add-packages--optional-components-reference
#>
function Add-BsafeWinPeOptionalPackages {
    param(
        [string] $MountDir,
        [switch] $Minimal,
        [switch] $SkipBitLockerStack,
        [string] $LangTag = "en-us"
    )
    if ([string]::IsNullOrWhiteSpace($MountDir)) {
        Write-Warning "Add-BsafeWinPeOptionalPackages: MountDir is required."
        return @{ AnyOk = $false }
    }
    $kitRoots = @(
        (Join-Path ${env:ProgramFiles(x86)} "Windows Kits\10\Assessment and Deployment Kit\Windows Preinstallation Environment\amd64\WinPE_OCs"),
        (Join-Path $env:ProgramFiles "Windows Kits\10\Assessment and Deployment Kit\Windows Preinstallation Environment\amd64\WinPE_OCs")
    )
    $ocRoot = $kitRoots | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
    if (-not $ocRoot) {
        $msg = "WinPE_OCs not found under Windows Kits\10. Install the Windows ADK with WinPE add-on (Deployment Tools). Nothing was added. Use -SkipWinPePowerShell to silence this when you customize images manually."
        Write-Warning $msg
        return @{ AnyOk = $false }
    }

    # Core: required order per Microsoft (Scripting before WinPE-PowerShell).
    $core = @(
        @{ P = "WinPE-WMI.cab"; A = @() },
        @{ P = "WinPE-NetFx.cab"; A = @("WinPE-NetFX.cab") },
        @{ P = "WinPE-Scripting.cab"; A = @() },
        @{ P = "WinPE-PowerShell.cab"; A = @() }
    )

    # Extended: DISM + storage (SMAPI / disk-partition-volume) + network helpers + Secure Boot cmdlets.
    $extended = @(
        @{ P = "WinPE-DismCmdlets.cab"; A = @() },
        @{ P = "WinPE-StorageWMI.cab"; A = @() },
        @{ P = "WinPE-SecureBootCmdlets.cab"; A = @() },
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
    if (-not $Minimal) {
        foreach ($e in $extended) { $toAdd.Add($e) | Out-Null }
        if (-not $SkipBitLockerStack) {
            foreach ($e in $bitLocker) { $toAdd.Add($e) | Out-Null }
        }
    }

    $anyOk = $false
    foreach ($entry in $toAdd) {
        $cab = Resolve-WinPeCabPath -OcRoot $ocRoot -PrimaryName $entry.P -AltNames $entry.A
        if (-not $cab) {
            Write-Warning "WinPE OC missing (skipped): $($entry.P) under $ocRoot"
            continue
        }
        if (Add-DismWinPePackage -MountDir $MountDir -CabPath $cab) {
            $anyOk = $true
            Add-WinPeLangCabIfPresent -MountDir $MountDir -OcRoot $ocRoot -LangTag $LangTag -NeutralCabPath $cab
        }
        else {
            Write-Warning "DISM could not add $(Split-Path -Leaf $cab)."
        }
    }

    if ($anyOk) {
        Write-Host "WinPE optional packages applied from: $ocRoot" -ForegroundColor Green
        if ($Minimal) {
            Write-Host "  (minimal: core stack only; extended OCs omitted)" -ForegroundColor DarkGray
        }
        else {
            Write-Host "  Includes StorageWMI, DismCmdlets, Dot3Svc, and related OCs when cabs exist (no RNDIS; wired recovery only)." -ForegroundColor DarkGray
            if ($SkipBitLockerStack) {
                Write-Host "  BitLocker stack (SecureStartup / PlatformID) was skipped (-SkipWinPeBitLockerPackages)." -ForegroundColor DarkGray
            }
        }
    }
    return @{ AnyOk = $anyOk }
}

function Install-BsafeUsbDataFolder {
    param(
        [Parameter(Mandatory = $true)] [string] $RootPath
    )
    $root = $RootPath.TrimEnd('\', '/')
    if ([string]::IsNullOrWhiteSpace($root) -or -not (Test-Path -LiteralPath $root)) {
        Write-Warning "Install-BsafeUsbDataFolder: path not found ($RootPath)."
        return
    }
    $dir = Join-Path $root "BSAFE"
    New-Item -ItemType Directory -Path $dir -Force | Out-Null
    New-Item -ItemType Directory -Path (Join-Path $dir "screens") -Force | Out-Null
    $readmeSrc = Join-Path $RepoRoot "tools\recovery-pe\BSAFE-DATA-README.txt"
    if (Test-Path -LiteralPath $readmeSrc) {
        Copy-Item -LiteralPath $readmeSrc (Join-Path $dir "README.txt") -Force
    }
    Write-Host "Operator data folder: $dir" -ForegroundColor Green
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

if (-not $SkipIso -and -not [string]::IsNullOrWhiteSpace($UsbDrive)) {
    $earlyUsb = Normalize-UsbDriveLetter $UsbDrive
    $earlyRoot = $earlyUsb + '\'
    if (-not (Test-Path -LiteralPath $earlyRoot)) {
        throw "USB path not found: $earlyUsb\ (insert the stick and pick the correct letter)."
    }
    $earlyLetter = $earlyUsb.TrimEnd('\').TrimEnd(':').ToUpperInvariant()
    $sysDrive = ([string]$env:SystemDrive).TrimEnd('\').TrimEnd(':').ToUpperInvariant()
    if ($earlyLetter -eq $sysDrive) {
        throw "Refusing to format the Windows system drive ${earlyLetter}:. Choose a USB stick."
    }
}

if (-not $SkipSourceBuild) {
    $MsBuild = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -requires Microsoft.Component.MSBuild -find "MSBuild\**\Bin\MSBuild.exe" 2>$null | Select-Object -First 1
    if (-not $MsBuild -or -not (Test-Path $MsBuild)) {
        throw "MSBuild not found. Install Visual Studio Build Tools or use a Developer PowerShell."
    }

    Write-Host "== MSBuild: bsafe (Recovery|x64) ==" -ForegroundColor Cyan
    $solutionDir = $RepoRoot.TrimEnd('\', '/') + '\'
    & $MsBuild "$RepoRoot\bsafe\bsafe.vcxproj" /p:Configuration=Recovery /p:Platform=x64 /p:SolutionDir="$solutionDir" /t:Build /v:m
    if ($LASTEXITCODE -ne 0) { throw "Native recovery build failed." }

    $RecoveryExe = Join-Path $RepoRoot "artifacts\native\x64\Recovery\bsafe_recovery.exe"
    if (-not (Test-Path $RecoveryExe)) { throw "Missing $RecoveryExe" }

    Write-Host "== dotnet publish bsafe_ui (renamed to bsafe_recovery_ui) ==" -ForegroundColor Cyan
    # BENDOC Task 6 phase 4: bsafe_ui.csproj is now a single build
    # variant. Publish it, rename the exe / pdb to the historical
    # bsafe_recovery_ui.exe name expected by the WinPE launcher
    # scripts, and stage the bootstrap scripts from
    # bsafe_ui\RecoveryMedia next to it. The runtime BsafeUiMode
    # detection picks "recovery host" inside WinPE.
    dotnet publish "$RepoRoot\bsafe_ui\bsafe_ui.csproj" -c Release -r win-x64 --self-contained true `
        -o $PublishDir -v minimal
    if ($LASTEXITCODE -ne 0) { throw "dotnet publish failed." }

    # Rename bsafe_ui.exe / .pdb -> bsafe_recovery_ui.exe / .pdb so
    # the rest of the staging chain (and the WinPE startnet.cmd /
    # BootHidden.vbs scripts) keep finding the expected filename.
    $uiSrc = Join-Path $PublishDir "bsafe_ui.exe"
    $uiDst = Join-Path $PublishDir "bsafe_recovery_ui.exe"
    if (Test-Path -LiteralPath $uiSrc) {
        if (Test-Path -LiteralPath $uiDst) { Remove-Item -LiteralPath $uiDst -Force }
        Move-Item -LiteralPath $uiSrc -Destination $uiDst -Force
    }
    $pdbSrc = Join-Path $PublishDir "bsafe_ui.pdb"
    $pdbDst = Join-Path $PublishDir "bsafe_recovery_ui.pdb"
    if (Test-Path -LiteralPath $pdbSrc) {
        if (Test-Path -LiteralPath $pdbDst) { Remove-Item -LiteralPath $pdbDst -Force }
        Move-Item -LiteralPath $pdbSrc -Destination $pdbDst -Force
    }
    if (-not (Test-Path -LiteralPath $uiDst)) {
        throw "Recovery rename failed: $uiDst not found after publish (publish dir: $PublishDir)."
    }

    # Copy the recovery bootstrap scripts (used to be a recovery-only
    # <Content> group inside bsafe_ui.csproj; moved to packaging in
    # phase 4) next to the exe so startnet.cmd can call them.
    $rmSrc = Join-Path $RepoRoot "bsafe_ui\RecoveryMedia"
    foreach ($name in @('LoadUsbDrivers.cmd', 'LaunchRecoveryUi.vbs', 'BootHidden.vbs', 'LoadUsbDrivers.vbs')) {
        $from = Join-Path $rmSrc $name
        if (-not (Test-Path -LiteralPath $from)) {
            throw "Recovery media file missing in source tree: $from"
        }
        Copy-Item -Force -LiteralPath $from -Destination (Join-Path $PublishDir $name)
    }

    Copy-Item -Force $RecoveryExe $PublishDir
}
else {
    Write-Host "== SkipSourceBuild: using pre-staged $PublishDir ==" -ForegroundColor Cyan
    $needUi = Join-Path $PublishDir "bsafe_recovery_ui.exe"
    $needExe = Join-Path $PublishDir "bsafe_recovery.exe"
    if (-not (Test-Path -LiteralPath $needUi)) { throw "SkipSourceBuild: missing $needUi" }
    if (-not (Test-Path -LiteralPath $needExe)) { throw "SkipSourceBuild: missing $needExe" }
}

$ShellLauncher = Join-Path $PublishDir "BSAFE_Recovery_Shell.cmd"
if (-not (Test-Path -LiteralPath $ShellLauncher)) {
    @'
@echo off
set PATH=%~dp0;%PATH%
title BSAFE Recovery
echo BSAFE Recovery   GUI: bsafe_recovery_ui.exe   CLI: bsafe_recovery.exe
echo.
cmd /k
'@ | Set-Content -LiteralPath $ShellLauncher -Encoding ASCII
}

Write-Host "Published: $PublishDir" -ForegroundColor Green

if ($SkipIso) {
    Write-Host "SkipIso: copy the publish folder into WinPE after mounting boot.wim (see docs/developer/bsafe/PE_RECOVERY.html)." -ForegroundColor Yellow
    # Use return (not exit) so callers such as Run-BuildRecoveryIso-Ui.ps1 can show "Press Enter to close".
    return
}

Initialize-BsafeAdkForMediaBuild

if (-not (Test-BsafeAdkReadyForCopype)) {
    throw @'
copype / MakeWinPEMedia were still not available after BSAFE searched (and no usable -BsafeAdkCopypeCmd / -BsafeAdkMakeWinPeMediaCmd from PE Builder):

  - All string paths under HKLM\...\Windows Kits\Installed Roots (not only KitsRoot10)
  - Program Files and Program Files (x86)\Windows Kits\<version>\Assessment and Deployment Kit
  - Standard Deployment Tools\<arch>\Oscdimg layouts (amd64, arm64, x86)
  - Recursive search under each Assessment and Deployment Kit folder for copype.cmd paired with MakeWinPEMedia.cmd
  - Recursive search under each Windows Kits\<version> root for the same pair
  - Split-folder fallback: first copype.cmd and first MakeWinPEMedia.cmd found under those trees, with both parent folders added to PATH

Install or repair Microsoft components, then run this script again from an elevated PowerShell.

  Official Microsoft ADK and Windows PE add-on (download links and which features to enable):
    https://learn.microsoft.com/en-us/windows-hardware/get-started/adk-install

  On that page: install the Windows ADK with Deployment Tools, then install the Windows PE add-on that matches your ADK version (Microsoft shows the correct order and any separate download).

Also try: Start menu -> "Deployment and Imaging Tools Environment" -> Run as administrator, then run this build from that window (or start PowerShell from it).

Typical Oscdimg location on a 64-bit PC:
  ...\Windows Kits\10\Assessment and Deployment Kit\Deployment Tools\amd64\Oscdimg

Advanced: set environment variable BSAFE_ADK_OSCDIMG to that Oscdimg folder (both copype.cmd and MakeWinPEMedia.cmd inside), then run the build again.
'@
}

Assert-BsafeAdkVersionPinned

if (-not (Test-BsafeRunningElevated)) {
    Show-BsafeDismTroubleshootHints
    throw "Build-RecoveryIso requires an elevated Administrator shell for copype and DISM (mounting boot.wim). Right-click PowerShell or Terminal, choose Run as administrator, then retry."
}

if (-not [string]::IsNullOrWhiteSpace($UsbDrive)) {
    Assert-BsafeUsbTargetSafe -DriveLetterColon (Normalize-UsbDriveLetter $UsbDrive)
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

$peArch = if ($null -ne $script:BsafeChosenWinPeArch -and -not [string]::IsNullOrWhiteSpace($script:BsafeChosenWinPeArch)) {
    $script:BsafeChosenWinPeArch
}
else {
    'amd64'
}
Write-Host "== copype $peArch ==" -ForegroundColor Cyan
Invoke-BsafeCopype -Arch $peArch -WorkDirPath $WorkDir
if ($LASTEXITCODE -ne 0) {
    Show-BsafeDismTroubleshootHints
    Write-Host ""
    Write-Host "If copype reported that a processor architecture was not found, the Windows PE add-on for this ADK is missing or incomplete for that architecture." -ForegroundColor Yellow
    Write-Host "Install the Windows PE add-on that matches your Windows Kits\10 ADK version (same build), then confirm winpe.wim exists under:" -ForegroundColor Yellow
    Write-Host "  ...\Assessment and Deployment Kit\Windows Preinstallation Environment\$peArch\en-us\" -ForegroundColor Gray
    Write-Host "See: https://learn.microsoft.com/en-us/windows-hardware/get-started/adk-install" -ForegroundColor Gray
    throw "copype failed (it stages WinPE and mounts boot.wim via DISM). Typical causes: missing WinPE add-on for $peArch, not running as Administrator, or a stale DISM mount. Try -CleanupDismMountpoints or dism /Cleanup-Mountpoints, then retry."
}

$BootWim = Join-Path $WorkDir "media\sources\boot.wim"
if (-not (Test-Path $BootWim)) { throw "boot.wim not found: $BootWim" }
# Sidecar folder on the WinPE media volume (ISO and USB). Writable after the
# image is written to a stick; read-only if the ISO is only mounted as a drive.
Install-BsafeUsbDataFolder -RootPath (Join-Path $WorkDir "media")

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

    if ($SkipPeNetcfgNdisuio) {
        $flag = Join-Path $Dest "PeBootSkipNetcfg.flag"
        New-Item -ItemType File -Path $flag -Force | Out-Null
        Write-Host "PeBootSkipNetcfg.flag: netcfg MS_NDISUIO step will be skipped at boot (faster; verify networking still works)." -ForegroundColor DarkYellow
    }

    if (-not $SkipWinPePowerShell) {
        Write-Host "== DISM Add-Package: WinPE optional components (ADK WinPE_OCs; not bundled in repo) ==" -ForegroundColor Cyan
        $null = Add-BsafeWinPeOptionalPackages -MountDir $MountDir `
            -Minimal:$WinPeMinimalOptionalPackages `
            -SkipBitLockerStack:$SkipWinPeBitLockerPackages `
            -LangTag $WinPeLang
    }
    else {
        Write-Host "SkipWinPePowerShell: leaving stock WinPE (no optional DISM packages)." -ForegroundColor DarkGray
        Write-Warning "Without WinPE-Scripting there is no wscript.exe: winpeshl keeps the stock cmd shell, so a black console at boot is expected. Omit -SkipWinPePowerShell for silent boot (wscript -> BsafePeBoot.vbs)."
    }

    # WinPE desktop wallpaper: solid brand color (no hero image). Splash HTA is full-screen (covers netcfg/cmd flashes) through wpeinit + driver load until the UI exe launches.
    $Sys32 = Join-Path $MountDir "Windows\System32"
    $WinpeJpg = Join-Path $Sys32 "winpe.jpg"
    $SplashSrc = Join-Path $BsafeRecoveryMediaDir "BsafePeBootSplash.hta"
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
        $fragPath = Join-Path $BsafeRecoveryMediaDir "BootPeCoreFragment.vbs"
        if (-not (Test-Path -LiteralPath $fragPath)) {
            throw "BootPeCoreFragment.vbs missing at $fragPath (required for BsafePeBoot.vbs)."
        }
        $frag = [System.IO.File]::ReadAllText($fragPath)
        if ($frag -notmatch "\r\n") { $frag = $frag -replace "`n", "`r`n" }
        if (-not $frag.EndsWith("`r`n")) { $frag = $frag.TrimEnd("`r", "`n") + "`r`n" }
        $vbsHead = @(
            'Option Explicit'
            ''' Auto-generated: head matches BootHidden.vbs; tail from BootPeCoreFragment.vbs (see tools/Verify-PeBootScriptParity.ps1).'
            'Dim sh, fso, base, exe, drvBat, drvVbs, ws, doneFlag, splashHta, tmpDir, df, netcfgExe, comspec, wpeExe, skipNetcfg'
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
        '  if exist "%SystemRoot%\System32\net.exe" ("%SystemRoot%\System32\net.exe" start RpcSs >nul 2>&1)'
        '  if exist "%SystemRoot%\System32\net.exe" ("%SystemRoot%\System32\net.exe" start nsi >nul 2>&1)'
        '  if exist "%SystemRoot%\System32\BsafePeBootSplash.hta" type nul >"%SystemRoot%\Temp\BSAFE_wpeinit.done" 2>nul'
        '  "%BSAFEPE%\bsafe_recovery_ui.exe"'
        ')'
        'exit'
    )
    Set-Content -LiteralPath $StartNetPath -Value ($startNetLines -join "`r`n") -Encoding ASCII
    Write-Host "startnet.cmd -> wscript BootHidden.vbs if wscript exists, else direct bsafe_recovery_ui.exe." -ForegroundColor DarkGray

    # Audit W13.C: emit a CycloneDX 1.5 SBOM for the WinPE image while it is
    # still mounted so DISM /Get-Packages and /Get-Drivers see the final
    # contents. Best-effort; a failure here is logged but does not abort the
    # build (a customer can always rebuild without -SkipSbom if needed).
    try {
        $sbomScript = Join-Path $PSScriptRoot 'Generate-WinPeSbom.ps1'
        if (Test-Path -LiteralPath $sbomScript) {
            # $IsoOut is computed later in the script; mirror that logic to pick
            # the SBOM output path. For USB-only builds the SBOM lands next to
            # the staging dir so it can be copied onto the stick.
            $sbomOut = $null
            $ripSbom = ([string]$RecoveryIsoPath).Trim().Trim('"')
            if (-not $UsbDest -or $RecoveryIsoPath) {
                if ([string]::IsNullOrWhiteSpace($ripSbom)) {
                    $sbomOut = Join-Path $RepoRoot "dist\BSAFE-Recovery.cdx.json"
                } elseif ([System.IO.Path]::IsPathRooted($ripSbom)) {
                    $sbomOut = [System.IO.Path]::ChangeExtension([System.IO.Path]::GetFullPath($ripSbom), '.cdx.json')
                } else {
                    $sbomOut = [System.IO.Path]::ChangeExtension([System.IO.Path]::GetFullPath((Join-Path $RepoRoot $ripSbom)), '.cdx.json')
                }
            } else {
                $sbomOut = Join-Path $WorkDir 'BSAFE-Recovery.cdx.json'
            }
            Write-Host "== W13.C: generating WinPE SBOM -> $sbomOut ==" -ForegroundColor Cyan
            & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $sbomScript `
                -MountDir $MountDir -OutPath $sbomOut
            if ($LASTEXITCODE -ne 0) {
                Write-Warning "WinPE SBOM generation returned exit code $LASTEXITCODE; continuing without SBOM."
            }
        }
        else {
            Write-Warning "Generate-WinPeSbom.ps1 not found next to Build-RecoveryIso.ps1; SBOM skipped."
        }
    } catch {
        Write-Warning "WinPE SBOM generation threw: $($_.Exception.Message); continuing."
    }
}
finally {
    Write-Host "== DISM Unmount-Image (commit) ==" -ForegroundColor Cyan
    dism /Unmount-Image /MountDir:$MountDir /Commit
    if ($LASTEXITCODE -ne 0) { throw "DISM Unmount failed." }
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
    Assert-BsafeUsbTargetSafe -DriveLetterColon $UsbDest
    Write-Warning "MakeWinPEMedia /ufd will format $UsbDest and erase all data on that volume. Confirm in the prompt unless you used -ForceMedia."
}

if ($UsbDest) {
    Write-Host "== MakeWinPEMedia /ufd $UsbDest ==" -ForegroundColor Cyan
    if ($ForceMedia) {
        Invoke-BsafeMakeWinPeMedia -ArgList @('/ufd', '/f', $WorkDir, $UsbDest)
    }
    else {
        Invoke-BsafeMakeWinPeMedia -ArgList @('/ufd', $WorkDir, $UsbDest)
    }
    if ($LASTEXITCODE -ne 0) { throw "MakeWinPEMedia /ufd failed." }
    Set-RecoveryUsbVolumeLabel -DriveLetterColon $UsbDest -Label $UsbVolumeLabel
    $UsbDriversDir = Join-Path $UsbDest "BSAFE-PE-Drivers"
    New-Item -ItemType Directory -Path $UsbDriversDir -Force | Out-Null
    $ReadmeSrc = Join-Path $RepoRoot "tools\recovery-pe\BSAFE-PE-Drivers-README.txt"
    if (Test-Path $ReadmeSrc) {
        Copy-Item -LiteralPath $ReadmeSrc (Join-Path $UsbDriversDir "README.txt") -Force
    }
    Install-BsafeUsbDataFolder -RootPath $UsbDest
    Write-Host "Drop driver packages under: $UsbDriversDir" -ForegroundColor Green
    Write-Host "Copy notes and extra files under: $(Join-Path $UsbDest 'BSAFE')" -ForegroundColor Green
    Write-Host "Bootable USB: $UsbDest" -ForegroundColor Green
} else {
    $rip = ([string]$RecoveryIsoPath).Trim().Trim('"')
    if ([string]::IsNullOrWhiteSpace($rip)) {
        $IsoOut = Join-Path $RepoRoot "dist\BSAFE-Recovery.iso"
    }
    elseif ([System.IO.Path]::IsPathRooted($rip)) {
        $IsoOut = [System.IO.Path]::GetFullPath($rip)
    }
    else {
        $IsoOut = [System.IO.Path]::GetFullPath((Join-Path $RepoRoot $rip))
    }
    $IsoParent = Split-Path $IsoOut -Parent
    if (-not (Test-Path $IsoParent)) { New-Item -ItemType Directory -Path $IsoParent -Force | Out-Null }

    Write-Host "== MakeWinPEMedia /iso ==" -ForegroundColor Cyan
    if ($ForceMedia) {
        Invoke-BsafeMakeWinPeMedia -ArgList @('/iso', '/f', $WorkDir, $IsoOut)
    }
    else {
        Invoke-BsafeMakeWinPeMedia -ArgList @('/iso', $WorkDir, $IsoOut)
    }
    if ($LASTEXITCODE -ne 0) { throw "MakeWinPEMedia failed." }

    Write-Host "ISO: $IsoOut" -ForegroundColor Green
}
