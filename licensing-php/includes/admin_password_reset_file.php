<?php
/**
 * Emergency admin password reset via lic-data/admin-password-reset.on (FTP / file manager).
 * One-shot: file is removed on first processing attempt (success or failure).
 */
declare(strict_types=1);

function bsafe_admin_password_reset_candidate_names(): array
{
    return ['admin-password-reset.on', 'admin-password-reset.txt'];
}

function bsafe_admin_password_reset_find_file(string $dataDir): ?string
{
    $dataDir = rtrim(str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $dataDir), DIRECTORY_SEPARATOR);
    foreach (bsafe_admin_password_reset_candidate_names() as $name) {
        $path = $dataDir . DIRECTORY_SEPARATOR . $name;
        if (is_file($path) && is_readable($path)) {
            return $path;
        }
    }
    return null;
}

function bsafe_admin_password_reset_file_path(string $dataDir): string
{
    $found = bsafe_admin_password_reset_find_file($dataDir);
    if ($found !== null) {
        return $found;
    }
    return rtrim(str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $dataDir), DIRECTORY_SEPARATOR)
        . DIRECTORY_SEPARATOR . 'admin-password-reset.on';
}

function bsafe_admin_password_reset_ok_path(string $dataDir): string
{
    return rtrim(str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $dataDir), DIRECTORY_SEPARATOR)
        . DIRECTORY_SEPARATOR . 'admin-password-reset.ok';
}

function bsafe_admin_password_reset_failed_path(string $dataDir): string
{
    return rtrim(str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $dataDir), DIRECTORY_SEPARATOR)
        . DIRECTORY_SEPARATOR . 'admin-password-reset.failed';
}

function bsafe_admin_password_reset_pending(string $dataDir): bool
{
    return bsafe_admin_password_reset_find_file($dataDir) !== null;
}

/**
 * Bootstrap store for recovery (SQLite or JSON). Does not run config_validate_production.
 *
 * @return array{store:object,dataDir:string,cfg:array}|null
 */
function bsafe_admin_password_reset_bootstrap(string $appRoot): ?array
{
    $configFile = rtrim(str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $appRoot), DIRECTORY_SEPARATOR)
        . DIRECTORY_SEPARATOR . 'config.php';
    if (!is_file($configFile)) {
        return null;
    }
    $cfg = require $configFile;
    if (!is_array($cfg)) {
        return null;
    }

    $dataDir = $cfg['data_dir'] ?? ($appRoot . DIRECTORY_SEPARATOR . 'lic-data');
    $dataDir = str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $dataDir);
    if (!is_dir($dataDir)) {
        @mkdir($dataDir, 0755, true);
    }
    $dataDir = realpath($dataDir) ?: $dataDir;

    require_once $appRoot . DIRECTORY_SEPARATOR . 'includes' . DIRECTORY_SEPARATOR . 'storage_mode.php';
    $useJson = !bsafe_storage_use_sqlite($cfg, $dataDir);
    if ($useJson) {
        require_once $appRoot . DIRECTORY_SEPARATOR . 'includes' . DIRECTORY_SEPARATOR . 'storage_interface.php';
        require_once $appRoot . DIRECTORY_SEPARATOR . 'storage_json.php';
        $store = new JsonStore($dataDir, (int) ($cfg['json_max_records_per_shard'] ?? 1000) ?: 1000);
    } else {
        require_once $appRoot . DIRECTORY_SEPARATOR . 'includes' . DIRECTORY_SEPARATOR . 'storage_interface.php';
        require_once $appRoot . DIRECTORY_SEPARATOR . 'storage_pdo.php';
        $dbPath = $dataDir . DIRECTORY_SEPARATOR . 'licensing.db';
        $schemaPath = $appRoot . DIRECTORY_SEPARATOR . 'schema.sql';
        $initDb = !is_file($dbPath) && is_file($schemaPath);
        try {
            $pdo = new PDO('sqlite:' . $dbPath, null, null, [PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION]);
            $pdo->exec('PRAGMA journal_mode=WAL');
        } catch (PDOException $e) {
            return null;
        }
        if ($initDb) {
            $pdo->exec(file_get_contents($schemaPath) ?: '');
            $pdo->exec("INSERT OR IGNORE INTO schema_version(version, applied_at) VALUES(8, datetime('now'))");
        }
        require_once $appRoot . DIRECTORY_SEPARATOR . 'includes' . DIRECTORY_SEPARATOR . 'sqlite_migrations.php';
        bsafe_sqlite_apply_pending_migrations($pdo, $appRoot);
        $store = new PdoStore($pdo);
    }

    return ['store' => $store, 'dataDir' => $dataDir, 'cfg' => $cfg];
}

/**
 * Process reset file if present. Safe to call multiple times per request.
 *
 * @return array{ok:true,email:string,created:bool}|array{ok:false,error:string}|null
 */
function bsafe_admin_password_reset_attempt(string $appRoot): ?array
{
    static $ran = false;
    static $result = null;
    if ($ran) {
        return $result;
    }
    $ran = true;

    $boot = bsafe_admin_password_reset_bootstrap($appRoot);
    if ($boot === null) {
        return null;
    }
    $result = bsafe_process_admin_password_reset_file(
        $boot['store'],
        $boot['dataDir'],
        $boot['cfg']['password_rules'] ?? null
    );
    if ($result !== null) {
        $GLOBALS['bsafe_store'] = $boot['store'];
        $GLOBALS['bsafe_data_dir'] = $boot['dataDir'];
        $GLOBALS['bsafe_admin_reset_last_result'] = $result;
    }
    return $result;
}

/**
 * @return array{ok:true,email:string,created:bool}|array{ok:false,error:string}|null null if no file
 */
function bsafe_process_admin_password_reset_file(object $store, string $dataDir, ?array $passwordRules = null): ?array
{
    $file = bsafe_admin_password_reset_find_file($dataDir);
    if ($file === null) {
        return null;
    }

    $raw = @file_get_contents($file);
    bsafe_admin_password_reset_remove_file($file);
    @unlink(bsafe_admin_password_reset_ok_path($dataDir));
    @unlink(bsafe_admin_password_reset_failed_path($dataDir));

    if ($raw === false || strlen($raw) > 4096) {
        $err = 'Reset file missing, unreadable, or too large (max 4 KB).';
        bsafe_admin_password_reset_write_failed($dataDir, $err);
        return ['ok' => false, 'error' => $err];
    }

    if (strncmp($raw, "\xEF\xBB\xBF", 3) === 0) {
        $raw = substr($raw, 3);
    }

    $parsed = bsafe_admin_password_reset_parse($raw);
    $email = $parsed['email'];
    $password = $parsed['password'];
    $clearMfa = $parsed['clear_mfa'];

    if ($password === '') {
        $err = 'No password= line found. Use: password=YourNewPassword123!';
        bsafe_admin_password_reset_write_failed($dataDir, $err);
        return ['ok' => false, 'error' => $err];
    }

    require_once __DIR__ . '/validation.php';
    $emailValid = validation_email($email);
    if ($emailValid === null) {
        $err = 'Invalid email in reset file.';
        bsafe_admin_password_reset_write_failed($dataDir, $err);
        return ['ok' => false, 'error' => $err];
    }
    $email = $emailValid;

    $pwCheck = bsafe_admin_password_reset_validate_password($password);
    if (!$pwCheck['ok']) {
        $err = 'Password rejected: ' . ($pwCheck['error'] ?? 'too weak.');
        bsafe_admin_password_reset_write_failed($dataDir, $err);
        return ['ok' => false, 'error' => $err];
    }

    require_once dirname(__DIR__) . '/auth.php';
    $hash = auth_hash_password($password);
    $now = gmdate('Y-m-d\TH:i:s\Z');
    $created = false;

    try {
        $user = $store->findUserByEmail($email);
        if (!$user) {
            $uid = 'usr-' . auth_generate_license_key();
            $store->createUser($uid, $email, $hash, $now, 'Admin', 'BSAFE');
            $created = true;
        } else {
            $uid = (string) ($user['id'] ?? '');
            if ($uid === '') {
                throw new RuntimeException('User record has no id.');
            }
            $store->updateUserPassword($uid, $hash);
            if (method_exists($store, 'upsertUserProfile')) {
                $store->upsertUserProfile($uid, 'Admin', 'BSAFE', $now);
            }
        }

        if (method_exists($store, 'grantAdmin')) {
            $store->grantAdmin($uid, $now);
        }
        if (method_exists($store, 'setUserMustChangePassword')) {
            $store->setUserMustChangePassword($uid, false, $now);
        }
        if ($clearMfa) {
            if (method_exists($store, 'setUserMfaEnabled')) {
                $store->setUserMfaEnabled($uid, false, $now);
            }
            if (method_exists($store, 'disableUserTotp')) {
                $store->disableUserTotp($uid, $now);
            }
        }

        if (method_exists($store, 'addAuditEvent')) {
            $store->addAuditEvent('admin.password_reset_file', json_encode([
                'email' => $email,
                'userId' => $uid,
                'created' => $created,
                'clearMfa' => $clearMfa,
                'ip' => $_SERVER['REMOTE_ADDR'] ?? '?',
            ]), $now);
        }

        if (function_exists('bsafe_cleanup_initial_admin_credentials_file')) {
            bsafe_cleanup_initial_admin_credentials_file($store, $uid, $dataDir);
        } else {
            $credFile = rtrim(str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $dataDir), DIRECTORY_SEPARATOR)
                . DIRECTORY_SEPARATOR . 'initial_admin_credentials.txt';
            if (strtolower($email) === 'admin@bsafesoft.com' && is_file($credFile)) {
                @unlink($credFile);
            }
        }

        require_once __DIR__ . '/session_handler.php';
        bsafe_session_purge_all($store, $dataDir);

        require_once __DIR__ . '/blocklist.php';
        blocklist_remove_email($dataDir, $email);
        require_once __DIR__ . '/rate_limit_unblock.php';
        rate_limit_unblock_by_email($dataDir, $store, $email);
        $clientIp = trim((string) ($_SERVER['REMOTE_ADDR'] ?? ''));
        if ($clientIp !== '') {
            blocklist_remove_ip($dataDir, $clientIp);
            rate_limit_unblock_by_ip($dataDir, $clientIp);
        }
        if (method_exists($store, 'upsertSiteSetting')) {
            $store->upsertSiteSetting('user_token_cutoff_' . $uid, '0', $now);
        }

        bsafe_admin_password_reset_write_ok($dataDir, $email, $now);
        error_log("BSAFE: Admin password reset via reset file for {$email} (user {$uid}).");
        return ['ok' => true, 'email' => $email, 'created' => $created];
    } catch (Throwable $e) {
        $err = 'Reset failed: ' . $e->getMessage();
        bsafe_admin_password_reset_write_failed($dataDir, $err);
        error_log('BSAFE: admin password reset file failed: ' . $e->getMessage());
        return ['ok' => false, 'error' => $err];
    }
}

function bsafe_admin_password_reset_remove_file(string $file): void
{
    if (@unlink($file)) {
        return;
    }
    $done = $file . '.processed.' . gmdate('YmdHis');
    @rename($file, $done);
    @unlink($done);
}

/** Emergency reset: min 8 chars only (ignores site password_rules). */
function bsafe_admin_password_reset_validate_password(string $password): array
{
    if (strlen($password) < 8) {
        return ['ok' => false, 'error' => 'Password must be at least 8 characters.'];
    }
    if (strlen($password) > 256) {
        return ['ok' => false, 'error' => 'Password must be no more than 256 characters.'];
    }
    return ['ok' => true];
}

/**
 * @return array{email:string,message:string,type:string}|null
 */
function bsafe_admin_password_reset_consume_notice(string $dataDir): ?array
{
    $okFile = bsafe_admin_password_reset_ok_path($dataDir);
    if (is_file($okFile)) {
        $raw = trim((string) @file_get_contents($okFile));
        @unlink($okFile);
        $email = '';
        foreach (preg_split('/\r\n|\r|\n/', $raw) ?: [] as $line) {
            $line = trim($line);
            if (stripos($line, 'email=') === 0) {
                $email = trim(substr($line, 6));
            }
        }
        return [
            'email' => $email,
            'message' => 'Admin password was reset. Sign in with the password from your reset file.',
            'type' => 'success',
        ];
    }

    $failFile = bsafe_admin_password_reset_failed_path($dataDir);
    if (!is_file($failFile)) {
        return null;
    }
    $mtime = (int) @filemtime($failFile);
    if ($mtime > 0 && (time() - $mtime) > 86400) {
        @unlink($failFile);
        return null;
    }
    $raw = trim((string) @file_get_contents($failFile));
    @unlink($failFile);
    $msg = $raw !== '' ? $raw : 'Admin password reset failed. Check the file format and try again.';
    return ['email' => '', 'message' => $msg, 'type' => 'error'];
}

/** @return array{email:string,password:string,clear_mfa:bool} */
function bsafe_admin_password_reset_parse(string $raw): array
{
    $email = 'admin@bsafesoft.com';
    $password = '';
    $clearMfa = true;

    foreach (preg_split('/\r\n|\r|\n/', $raw) ?: [] as $line) {
        $line = trim($line);
        if ($line === '' || ($line !== '' && $line[0] === '#')) {
            continue;
        }
        if (strpos($line, '=') === false) {
            continue;
        }
        [$key, $value] = array_map('trim', explode('=', $line, 2));
        $value = trim($value, " \t\"'");
        $key = strtolower($key);
        if ($key === 'email') {
            $email = $value;
        } elseif ($key === 'password') {
            $password = $value;
        } elseif ($key === 'clear_mfa') {
            $clearMfa = !in_array(strtolower($value), ['0', 'false', 'no', 'off'], true);
        }
    }

    return [
        'email' => $email,
        'password' => $password,
        'clear_mfa' => $clearMfa,
    ];
}

function bsafe_admin_password_reset_write_ok(string $dataDir, string $email, string $now): void
{
    $body = "status=ok\nemail={$email}\ntime={$now}\n";
    @file_put_contents(bsafe_admin_password_reset_ok_path($dataDir), $body, LOCK_EX);
    @chmod(bsafe_admin_password_reset_ok_path($dataDir), 0600);
}

function bsafe_admin_password_reset_write_failed(string $dataDir, string $message): void
{
    $body = substr(trim($message), 0, 500) . "\n";
    @file_put_contents(bsafe_admin_password_reset_failed_path($dataDir), $body, LOCK_EX);
    @chmod(bsafe_admin_password_reset_failed_path($dataDir), 0600);
}

function bsafe_admin_password_reset_sample_contents(): string
{
    return <<<'TXT'
# Emergency admin password reset (one-shot).
# Upload as lic-data/admin-password-reset.on (exact name, not .sample or .txt unless .txt is your only option)
#
# email=admin@bsafesoft.com
# password=YourNewPassword123!
# clear_mfa=1

email=admin@bsafesoft.com
password=ReplaceWithAStrongPassword123!
clear_mfa=1
TXT;
}

/** Standalone recovery page (bypasses blocklist, staging gate, config_validate). */
function bsafe_admin_password_reset_recovery_http(string $appRoot, string $basePath): void
{
    require_once __DIR__ . '/error_handler.php';

    $boot = bsafe_admin_password_reset_bootstrap($appRoot);
    $dataDir = $boot['dataDir'] ?? '';
    $pendingBefore = $dataDir !== '' ? bsafe_admin_password_reset_find_file($dataDir) : null;
    $result = null;

    if ($boot !== null && $pendingBefore !== null) {
        $result = bsafe_process_admin_password_reset_file(
            $boot['store'],
            $boot['dataDir'],
            $boot['cfg']['password_rules'] ?? null
        );
    } elseif ($boot !== null && $dataDir !== '') {
        $notice = bsafe_admin_password_reset_consume_notice($dataDir);
        if ($notice !== null) {
            $result = ($notice['type'] ?? '') === 'success'
                ? ['ok' => true, 'email' => $notice['email'], 'created' => false, 'notice' => $notice['message']]
                : ['ok' => false, 'error' => $notice['message']];
        }
    }

    $pendingAfter = $dataDir !== '' ? bsafe_admin_password_reset_find_file($dataDir) : null;
    $loginUrl = ($basePath !== '' ? $basePath : '') . '/login';

    header('Content-Type: text/html; charset=utf-8');
    header('X-Robots-Tag: noindex, nofollow');
    http_response_code(200);

    $esc = static function (string $s): string {
        return htmlspecialchars($s, ENT_QUOTES, 'UTF-8');
    };

    echo '<!doctype html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">';
    echo '<title>Admin password recovery</title>';
    echo '<style>body{font-family:system-ui,sans-serif;background:#0b0f19;color:#e5e7eb;margin:0;padding:2rem;line-height:1.5}';
    echo '.box{max-width:40rem;margin:0 auto;background:#151b2b;border:1px solid #2a3348;border-radius:8px;padding:1.25rem 1.5rem}';
    echo 'code{background:#0b0f19;padding:.15rem .35rem;border-radius:4px}pre{background:#0b0f19;padding:.75rem;border-radius:6px;overflow:auto}';
    echo '.ok{color:#86efac}.err{color:#fca5a5}a{color:#93c5fd}</style></head><body><div class="box">';
    echo '<h1>Admin password recovery</h1>';

    if ($boot === null) {
        echo '<p class="err">Could not open site storage. Check config.php <code>data_dir</code> is writable and contains your live data.</p>';
        echo '<p style="font-size:.9rem">Expected markers: <code>licensing.db</code> (SQLite, when <code>storage=&apos;sqlite&apos;</code>) or <code>_index.json</code> plus <code>users_*.json</code> (default JSON mode when <code>storage</code> is null).</p>';
    } elseif ($result !== null && !empty($result['ok'])) {
        $em = (string) ($result['email'] ?? 'admin@bsafesoft.com');
        echo '<p class="ok"><strong>Password reset succeeded</strong> for <code>' . $esc($em) . '</code>.</p>';
        echo '<p>Sign in at <a href="' . $esc($loginUrl) . '">' . $esc($loginUrl) . '</a> using the password from your reset file.</p>';
    } elseif ($result !== null && empty($result['ok'])) {
        echo '<p class="err"><strong>Reset failed:</strong> ' . $esc((string) ($result['error'] ?? 'unknown error')) . '</p>';
        echo '<p>Fix the file and upload again as <code>admin-password-reset.on</code>.</p>';
    } elseif ($pendingBefore === null) {
        echo '<p>No reset file found.</p>';
        echo '<p>Upload <code>admin-password-reset.on</code> to your configured data directory, then reload this page.</p>';
    } else {
        echo '<p class="err">Reset file was found but could not be processed. Check PHP can write to lic-data/.</p>';
    }

    if ($dataDir !== '') {
        require_once __DIR__ . '/storage_mode.php';
        $cfgForMode = $boot['cfg'] ?? [];
        if ($boot === null && is_file(rtrim(str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $appRoot), DIRECTORY_SEPARATOR) . DIRECTORY_SEPARATOR . 'config.php')) {
            $cfgForMode = require rtrim(str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $appRoot), DIRECTORY_SEPARATOR) . DIRECTORY_SEPARATOR . 'config.php';
        }
        $markers = bsafe_storage_data_markers($dataDir);
        echo '<p style="font-size:.9rem;opacity:.85">Storage mode: <code>' . $esc(bsafe_storage_mode_name(is_array($cfgForMode) ? $cfgForMode : [], $dataDir)) . '</code> (' . $esc(bsafe_storage_mode_description(is_array($cfgForMode) ? $cfgForMode : [], $dataDir)) . ')</p>';
        echo '<p style="font-size:.9rem;opacity:.85">Data directory: <code>' . $esc($dataDir) . '</code></p>';
        echo '<p style="font-size:.85rem;opacity:.75">Found: ';
        echo '<code>licensing.db</code>=' . ($markers['licensing_db'] ? 'yes' : 'no') . ', ';
        echo '<code>_index.json</code>=' . ($markers['index_json'] ? 'yes' : 'no');
        echo '</p>';
        echo '<p style="font-size:.85rem;opacity:.75">Reset file names: ';
        foreach (bsafe_admin_password_reset_candidate_names() as $n) {
            echo '<code>' . $esc($n) . '</code> ';
        }
        echo '</p>';
        if ($pendingBefore !== null) {
            echo '<p style="font-size:.85rem">File before: <code>' . $esc($pendingBefore) . '</code></p>';
        }
        if ($pendingAfter !== null) {
            echo '<p class="err" style="font-size:.85rem">File still present: <code>' . $esc($pendingAfter) . '</code> (PHP may lack permission to delete it; remove manually after a successful reset).</p>';
        }
    }

    echo '<pre>email=admin@bsafesoft.com
password=YourNewPassword123!
clear_mfa=1</pre>';
    echo '<p style="font-size:.85rem">Use plain ASCII lines. Password needs at least 8 characters for emergency reset.</p>';
    echo '</div></body></html>';
}
