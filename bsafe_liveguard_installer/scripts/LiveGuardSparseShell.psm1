# Copyright (C) BSAFE Software
#
# Shared helpers for the LiveGuard sparse-package install actions. Register and
# unregister import this so both agree on package identity, logging, and the
# bounded-job pattern that stops a wedged AppX deployment from hanging the MSI.

Set-StrictMode -Version Latest

$script:PackageName = 'BSAFE.LiveGuard.Shell'
$script:LogPaths = @()

function Get-LiveGuardPackageName {
    return $script:PackageName
}

function Initialize-LiveGuardLog {
    param([string[]]$CandidateDirs)

    $script:LogPaths = @()
    foreach ($dir in $CandidateDirs) {
        if (-not $dir) { continue }
        try {
            if (-not (Test-Path -LiteralPath $dir)) {
                New-Item -ItemType Directory -Path $dir -Force -ErrorAction Stop | Out-Null
            }
            $script:LogPaths += (Join-Path $dir 'sparse_shell_register.log')
        } catch {}
    }
}

function Write-LiveGuardLog {
    param([string]$Message)

    $line = '[{0}] {1}' -f (Get-Date -Format 'yyyy-MM-dd HH:mm:ss'), $Message
    # Straight to stdout so WixQuietExec still captures it into the MSI log
    # without the text landing in the pipeline output of the calling function.
    [Console]::Out.WriteLine($line)
    foreach ($path in $script:LogPaths) {
        try {
            Add-Content -LiteralPath $path -Value $line -Encoding UTF8 -ErrorAction Stop
            break
        } catch {}
    }
}

# Runs $Script in a child job and gives up after $TimeoutSec. AppX deployment
# calls can block indefinitely when the package is in use, and the MSI progress
# bar is frozen until this returns, so every call has to be bounded.
function Invoke-BoundedJob {
    param(
        [Parameter(Mandatory = $true)][scriptblock]$Script,
        [Parameter(Mandatory = $true)][int]$TimeoutSec,
        [Parameter(Mandatory = $true)][string]$Label,
        [object[]]$ArgumentList = @()
    )

    $job = if ($ArgumentList -and $ArgumentList.Count -gt 0) {
        Start-Job -ScriptBlock $Script -ArgumentList $ArgumentList
    } else {
        Start-Job -ScriptBlock $Script
    }
    try {
        if (-not (Wait-Job -Job $job -Timeout $TimeoutSec)) {
            Stop-Job -Job $job -ErrorAction SilentlyContinue
            throw ('{0} timed out after {1}s' -f $Label, $TimeoutSec)
        }
        $out = Receive-Job -Job $job -ErrorAction SilentlyContinue 2>&1
        if ($job.State -eq 'Failed') {
            $err = ($out | Out-String).Trim()
            if (-not $err) { $err = 'job failed' }
            throw ('{0} failed: {1}' -f $Label, $err)
        }
        foreach ($item in @($out)) {
            if ($item -is [System.Management.Automation.ErrorRecord]) {
                throw ('{0} failed: {1}' -f $Label, $item.ToString())
            }
        }
        return $out
    } finally {
        Remove-Job -Job $job -Force -ErrorAction SilentlyContinue
    }
}

function Reset-AppxDeploymentStack {
    Write-LiveGuardLog 'Restarting AppX deployment services to clear stuck package state'
    foreach ($name in @('AppXSvc', 'ClipSVC', 'StateRepository')) {
        try {
            if (Get-Service -Name $name -ErrorAction SilentlyContinue) {
                Restart-Service -Name $name -Force -ErrorAction SilentlyContinue
            }
        } catch {
            Write-LiveGuardLog ('Could not restart {0}: {1}' -f $name, $_.Exception.Message)
        }
    }
    Start-Sleep -Seconds 2
}

# $AllUsers needs an elevated caller; the impersonated register action passes
# it as $false and only ever sees its own registration.
function Get-LiveGuardSparsePackage {
    param([switch]$AllUsers)

    $name = $script:PackageName
    try {
        $rows = Invoke-BoundedJob -TimeoutSec 8 -Label 'Get-AppxPackage' -ArgumentList @($name, [bool]$AllUsers) -Script {
            param($Name, $WantAllUsers)
            $ProgressPreference = 'SilentlyContinue'
            $found = if ($WantAllUsers) {
                Get-AppxPackage -AllUsers -Name $Name -ErrorAction SilentlyContinue
            } else {
                Get-AppxPackage -Name $Name -ErrorAction SilentlyContinue
            }
            # Status is an enum; crossing the job boundary would deserialize it
            # to its numeric value, so flatten every field to a string here.
            $found | Select-Object -Property `
                @{ n = 'Name'; e = { [string]$_.Name } }, `
                @{ n = 'Version'; e = { [string]$_.Version } }, `
                @{ n = 'PackageFullName'; e = { [string]$_.PackageFullName } }, `
                @{ n = 'Status'; e = { [string]$_.Status } }, `
                @{ n = 'InstallLocation'; e = { [string]$_.InstallLocation } }
        }
        # @($null) would count as one element, so drop empties first. The comma
        # keeps the array intact; a bare return would unroll a single match into
        # a scalar and break the Count checks in the callers.
        return , @(@($rows) | Where-Object { $null -ne $_ })
    } catch {
        Write-LiveGuardLog ('Get-AppxPackage: {0}' -f $_.Exception.Message)
        return , @()
    }
}

# Removes the sparse package for every user on the machine. Requires an
# elevated (SYSTEM) caller. Returns $true when nothing is left registered.
function Remove-LiveGuardSparsePackage {
    param([int]$TimeoutSec = 30)

    $name = $script:PackageName
    $packages = Get-LiveGuardSparsePackage -AllUsers
    if ($packages.Count -eq 0) {
        Write-LiveGuardLog 'No sparse package registered; nothing to remove'
        return $true
    }
    foreach ($pkg in $packages) {
        Write-LiveGuardLog ('Removing {0} Status={1}' -f $pkg.PackageFullName, [string]$pkg.Status)
    }

    try {
        Invoke-BoundedJob -TimeoutSec $TimeoutSec -Label 'Remove-AppxPackage' -ArgumentList @($name) -Script {
            param($Name)
            $ProgressPreference = 'SilentlyContinue'
            $ErrorActionPreference = 'Continue'
            Get-AppxPackage -AllUsers -Name $Name -ErrorAction SilentlyContinue | ForEach-Object {
                Remove-AppxPackage -Package $_.PackageFullName -AllUsers -ErrorAction SilentlyContinue
            }
        } | Out-Null
    } catch {
        Write-LiveGuardLog ('Remove-AppxPackage: {0}' -f $_.Exception.Message)
    }

    if ((Get-LiveGuardSparsePackage -AllUsers).Count -eq 0) {
        Write-LiveGuardLog 'Sparse package removed'
        return $true
    }

    # A package left mid-deployment keeps its registration and blocks the next
    # install, so it is worth one service reset plus a second attempt.
    Reset-AppxDeploymentStack
    try {
        Invoke-BoundedJob -TimeoutSec $TimeoutSec -Label 'Remove-AppxPackage-retry' -ArgumentList @($name) -Script {
            param($Name)
            $ProgressPreference = 'SilentlyContinue'
            $ErrorActionPreference = 'Continue'
            Get-AppxPackage -AllUsers -Name $Name -ErrorAction SilentlyContinue | ForEach-Object {
                Remove-AppxPackage -Package $_.PackageFullName -AllUsers -ErrorAction SilentlyContinue
            }
        } | Out-Null
    } catch {
        Write-LiveGuardLog ('Remove-AppxPackage-retry: {0}' -f $_.Exception.Message)
    }

    $left = Get-LiveGuardSparsePackage -AllUsers
    if ($left.Count -eq 0) {
        Write-LiveGuardLog 'Sparse package removed after AppX reset'
        return $true
    }
    Write-LiveGuardLog ('Sparse package still registered: {0}' -f ($left[0].PackageFullName))
    return $false
}

Export-ModuleMember -Function `
    Get-LiveGuardPackageName, `
    Initialize-LiveGuardLog, `
    Write-LiveGuardLog, `
    Invoke-BoundedJob, `
    Reset-AppxDeploymentStack, `
    Get-LiveGuardSparsePackage, `
    Remove-LiveGuardSparsePackage
