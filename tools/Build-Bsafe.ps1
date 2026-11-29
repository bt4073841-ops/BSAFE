#Requires -Version 5.1
<#
.SYNOPSIS
  Builds BSAFE.sln with MSBuild (x64) using a single configuration.

.DESCRIPTION
  Native binaries, .NET apps, and WiX outputs are written under artifacts\ (see build/Bsafe.Artifacts.props).
  Use -StageDist to copy common release binaries and MSIs into dist\<Configuration>\x64\ for a quick snapshot.

.PARAMETER Configuration
  Debug, Release, or Recovery (matches solution configurations).

.PARAMETER Target
  Optional MSBuild target (e.g. bsafe). Default: Build (full solution).

.PARAMETER StageDist
  After a successful build, copy key outputs into dist\<Configuration>\x64\.
#>
param(
    [ValidateSet('Debug', 'Release', 'Recovery')]
    [string] $Configuration = 'Release',
    [string] $Target = '',
    [switch] $StageDist
)

$ErrorActionPreference = 'Stop'
$RepoRoot = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
if (-not (Test-Path -LiteralPath (Join-Path $RepoRoot 'BSAFE.sln'))) {
    throw "Expected BSAFE.sln under repo root: $RepoRoot"
}

$MsBuild = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -requires Microsoft.Component.MSBuild -find 'MSBuild\**\Bin\MSBuild.exe' 2>$null | Select-Object -First 1
if (-not $MsBuild -or -not (Test-Path -LiteralPath $MsBuild)) {
    throw 'MSBuild not found. Install Visual Studio or Build Tools with the MSBuild workload.'
}

$sln = Join-Path $RepoRoot 'BSAFE.sln'
$args = @($sln, '/m', "/p:Configuration=$Configuration", '/p:Platform=x64', '/v:m')
if ($Target) {
    $args = @($sln, "/t:$Target", "/p:Configuration=$Configuration", '/p:Platform=x64', '/v:m')
}

Write-Host "MSBuild: $($args -join ' ')" -ForegroundColor Cyan
& $MsBuild @args
if ($LASTEXITCODE -ne 0) { throw "MSBuild failed with exit code $LASTEXITCODE." }

if ($StageDist) {
    $dist = Join-Path $RepoRoot "dist\$Configuration\x64"
    New-Item -ItemType Directory -Path $dist -Force | Out-Null
    $native = Join-Path $RepoRoot "artifacts\native\x64\$Configuration"
    if (Test-Path -LiteralPath $native) {
        Copy-Item -Path (Join-Path $native '*') -Destination $dist -Recurse -Force -ErrorAction SilentlyContinue
    }
    $msiCfg = if ($Configuration -eq 'Debug') { 'Debug' } else { 'Release' }
    $msiAgentEnUs = Join-Path $RepoRoot "artifacts\installers\bsafe_agent\$msiCfg\en-us\bsafe_agent.msi"
    $msiAgentFlat = Join-Path $RepoRoot "artifacts\installers\bsafe_agent\$msiCfg\bsafe_agent.msi"
    $msiAgent = if (Test-Path -LiteralPath $msiAgentEnUs) { $msiAgentEnUs } else { $msiAgentFlat }
    $msiMgr = Join-Path $RepoRoot "artifacts\installers\bsafe_manager\$msiCfg\bsafe_manager.msi"
    $msiPe = Join-Path $RepoRoot "artifacts\installers\bsafe_pe_builder\$msiCfg\bsafe_pe_builder.msi"
    foreach ($msi in @($msiAgent, $msiMgr, $msiPe)) {
        if (Test-Path -LiteralPath $msi) {
            Copy-Item -LiteralPath $msi -Destination $dist -Force
        }
    }
    Write-Host "Staged: $dist" -ForegroundColor Green
}

Write-Host 'Done.' -ForegroundColor Green
