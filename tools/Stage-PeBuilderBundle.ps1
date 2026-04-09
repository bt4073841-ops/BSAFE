#Requires -Version 5.1
<#
.SYNOPSIS
  Builds recovery payload (bsafe_recovery.exe + published bsafe_recovery_ui) and copies tools + WinPE media files next to a PE Builder publish folder.

.DESCRIPTION
  Run from a developer machine with Visual Studio (MSBuild) and the .NET SDK. Use after:
    dotnet publish bsafe_pe_builder\BSAFE.PeBuilder.csproj -c Release -p:PublishProfile=Win64-SelfContained -p:StagePeBuilderBundle=true

  Or invoke this script with -BundleRoot pointing at your publish output directory.

.PARAMETER RepoRoot
  BSAFE repository root (folder that contains BSAFE.sln).

.PARAMETER BundleRoot
  Folder that will contain BSAFE.PeBuilder.exe (publish output). Subfolders tools, bsafe_ui\RecoveryMedia, dist\recovery-publish are created or replaced under this path.
#>
param(
    [Parameter(Mandatory = $true)] [string] $RepoRoot,
    [Parameter(Mandatory = $true)] [string] $BundleRoot
)

$ErrorActionPreference = "Stop"
$RepoRoot = [System.IO.Path]::GetFullPath($RepoRoot.TrimEnd('\', '/'))
$BundleRoot = [System.IO.Path]::GetFullPath($BundleRoot.TrimEnd('\', '/'))

if (-not (Test-Path -LiteralPath (Join-Path $RepoRoot "BSAFE.sln"))) {
    throw "RepoRoot does not look like the BSAFE repo (missing BSAFE.sln): $RepoRoot"
}

$MsBuild = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -requires Microsoft.Component.MSBuild -find "MSBuild\**\Bin\MSBuild.exe" 2>$null | Select-Object -First 1
if (-not $MsBuild -or -not (Test-Path $MsBuild)) {
    throw "MSBuild not found. Install Visual Studio or Build Tools with MSBuild."
}

$StagePublish = Join-Path $env:TEMP ("bsafe-pe-builder-stage-" + [Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $StagePublish -Force | Out-Null
try {
    Write-Host "== StagePeBuilderBundle: MSBuild bsafe (Recovery|x64) ==" -ForegroundColor Cyan
    & $MsBuild "$RepoRoot\BSAFE.sln" /t:bsafe /p:Configuration=Recovery /p:Platform=x64 /v:m
    if ($LASTEXITCODE -ne 0) { throw "Native recovery build failed." }

    $RecoveryExe = Join-Path $RepoRoot "x64\Recovery\bsafe_recovery.exe"
    if (-not (Test-Path -LiteralPath $RecoveryExe)) { throw "Missing $RecoveryExe" }

    Write-Host "== StagePeBuilderBundle: dotnet publish bsafe_recovery_ui ==" -ForegroundColor Cyan
    dotnet publish "$RepoRoot\bsafe_ui\bsafe_ui.csproj" -c Release -r win-x64 --self-contained true `
        -p:BSAFE_RECOVERY_MEDIA=true -o $StagePublish -v minimal
    if ($LASTEXITCODE -ne 0) { throw "dotnet publish failed." }

    Copy-Item -Force $RecoveryExe $StagePublish

    $ShellLauncher = Join-Path $StagePublish "BSAFE_Recovery_Shell.cmd"
    @'
@echo off
set PATH=%~dp0;%PATH%
title BSAFE Recovery
echo BSAFE Recovery   GUI: bsafe_recovery_ui.exe   CLI: bsafe_recovery.exe
echo.
cmd /k
'@ | Set-Content -LiteralPath $ShellLauncher -Encoding ASCII

    $toolsDst = Join-Path $BundleRoot "tools"
    if (Test-Path -LiteralPath $toolsDst) { Remove-Item -LiteralPath $toolsDst -Recurse -Force }
    New-Item -ItemType Directory -Path $toolsDst -Force | Out-Null
    Copy-Item -LiteralPath (Join-Path $RepoRoot "tools\Build-RecoveryIso.ps1") -Destination $toolsDst
    Copy-Item -LiteralPath (Join-Path $RepoRoot "tools\Verify-PeBootScriptParity.ps1") -Destination $toolsDst
    New-Item -ItemType Directory -Path (Join-Path $toolsDst "recovery-pe") -Force | Out-Null
    Copy-Item -LiteralPath (Join-Path $RepoRoot "tools\recovery-pe\*") -Destination (Join-Path $toolsDst "recovery-pe") -Recurse

    $mediaDst = Join-Path $BundleRoot "bsafe_ui\RecoveryMedia"
    if (Test-Path -LiteralPath $mediaDst) { Remove-Item -LiteralPath $mediaDst -Recurse -Force }
    New-Item -ItemType Directory -Path $mediaDst -Force | Out-Null
    Copy-Item -LiteralPath (Join-Path $RepoRoot "bsafe_ui\RecoveryMedia\*") -Destination $mediaDst -Recurse

    $rpDst = Join-Path $BundleRoot "dist\recovery-publish"
    if (Test-Path -LiteralPath $rpDst) { Remove-Item -LiteralPath $rpDst -Recurse -Force }
    New-Item -ItemType Directory -Path $rpDst -Force | Out-Null
    Copy-Item -LiteralPath (Join-Path $StagePublish "*") -Destination $rpDst -Recurse

    New-Item -ItemType File -Path (Join-Path $rpDst ".pe-builder-bundled") -Force | Out-Null

    $readme = Join-Path $BundleRoot "README-PE-Builder-Customer.txt"
    $docsUrl = "https://www.bsafesoft.com/docs/user/USER_RECOVERY_USB_WINPE_SETUP.html"
    $envDocs = $env:BSAFE_DOCS_PE_BUILDER
    if ($envDocs -and $envDocs.Trim().Length -gt 0) { $docsUrl = $envDocs.Trim() }
    @"
BSAFE PE Builder (customer package)
===================================

What you have
  This folder includes BSAFE PE Builder with the .NET runtime built in. You do not need
  to install a separate .NET Desktop runtime.

  It also includes the recovery tools and media files the builder uses (tools, dist,
  bsafe_ui). Do not delete or move only BSAFE.PeBuilder.exe; keep this whole folder together.

Before you build a USB or ISO
  Install the Windows Assessment and Deployment Kit (ADK) and the WinPE add-on that
  matches your Windows version. In BSAFE PE Builder, open "Setup guide" or "Microsoft ADK"
  for download links and steps.

Build
  1. Connect the USB stick you want to use (for USB mode).
  2. Run BSAFE.PeBuilder.exe.
  3. Follow the app. You may be asked for administrator permission (UAC) during the build.

More help
  $docsUrl
"@ | Set-Content -LiteralPath $readme -Encoding UTF8

    Write-Host "PE Builder bundle staged: $BundleRoot" -ForegroundColor Green
}
finally {
    if (Test-Path -LiteralPath $StagePublish) {
        Remove-Item -LiteralPath $StagePublish -Recurse -Force -ErrorAction SilentlyContinue
    }
}
