<?php
/**
 * Build a clean lic-data folder from a backup: keep site settings (Stripe, SMTP,
 * auth secrets) but drop blocklists, rate-limit files, and customer accounts.
 *
 * Usage (from licensing-php directory):
 *   php scripts/prepare-lic-data-clean.php --backup=C:\path\to\backup\lic-data --output=C:\path\to\lic-data-clean
 *
 * Then upload fresh code + config.php + the cleaned lic-data folder.
 * On the server, set a new admin password (either method):
 *   php admin.php create-admin --email admin@bsafesoft.com --password "YourNewPassword"
 *   OR upload lic-data/admin-password-reset.on (see admin-password-reset.on.sample) and visit /login once.
 */
declare(strict_types=1);

if (php_sapi_name() !== 'cli') {
    fwrite(STDERR, "Run from CLI only.\n");
    exit(1);
}

$backup = '';
$output = '';
$keepReleases = true;
$adminEmail = 'admin@bsafesoft.com';

for ($i = 1; $i < $argc; $i++) {
    if (str_starts_with($argv[$i], '--backup=')) {
        $backup = substr($argv[$i], 9);
    } elseif (str_starts_with($argv[$i], '--output=')) {
        $output = substr($argv[$i], 9);
    } elseif ($argv[$i] === '--no-releases') {
        $keepReleases = false;
    } elseif (str_starts_with($argv[$i], '--admin-email=')) {
        $adminEmail = strtolower(trim(substr($argv[$i], 14)));
    } elseif ($argv[$i] === '--help' || $argv[$i] === '-h') {
        fwrite(STDOUT, "Usage: php prepare-lic-data-clean.php --backup=DIR --output=DIR [--no-releases] [--admin-email=admin@bsafesoft.com]\n");
        exit(0);
    }
}

if ($backup === '' || $output === '') {
    fwrite(STDERR, "Required: --backup=DIR --output=DIR\n");
    exit(1);
}

$backup = rtrim(str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $backup), DIRECTORY_SEPARATOR);
$output = rtrim(str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $output), DIRECTORY_SEPARATOR);

if (!is_dir($backup)) {
    fwrite(STDERR, "Backup directory not found: {$backup}\n");
    exit(1);
}

$dbSrc = $backup . DIRECTORY_SEPARATOR . 'licensing.db';
if (!is_file($dbSrc)) {
    fwrite(STDERR, "No licensing.db in backup (expected at {$dbSrc}).\n");
    exit(1);
}

if (is_dir($output)) {
    fwrite(STDERR, "Output directory already exists: {$output}\nRemove it first or choose another path.\n");
    exit(1);
}
mkdir($output, 0755, true);

$dbDst = $output . DIRECTORY_SEPARATOR . 'licensing.db';
if (!copy($dbSrc, $dbDst)) {
    fwrite(STDERR, "Could not copy licensing.db\n");
    exit(1);
}

try {
    $pdo = new PDO('sqlite:' . $dbDst, null, null, [PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION]);
    $pdo->exec('PRAGMA journal_mode=WAL');

    // Customer / account data (not site_settings).
    foreach ([
        'activations', 'machine_inventory', 'payments', 'licenses',
        'external_identities', 'signup_pending', 'email_challenges',
        'renewal_reminders', 'alerts', 'manager_connection_tokens',
        'update_events', 'trial_used_emails',
    ] as $table) {
        try {
            $pdo->exec("DELETE FROM {$table}");
        } catch (PDOException $e) {
            /* table may not exist on very old backups */
        }
    }

    // Activity / audit (optional clean slate).
    foreach (['activity_log', 'audit_log'] as $table) {
        try {
            $pdo->exec("DELETE FROM {$table}");
        } catch (PDOException $e) {
        }
    }

    // Users: keep only the admin account (by email); drop everyone else.
    $st = $pdo->prepare('SELECT id FROM users WHERE lower(email) = lower(?) LIMIT 1');
    $st->execute([$adminEmail]);
    $adminRow = $st->fetch(PDO::FETCH_ASSOC);
    $adminId = is_array($adminRow) ? (string) ($adminRow['id'] ?? '') : '';

    if ($adminId !== '') {
        $pdo->exec('DELETE FROM users WHERE id != ' . $pdo->quote($adminId));
        $pdo->exec('DELETE FROM user_profiles WHERE user_id != ' . $pdo->quote($adminId));
        $pdo->exec('DELETE FROM admin_users WHERE user_id != ' . $pdo->quote($adminId));
        // Ensure admin flag exists.
        $pdo->prepare('INSERT OR IGNORE INTO admin_users(user_id, granted_at) VALUES (?, datetime(\'now\'))')
            ->execute([$adminId]);
    } else {
        // No admin user in backup; wipe accounts. Fresh bootstrap on first API hit.
        $pdo->exec('DELETE FROM admin_users');
        $pdo->exec('DELETE FROM user_profiles');
        $pdo->exec('DELETE FROM users');
        fwrite(STDOUT, "Note: {$adminEmail} was not in the backup. The site will create it on first load, or use create-admin on the server.\n");
    }

    // Sessions table if present.
    try {
        $pdo->exec('DELETE FROM sessions');
    } catch (PDOException $e) {
    }

    $pdo->exec('VACUUM');
} catch (PDOException $e) {
    fwrite(STDERR, 'Database cleanup failed: ' . $e->getMessage() . "\n");
    exit(1);
}

// Empty blocklist (do not restore blocked IPs/emails).
blocklist_write($output, ['ips' => [], 'emails' => []]);
@file_put_contents($output . DIRECTORY_SEPARATOR . 'blocklist_warnings.json', json_encode(['warnings' => []], JSON_PRETTY_PRINT));

// Optional: copy release/download trees (installers), skip logs and rate-limit state.
if ($keepReleases) {
    foreach (['releases', 'downloads'] as $subdir) {
        $src = $backup . DIRECTORY_SEPARATOR . $subdir;
        if (is_dir($src)) {
            copy_tree($src, $output . DIRECTORY_SEPARATOR . $subdir);
            fwrite(STDOUT, "Copied {$subdir}/\n");
        }
    }
}

// Skip: blocklist.json (from backup), rate_*.json, oops-dump.log, app-errors.log, initial_admin_credentials.txt

fwrite(STDOUT, "\nClean lic-data ready at:\n  {$output}\n\n");
fwrite(STDOUT, "Next steps:\n");
fwrite(STDOUT, "  1. pack-site.bat overwrite  (or upgrade)\n");
fwrite(STDOUT, "  2. Upload fresh PHP zip to hosting\n");
fwrite(STDOUT, "  3. Upload config.php\n");
fwrite(STDOUT, "  4. Upload this cleaned lic-data folder to data_dir in config.php\n");
fwrite(STDOUT, "  5. Set admin password: php admin.php create-admin ... OR upload admin-password-reset.on and visit /login\n");
fwrite(STDOUT, "  6. Sign in at /login\n\n");

function blocklist_write(string $dataDir, array $data): void {
    $file = $dataDir . DIRECTORY_SEPARATOR . 'blocklist.json';
    file_put_contents($file, json_encode([
        'ips' => $data['ips'] ?? [],
        'emails' => $data['emails'] ?? [],
    ], JSON_PRETTY_PRINT | JSON_UNESCAPED_SLASHES));
}

function copy_tree(string $src, string $dst): void {
    if (!is_dir($dst)) {
        mkdir($dst, 0755, true);
    }
    $it = new RecursiveIteratorIterator(
        new RecursiveDirectoryIterator($src, RecursiveDirectoryIterator::SKIP_DOTS),
        RecursiveIteratorIterator::SELF_FIRST
    );
    foreach ($it as $item) {
        $target = $dst . DIRECTORY_SEPARATOR . $it->getSubPathName();
        if ($item->isDir()) {
            if (!is_dir($target)) {
                mkdir($target, 0755, true);
            }
        } else {
            $parent = dirname($target);
            if (!is_dir($parent)) {
                mkdir($parent, 0755, true);
            }
            copy($item->getPathname(), $target);
        }
    }
}
