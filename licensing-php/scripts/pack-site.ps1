# Build a zip of licensing-php files ready to upload to a web host.

# Usage:

#   .\scripts\pack-site.ps1 -Mode Upgrade

#   .\scripts\pack-site.ps1 -Mode Keep

#   .\scripts\pack-site.ps1 -Mode Overwrite

param(

    [ValidateSet('Overwrite', 'Keep', 'Upgrade')]

    [string]$Mode = 'Upgrade'

)



$ErrorActionPreference = 'Stop'

Add-Type -AssemblyName System.IO.Compression

Add-Type -AssemblyName System.IO.Compression.FileSystem



$Root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)

$DistDir = Join-Path $Root 'dist'

$Stamp = Get-Date -Format 'yyyyMMdd-HHmm'

$ZipName = "bsafe-portal-$($Mode.ToLower())-$Stamp.zip"

$ZipPath = Join-Path $DistDir $ZipName



# Root files required at runtime (verified before zipping)

$RequiredRootFiles = @(

    'index.php', 'api.php', 'router.php', 'admin.php', 'auth.php', 'jwt.php',

    'storage_pdo.php', 'storage_json.php', 'schema.sql', '.htaccess'

)



# Top-level files copied into every package

$IncludeFiles = @(

    'index.php', 'api.php', 'router.php', 'admin.php', 'auth.php', 'jwt.php', 'bsafebugs.php',

    'storage_pdo.php', 'storage_json.php', 'schema.sql', '.htaccess'

)



# Directories to copy recursively (web-safe application code only)

$IncludeDirs = @('includes', 'pages', 'public', 'migrations', 'legal')



$ExcludeFilePatterns = @(

    'config.php', 'config.php.*', 'config.deploy.php', 'config.sample.php',

    '*.bat', '*.ps1', '*.md', 'run-tests.bat', 'pack-site.bat'

)



function Test-ExcludedFile {

    param([string]$RelativePath)

    $base = Split-Path -Leaf $RelativePath

    foreach ($pat in $ExcludeFilePatterns) {

        if ($base -like $pat) { return $true }

    }

    return $false

}



function Test-PackComplete {

    param([string]$TempRoot, [string[]]$ExtraRequired)

    $missing = @()

    foreach ($f in ($RequiredRootFiles + $ExtraRequired)) {

        $p = Join-Path $TempRoot $f

        if (-not (Test-Path $p)) { $missing += $f }

    }

    $requiredIncludes = @(

        'includes\session_jwt.php',

        'includes\bootstrap_admin.php',

        'includes\startup_helpers.php',

        'includes\storage_mode.php',

        'includes\totp.php',

        'includes\qr.php'

    )

    foreach ($f in $requiredIncludes) {

        $p = Join-Path $TempRoot $f

        if (-not (Test-Path $p)) { $missing += ($f -replace '\\', '/') }

    }

    foreach ($d in @('includes', 'pages', 'public', 'migrations', 'legal')) {

        $p = Join-Path $TempRoot $d

        if (-not (Test-Path $p)) { $missing += "$d/" }

    }

    if ($missing.Count -gt 0) {

        throw "Pack verification failed. Missing: $($missing -join ', ')"

    }

}



function Get-GitShortHash {

    try {

        Push-Location $Root

        $h = (git rev-parse --short HEAD 2>$null)

        Pop-Location

        if ($h) { return $h.Trim() }

    } catch { }

    return 'unknown'

}



if (-not (Test-Path $DistDir)) {

    New-Item -ItemType Directory -Path $DistDir | Out-Null

}

if (Test-Path $ZipPath) {

    Remove-Item $ZipPath -Force

}



$GitHash = Get-GitShortHash

$BuildUtc = (Get-Date).ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ssZ')



$DeployTexts = @{

    Overwrite = @"

BSAFE licensing portal - FRESH INSTALL (overwrite)

==================================================



This package is for a new site or a full redeploy where you will configure

settings from scratch.



INCLUDED

  - Application PHP, assets, migrations/, schema.sql

  - config.php (site_url https://bsafesoft.com; edit if your domain differs)



NOT INCLUDED (you create on the server)

  - lic-data/   (database, uploads, logs; keep outside public_html if possible)



STEPS

  1. Back up any existing site if replacing an old install.

  2. Upload and extract this zip into your web root (or subdirectory).

  3. Review config.php site_url if needed (default https://bsafesoft.com).

  4. Ensure lic-data/ is writable (see lic-data/README.txt). PHP creates JSON storage and secrets on first request.

  5. Visit /recovery/startup once (checks lic-data writable, creates admin + secrets).

  6. Open lic-data/initial_admin_credentials.txt for admin@bsafesoft.com password, then sign in at /login.



WARNING: This mode replaces application files. It does NOT include your old

lic-data. Do not delete lic-data on the server unless you intend to wipe customer data.

"@



    Keep = @"

BSAFE licensing portal - CODE UPDATE (keep settings)

====================================================



Upload this over an existing install WITHOUT replacing server-specific files.



PRESERVE ON THE SERVER (do not overwrite)

  - config.php

  - lic-data/  (database, sessions, logs, releases, backups)



INCLUDED

  - Updated PHP, pages, includes, public assets



STEPS

  1. Back up config.php and lic-data/ before extracting.

  2. Upload and extract this zip over the existing site.

  3. When prompted, skip or keep existing config.php and lic-data/.

  4. Clear any opcode cache (PHP-FPM restart or hosting panel) if needed.

  5. Load the site and sign in to confirm.



No database migration is expected in this mode unless you also use Upgrade.

"@



    Upgrade = @"

BSAFE licensing portal - UPGRADE (keep settings, migrate schema)

==============================================================



Use this for version updates that add schema changes (new columns, tables).

Your config.php and lic-data/ stay on the server; data is migrated in place.



PRESERVE ON THE SERVER (do not overwrite)

  - config.php

  - lic-data/  (especially licensing.db and site settings)



INCLUDED

  - Updated application code

  - migrations/*.sql and includes/sqlite_migrations.php

  - schema.sql (reference only; live DB is migrated, not replaced)



STEPS

  1. Back up config.php and lic-data/ (full folder copy).

  2. Upload and extract this zip over the existing site.

  3. Do NOT replace config.php or lic-data/licensing.db from the zip.

  4. Visit any page once (e.g. /login). The app runs pending SQLite migrations

     automatically via includes/sqlite_migrations.php and runtime schema

     helpers (e.g. TOTP columns on user_profiles).

  5. Check Admin > Logs > Application errors if anything fails.

  6. Run smoke tests: sign in, account page, admin panel, checkout if used.



Build: $BuildUtc  Git: $GitHash  Mode: Upgrade

"@

}



$DeployText = $DeployTexts[$Mode]

$LicDataReadme = @"

lic-data/ on the server

=======================



This folder holds runtime data and must be writable by PHP.



Suggested layout (adjust data_dir in config.php):



  lic-data/

    initial_admin_credentials.txt  Created on first request (bootstrap admin password)

    _index.json       JSON storage index (default when storage is null)

    users_*.json      User accounts (JSON mode)

    site_settings_*.json  Site secrets/settings (JSON mode)

    licensing.db      SQLite database (only when storage='sqlite' in config.php)

    releases/         Published installer files (often outside web root)

    downloads/        Public download artifacts (optional)

    maintenance.on    Optional: site-wide maintenance (delete to resume)

    admin-password-reset.on  One-shot admin password reset (see .sample)

    rate_*.json       Rate-limit state

    oops-dump.log     Error diagnostics

    app-errors.log    Application errors



On shared hosting, place lic-data OUTSIDE public_html and point config.php

data_dir to that absolute path.



Permissions: typically 750 or 755 for the directory; not world-readable for

secrets if your host allows tighter ACLs.

"@



$BuildInfo = "BSAFE portal package`nMode: $Mode`nBuilt (UTC): $BuildUtc`nGit: $GitHash`n"



$TempRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("bsafe-pack-" + [guid]::NewGuid().ToString('N'))

New-Item -ItemType Directory -Path $TempRoot | Out-Null



try {

    foreach ($f in $IncludeFiles) {

        $src = Join-Path $Root $f

        if (-not (Test-Path $src)) {

            throw "Source file missing from repo: $f"

        }

        $dest = Join-Path $TempRoot $f

        $destDir = Split-Path -Parent $dest

        if (-not (Test-Path $destDir)) { New-Item -ItemType Directory -Path $destDir -Force | Out-Null }

        Copy-Item $src $dest -Force

    }



    foreach ($dir in $IncludeDirs) {

        $srcDir = Join-Path $Root $dir
        if (-not (Test-Path $srcDir)) { continue }

        Get-ChildItem -Path $srcDir -Recurse -File | ForEach-Object {

            $rel = $_.FullName.Substring($Root.Length + 1) -replace '\\', '/'

            if (Test-ExcludedFile $rel) { return }

            $dest = Join-Path $TempRoot ($_.FullName.Substring($Root.Length + 1))

            $destParent = Split-Path -Parent $dest

            if (-not (Test-Path $destParent)) { New-Item -ItemType Directory -Path $destParent -Force | Out-Null }

            Copy-Item $_.FullName $dest -Force

        }

    }



    $extraRequired = @()

    if ($Mode -eq 'Overwrite') {

        $deployConfig = Join-Path $Root 'config.deploy.php'

        if (-not (Test-Path $deployConfig)) {

            throw 'config.deploy.php missing (needed for Overwrite config.php)'

        }

        Copy-Item $deployConfig (Join-Path $TempRoot 'config.php') -Force

        $extraRequired += 'config.php'

    }



    Test-PackComplete -TempRoot $TempRoot -ExtraRequired $extraRequired



    Set-Content -Path (Join-Path $TempRoot 'DEPLOY.txt') -Value $DeployText -Encoding UTF8

    Set-Content -Path (Join-Path $TempRoot 'BUILD_INFO.txt') -Value $BuildInfo -Encoding UTF8



    if ($Mode -eq 'Overwrite') {

        $ld = Join-Path $TempRoot 'lic-data'

        New-Item -ItemType Directory -Path $ld -Force | Out-Null

        Set-Content -Path (Join-Path $ld 'README.txt') -Value $LicDataReadme -Encoding UTF8

        $sampleReset = @'

# Emergency admin password reset (one-shot).

# 1. Rename this file to admin-password-reset.on (remove .sample)

# 2. Set email and password below

# 3. Upload to lic-data/ via FTP or file manager

# 4. Visit your site once (e.g. /login). The .on file is deleted automatically.

# 5. Sign in with the password below. MFA is cleared by default (clear_mfa=1).



email=admin@bsafesoft.com

password=ReplaceWithAStrongPassword123!

clear_mfa=1

'@

        Set-Content -Path (Join-Path $ld 'admin-password-reset.on.sample') -Value $sampleReset -Encoding UTF8

    }



    [System.IO.Compression.ZipFile]::CreateFromDirectory($TempRoot, $ZipPath, [System.IO.Compression.CompressionLevel]::Optimal, $false)



    $sizeKb = [math]::Round((Get-Item $ZipPath).Length / 1KB, 1)

    Write-Host ""

    Write-Host "Created: $ZipPath ($sizeKb KB)" -ForegroundColor Green

    Write-Host "Mode:    $Mode"

    Write-Host "Verified: jwt.php, config.php (overwrite only), includes/, pages/, public/"

    Write-Host ""

    Write-Host "Upload this zip to your host and extract per DEPLOY.txt inside the archive."

}

finally {

    if (Test-Path $TempRoot) {

        Remove-Item $TempRoot -Recurse -Force -ErrorAction SilentlyContinue

    }

}


