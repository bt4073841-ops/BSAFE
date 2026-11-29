#Requires -Version 5.1
<#
.SYNOPSIS
  Deletes Windows build outputs from the pre-artifacts layout (solution root x64\, per-project x64\, old WiX bin\obj\, stale SDK bin\).

.DESCRIPTION
  After migrating to artifacts\ (Directory.Build.props), these folders are obsolete and safe to remove. They are gitignored but often remain on disk.

  Does not remove artifacts\, dist\, or each project’s obj\ (still used for WPF / SDK intermediates), except the test project’s bin\obj which are recreated under artifacts\ on the next build.

.PARAMETER RepoRoot
  Folder containing BSAFE.sln.

.PARAMETER IncludeGitignoredLinuxBuildRoots
  Also removes repo-root build-linux-recovery-test and build-linux-recovery-nossl if present (.gitignore local CMake trees).
#>
param(
    [string] $RepoRoot = "",
    [switch] $IncludeGitignoredLinuxBuildRoots
)

$ErrorActionPreference = "Stop"
if (-not $RepoRoot) {
    $RepoRoot = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot ".."))
}

if (-not (Test-Path -LiteralPath (Join-Path $RepoRoot "BSAFE.sln"))) {
    throw "RepoRoot does not contain BSAFE.sln: $RepoRoot"
}

function Remove-IfExists([string] $Path) {
    if (Test-Path -LiteralPath $Path) {
        Remove-Item -LiteralPath $Path -Recurse -Force
        Write-Host "Removed: $Path" -ForegroundColor Green
    }
}

$nativeProjects = @("bsafe", "bsafe_core", "bsafe_engine", "bsafe_service", "bsafe_manager")
foreach ($proj in $nativeProjects) {
    Remove-IfExists (Join-Path $RepoRoot "$proj\x64")
}

Remove-IfExists (Join-Path $RepoRoot "x64")

Remove-IfExists (Join-Path $RepoRoot "bsafe_installer\bin")
Remove-IfExists (Join-Path $RepoRoot "bsafe_installer\obj")
Remove-IfExists (Join-Path $RepoRoot "bsafe_manager_installer\bin")
Remove-IfExists (Join-Path $RepoRoot "bsafe_manager_installer\obj")

Remove-IfExists (Join-Path $RepoRoot "bsafe_pe_builder\bin")
Remove-IfExists (Join-Path $RepoRoot "bsafe_pe_builder\obj")

# Outputs now under artifacts\bin\bsafe_ui\; any project-level bin\ is leftover from before BaseOutputPath.
Remove-IfExists (Join-Path $RepoRoot "bsafe_ui\bin")

Remove-IfExists (Join-Path $RepoRoot "tests\BSAFE.BuildIntegrity.Tests\bin")
Remove-IfExists (Join-Path $RepoRoot "tests\BSAFE.BuildIntegrity.Tests\obj")

if ($IncludeGitignoredLinuxBuildRoots) {
    Remove-IfExists (Join-Path $RepoRoot "build-linux-recovery-test")
    Remove-IfExists (Join-Path $RepoRoot "build-linux-recovery-nossl")
}

Write-Host "Legacy build output cleanup finished." -ForegroundColor Cyan
