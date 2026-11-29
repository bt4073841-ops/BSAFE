#Requires -Version 5.1
#Requires -RunAsAdministrator
<#
.SYNOPSIS
  Creates the writable BSAFE folder on a recovery USB (WinPE volume or leftover Linux hybrid space).

.DESCRIPTION
  WinPE sticks already have a writable FAT32 root. This script creates BSAFE\ and BSAFE\screens\.

  Linux recovery ISOs written with Rufus/dd leave unused space after the read-only live
  partition. This script can add a FAT32 or exFAT partition labelled BSAFE in that space,
  then create the same folder so Windows Explorer and the live image can both use it.

  USB / SD disks only. Refuses system/boot disks.

.PARAMETER DriveLetter
  Existing volume letter (E or E:). Creates BSAFE\ on that volume. If the disk still has
  unused space (Linux hybrid after Rufus), also adds a BSAFE data partition.

.PARAMETER DiskNumber
  Whole-disk number from Get-Disk (for a Linux hybrid stick Windows has not lettered).

.PARAMETER Force
  Skip the unused-space confirmation when creating a new partition.

.PARAMETER FolderOnly
  Never create a partition; only mkdir BSAFE on the given letter.
#>
[CmdletBinding(DefaultParameterSetName = 'Letter')]
param(
    [Parameter(ParameterSetName = 'Letter', Mandatory = $true)]
    [string] $DriveLetter,

    [Parameter(ParameterSetName = 'Disk', Mandatory = $true)]
    [uint32] $DiskNumber,

    [switch] $Force,
    [switch] $FolderOnly
)

$ErrorActionPreference = 'Stop'
$RepoRoot = Split-Path -Parent $PSScriptRoot
$ReadmeSrc = Join-Path $RepoRoot 'tools\recovery-pe\BSAFE-DATA-README.txt'
$MinFreeBytes = 64MB

function Install-BsafeFolderOnRoot {
    param([Parameter(Mandatory = $true)] [string] $RootPath)
    $root = $RootPath.TrimEnd('\', '/')
    if (-not (Test-Path -LiteralPath $root)) {
        throw "Path not found: $root"
    }
    $dir = Join-Path $root 'BSAFE'
    New-Item -ItemType Directory -Path $dir -Force | Out-Null
    New-Item -ItemType Directory -Path (Join-Path $dir 'screens') -Force | Out-Null
    if (Test-Path -LiteralPath $ReadmeSrc) {
        Copy-Item -LiteralPath $ReadmeSrc (Join-Path $dir 'README.txt') -Force
    }
    Write-Host "Operator data folder: $dir"
}

function Test-BsafeUsbDisk {
    param([Parameter(Mandatory = $true)] $Disk)
    if ($Disk.IsBoot -or $Disk.IsSystem) {
        throw "Refusing disk $($Disk.Number) ($($Disk.FriendlyName)): it is a system/boot disk."
    }
    $bus = [string]$Disk.BusType
    if ($bus -notin @('USB', 'SD', 'MMC')) {
        throw "Refusing disk $($Disk.Number): bus type is $bus (USB/SD only)."
    }
}

function Get-BsafeUnusedBytes {
    param([Parameter(Mandatory = $true)] $Disk)
    $parts = @(Get-Partition -DiskNumber $Disk.Number -ErrorAction SilentlyContinue)
    if ($parts.Count -eq 0) {
        return [int64]$Disk.Size
    }
    $last = $parts | Sort-Object Offset | Select-Object -Last 1
    $end = [int64]$last.Offset + [int64]$last.Size
    $free = [int64]$Disk.Size - $end
    if ($free -lt 0) { return [int64]0 }
    return $free
}

function Add-BsafeDataPartition {
    param(
        [Parameter(Mandatory = $true)] $Disk,
        [switch] $Force
    )
    $existing = Get-Volume | Where-Object { $_.FileSystemLabel -eq 'BSAFE' }
    if ($existing) {
        $letter = $existing.DriveLetter
        if ($letter) {
            Install-BsafeFolderOnRoot -RootPath ($letter.ToString() + ':\')
            return
        }
    }
    $free = Get-BsafeUnusedBytes -Disk $Disk
    if ($free -lt $MinFreeBytes) {
        Write-Host "Disk $($Disk.Number) has no unused space for a BSAFE data partition ($free bytes)."
        return
    }
    if (-not $Force) {
        $gb = [math]::Round($free / 1GB, 2)
        $ans = Read-Host "Create a $gb GB BSAFE data partition on disk $($Disk.Number) ($($Disk.FriendlyName))? Type YES to continue"
        if ($ans -ne 'YES') {
            throw 'Aborted.'
        }
    }
    $fs = 'FAT32'
    if ($free -gt 32GB) { $fs = 'exFAT' }
    Write-Host "Creating $fs partition labelled BSAFE on disk $($Disk.Number)..."
    $part = New-Partition -DiskNumber $Disk.Number -UseMaximumSize -AssignDriveLetter
    $vol = Format-Volume -Partition $part -FileSystem $fs -NewFileSystemLabel 'BSAFE' -Confirm:$false
    $letter = $vol.DriveLetter
    if (-not $letter) { $letter = $part.DriveLetter }
    if (-not $letter) {
        throw 'Partition was created but no drive letter was assigned.'
    }
    Install-BsafeFolderOnRoot -RootPath ($letter.ToString() + ':\')
}

if ($PSCmdlet.ParameterSetName -eq 'Letter') {
    $letterPart = $DriveLetter.TrimEnd('\').TrimEnd(':').ToUpperInvariant()
    if ($letterPart.Length -ne 1 -or $letterPart -notmatch '^[A-Z]$') {
        throw "DriveLetter must be a single letter (got '$DriveLetter')."
    }
    $root = $letterPart + ':\'
    if (-not (Test-Path -LiteralPath $root)) {
        throw "Drive $root is not available."
    }
    try {
        Install-BsafeFolderOnRoot -RootPath $root
    }
    catch {
        Write-Warning "Could not create BSAFE on ${root}: $_"
    }
    if ($FolderOnly) { return }
    $part = Get-Partition -DriveLetter $letterPart -ErrorAction SilentlyContinue
    if (-not $part) { return }
    $disk = Get-Disk -Number $part.DiskNumber
    Test-BsafeUsbDisk -Disk $disk
    Add-BsafeDataPartition -Disk $disk -Force:$Force
}
else {
    $disk = Get-Disk -Number $DiskNumber
    Test-BsafeUsbDisk -Disk $disk
    if ($FolderOnly) {
        throw 'FolderOnly requires -DriveLetter.'
    }
    Add-BsafeDataPartition -Disk $disk -Force:$Force
}
