#Requires -Version 5.1
<#
.SYNOPSIS
  Copies recovery payload and WinPE tooling next to a PE Builder publish folder (for MSI / customer bundle).

.DESCRIPTION
  Two modes:

  -Default (no -CopyPrebuiltRecoveryOnly): runs MSBuild (bsafe Recovery|x64) and dotnet publish (bsafe_ui)
   into a temp folder, renames bsafe_ui.exe -> bsafe_recovery_ui.exe, copies the recovery bootstrap scripts
   from bsafe_ui\RecoveryMedia next to the exe, then copies the payload plus tools and RecoveryMedia
   into BundleRoot. Use on a dev machine when you want one command to build everything.

  -CopyPrebuiltRecoveryOnly: does not compile BSAFE. Expects you to have already produced:
    - artifacts\native\x64\Recovery\bsafe_recovery.exe
    - A self-contained recovery UI publish directory containing bsafe_recovery_ui.exe (see -RecoveryPublishSource).

  Prebuilt publish lookup (when -RecoveryPublishSource is omitted):
    1) artifacts\staging\pe-builder-recovery-publish  (recommended for CI / release)
    2) dist\recovery-publish

  The PE Builder MSI build uses -CopyPrebuiltRecoveryOnly so the installer project only assembles files.

  Phase 4 (BENDOC Task 6) note: bsafe_ui.csproj no longer carries a BSAFE_RECOVERY_MEDIA build
  variant. There is one .csproj that always builds as bsafe_ui.exe; this script renames the
  published exe + pdb to bsafe_recovery_ui.exe and stages the RecoveryMedia bootstrap scripts.
  At runtime BsafeUiMode detects "this is the recovery host" via WinPE registry key + the
  bsafe_recovery_ui process-name heuristic (see bsafe_ui/BsafeUiMode.cs).

.EXAMPLE
  dotnet publish bsafe_pe_builder\BSAFE.PeBuilder.csproj -c Release -p:PublishProfile=Win64-SelfContained -p:StagePeBuilderBundle=true

.EXAMPLE
  .\tools\Stage-PeBuilderBundle.ps1 -RepoRoot F:\BSAFE -BundleRoot F:\out\pe -CopyPrebuiltRecoveryOnly
#>
param(
    [Parameter(Mandatory = $true)] [string] $RepoRoot,
    [Parameter(Mandatory = $true)] [string] $BundleRoot,
    [switch] $CopyPrebuiltRecoveryOnly,
    [string] $RecoveryPublishSource = ""
)

$ErrorActionPreference = "Stop"
$RepoRoot = [System.IO.Path]::GetFullPath($RepoRoot.TrimEnd('\', '/'))
$BundleRoot = [System.IO.Path]::GetFullPath($BundleRoot.TrimEnd('\', '/'))

if (-not (Test-Path -LiteralPath (Join-Path $RepoRoot "BSAFE.sln"))) {
    throw "RepoRoot does not look like the BSAFE repo (missing BSAFE.sln): $RepoRoot"
}

function Resolve-BsafePrebuiltRecoveryPublishDir {
    param(
        [Parameter(Mandatory = $true)] [string] $Root,
        [string] $Override
    )
    if (-not [string]::IsNullOrWhiteSpace($Override)) {
        $p = [System.IO.Path]::GetFullPath($Override.Trim())
        if (-not (Test-Path -LiteralPath $p -PathType Container)) {
            throw "RecoveryPublishSource is not a directory: $p"
        }
        return $p
    }
    $candidates = @(
        (Join-Path $Root "artifacts\staging\pe-builder-recovery-publish"),
        (Join-Path $Root "dist\recovery-publish")
    )
    foreach ($c in $candidates) {
        $ui = Join-Path $c "bsafe_recovery_ui.exe"
        if (Test-Path -LiteralPath $ui) { return $c }
    }
    throw @"
Copy-only staging: pre-built recovery UI publish not found.
  Publish self-contained bsafe_ui into one of:
    artifacts\staging\pe-builder-recovery-publish
    dist\recovery-publish
  then rename bsafe_ui.exe -> bsafe_recovery_ui.exe, copy bsafe_recovery.exe in, and copy
  bsafe_ui\RecoveryMedia\*.cmd|*.vbs alongside. Or pass -RecoveryPublishSource `"<path>`".
  Reference: see Publish-BsafeRecoveryUiTo in this script for the canonical sequence.
"@
}

# Publish bsafe_ui to the requested folder, rename the exe to the
# historical recovery name, and stage the RecoveryMedia bootstrap
# scripts alongside it. Captures the BENDOC Task 6 phase 4 transition
# where the recovery host is no longer a separate csproj build variant
# but a runtime-detected mode of the single bsafe_ui binary.
function Publish-BsafeRecoveryUiTo {
    param(
        [Parameter(Mandatory = $true)] [string] $RepoRoot,
        [Parameter(Mandatory = $true)] [string] $OutDir
    )
    if (-not (Test-Path -LiteralPath $OutDir)) {
        New-Item -ItemType Directory -Path $OutDir -Force | Out-Null
    }
    dotnet publish "$RepoRoot\bsafe_ui\bsafe_ui.csproj" -c Release -r win-x64 --self-contained true `
        -o $OutDir -v minimal
    if ($LASTEXITCODE -ne 0) { throw "dotnet publish failed." }

    Rename-BsafeUiToRecovery -PublishDir $OutDir
    Copy-BsafeRecoveryMediaTo -RepoRoot $RepoRoot -PublishDir $OutDir
}

# Rename the published bsafe_ui.exe/.pdb to the recovery launcher
# name expected by startnet.cmd, BootHidden.vbs, the WIX MSI and the
# Build-RecoveryIso.ps1 staging step. Safe to re-run (no-op when the
# rename already happened).
function Rename-BsafeUiToRecovery {
    param([Parameter(Mandatory = $true)] [string] $PublishDir)
    $src = Join-Path $PublishDir "bsafe_ui.exe"
    $dst = Join-Path $PublishDir "bsafe_recovery_ui.exe"
    if (Test-Path -LiteralPath $src) {
        if (Test-Path -LiteralPath $dst) { Remove-Item -LiteralPath $dst -Force }
        Move-Item -LiteralPath $src -Destination $dst -Force
    }
    $pdbSrc = Join-Path $PublishDir "bsafe_ui.pdb"
    $pdbDst = Join-Path $PublishDir "bsafe_recovery_ui.pdb"
    if (Test-Path -LiteralPath $pdbSrc) {
        if (Test-Path -LiteralPath $pdbDst) { Remove-Item -LiteralPath $pdbDst -Force }
        Move-Item -LiteralPath $pdbSrc -Destination $pdbDst -Force
    }
    if (-not (Test-Path -LiteralPath $dst)) {
        throw "Recovery rename failed: $dst not found after publish (publish dir: $PublishDir)."
    }
}

# Copy the WinPE bootstrap scripts (LoadUsbDrivers.cmd, .vbs,
# LaunchRecoveryUi.vbs, BootHidden.vbs) alongside the published exe.
# They used to be carried by a recovery-only <Content> group in
# bsafe_ui.csproj; phase 4 moved them to packaging.
function Copy-BsafeRecoveryMediaTo {
    param(
        [Parameter(Mandatory = $true)] [string] $RepoRoot,
        [Parameter(Mandatory = $true)] [string] $PublishDir
    )
    $src = Join-Path $RepoRoot "bsafe_ui\RecoveryMedia"
    if (-not (Test-Path -LiteralPath $src -PathType Container)) {
        throw "Recovery media source missing: $src"
    }
    foreach ($name in @('LoadUsbDrivers.cmd', 'LaunchRecoveryUi.vbs', 'BootHidden.vbs', 'LoadUsbDrivers.vbs')) {
        $from = Join-Path $src $name
        if (-not (Test-Path -LiteralPath $from)) {
            throw "Recovery media file missing in source: $from"
        }
        Copy-Item -Force -LiteralPath $from -Destination (Join-Path $PublishDir $name)
    }
}

function New-BsafeRecoveryShellCmd {
    param([Parameter(Mandatory = $true)] [string] $Path)
    @'
@echo off
set PATH=%~dp0;%PATH%
title BSAFE Recovery
echo BSAFE Recovery   GUI: bsafe_recovery_ui.exe   CLI: bsafe_recovery.exe
echo.
cmd /k
'@ | Set-Content -LiteralPath $Path -Encoding ASCII
}

$StagePublish = $null
$tempCreated = $false
$RecoveryExe = Join-Path $RepoRoot "artifacts\native\x64\Recovery\bsafe_recovery.exe"

if ($CopyPrebuiltRecoveryOnly) {
    if (-not (Test-Path -LiteralPath $RecoveryExe)) {
        throw "Copy-only: missing $RecoveryExe. Build bsafe (Configuration=Recovery, Platform=x64) first."
    }
    $RecoveryPayloadDir = Resolve-BsafePrebuiltRecoveryPublishDir -Root $RepoRoot -Override $RecoveryPublishSource
    Write-Host "== StagePeBuilderBundle: copy pre-built recovery (no MSBuild / dotnet) ==" -ForegroundColor Cyan
    Write-Host "    Recovery publish: $RecoveryPayloadDir" -ForegroundColor DarkGray
}
else {
    $MsBuild = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -requires Microsoft.Component.MSBuild -find "MSBuild\**\Bin\MSBuild.exe" 2>$null | Select-Object -First 1
    if (-not $MsBuild -or -not (Test-Path $MsBuild)) {
        throw "MSBuild not found. Install Visual Studio or Build Tools with MSBuild, or use -CopyPrebuiltRecoveryOnly with artifacts already built."
    }

    $StagePublish = Join-Path $env:TEMP ("bsafe-pe-builder-stage-" + [Guid]::NewGuid().ToString("N"))
    New-Item -ItemType Directory -Path $StagePublish -Force | Out-Null
    $tempCreated = $true

    Write-Host "== StagePeBuilderBundle: MSBuild bsafe (Recovery|x64) ==" -ForegroundColor Cyan
    $bsafeProj = Join-Path $RepoRoot "bsafe\bsafe.vcxproj"
    $solutionDir = $RepoRoot.TrimEnd('\', '/') + '\'
    & $MsBuild "$bsafeProj" /p:Configuration=Recovery /p:Platform=x64 /p:SolutionDir="$solutionDir" /t:Build /v:m
    if ($LASTEXITCODE -ne 0) { throw "Native recovery build failed." }

    if (-not (Test-Path -LiteralPath $RecoveryExe)) { throw "Missing $RecoveryExe" }

    Write-Host "== StagePeBuilderBundle: dotnet publish bsafe_ui (renamed to bsafe_recovery_ui) ==" -ForegroundColor Cyan
    Publish-BsafeRecoveryUiTo -RepoRoot $RepoRoot -OutDir $StagePublish

    Copy-Item -Force $RecoveryExe $StagePublish
    $RecoveryPayloadDir = $StagePublish
}

try {
    $shellInPayload = Join-Path $RecoveryPayloadDir "BSAFE_Recovery_Shell.cmd"
    if (-not (Test-Path -LiteralPath $shellInPayload)) {
        New-BsafeRecoveryShellCmd -Path $shellInPayload
    }

    $toolsDst = Join-Path $BundleRoot "tools"
    if (Test-Path -LiteralPath $toolsDst) { Remove-Item -LiteralPath $toolsDst -Recurse -Force }
    New-Item -ItemType Directory -Path $toolsDst -Force | Out-Null
    Copy-Item -LiteralPath (Join-Path $RepoRoot "tools\Build-RecoveryIso.ps1") -Destination $toolsDst
    Copy-Item -LiteralPath (Join-Path $RepoRoot "tools\Run-BuildRecoveryIso-Ui.ps1") -Destination $toolsDst
    Copy-Item -LiteralPath (Join-Path $RepoRoot "tools\Verify-PeBootScriptParity.ps1") -Destination $toolsDst
    New-Item -ItemType Directory -Path (Join-Path $toolsDst "recovery-pe") -Force | Out-Null
    Copy-Item -Path (Join-Path $RepoRoot "tools\recovery-pe\*") -Destination (Join-Path $toolsDst "recovery-pe") -Recurse -Force

    $mediaDst = Join-Path $BundleRoot "bsafe_ui\RecoveryMedia"
    if (Test-Path -LiteralPath $mediaDst) { Remove-Item -LiteralPath $mediaDst -Recurse -Force }
    New-Item -ItemType Directory -Path $mediaDst -Force | Out-Null
    Copy-Item -Path (Join-Path $RepoRoot "bsafe_ui\RecoveryMedia\*") -Destination $mediaDst -Recurse -Force

    foreach ($req in @('BootHidden.vbs', 'BootPeCoreFragment.vbs')) {
        $p = Join-Path $mediaDst $req
        if (-not (Test-Path -LiteralPath $p)) {
            throw "PE Builder bundle incomplete: missing bsafe_ui\RecoveryMedia\$req under $BundleRoot (source: $(Join-Path $RepoRoot 'bsafe_ui\RecoveryMedia'))."
        }
    }

    $rpDst = Join-Path $BundleRoot "dist\recovery-publish"
    if (Test-Path -LiteralPath $rpDst) { Remove-Item -LiteralPath $rpDst -Recurse -Force }
    New-Item -ItemType Directory -Path $rpDst -Force | Out-Null
    Copy-Item -Path (Join-Path $RecoveryPayloadDir "*") -Destination $rpDst -Recurse -Force
    Copy-Item -Force $RecoveryExe (Join-Path $rpDst "bsafe_recovery.exe")

    foreach ($req in @('bsafe_recovery.exe', 'bsafe_recovery_ui.exe')) {
        $p = Join-Path $rpDst $req
        if (-not (Test-Path -LiteralPath $p)) {
            throw "dist\recovery-publish incomplete: missing $req under $rpDst."
        }
    }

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
  for download links and steps. Select "Deployment Tools" and Windows Preinstallation
  Environment (WinPE) during ADK setup.

If the build says copype or MakeWinPEMedia was not found
  Open the Start menu and run "Deployment and Imaging Tools Environment" as Administrator,
  then run your build again from that environment (or use Advanced -> Copy PowerShell command
  in an elevated PowerShell after opening that shortcut). The build script also prints a
  one-line PATH hint when KitsRoot10 is in the registry.

Build
  1. Connect the USB stick you want to use (for USB mode).
  2. Run BSAFE.PeBuilder.exe.
  3. Follow the app. Approve the UAC prompt; the app shows when the build finishes (no console
     window for the normal Start build flow). Advanced -> Copy PowerShell command opens a full
     console if you run that line yourself.

More help
  $docsUrl
"@ | Set-Content -LiteralPath $readme -Encoding UTF8

    Write-Host "PE Builder bundle staged: $BundleRoot" -ForegroundColor Green
}
finally {
    if ($tempCreated -and $null -ne $StagePublish -and (Test-Path -LiteralPath $StagePublish)) {
        Remove-Item -LiteralPath $StagePublish -Recurse -Force -ErrorAction SilentlyContinue
    }
}
