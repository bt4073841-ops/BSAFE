# Copyright (C) BSAFE Software
#
# Registers the LiveGuard sparse Explorer package (Win11 IExplorerCommand menu).
# Runs impersonated so the registration belongs to the installing user, and
# elevated because it writes LocalMachine cert stores and HKLM.
#
# The MSI progress bar is frozen for the whole of this script, so every AppX
# call is bounded and the common "already registered" case does no work at all.

param(
    [Parameter(Mandatory = $true)][string]$InstallDir
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$WarningPreference = 'SilentlyContinue'

Import-Module (Join-Path $PSScriptRoot 'LiveGuardSparseShell.psm1') -Force

$MarkerKey = 'HKLM:\SOFTWARE\bsafe\LiveGuard'
$MarkerVersionValue = 'SparseShellVersion'
$MarkerLocationValue = 'SparseShellLocation'

function Get-MsixManifestVersion {
    param([string]$MsixPath)

    try {
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        $zip = [System.IO.Compression.ZipFile]::OpenRead($MsixPath)
        try {
            $entry = $zip.Entries | Where-Object { $_.FullName -eq 'AppxManifest.xml' } | Select-Object -First 1
            if (-not $entry) { return $null }
            $stream = $entry.Open()
            try {
                $reader = New-Object System.IO.StreamReader($stream)
                try {
                    $xml = [xml]$reader.ReadToEnd()
                } finally {
                    $reader.Dispose()
                }
            } finally {
                $stream.Dispose()
            }
            return [string]$xml.Package.Identity.Version
        } finally {
            $zip.Dispose()
        }
    } catch {
        Write-LiveGuardLog ('Could not read MSIX manifest version: {0}' -f $_.Exception.Message)
        return $null
    }
}

function Get-RegisteredLocationMarker {
    try {
        return [string](Get-ItemProperty -Path $MarkerKey -Name $MarkerLocationValue -ErrorAction SilentlyContinue).$MarkerLocationValue
    } catch {
        return $null
    }
}

function Set-RegisteredMarker {
    param([string]$Version, [string]$Location)

    try {
        if (-not (Test-Path $MarkerKey)) { New-Item -Path $MarkerKey -Force | Out-Null }
        New-ItemProperty -Path $MarkerKey -Name $MarkerVersionValue -Value $Version -PropertyType String -Force | Out-Null
        New-ItemProperty -Path $MarkerKey -Name $MarkerLocationValue -Value $Location -PropertyType String -Force | Out-Null
    } catch {
        Write-LiveGuardLog ('Could not record sparse shell marker: {0}' -f $_.Exception.Message)
    }
}

function Enable-TrustedApps {
    $key = 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\AppModelUnlock'
    if (-not (Test-Path $key)) { New-Item -Path $key -Force | Out-Null }
    $current = $null
    try {
        $current = (Get-ItemProperty -Path $key -Name 'AllowAllTrustedApps' -ErrorAction SilentlyContinue).AllowAllTrustedApps
    } catch {}
    if ($current -ne 1) {
        New-ItemProperty -Path $key -Name 'AllowAllTrustedApps' -Value 1 -PropertyType DWord -Force | Out-Null
        Write-LiveGuardLog 'Enabled AllowAllTrustedApps=1 for trusted sideloading'
    }
}

function Import-PublisherCer {
    param([string]$CerPath)

    foreach ($store in @('Cert:\LocalMachine\TrustedPeople', 'Cert:\LocalMachine\TrustedPublisher')) {
        $imported = Import-Certificate -FilePath $CerPath -CertStoreLocation $store
        Write-LiveGuardLog ('Imported publisher CER into {0} thumbprint={1}' -f $store, $imported.Thumbprint)
    }
}

# ForceApplicationShutdown makes AppX tear down whatever is hosting the
# extension, which means Explorer. That can block for a long time, so it is
# kept for the retry rather than the first attempt.
function Add-SparsePackage {
    param(
        [string]$MsixPath,
        [string]$ExtLoc,
        [string]$Label,
        [int]$TimeoutSec = 30,
        [switch]$ForceShutdown
    )

    Invoke-BoundedJob -TimeoutSec $TimeoutSec -Label $Label -ArgumentList @($MsixPath, $ExtLoc, [bool]$ForceShutdown) -Script {
        param($MsixPath, $ExtLoc, $WantForceShutdown)
        $ProgressPreference = 'SilentlyContinue'
        $ErrorActionPreference = 'Stop'
        if ($WantForceShutdown) {
            Add-AppxPackage -Path $MsixPath -ExternalLocation $ExtLoc -ForceUpdateFromAnyVersion -ForceApplicationShutdown
        } else {
            Add-AppxPackage -Path $MsixPath -ExternalLocation $ExtLoc -ForceUpdateFromAnyVersion
        }
    }
}

function Test-PackageUsable {
    param([string]$WantVersion)

    $pkg = @(Get-LiveGuardSparsePackage) | Select-Object -First 1
    if (-not $pkg) { return $null }
    $status = [string]$pkg.Status
    if ($status -match 'DeploymentInProgress|Servicing') { return $null }
    if ($WantVersion -and ([string]$pkg.Version) -ne $WantVersion) { return $null }
    return $pkg
}

try {
    # WiX passes "[INSTALLFOLDER]." so a trailing \ cannot escape the closing quote.
    $InstallDir = $InstallDir.Trim().Trim('"').TrimEnd('\', '/', '.')

    Initialize-LiveGuardLog -CandidateDirs @(
        (Join-Path $env:ProgramData 'BSAFE\LiveGuard\Logs'),
        (Join-Path $InstallDir 'logs'),
        $env:TEMP
    )
    Write-LiveGuardLog "RegisterLiveGuardSparseShell starting. InstallDir=$InstallDir"

    $manifestDir = Join-Path $InstallDir 'sparse'
    $msix = Join-Path $manifestDir 'BSAFE.LiveGuard.Shell.msix'
    $cer = Join-Path $manifestDir 'BSAFE.LiveGuard.Shell.cer'
    $dll = Join-Path $InstallDir 'bsafe_shell.dll'
    $exe = Join-Path $InstallDir 'bsafe_liveguard.exe'

    if (-not (Test-Path -LiteralPath $msix)) { throw "Sparse MSIX not found: $msix" }
    if (-not (Test-Path -LiteralPath $cer)) { throw "Publisher CER not found: $cer" }
    if (-not (Test-Path -LiteralPath $dll)) { throw "Shell extension DLL not found: $dll" }
    if (-not (Test-Path -LiteralPath $exe)) { throw "LiveGuard EXE not found: $exe" }

    $msixVersion = Get-MsixManifestVersion -MsixPath $msix

    # Re-adding a package that is already registered at this version and
    # location is what wedges Add-AppxPackage while Explorer holds the
    # extension, and it buys nothing: sparse content is read from InstallDir
    # at runtime, so refreshed files are picked up without re-registering.
    if ($msixVersion) {
        $current = Test-PackageUsable -WantVersion $msixVersion
        if ($current -and (Get-RegisteredLocationMarker) -eq $InstallDir) {
            Write-LiveGuardLog ('Already registered: {0} Status={1}; skipping re-register' -f `
                    $current.PackageFullName, [string]$current.Status)
            exit 0
        }
    }

    Enable-TrustedApps
    Import-PublisherCer -CerPath $cer

    $existing = @(Get-LiveGuardSparsePackage) | Select-Object -First 1
    if ($existing) {
        $statusText = [string]$existing.Status
        Write-LiveGuardLog ('Existing package {0} Version={1} Status={2}' -f `
                $existing.PackageFullName, [string]$existing.Version, $statusText)
        if ($statusText -match 'DeploymentInProgress|Servicing') {
            Reset-AppxDeploymentStack
        }
    }

    # Avoid Remove-AppxPackage here: it hangs and leaves DeploymentInProgress.
    # ForceUpdateFromAnyVersion replaces the registration in place.
    Write-LiveGuardLog 'Add-AppxPackage -ExternalLocation (bounded)'
    try {
        Add-SparsePackage -MsixPath $msix -ExtLoc $InstallDir -Label 'Add-AppxPackage'
    } catch {
        Write-LiveGuardLog ('Add-AppxPackage error: {0}' -f $_.Exception.Message)
        Reset-AppxDeploymentStack
        Write-LiveGuardLog 'Retrying Add-AppxPackage with -ForceApplicationShutdown'
        try {
            Add-SparsePackage -MsixPath $msix -ExtLoc $InstallDir -Label 'Add-AppxPackage-retry' -ForceShutdown
        } catch {
            Write-LiveGuardLog ('Add-AppxPackage retry error: {0}' -f $_.Exception.Message)
        }
    }

    # A timeout does not mean failure: the deployment often lands after the
    # call is abandoned. Trust the registration that is actually present.
    $pkg = Test-PackageUsable -WantVersion $msixVersion
    if (-not $pkg) {
        $pkg = Test-PackageUsable -WantVersion $null
    }
    if (-not $pkg) {
        throw 'Sparse package registration did not produce a usable AppxPackage entry.'
    }

    Set-RegisteredMarker -Version ([string]$pkg.Version) -Location $InstallDir
    Write-LiveGuardLog ('BSAFE LiveGuard sparse shell registered. PackageFullName={0} Status={1}' -f `
            $pkg.PackageFullName, [string]$pkg.Status)
    exit 0
}
catch {
    Write-LiveGuardLog ('ERROR: {0}' -f $_.Exception.Message)
    if ($_.ScriptStackTrace) { Write-LiveGuardLog $_.ScriptStackTrace }
    exit 1
}
