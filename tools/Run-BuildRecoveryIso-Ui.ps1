#Requires -Version 5.1
<#
.SYNOPSIS
  Runs Build-RecoveryIso.ps1. In normal mode keeps the console open so clients can read output and errors.

.DESCRIPTION
  BSAFE PE Builder launches this script elevated. All unbound arguments are forwarded to Build-RecoveryIso.ps1.

  Use -PeBuilderUiMode with -PeBuilderLogPath and -PeBuilderResultPath for a hidden-window flow: output is
  transcribed to the log file and the decimal exit code is written to the result file when finished.

.EXAMPLE
  .\tools\Run-BuildRecoveryIso-Ui.ps1 -UsbDrive I -ForceMedia
#>
param(
    [switch] $PeBuilderUiMode,
    [string] $PeBuilderLogPath = "",
    [string] $PeBuilderResultPath = ""
)

$ErrorActionPreference = "Continue"
$build = Join-Path $PSScriptRoot "Build-RecoveryIso.ps1"
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$transcriptStarted = $false

if (-not (Test-Path -LiteralPath $build)) {
    Write-Host "ERROR: Build-RecoveryIso.ps1 not found in: $PSScriptRoot" -ForegroundColor Red
    Write-Host "Reinstall BSAFE PE Builder or keep tools next to BSAFE.PeBuilder.exe." -ForegroundColor Yellow
    Write-Host ""
    Write-Host "Press Enter to close..."
    Read-Host
    exit 2
}

if ($PeBuilderUiMode) {
    if ([string]::IsNullOrWhiteSpace($PeBuilderLogPath) -or [string]::IsNullOrWhiteSpace($PeBuilderResultPath)) {
        Write-Host "ERROR: -PeBuilderUiMode requires -PeBuilderLogPath and -PeBuilderResultPath." -ForegroundColor Red
        exit 2
    }
}

function Get-BsafeKitsRoot10 {
    foreach ($rk in @(
            "HKLM:\SOFTWARE\Microsoft\Windows Kits\Installed Roots",
            "HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows Kits\Installed Roots"
        )) {
        if (-not (Test-Path -LiteralPath $rk)) { continue }
        try {
            $p = Get-ItemProperty -LiteralPath $rk -ErrorAction SilentlyContinue
            if ($null -eq $p) { continue }
            foreach ($vn in @("KitsRoot10", "KitsRoot81", "KitsRoot")) {
                $root = [string]$p.$vn
                if ([string]::IsNullOrWhiteSpace($root)) { continue }
                return $root.Trim().TrimEnd("\", "/")
            }
        }
        catch { /* ignore */ }
    }
    return $null
}

if (-not $PeBuilderUiMode) {
    Write-Host ""
    Write-Host "  BSAFE WinPE recovery media build" -ForegroundColor Cyan
    Write-Host "  --------------------------------" -ForegroundColor Cyan
    Write-Host "  Repo/install folder: $repoRoot" -ForegroundColor Gray
    Write-Host "  Use an elevated Administrator session (UAC). This can take several minutes." -ForegroundColor Gray
    Write-Host ""
    Write-Host "  The build script searches the Windows Kits registry, Program Files, and kit trees for copype / MakeWinPEMedia." -ForegroundColor Gray
    Write-Host "  If it still cannot find them, install the Windows ADK with Deployment Tools and the WinPE add-on (see the error text for the Microsoft URL), or open" -ForegroundColor Gray
    Write-Host "  Start -> ""Deployment and Imaging Tools Environment"" as Administrator and run this script again from there." -ForegroundColor Gray
    Write-Host ""

    $kits10 = Get-BsafeKitsRoot10
    if ($kits10) {
        $adk = Join-Path $kits10 "Assessment and Deployment Kit"
        $oscd = Join-Path $adk "Deployment Tools\amd64\Oscdimg"
        Write-Host "  ADK hint (this PC): $oscd" -ForegroundColor DarkGray
        if (-not (Test-Path -LiteralPath (Join-Path $oscd "copype.cmd"))) {
            Write-Host "  (copype.cmd not at that path; repair the ADK or pick the matching WinPE/ADK version.)" -ForegroundColor DarkYellow
        }
        Write-Host ""
        Write-Host "  Manual PATH bootstrap (paste in this window if the build still cannot find copype):" -ForegroundColor DarkGray
        Write-Host ('  $env:Path = "' + $oscd + ';" + $env:Path') -ForegroundColor DarkGray
        Write-Host ""
    }
}

if ($PeBuilderUiMode) {
    try {
        Start-Transcript -Path $PeBuilderLogPath -Force -ErrorAction Stop | Out-Null
        $transcriptStarted = $true
    }
    catch {
        # Continue without transcript if the path is not writable.
    }
}

$exitCode = 0
try {
    Push-Location -LiteralPath $repoRoot
    try {
        & $build @args
        if ($null -ne $LASTEXITCODE -and $LASTEXITCODE -ne 0) { $exitCode = $LASTEXITCODE }
    }
    finally {
        Pop-Location
    }
}
catch {
    Write-Host ""
    Write-Host "ERROR: $($_.Exception.Message)" -ForegroundColor Red
    if ($_.ScriptStackTrace) { Write-Host $_.ScriptStackTrace -ForegroundColor DarkRed }
    $exitCode = 1
}
finally {
    if ($transcriptStarted) {
        try { Stop-Transcript | Out-Null } catch { }
    }
    if ($PeBuilderUiMode -and -not [string]::IsNullOrWhiteSpace($PeBuilderResultPath)) {
        try {
            [System.IO.File]::WriteAllText($PeBuilderResultPath, $exitCode.ToString(), [System.Text.UTF8Encoding]::new($false))
        }
        catch { }
    }
}

if (-not $PeBuilderUiMode) {
    Write-Host ""
    if ($exitCode -eq 0) {
        Write-Host "Build finished successfully." -ForegroundColor Green
    }
    else {
        Write-Host "Build stopped with exit code $exitCode. Scroll up for details." -ForegroundColor Yellow
    }

    Write-Host ""
    Write-Host "Press Enter to close this window..."
    Read-Host | Out-Null
}
exit $exitCode
