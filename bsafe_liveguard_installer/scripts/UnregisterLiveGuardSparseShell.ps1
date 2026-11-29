# Copyright (C) BSAFE Software
#
# Removes the LiveGuard sparse Explorer package on uninstall.
#
# Registration is per-user (the register action is impersonated), so this runs
# as SYSTEM and sweeps -AllUsers. A SYSTEM-only Get-AppxPackage would list
# SYSTEM's own packages, find nothing, and leave the installing user's
# registration behind, which then makes the next install hang in
# Add-AppxPackage re-adding an identical package.
#
# Never fails the uninstall: the MSI progress bar is frozen until this returns.

$ErrorActionPreference = 'SilentlyContinue'
$ProgressPreference = 'SilentlyContinue'
$WarningPreference = 'SilentlyContinue'

try {
    Import-Module (Join-Path $PSScriptRoot 'LiveGuardSparseShell.psm1') -Force -ErrorAction Stop

    Initialize-LiveGuardLog -CandidateDirs @(
        (Join-Path $env:ProgramData 'BSAFE\LiveGuard\Logs'),
        (Join-Path $PSScriptRoot 'logs'),
        $env:TEMP
    )

    Write-LiveGuardLog 'UnregisterLiveGuardSparseShell starting'
    $removed = Remove-LiveGuardSparsePackage
    if (-not $removed) {
        Write-LiveGuardLog 'WARNING: sparse package could not be removed; a reboot clears it'
    }

    # Drop the marker the register action uses to decide it can skip, so a
    # later install always re-registers rather than trusting a stale entry.
    foreach ($value in @('SparseShellVersion', 'SparseShellLocation')) {
        Remove-ItemProperty -Path 'HKLM:\SOFTWARE\bsafe\LiveGuard' -Name $value -Force -ErrorAction SilentlyContinue
    }

    Write-LiveGuardLog 'UnregisterLiveGuardSparseShell finished'
} catch {
    # Best effort only. A failure here must not block removing the product.
    Write-Output ('BSAFE LiveGuard sparse shell unregister error: {0}' -f $_.Exception.Message)
}

exit 0
