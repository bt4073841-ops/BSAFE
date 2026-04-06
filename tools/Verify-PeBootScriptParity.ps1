#Requires -Version 5.1
<#
.SYNOPSIS
  Ensures BootHidden.vbs tail matches BootPeCoreFragment.vbs (single source for ISO BsafePeBoot.vbs generation).

.EXAMPLE
  .\tools\Verify-PeBootScriptParity.ps1
#>
param(
    [string] $RepoRoot = ""
)
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrWhiteSpace($RepoRoot)) {
    $RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
}

function Normalize-Crlf([string] $t) {
    return ($t -replace "`r`n", "`n").TrimEnd()
}

$bootPath = Join-Path $RepoRoot "bsafe_ui\RecoveryMedia\BootHidden.vbs"
$fragPath = Join-Path $RepoRoot "bsafe_ui\RecoveryMedia\BootPeCoreFragment.vbs"
foreach ($p in @($bootPath, $fragPath)) {
    if (-not (Test-Path -LiteralPath $p)) { throw "Missing: $p" }
}

$bootLines = Get-Content -LiteralPath $bootPath -Encoding UTF8
$marker = "base = fso.GetParentFolderName(WScript.ScriptFullName)"
$idx = -1
for ($i = 0; $i -lt $bootLines.Count; $i++) {
    if ($bootLines[$i].Trim() -eq $marker) { $idx = $i; break }
}
if ($idx -lt 0) { throw "BootHidden.vbs: expected line '$marker' not found." }

$tailLines = @()
for ($j = $idx + 1; $j -lt $bootLines.Count; $j++) {
    $line = $bootLines[$j]
    if ($tailLines.Count -eq 0 -and [string]::IsNullOrWhiteSpace($line)) { continue }
    $tailLines += $line
}
$bootTail = Normalize-Crlf ($tailLines -join "`n")
$frag = Normalize-Crlf ([System.IO.File]::ReadAllText($fragPath))

if ($bootTail -ne $frag) {
    Write-Host "BootHidden.vbs tail and BootPeCoreFragment.vbs differ. Re-copy the fragment into BootHidden after the blank line following the base = assignment, or regenerate from Build-RecoveryIso.ps1." -ForegroundColor Red
    Write-Host "--- fragment (first 200 chars) ---" -ForegroundColor DarkGray
    Write-Host $frag.Substring(0, [Math]::Min(200, $frag.Length))
    Write-Host "--- boot tail (first 200 chars) ---" -ForegroundColor DarkGray
    Write-Host $bootTail.Substring(0, [Math]::Min(200, $bootTail.Length))
    exit 1
}

Write-Host "Pe boot script parity OK: BootHidden.vbs matches BootPeCoreFragment.vbs" -ForegroundColor Green
exit 0
