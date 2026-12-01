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

$pfxPassPlain = [guid]::NewGuid().ToString('N') + 'Aa1!'
$pfxPass = ConvertTo-SecureString -String $pfxPassPlain -Force -AsPlainText
$pfx = Join-Path $env:TEMP ('bsafe-lg-publisher-' + [guid]::NewGuid().ToString('N') + '.pfx')

# Build-machine code-signing material for sparse MSIX + shell DLL.
# Prefer reusing an exportable CurrentUser\My cert when the Cert: PSDrive
# works. GitHub-hosted runners often have Import-Module PKI succeed while
# Cert: stays unavailable; New-SelfSignedCertificate then fails. In that
# case (or when no reusable cert exists) mint via .NET CertificateRequest
# and export PFX/CER with no certificate store dependency.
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

function Export-ExistingPublisherArtifacts(
    [System.Security.Cryptography.X509Certificates.X509Certificate2]$Cert,
    [string]$PfxPath,
    [securestring]$PfxPassword,
    [string]$CerPath
) {
    Export-PfxCertificate -Cert $Cert -FilePath $PfxPath -Password $PfxPassword | Out-Null
    Export-Certificate -Cert $Cert -FilePath $CerPath -Type CERT | Out-Null
}

function New-PublisherArtifactsViaDotNet(
    [string]$SubjectName,
    [string]$PfxPath,
    [string]$PfxPasswordPlain,
    [string]$CerPath
) {
    # CertificateRequest needs .NET Framework 4.7.2+ / .NET Core 2.0+.
    # Windows PowerShell 5.1 on GHA windows-latest satisfies this.
    # Avoid Cert:\ / New-SelfSignedCertificate entirely so CI works when the
    # Certificate PSDrive is missing after Import-Module PKI.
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

$usedStoreCert = $false
Import-Module PKI -ErrorAction SilentlyContinue | Out-Null
$certDrive = Get-PSDrive -Name Cert -ErrorAction SilentlyContinue
if (-not $certDrive) {
    # Some hosts need an explicit remount after PKI import.
    try {
        New-PSDrive -Name Cert -PSProvider Certificate -Root '\' -ErrorAction Stop | Out-Null
        $certDrive = Get-PSDrive -Name Cert -ErrorAction SilentlyContinue
    } catch {
        $certDrive = $null
    }
}

if ($certDrive) {
    $certStore = 'Cert:\CurrentUser\My'
    $cert = Get-ChildItem $certStore -ErrorAction SilentlyContinue |
        Where-Object { $_.Subject -eq $subject -and $_.HasPrivateKey } |
        Sort-Object NotBefore -Descending |
        Where-Object { Test-CertPfxExportable $_ } |
        Select-Object -First 1
    if ($cert) {
        Write-Output "Reusing exportable publisher cert from $certStore"
        Export-ExistingPublisherArtifacts -Cert $cert -PfxPath $pfx -PfxPassword $pfxPass -CerPath $cer
        $usedStoreCert = $true
    } else {
        try {
            Write-Output "Creating build-time publisher cert in $certStore"
            $cert = New-SelfSignedCertificate `
                -Type CodeSigningCert `
                -Subject $subject `
                -CertStoreLocation $certStore `
                -HashAlgorithm SHA256 `
                -KeyExportPolicy Exportable `
                -NotAfter (Get-Date).AddYears(10)
            Export-ExistingPublisherArtifacts -Cert $cert -PfxPath $pfx -PfxPassword $pfxPass -CerPath $cer
            $usedStoreCert = $true
        } catch {
            Write-Warning ("Store-based publisher cert failed ({0}); falling back to .NET CertificateRequest." -f $_.Exception.Message)
        }
    }
} else {
    Write-Output 'Cert: PSDrive unavailable; minting publisher cert via .NET CertificateRequest (no store).'
}

if (-not $usedStoreCert) {
    Write-Output "Creating build-time publisher cert via CertificateRequest: $subject"
    New-PublisherArtifactsViaDotNet -SubjectName $subject -PfxPath $pfx -PfxPasswordPlain $pfxPassPlain -CerPath $cer
}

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
