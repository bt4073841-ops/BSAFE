#Requires -Version 5.1
#Requires -RunAsAdministrator
<#
.SYNOPSIS
  Copies WLAN-related WinRE System32 DLLs and exports Microsoft\NetSh from WinRE SOFTWARE into tools\PeWifiResources for Build-RecoveryIso.ps1.

.DESCRIPTION
  Default source is %SystemRoot%\System32\Recovery\winre.wim. Many PCs do not have that file (disabled WinRE, compact OS, etc.).
  If it is missing, this script can extract nested winre.wim from Windows setup media: pass -InstallWim or mount an ISO/USB so
  a drive has \sources\install.wim or \sources\install.esd (auto-detected).

.PARAMETER WinReWim
  Path to winre.wim. When omitted, tries host winre.wim first, then install media fallback.

.PARAMETER Index
  WIM index when mounting WinReWim (default 1). Ignored when winre.wim was just extracted from an install image (always 1).

.PARAMETER InstallWim
  Optional path to install.wim or install.esd. Used only when WinReWim is not set or the resolved path does not exist.

.PARAMETER OutDir
  Output root (default: repo\tools\PeWifiResources).

.PARAMETER MuiLang
  Language folder under System32 for satellite message DLLs (default en-US). WinPE copype images are usually en-US; without matching *.mui next to the WLAN DLLs, netsh wlan often reports FormatMessage errors.
#>
param(
    [string] $WinReWim = "",
    [int] $Index = 1,
    [string] $InstallWim = "",
    [string] $OutDir = "",
    [string] $MuiLang = "en-US"
)

$ErrorActionPreference = "Stop"

. (Join-Path $PSScriptRoot "Bsafe-DismWimIndices.ps1")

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

function Export-BsafeNestedWinReFromInstallImage {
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
            # DISM must not write to the output stream or callers see that instead of the returned path.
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

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
if ([string]::IsNullOrWhiteSpace($OutDir)) {
    $OutDir = Join-Path $RepoRoot "tools\PeWifiResources"
}
$OutDir = [System.IO.Path]::GetFullPath($OutDir.Trim())
$sysOut = Join-Path $OutDir "System32"
New-Item -ItemType Directory -Path $sysOut -Force | Out-Null

$hostWinReDefault = Join-Path $env:SystemRoot "System32\Recovery\winre.wim"
$explicitWinRe = -not [string]::IsNullOrWhiteSpace($WinReWim.Trim())
if ($explicitWinRe) {
    $winRePath = [System.IO.Path]::GetFullPath($WinReWim.Trim())
}
else {
    $winRePath = [System.IO.Path]::GetFullPath($hostWinReDefault)
}

$pulledArtifactsDir = $null
$mountIndex = $Index

if (-not (Test-Path -LiteralPath $winRePath)) {
    if ($explicitWinRe) {
        throw "WinReWim not found: $winRePath"
    }

    Write-Host "Host winre.wim not found: $hostWinReDefault" -ForegroundColor DarkYellow
    $inst = $InstallWim.Trim()
    if (-not [string]::IsNullOrWhiteSpace($inst)) {
        $inst = [System.IO.Path]::GetFullPath($inst)
    }
    else {
        $inst = Find-BsafeSourcesInstallImage
        if ($inst) {
            Write-Host "Found install media: $inst" -ForegroundColor DarkCyan
        }
    }

    if (-not $inst -or -not (Test-Path -LiteralPath $inst)) {
        throw @"
Could not find winre.wim or Windows install media.

This PC has no $hostWinReDefault and no \sources\install.wim or \sources\install.esd on a ready drive.

Do one of the following:
  - Mount a Windows 10/11 ISO or USB installer, then run this script again (it will detect D:\sources\install.wim etc.), or
  - Pass the setup image explicitly:
      .\tools\Export-PeWifiResourcesFromWinRe.ps1 -InstallWim "E:\sources\install.wim"
  - Or copy winre.wim from another machine and run:
      .\tools\Export-PeWifiResourcesFromWinRe.ps1 -WinReWim "C:\path\winre.wim"

To restore WinRE on this OS (when supported): open elevated cmd and run  reagentc /enable  (then check for winre.wim again).
"@
    }

    $pulledArtifactsDir = Join-Path $env:Temp ("bsafe-pewifi-pull-" + [Guid]::NewGuid().ToString("N"))
    New-Item -ItemType Directory -Path $pulledArtifactsDir -Force | Out-Null
    try {
        Write-Host "Extracting nested winre.wim from install image..." -ForegroundColor Cyan
        $pulled = Export-BsafeNestedWinReFromInstallImage -InstallImagePath $inst -WorkDir $pulledArtifactsDir
        if ($pulled -is [array]) {
            $pulled = @($pulled) | Where-Object { $_ -is [string] -and -not [string]::IsNullOrWhiteSpace($_) -and (Test-Path -LiteralPath $_) } | Select-Object -Last 1
        }
        if ([string]::IsNullOrWhiteSpace([string]$pulled) -or -not (Test-Path -LiteralPath $pulled)) {
            throw "Could not extract Windows\System32\Recovery\winre.wim from: $inst"
        }
        $winRePath = $pulled
        $mountIndex = 1
    }
    catch {
        if (Test-Path -LiteralPath $pulledArtifactsDir) {
            Remove-Item -LiteralPath $pulledArtifactsDir -Recurse -Force -ErrorAction SilentlyContinue
        }
        throw
    }
}

$dlls = @(
    'wlancfg.dll', 'wlanapi.dll', 'wlanhlp.dll', 'wlanmsm.dll', 'wlanprefs.dll', 'wlansec.dll', 'wlanui.dll', 'wlanutil.dll',
    'onex.dll', 'eappcfg.dll', 'eappprxy.dll', 'eaphost.dll',
    'WcnNetsh.dll',
    'dmcmnutils.dll', 'mdmregistration.dll', 'mdmpostprocessevaluator.dll',
    'wwancfg.dll'
)
# Same bases plus netsh.exe so netsh.exe.mui is copied (wlan context messages).
$muiBases = $dlls + @('netsh.exe')

$scratch = Join-Path $env:Temp ("bsafe-pewifi-export-" + [Guid]::NewGuid().ToString("N"))
if (Test-Path -LiteralPath $scratch) {
    Remove-Item -LiteralPath $scratch -Recurse -Force
}
New-Item -ItemType Directory -Path $scratch -Force | Out-Null
$mounted = $false
try {
    Write-Host "DISM Mount-Image: $(Split-Path -Leaf $winRePath) index $mountIndex" -ForegroundColor Cyan
    & dism.exe /Mount-Image /ImageFile:$winRePath /Index:$mountIndex /MountDir:$scratch /ReadOnly
    if ($LASTEXITCODE -ne 0) {
        & dism.exe /Mount-Image /ImageFile:$winRePath /Index:$mountIndex /MountDir:$scratch
        if ($LASTEXITCODE -ne 0) {
            throw "DISM could not mount WinRE (exit $LASTEXITCODE)."
        }
    }
    $mounted = $true

    $wrSys = Join-Path $scratch "Windows\System32"
    if (-not (Test-Path -LiteralPath $wrSys)) {
        throw "Mounted image has no Windows\System32."
    }

    $n = 0
    foreach ($d in $dlls) {
        $src = Join-Path $wrSys $d
        if (Test-Path -LiteralPath $src) {
            Copy-Item -LiteralPath $src (Join-Path $sysOut $d) -Force
            $n++
        }
    }
    Write-Host "Copied $n DLL(s) to $sysOut" -ForegroundColor Green

    $wrMui = Join-Path $wrSys $MuiLang.Trim()
    $outMui = Join-Path $sysOut $MuiLang.Trim()
    if (Test-Path -LiteralPath $wrMui) {
        New-Item -ItemType Directory -Path $outMui -Force | Out-Null
        $m = 0
        foreach ($base in $muiBases) {
            $muiFile = $base + '.mui'
            $ms = Join-Path $wrMui $muiFile
            if (Test-Path -LiteralPath $ms) {
                Copy-Item -LiteralPath $ms -Destination (Join-Path $outMui $muiFile) -Force
                $m++
            }
        }
        Write-Host "Copied $m MUI satellite(s) to $outMui" -ForegroundColor Green
    }
    else {
        Write-Warning "WinRE has no System32\$($MuiLang.Trim()) folder; WLAN/netsh may show FormatMessage errors in PE. Try -MuiLang for your image language."
    }

    $wrSoft = Join-Path $scratch "Windows\System32\config\SOFTWARE"
    $regOut = Join-Path $OutDir "Microsoft-NetSh.reg"
    if (-not (Test-Path -LiteralPath $wrSoft)) {
        Write-Warning "SOFTWARE hive not found on mounted WinRE; skip registry export."
    }
    else {
        $hn = "BSAFE_PE_WIFI_RES"
        $pw = Start-Process -FilePath "reg.exe" -ArgumentList @("load", "HKLM\$hn", $wrSoft) -Wait -PassThru -NoNewWindow
        if ($pw.ExitCode -ne 0) {
            Write-Warning "reg load WinRE SOFTWARE failed ($($pw.ExitCode)); skip NetSh export."
        }
        else {
            try {
                $key = "HKLM\$hn\Microsoft\NetSh"
                $pq = Start-Process -FilePath "reg.exe" -ArgumentList @("query", $key) -Wait -PassThru -NoNewWindow
                if ($pq.ExitCode -ne 0) {
                    Write-Warning "Microsoft\NetSh not found under mounted WinRE SOFTWARE."
                }
                else {
                    if (Test-Path -LiteralPath $regOut) {
                        Remove-Item -LiteralPath $regOut -Force
                    }
                    $ie = Start-Process -FilePath "reg.exe" -ArgumentList @("export", $key, $regOut, "/y") -Wait -PassThru -NoNewWindow
                    if ($ie.ExitCode -eq 0) {
                        Write-Host "Exported $regOut" -ForegroundColor Green
                    }
                    else {
                        Write-Warning "reg export failed ($($ie.ExitCode))."
                    }
                }
            }
            finally {
                Start-Process -FilePath "reg.exe" -ArgumentList @("unload", "HKLM\$hn") -Wait -NoNewWindow | Out-Null
            }
        }
    }
}
finally {
    if ($mounted) {
        & dism.exe /Unmount-Image /MountDir:$scratch /Discard
        if ($LASTEXITCODE -ne 0) {
            Write-Warning "DISM Unmount-Image exit $LASTEXITCODE"
        }
    }
    if (Test-Path -LiteralPath $scratch) {
        Remove-Item -LiteralPath $scratch -Recurse -Force -ErrorAction SilentlyContinue
    }
    if ($pulledArtifactsDir -and (Test-Path -LiteralPath $pulledArtifactsDir)) {
        Remove-Item -LiteralPath $pulledArtifactsDir -Recurse -Force -ErrorAction SilentlyContinue
    }
}

Write-Host "Done. Next: run tools\Build-RecoveryIso.ps1 (PeWifiResources overlay runs when wlancfg.dll is present)." -ForegroundColor Cyan
