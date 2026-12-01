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

# Build-machine publisher material for sparse MSIX + shell DLL.
# Do NOT use ConvertTo-SecureString / Export-PfxCertificate / Cert: PSDrive:
# GitHub-hosted Windows runners often fail to autoload
# Microsoft.PowerShell.Security or PKI under `powershell -NoProfile`, and
# Cert: may be missing even after Import-Module PKI. Mint via .NET
# CertificateRequest and export PFX/CER with a plain string password that
# signtool consumes directly.
$pfxPassPlain = [guid]::NewGuid().ToString('N') + 'Aa1!'
$pfx = Join-Path $env:TEMP ('bsafe-lg-publisher-' + [guid]::NewGuid().ToString('N') + '.pfx')

function New-PublisherArtifactsViaDotNet(
    [string]$SubjectName,
    [string]$PfxPath,
    [string]$PfxPasswordPlain,
    [string]$CerPath
) {
    # CertificateRequest: .NET Framework 4.7.2+ / .NET Core 2.0+.
    # Windows PowerShell 5.1 on GHA windows-latest satisfies this.
    $rsa = [System.Security.Cryptography.RSA]::Create(2048)
    try {
        $req = New-Object System.Security.Cryptography.X509Certificates.CertificateRequest(
            $SubjectName,
            $rsa,
            [System.Security.Cryptography.HashAlgorithmName]::SHA256,
            [System.Security.Cryptography.RSASignaturePadding]::Pkcs1
        )
        $req.CertificateExtensions.Add(
            (New-Object System.Security.Cryptography.X509Certificates.X509BasicConstraintsExtension($false, $false, 0, $true))
        )
        $req.CertificateExtensions.Add(
            (New-Object System.Security.Cryptography.X509Certificates.X509KeyUsageExtension(
                [System.Security.Cryptography.X509Certificates.X509KeyUsageFlags]::DigitalSignature,
                $true))
        )
        $oids = New-Object System.Security.Cryptography.OidCollection
        [void]$oids.Add((New-Object System.Security.Cryptography.Oid('1.3.6.1.5.5.7.3.3', 'Code Signing')))
        $req.CertificateExtensions.Add(
            (New-Object System.Security.Cryptography.X509Certificates.X509EnhancedKeyUsageExtension($oids, $false))
        )
        $req.CertificateExtensions.Add(
            (New-Object System.Security.Cryptography.X509Certificates.X509SubjectKeyIdentifierExtension($req.PublicKey, $false))
        )

        $notBefore = [datetime]::UtcNow.AddDays(-1)
        $notAfter = [datetime]::UtcNow.AddYears(10)
        $cert = $req.CreateSelfSigned($notBefore, $notAfter)
        try {
            $pfxBytes = $cert.Export(
                [System.Security.Cryptography.X509Certificates.X509ContentType]::Pfx,
                $PfxPasswordPlain
            )
            [System.IO.File]::WriteAllBytes($PfxPath, $pfxBytes)
            $cerBytes = $cert.Export(
                [System.Security.Cryptography.X509Certificates.X509ContentType]::Cert
            )
            [System.IO.File]::WriteAllBytes($CerPath, $cerBytes)
        } finally {
            $cert.Dispose()
        }
    } finally {
        $rsa.Dispose()
    }
}

Write-Output "Creating build-time publisher cert via CertificateRequest: $subject"
New-PublisherArtifactsViaDotNet -SubjectName $subject -PfxPath $pfx -PfxPasswordPlain $pfxPassPlain -CerPath $cer

if (-not (Test-Path -LiteralPath $pfx)) { throw "Publisher PFX was not created at $pfx" }
if (-not (Test-Path -LiteralPath $cer)) { throw "Publisher CER was not created at $cer" }

try {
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
