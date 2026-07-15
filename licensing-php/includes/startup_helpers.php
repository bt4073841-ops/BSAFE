<?php
/**
 * First-run checks and /recovery/startup diagnostics.
 */
declare(strict_types=1);

function bsafe_check_data_dir_writable(string $dataDir): ?string
{
    $dataDir = rtrim(str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $dataDir), DIRECTORY_SEPARATOR);
    if ($dataDir === '') {
        return 'data_dir is empty in config.php.';
    }
    if (!is_dir($dataDir) && !@mkdir($dataDir, 0755, true)) {
        return 'Cannot create data directory: ' . $dataDir;
    }
    $test = $dataDir . DIRECTORY_SEPARATOR . '.write_test_' . bin2hex(random_bytes(4));
    if (@file_put_contents($test, 'ok', LOCK_EX) === false) {
        return 'Data directory is not writable by PHP. Fix permissions on: ' . $dataDir;
    }
    @unlink($test);
    return null;
}

function bsafe_config_effective_site_url(array $cfg): string
{
    $url = trim((string) ($cfg['site_url'] ?? ''));
    if ($url !== '') {
        return $url;
    }
    if (php_sapi_name() === 'cli') {
        return '';
    }
    require_once __DIR__ . '/request_https.php';
    $host = trim((string) ($_SERVER['HTTP_HOST'] ?? ''));
    if ($host === '' || $host === 'localhost') {
        return '';
    }
    $scheme = bsafe_request_is_https() ? 'https' : 'http';
    return $scheme . '://' . preg_replace('/:\d+$/', '', $host);
}

/** @return array{ok:bool,messages:array<int,string>,dataDir:string,storage:string,credentials:bool} */
function bsafe_startup_self_test(string $appRoot): array
{
    $messages = [];
    $configFile = rtrim(str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $appRoot), DIRECTORY_SEPARATOR)
        . DIRECTORY_SEPARATOR . 'config.php';
    if (!is_file($configFile)) {
        return ['ok' => false, 'messages' => ['config.php is missing. Upload config.php from the install zip (Overwrite package includes it).'], 'dataDir' => '', 'storage' => '', 'credentials' => false];
    }
    $cfg = require $configFile;
    if (!is_array($cfg)) {
        return ['ok' => false, 'messages' => ['config.php must return an array.'], 'dataDir' => '', 'storage' => '', 'credentials' => false];
    }
    $dataDir = $cfg['data_dir'] ?? ($appRoot . DIRECTORY_SEPARATOR . 'lic-data');
    $dataDir = str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $dataDir);
    if (!is_dir($dataDir)) {
        @mkdir($dataDir, 0755, true);
    }
    $dataDir = realpath($dataDir) ?: $dataDir;

    $writableErr = bsafe_check_data_dir_writable($dataDir);
    if ($writableErr !== null) {
        $messages[] = $writableErr;
        return ['ok' => false, 'messages' => $messages, 'dataDir' => $dataDir, 'storage' => '', 'credentials' => false];
    }

    require_once __DIR__ . '/storage_mode.php';
    $useSqlite = bsafe_storage_use_sqlite($cfg, $dataDir);
    $storage = $useSqlite ? 'sqlite' : 'json';

    try {
        if ($useSqlite) {
            require_once $appRoot . DIRECTORY_SEPARATOR . 'includes' . DIRECTORY_SEPARATOR . 'storage_interface.php';
            require_once $appRoot . DIRECTORY_SEPARATOR . 'storage_pdo.php';
            $dbPath = $dataDir . DIRECTORY_SEPARATOR . 'licensing.db';
            $pdo = new PDO('sqlite:' . $dbPath, null, null, [PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION]);
            $pdo->exec('PRAGMA journal_mode=WAL');
            if (!is_file($dbPath)) {
                $schemaPath = $appRoot . DIRECTORY_SEPARATOR . 'schema.sql';
                if (is_file($schemaPath)) {
                    $pdo->exec(file_get_contents($schemaPath) ?: '');
                }
            }
            require_once $appRoot . DIRECTORY_SEPARATOR . 'includes' . DIRECTORY_SEPARATOR . 'sqlite_migrations.php';
            bsafe_sqlite_apply_pending_migrations($pdo, $appRoot);
            $store = new PdoStore($pdo);
        } else {
            require_once $appRoot . DIRECTORY_SEPARATOR . 'includes' . DIRECTORY_SEPARATOR . 'storage_interface.php';
            require_once $appRoot . DIRECTORY_SEPARATOR . 'storage_json.php';
            $store = new JsonStore($dataDir, (int) ($cfg['json_max_records_per_shard'] ?? 1000) ?: 1000);
        }
        require_once __DIR__ . '/bootstrap_admin.php';
        bsafe_bootstrap_site_secrets($store, $cfg);
        bsafe_bootstrap_default_admin($store, $dataDir);
        require_once __DIR__ . '/license_key.php';
        $licKey = bsafe_license_key_status($cfg, $dataDir);
        $messages[] = $licKey['message'];
        if (!$licKey['ok']) {
            return ['ok' => false, 'messages' => $messages, 'dataDir' => $dataDir, 'storage' => $storage, 'credentials' => false];
        }
        $messages[] = 'Storage opened (' . $storage . ').';
        $messages[] = 'Site secrets initialized.';
        $credFile = $dataDir . DIRECTORY_SEPARATOR . 'initial_admin_credentials.txt';
        $hasCreds = is_file($credFile);
        if ($hasCreds) {
            $messages[] = 'Bootstrap admin credentials file exists (admin@bsafesoft.com).';
        } else {
            $messages[] = 'Admin user already exists (no new credentials file).';
        }
        $siteUrl = bsafe_config_effective_site_url($cfg);
        if (trim((string) ($cfg['site_url'] ?? '')) === '' && $siteUrl !== '') {
            $messages[] = 'Tip: set site_url in config.php to ' . $siteUrl;
        }
        return ['ok' => true, 'messages' => $messages, 'dataDir' => $dataDir, 'storage' => $storage, 'credentials' => $hasCreds];
    } catch (Throwable $e) {
        $messages[] = 'Startup failed: ' . $e->getMessage();
        error_log('[BSAFE] recovery startup: ' . $e->getMessage());
        return ['ok' => false, 'messages' => $messages, 'dataDir' => $dataDir, 'storage' => $storage, 'credentials' => false];
    }
}

function bsafe_startup_recovery_http(string $appRoot, string $basePath): void
{
    $result = bsafe_startup_self_test($appRoot);
    header('Content-Type: text/html; charset=utf-8');
    header('X-Robots-Tag: noindex, nofollow');
    http_response_code($result['ok'] ? 200 : 500);
    $esc = static fn(string $s): string => htmlspecialchars($s, ENT_QUOTES, 'UTF-8');
    echo '<!doctype html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">';
    echo '<title>BSAFE startup check</title>';
    echo '<style>body{font-family:system-ui,sans-serif;background:#0b0f19;color:#e5e7eb;margin:0;padding:2rem;line-height:1.5}';
    echo '.box{max-width:42rem;margin:0 auto;background:#151b2b;border:1px solid #2a3348;border-radius:8px;padding:1.25rem 1.5rem}';
    echo '.ok{color:#86efac}.err{color:#fca5a5}code{background:#0b0f19;padding:.15rem .35rem;border-radius:4px}ul{margin:.5rem 0 0 1.1rem}</style></head><body><div class="box">';
    echo '<h1>Startup check</h1>';
    echo $result['ok'] ? '<p class="ok"><strong>OK</strong> — site storage is working.</p>' : '<p class="err"><strong>Failed</strong> — fix the items below, then reload.</p>';
    echo '<ul>';
    foreach ($result['messages'] as $line) {
        echo '<li>' . $esc($line) . '</li>';
    }
    echo '</ul>';
    if ($result['dataDir'] !== '') {
        echo '<p style="font-size:.9rem;margin-top:1rem">Data directory: <code>' . $esc($result['dataDir']) . '</code></p>';
    }
    if ($result['credentials']) {
        echo '<p style="font-size:.9rem">Open <code>initial_admin_credentials.txt</code> in that folder for the admin password, then <a href="' . $esc(($basePath !== '' ? $basePath : '') . '/login') . '">sign in</a>.</p>';
    }
    echo '<p style="font-size:.85rem;margin-top:1rem"><a href="' . $esc(($basePath !== '' ? $basePath : '') . '/login') . '">Go to login</a> &middot; <a href="' . $esc(($basePath !== '' ? $basePath : '') . '/recovery/provision') . '">Full provision check</a> &middot; <a href="' . $esc(($basePath !== '' ? $basePath : '') . '/recovery/auth-check') . '">Auth check</a></p>';
    echo '</div></body></html>';
}

/** One-page fresh install checklist (storage, license key, admin, auth). */
function bsafe_provision_recovery_http(string $appRoot, string $basePath): void
{
    $result = bsafe_startup_self_test($appRoot);
    header('Content-Type: text/html; charset=utf-8');
    header('X-Robots-Tag: noindex, nofollow');
    http_response_code($result['ok'] ? 200 : 500);
    $esc = static fn(string $s): string => htmlspecialchars($s, ENT_QUOTES, 'UTF-8');
    $base = $basePath !== '' ? rtrim($basePath, '/') : '';

    echo '<!doctype html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">';
    echo '<title>BSAFE provision check</title>';
    echo '<style>body{font-family:system-ui,sans-serif;background:#0b0f19;color:#e5e7eb;margin:0;padding:2rem;line-height:1.55}';
    echo '.box{max-width:46rem;margin:0 auto;background:#151b2b;border:1px solid #2a3348;border-radius:8px;padding:1.25rem 1.5rem}';
    echo 'h1{margin-top:0}.ok{color:#86efac}.err{color:#fca5a5}code{background:#0b0f19;padding:.15rem .35rem;border-radius:4px}';
    echo 'ol{margin:.75rem 0 0 1.2rem}li{margin:.35rem 0}a{color:#93c5fd}</style></head><body><div class="box">';
    echo '<h1>Provision check</h1>';
    echo $result['ok']
        ? '<p class="ok"><strong>Core provisioning OK.</strong> Complete the steps below if you have not already.</p>'
        : '<p class="err"><strong>Provisioning incomplete.</strong> Fix the errors below first.</p>';
    echo '<ul>';
    foreach ($result['messages'] as $line) {
        echo '<li>' . $esc($line) . '</li>';
    }
    echo '</ul>';

    if ($result['dataDir'] !== '') {
        echo '<p>Data directory: <code>' . $esc($result['dataDir']) . '</code></p>';
    }

    echo '<h2>Finish setup</h2><ol>';
    echo '<li>Ensure <code>lic-data/</code> is writable (755 or 750).</li>';
    echo '<li>Set admin password: create <code>lic-data/admin-password-reset.on</code> with <code>email=</code>, <code>password=</code>, <code>clear_mfa=1</code>, then open <a href="' . $esc($base . '/recovery/admin-password') . '">/recovery/admin-password</a>.</li>';
    echo '<li>Sign in at <a href="' . $esc($base . '/login') . '">/login</a> (always use <code>www.bsafesoft.com</code>).</li>';
    echo '<li>Confirm session at <a href="' . $esc($base . '/recovery/auth-check') . '">/recovery/auth-check</a> (must show Signed in OK).</li>';
    echo '<li>Remove <code>lic-data/maintenance.on</code> if present (blocks the whole site).</li>';
    echo '</ol>';

    echo '<p style="font-size:.88rem;margin-top:1.5rem">If API calls failed with &quot;not provisioned&quot;, re-upload <code>api.php</code> and <code>includes/license_key.php</code> from the latest zip, then reload this page.</p>';
    echo '</div></body></html>';
}
