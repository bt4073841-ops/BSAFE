#Requires -Version 5.1
<#
.SYNOPSIS
  Produces a self-contained BSAFE PE Builder folder you can zip and give to a customer.

.DESCRIPTION
  Runs dotnet publish with Win64-SelfContained and StagePeBuilderBundle so the output
  includes the .NET runtime, Build-RecoveryIso.ps1, recovery binaries, and RecoveryMedia.

  The customer still installs Microsoft Windows ADK + WinPE on their PC (see in-app Setup guide).

.EXAMPLE
  .\tools\Build-Customer-PeBuilderBundle.ps1
#>
$ErrorActionPreference = "Stop"
$RepoRoot = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot ".."))

if (-not (Test-Path -LiteralPath (Join-Path $RepoRoot "BSAFE.sln"))) {
    throw "Run from the BSAFE repo (missing BSAFE.sln at $RepoRoot)."
}

$proj = Join-Path $RepoRoot "bsafe_pe_builder\BSAFE.PeBuilder.csproj"
Write-Host "Publishing self-contained PE Builder + recovery bundle (requires MSBuild for native bsafe_recovery.exe)..." -ForegroundColor Cyan

dotnet publish $proj -c Release -p:PublishProfile=Win64-SelfContained -p:StagePeBuilderBundle=true -v minimal
if ($LASTEXITCODE -ne 0) { throw "dotnet publish failed." }

$out = Join-Path $RepoRoot "bsafe_pe_builder\bin\Release\net8.0-windows\publish\win-x64"
Write-Host ""
Write-Host "Customer package folder:" -ForegroundColor Green
Write-Host "  $out"
Write-Host ""
Write-Host "Zip the entire win-x64 folder (all subfolders). The customer extracts it and runs BSAFE.PeBuilder.exe." -ForegroundColor Yellow
Write-Host "They must install Windows ADK + WinPE first (see README in that folder and the app Setup guide)." -ForegroundColor Yellow
