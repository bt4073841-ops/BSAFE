#Requires -Version 5.1
<#
.SYNOPSIS
  Ensures BootHidden.vbs tail matches BootPeCoreFragment.vbs (single source for ISO BsafePeBoot.vbs generation).

.EXAMPLE
  .\tools\Verify-PeBootScriptParity.ps1
#>
param(
    [string] $RepoRoot = "",
    [string] $RecoveryMediaDir = ""
)
$ErrorActionPreference = "Stop"
if ([string]::IsNullOrWhiteSpace($RepoRoot)) {
    $RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
}

function Normalize-Crlf([string] $t) {
    return ($t -replace "`r`n", "`n").TrimEnd()
}

function Resolve-BsafeRecoveryMediaDir {
    param([Parameter(Mandatory = $true)] [string] $Root)
    foreach ($rel in @('bsafe_ui\RecoveryMedia', 'RecoveryMedia')) {
        $c = Join-Path $Root $rel
        $boot = Join-Path $c 'BootHidden.vbs'
        $frag = Join-Path $c 'BootPeCoreFragment.vbs'
        if ((Test-Path -LiteralPath $boot) -and (Test-Path -LiteralPath $frag)) {
            return (Resolve-Path -LiteralPath $c).Path
        }
    }
    return $null
}

if ([string]::IsNullOrWhiteSpace($RecoveryMediaDir)) {
    $RecoveryMediaDir = Resolve-BsafeRecoveryMediaDir $RepoRoot
}
else {
    $RecoveryMediaDir = (Resolve-Path -LiteralPath $RecoveryMediaDir).Path
}

if ([string]::IsNullOrWhiteSpace($RecoveryMediaDir)) {
    $a = Join-Path $RepoRoot 'bsafe_ui\RecoveryMedia'
    $b = Join-Path $RepoRoot 'RecoveryMedia'
    throw "Recovery media not found (need BootHidden.vbs and BootPeCoreFragment.vbs). Looked under: $a and $b. Reinstall BSAFE PE Builder or restore bsafe_ui\RecoveryMedia from a full bundle."
}

$bootPath = Join-Path $RecoveryMediaDir "BootHidden.vbs"
$fragPath = Join-Path $RecoveryMediaDir "BootPeCoreFragment.vbs"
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
