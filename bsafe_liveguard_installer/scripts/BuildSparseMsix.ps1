param(
    [Parameter(Mandatory = $true)][string]$SparseDir,
    [Parameter(Mandatory = $true)][string]$ShellDll
)

$ErrorActionPreference = 'Stop'
$SparseDir = $SparseDir.TrimEnd('\', '/')
$assets = Join-Path $SparseDir 'Assets'
$logo = Join-Path $assets 'Logo.png'
$manifest = Join-Path $SparseDir 'AppxManifest.xml'
$msix = Join-Path $SparseDir 'BSAFE.LiveGuard.Shell.msix'
$cer = Join-Path $SparseDir 'BSAFE.LiveGuard.Shell.cer'
$subject = 'CN=BSAFE LiveGuard Shell Publisher'

if (-not (Test-Path $ShellDll)) { throw "Shell DLL not found: $ShellDll" }
if (-not (Test-Path $assets)) { New-Item -ItemType Directory -Path $assets -Force | Out-Null }
if (-not (Test-Path $logo)) {
    Add-Type -AssemblyName System.Drawing
    $b = New-Object System.Drawing.Bitmap 44, 44
    $g = [System.Drawing.Graphics]::FromImage($b)
    $g.Clear([System.Drawing.Color]::FromArgb(255, 11, 18, 24))
    $g.Dispose()
    $b.Save($logo, [System.Drawing.Imaging.ImageFormat]::Png)
    $b.Dispose()
}
if (-not (Test-Path $manifest)) { throw "Missing AppxManifest.xml at $manifest" }

function Find-SdkTool([string]$Name) {
    $pf86 = (Get-Item 'Env:ProgramFiles(x86)').Value
    $kitsRoot = Join-Path $pf86 'Windows Kits\10\bin'
    if (Test-Path $kitsRoot) {
        foreach ($dir in (Get-ChildItem $kitsRoot -Directory -ErrorAction SilentlyContinue | Sort-Object Name -Descending)) {
            $p = Join-Path $dir.FullName "x64\$Name"
            if (Test-Path $p) { return $p }
        }
    }
    $ack = Join-Path $pf86 "Windows Kits\10\App Certification Kit\$Name"
    if (Test-Path $ack) { return $ack }
    return $null
}

$makeappx = Find-SdkTool 'makeappx.exe'
$signtool = Find-SdkTool 'signtool.exe'
if (-not $makeappx) { throw 'makeappx.exe not found. Install the Windows SDK.' }
if (-not $signtool) { throw 'signtool.exe not found. Install the Windows SDK.' }

# Build-machine cert (CurrentUser\My so CI/dev builds do not require elevation).
# Prefer an already-exportable cert; older machines may have a non-exportable
# subject match that breaks Export-PfxCertificate.
# GitHub-hosted runners sometimes start PowerShell without the Cert: PSDrive
# until PKI is imported (New-SelfSignedCertificate then fails with
# "Cannot find drive. A drive with the name 'Cert' does not exist.").
Import-Module PKI -ErrorAction Stop
if (-not (Get-PSDrive -Name Cert -ErrorAction SilentlyContinue)) {
    throw "Cert: PSDrive is unavailable after Import-Module PKI. Cannot create/sign sparse MSIX."
}
$certStore = 'Cert:\CurrentUser\My'
function Test-CertPfxExportable([System.Security.Cryptography.X509Certificates.X509Certificate2]$Candidate) {
  $probe = Join-Path $env:TEMP ('bsafe-lg-probe-' + [guid]::NewGuid().ToString('N') + '.pfx')
  $probePass = ConvertTo-SecureString -String ('probe-' + [guid]::NewGuid().ToString('N') + 'Aa1!') -Force -AsPlainText
  try {
    Export-PfxCertificate -Cert $Candidate -FilePath $probe -Password $probePass | Out-Null
    return $true
  } catch {
    return $false
  } finally {
    Remove-Item -LiteralPath $probe -Force -ErrorAction SilentlyContinue
  }
}
$cert = Get-ChildItem $certStore -ErrorAction SilentlyContinue |
    Where-Object { $_.Subject -eq $subject -and $_.HasPrivateKey } |
    Sort-Object NotBefore -Descending |
    Where-Object { Test-CertPfxExportable $_ } |
    Select-Object -First 1
if (-not $cert) {
    Write-Output "Creating build-time publisher cert: $subject"
    $cert = New-SelfSignedCertificate `
        -Type CodeSigningCert `
        -Subject $subject `
        -CertStoreLocation $certStore `
        -HashAlgorithm SHA256 `
        -KeyExportPolicy Exportable `
        -NotAfter (Get-Date).AddYears(10)
}

$pfxPassPlain = [guid]::NewGuid().ToString('N') + 'Aa1!'
$pfxPass = ConvertTo-SecureString -String $pfxPassPlain -Force -AsPlainText
$pfx = Join-Path $env:TEMP ('bsafe-lg-publisher-' + [guid]::NewGuid().ToString('N') + '.pfx')
try {
    Export-PfxCertificate -Cert $cert -FilePath $pfx -Password $pfxPass | Out-Null
    Export-Certificate -Cert $cert -FilePath $cer -Type CERT | Out-Null

    Write-Output "Signing shell DLL: $ShellDll"
    & $signtool sign /fd SHA256 /f $pfx /p $pfxPassPlain /td SHA256 $ShellDll
    if ($LASTEXITCODE -ne 0) { throw "signtool failed signing DLL ($LASTEXITCODE)" }

    $stage = Join-Path $env:TEMP ('bsafe-lg-sparse-' + [guid]::NewGuid().ToString('N'))
    $stageAssets = Join-Path $stage 'Assets'
    New-Item -ItemType Directory -Path $stageAssets -Force | Out-Null
    Copy-Item -LiteralPath $manifest -Destination (Join-Path $stage 'AppxManifest.xml') -Force
    Copy-Item -LiteralPath $logo -Destination (Join-Path $stageAssets 'Logo.png') -Force

    $tmpMsix = Join-Path $env:TEMP ('BSAFE.LiveGuard.Shell.' + [guid]::NewGuid().ToString('N') + '.msix')
    try {
        & $makeappx pack /d $stage /p $tmpMsix /nv /o
        if ($LASTEXITCODE -ne 0 -or -not (Test-Path $tmpMsix)) {
            throw "makeappx failed with exit code $LASTEXITCODE"
        }

        Write-Output "Signing sparse MSIX"
        & $signtool sign /fd SHA256 /f $pfx /p $pfxPassPlain /td SHA256 $tmpMsix
        if ($LASTEXITCODE -ne 0) { throw "signtool failed signing MSIX ($LASTEXITCODE)" }

        if (Test-Path $msix) { Remove-Item -LiteralPath $msix -Force -ErrorAction SilentlyContinue }
        Move-Item -LiteralPath $tmpMsix -Destination $msix -Force
    } finally {
        Remove-Item -LiteralPath $stage -Recurse -Force -ErrorAction SilentlyContinue
        Remove-Item -LiteralPath $tmpMsix -Force -ErrorAction SilentlyContinue
    }
} finally {
    Remove-Item -LiteralPath $pfx -Force -ErrorAction SilentlyContinue
}

Write-Output "Packed+signed sparse MSIX: $msix"
Write-Output "Publisher CER: $cer"
