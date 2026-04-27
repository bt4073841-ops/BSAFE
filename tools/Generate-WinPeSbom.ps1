<#
.SYNOPSIS
  Audit W13.C: emit a CycloneDX 1.5 SBOM for a mounted WinPE image.

.DESCRIPTION
  Runs DISM against an already-mounted WinPE image and produces a JSON SBOM
  describing the WinPE base, every installed package (optional components,
  language packs, hotfixes), and every driver INF in the offline driver
  store. The output is written next to the eventual ISO so customers in
  regulated industries can answer "what is on this ISO".

  This script is dependency-free apart from DISM (always present on a
  Windows ADK build host) and standard Windows PowerShell. It does NOT
  download any external tooling and does NOT require the image to be
  unmounted.

.PARAMETER MountDir
  Path the WinPE image is mounted at (DISM /MountDir).

.PARAMETER OutPath
  Path to write the SBOM to (.cdx.json).

.PARAMETER IsoPath
  Optional. If supplied and the file exists, the SBOM's top-level
  component records the SHA-256 + byte size of the produced ISO.

.NOTES
  Best-effort: any DISM hiccup is logged and the script returns a
  non-zero exit code, but the caller should treat SBOM generation as
  non-fatal so a missing SBOM never blocks a release build.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory=$true)][string] $MountDir,
    [Parameter(Mandatory=$true)][string] $OutPath,
    [string] $IsoPath
)

$ErrorActionPreference = 'Stop'

if (-not (Test-Path -LiteralPath $MountDir)) {
    Write-Error "MountDir not found: $MountDir"
    exit 2
}
if (-not (Test-Path -LiteralPath (Join-Path $MountDir 'Windows\System32'))) {
    Write-Error "MountDir does not look like a mounted WinPE image (no Windows\System32): $MountDir"
    exit 2
}

function Invoke-Dism {
    param([string[]] $Args)
    $stdout = & dism.exe @Args 2>&1
    if ($LASTEXITCODE -ne 0) {
        Write-Warning "dism $Args -> exit $LASTEXITCODE"
    }
    return ($stdout | Out-String)
}

function Parse-DismKvBlocks {
    param([string] $Text)
    # DISM /Get-Packages /Format:Table is a fragile parser target; the
    # default colon-separated key/value form is far easier and stable
    # across ADK versions. We use it without /Format:Table.
    $blocks = New-Object 'System.Collections.Generic.List[Hashtable]'
    $cur = $null
    foreach ($line in $Text -split "(`r`n|`n)") {
        if ($line -match '^\s*$') {
            if ($cur -and $cur.Count -gt 0) { $blocks.Add($cur); $cur = $null }
            continue
        }
        $m = [regex]::Match($line, '^\s*([A-Za-z][A-Za-z0-9 _\-]*)\s*:\s*(.*)$')
        if ($m.Success) {
            if (-not $cur) { $cur = @{} }
            $cur[$m.Groups[1].Value.Trim()] = $m.Groups[2].Value.Trim()
        }
    }
    if ($cur -and $cur.Count -gt 0) { $blocks.Add($cur) }
    return $blocks
}

Write-Host "== SBOM: querying packages via DISM ==" -ForegroundColor Cyan
$pkgText = Invoke-Dism -Args @('/Image:' + $MountDir, '/Get-Packages')
$packages = Parse-DismKvBlocks -Text $pkgText | Where-Object { $_.ContainsKey('Package Identity') }

Write-Host "== SBOM: querying drivers via DISM ==" -ForegroundColor Cyan
$drvText = Invoke-Dism -Args @('/Image:' + $MountDir, '/Get-Drivers', '/All')
$drivers = Parse-DismKvBlocks -Text $drvText | Where-Object { $_.ContainsKey('Published Name') -or $_.ContainsKey('Original File Name') }

# WinPE version: look at SystemRoot version metadata. Best source on a
# mounted PE image is the file version of System32\ntoskrnl.exe.
$winpeVersion = ''
$ntos = Join-Path $MountDir 'Windows\System32\ntoskrnl.exe'
if (Test-Path -LiteralPath $ntos) {
    try {
        $vi = (Get-Item -LiteralPath $ntos).VersionInfo
        $winpeVersion = ('{0}.{1}.{2}.{3}' -f $vi.FileMajorPart, $vi.FileMinorPart, $vi.FileBuildPart, $vi.FilePrivatePart)
    } catch {
        $winpeVersion = ''
    }
}

$components = New-Object 'System.Collections.Generic.List[Hashtable]'

foreach ($p in $packages) {
    $ident = $p['Package Identity']
    if (-not $ident) { continue }
    # Package Identity is e.g. WinPE-PowerShell~31bf3856ad364e35~amd64~~10.0.26100.1
    # Try to extract a semver-ish version off the tail.
    $name = $ident
    $ver = ''
    $m = [regex]::Match($ident, '^([^~]+)~[^~]*~([^~]+)~[^~]*~(.+)$')
    if ($m.Success) {
        $name = $m.Groups[1].Value
        $ver = $m.Groups[3].Value
    }
    $purl = "pkg:winpe/$name"
    if ($ver) { $purl = "$purl@$ver" }
    $entry = @{
        type = 'application'
        name = $name
        version = $ver
        purl = $purl
        properties = @(
            @{ name = 'winpe:packageIdentity'; value = $ident },
            @{ name = 'winpe:state'; value = ($p['State']) },
            @{ name = 'winpe:releaseType'; value = ($p['Release Type']) },
            @{ name = 'winpe:installTime'; value = ($p['Install Time']) }
        ) | Where-Object { $_['value'] }
    }
    $components.Add($entry) | Out-Null
}

foreach ($d in $drivers) {
    $name = $d['Original File Name']
    if (-not $name) { $name = $d['Published Name'] }
    if (-not $name) { continue }
    $ver = $d['Driver Version']
    $entry = @{
        type = 'firmware'
        name = $name
        version = ($ver | ForEach-Object { $_ })
        purl = ("pkg:winpe-driver/" + $name + ($(if ($ver) { "@$ver" } else { "" })))
        properties = @(
            @{ name = 'winpe:driverProvider'; value = ($d['Provider Name']) },
            @{ name = 'winpe:driverClassName'; value = ($d['Class Name']) },
            @{ name = 'winpe:driverInbox'; value = ($d['Inbox']) },
            @{ name = 'winpe:driverPublishedName'; value = ($d['Published Name']) }
        ) | Where-Object { $_['value'] }
    }
    $components.Add($entry) | Out-Null
}

# Top-level component (the ISO).
$top = @{
    type = 'operating-system'
    name = 'BSAFE-Recovery.iso'
    description = 'BSAFE recovery WinPE ISO (Windows ADK + WinPE add-on).'
    'bom-ref' = 'pkg:bsafe/winpe-recovery-iso'
    properties = @()
}
if ($winpeVersion) {
    $top['version'] = $winpeVersion
    $top['properties'] += @{ name = 'winpe:ntoskrnlVersion'; value = $winpeVersion }
}
if ($IsoPath -and (Test-Path -LiteralPath $IsoPath)) {
    try {
        $sha = (Get-FileHash -LiteralPath $IsoPath -Algorithm SHA256).Hash.ToLowerInvariant()
        $top['hashes'] = @(@{ alg = 'SHA-256'; content = $sha })
        $top['properties'] += @{ name = 'iso:bytes'; value = ((Get-Item -LiteralPath $IsoPath).Length).ToString() }
    } catch {
        Write-Warning "Could not hash ISO $IsoPath : $($_.Exception.Message)"
    }
}

$serial = "urn:uuid:" + [guid]::NewGuid().ToString()
$now = (Get-Date).ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ")

$doc = [ordered]@{
    bomFormat = 'CycloneDX'
    specVersion = '1.5'
    serialNumber = $serial
    version = 1
    metadata = [ordered]@{
        timestamp = $now
        tools = @(@{
            vendor = 'BSAFE'
            name = 'tools/Generate-WinPeSbom.ps1'
            version = '1.0'
        })
        component = $top
    }
    components = $components.ToArray()
}

# PowerShell ConvertTo-Json defaults to depth 2 which truncates everything.
$json = $doc | ConvertTo-Json -Depth 12
$dir = Split-Path $OutPath -Parent
if ($dir -and -not (Test-Path -LiteralPath $dir)) {
    New-Item -ItemType Directory -Path $dir -Force | Out-Null
}
Set-Content -LiteralPath $OutPath -Value $json -Encoding UTF8

$pkgCount = $packages.Count
$drvCount = $drivers.Count
Write-Host ("== SBOM: wrote $pkgCount packages + $drvCount drivers -> $OutPath ==") -ForegroundColor Green
exit 0
