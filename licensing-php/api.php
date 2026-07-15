<?php
/**
 * BSAFE Licensing API (PHP) - single entry point for normal hosting.
 * License activate/refresh, public key, updates check/download/report, store, auth, cron.
 * Storage: PDO SQLite if available, else JSON file (no extensions required).
 * Requires: PHP 7.4+, OpenSSL. No Composer.
 */
declare(strict_types=1);

error_reporting(E_ALL);
ini_set('display_errors', '0');
ini_set('log_errors', '1');

ob_start();
require_once __DIR__ . '/includes/security_headers.php';
bsafe_security_headers();
header('Content-Type: application/json; charset=utf-8');
header('X-Content-Type-Options: nosniff');

register_shutdown_function(function () {
    $e = error_get_last();
    if ($e !== null && in_array($e['type'], [E_ERROR, E_PARSE, E_CORE_ERROR, E_COMPILE_ERROR], true)) {
        if (ob_get_level()) ob_end_clean();
        http_response_code(500);
        echo json_encode(['error' => 'Server error.']);
    }
});

// Parse path/method first (before any heavy setup)
$method = $_SERVER['REQUEST_METHOD'] ?? 'GET';
$path = parse_url($_SERVER['REQUEST_URI'] ?? '/', PHP_URL_PATH);
$path = '/' . trim((string) $path, '/');
if (($base = dirname($_SERVER['SCRIPT_NAME'] ?? '')) !== '/' && $base !== '' && $base !== '.') {
    $path = preg_replace('#^' . preg_quote($base, '#') . '#', '', $path) ?: '/';
}
$path = '/' . trim($path, '/');
// Normalize /index.php/api/xyz to /api/xyz (when front controller is index.php)
if (strpos($path, '/index.php') === 0) {
    $path = substr($path, 10) ?: '/';
    $path = '/' . trim($path, '/');
}

// GET /api/health - liveness for load balancers (no config/store required)
if ($method === 'GET' && ($path === '/api/health' || $path === '/api/healthz')) {
    header('Content-Type: application/json; charset=utf-8');
    echo json_encode(['status' => 'ok', 'service' => 'BSAFE_Licensing']);
    exit;
}

// GET /api/store/locale - USD only (store display; checkout always charges USD)
if ($method === 'GET' && $path === '/api/store/locale') {
    while (ob_get_level()) ob_end_clean();
    header('Content-Type: application/json; charset=utf-8');
    echo json_encode(['currency' => 'USD', 'rates' => ['USD' => 1.0], 'ratesSource' => 'usd_only']);
    exit;
}

try {

$appRoot = defined('BSAFE_PHP_ROOT') ? BSAFE_PHP_ROOT : __DIR__;
$configFile = $appRoot . DIRECTORY_SEPARATOR . 'config.php';
if (!is_file($configFile)) {
    http_response_code(500);
    echo json_encode(['error' => 'Missing config.php. Copy config.sample.php to config.php and configure.']);
    exit;
}

$cfg = require $configFile;
require_once $appRoot . DIRECTORY_SEPARATOR . 'includes' . DIRECTORY_SEPARATOR . 'canonical_host_redirect.php';
bsafe_canonical_host_redirect_if_needed($cfg, (string) ($_SERVER['REQUEST_URI'] ?? '/'));
require_once $appRoot . DIRECTORY_SEPARATOR . 'includes' . DIRECTORY_SEPARATOR . 'config_validate.php';
config_validate_production($cfg, $configFile);
require_once $appRoot . DIRECTORY_SEPARATOR . 'includes' . DIRECTORY_SEPARATOR . 'error_handler.php';

// GET /api/auth/password-rules - public, no auth (for client-side validation on signup, reset, etc.)
if ($method === 'GET' && $path === '/api/auth/password-rules') {
    require_once $appRoot . DIRECTORY_SEPARATOR . 'includes' . DIRECTORY_SEPARATOR . 'validation.php';
    $rules = validation_password_rules_for_client($cfg['password_rules'] ?? null);
    while (ob_get_level()) ob_end_clean();
    header('Content-Type: application/json; charset=utf-8');
    echo json_encode($rules);
    exit;
}
require_once $appRoot . DIRECTORY_SEPARATOR . 'includes' . DIRECTORY_SEPARATOR . 'email.php';
$dataDir = $cfg['data_dir'] ?? ($appRoot . DIRECTORY_SEPARATOR . 'lic-data');
$dataDir = str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $dataDir);
$GLOBALS['bsafe_data_dir'] = $dataDir;
$issuer = $cfg['issuer'] ?? 'BSAFE_Licensing_Server';
$audience = $cfg['audience'] ?? 'BSAFE_Agent';

if (!is_dir($dataDir)) {
    if (!@mkdir($dataDir, 0755, true)) {
        http_response_code(500);
        error_log('[BSAFE] Cannot create data dir: ' . $dataDir . ' (app_root=' . $appRoot . ')');
        echo json_encode([
            'error' => 'Could not create data directory. Check server logs for details.',
        ]);
        exit;
    }
}
$dataDir = realpath($dataDir) ?: $dataDir;
$GLOBALS['bsafe_data_dir'] = $dataDir;

require_once $appRoot . DIRECTORY_SEPARATOR . 'includes' . DIRECTORY_SEPARATOR . 'blocklist.php';
$clientIp = $_SERVER['REMOTE_ADDR'] ?? '0.0.0.0';
require_once $appRoot . DIRECTORY_SEPARATOR . 'includes' . DIRECTORY_SEPARATOR . 'admin_password_reset_file.php';
$recoveryPending = bsafe_admin_password_reset_pending($dataDir);
if (!$recoveryPending && blocklist_is_ip_blocked($dataDir, $clientIp) !== null) {
    $homeBase = $GLOBALS['basePath'] ?? '';
    $homeUrl = $homeBase !== '' ? rtrim($homeBase, '/') . '/' : '/';
    bsafe_api_error(
        403,
        'Access denied.',
        'access_denied_blocklist',
        ['unauthorized' => true],
        [
            'title' => 'Access restricted',
            'html_message' => 'Traffic from your network has been temporarily blocked. If you think this is wrong, contact support.',
            'action_url' => $homeUrl,
            'action_label' => 'Go home',
        ]
    );
}

require_once $appRoot . DIRECTORY_SEPARATOR . 'includes' . DIRECTORY_SEPARATOR . 'storage_mode.php';
$useJsonStorage = !bsafe_storage_use_sqlite($cfg, $dataDir);
$pdo = null;
$jsonStore = null;

if ($useJsonStorage) {
    require_once __DIR__ . '/includes/storage_interface.php';
    require_once __DIR__ . '/storage_json.php';
    $maxRecordsPerShard = (int)($cfg['json_max_records_per_shard'] ?? 1000);
    $store = new JsonStore($dataDir, $maxRecordsPerShard > 0 ? $maxRecordsPerShard : 1000);
} else {
    require_once __DIR__ . '/includes/storage_interface.php';
    require_once __DIR__ . '/storage_pdo.php';
    $dbPath = $dataDir . DIRECTORY_SEPARATOR . 'licensing.db';
    $schemaPath = $appRoot . DIRECTORY_SEPARATOR . 'schema.sql';
    $initDb = !is_file($dbPath) && is_file($schemaPath);
    try {
        $pdo = new PDO('sqlite:' . $dbPath, null, null, [
            PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION,
        ]);
        $pdo->exec('PRAGMA journal_mode=WAL');
    } catch (PDOException $e) {
        http_response_code(500);
        error_log('[BSAFE] Database init failed: ' . $e->getMessage() . ' path=' . $dbPath);
        echo json_encode([
            'error' => 'Database unavailable. Check server logs for details.',
        ]);
        exit;
    }
    if ($initDb) {
        $sql = file_get_contents($schemaPath);
        $pdo->exec($sql);
        $pdo->exec("INSERT OR IGNORE INTO schema_version(version, applied_at) VALUES(8, datetime('now'))");
    }
    require_once __DIR__ . '/includes/sqlite_migrations.php';
    bsafe_sqlite_apply_pending_migrations($pdo, $appRoot);
    $store = new PdoStore($pdo);
}
$GLOBALS['bsafe_store'] = $store;
bsafe_process_admin_password_reset_file($store, $dataDir, $cfg['password_rules'] ?? null);
require_once __DIR__ . '/includes/session_handler.php';
require_once __DIR__ . '/includes/session_config.php';
session_handler_install($store, $dataDir);
require_once __DIR__ . '/includes/activity.php';
require_once __DIR__ . '/includes/admin_session.php';
require_once __DIR__ . '/includes/license_key.php';

$privateKeyPem = bsafe_resolve_license_private_key_pem($cfg, $dataDir);

require __DIR__ . '/jwt.php';
require_once __DIR__ . '/auth.php';
require __DIR__ . '/includes/session_jwt.php';

$authSecret = bsafe_resolve_auth_secret($store);

if (!function_exists('cleanText')) {
    function cleanText(mixed $v, int $maxLen = 256): string {
        if ($v === null || !is_string($v)) return '';
        $v = preg_replace('/[\x00-\x1f\x7f]/', '', $v);
        return substr(trim($v), 0, $maxLen);
    }
}
if (!function_exists('isoUtc')) {
    function isoUtc(): string {
        return gmdate('Y-m-d\TH:i:s\Z');
    }
}
require_once __DIR__ . '/includes/rate_limit.php';
require_once __DIR__ . '/includes/rate_limit_unblock.php';
if (!function_exists('rate_limit_by_id')) {
    function rate_limit_by_id(string $baseKey, string $identifier, string $dataDir, int $window, int $max): bool {
        $id = hash('sha256', $identifier, true);
        $idHex = bin2hex($id);
        $file = $dataDir . DIRECTORY_SEPARATOR . 'rate_' . preg_replace('/[^a-z0-9_]/', '', $baseKey) . '.json';
        $now = time();
        $fp = @fopen($file, 'c+');
        if (!$fp) {
            static $rate_limit_by_id_open_failed = [];
            if (!isset($rate_limit_by_id_open_failed[$baseKey]) && function_exists('app_log_error')) {
                $rate_limit_by_id_open_failed[$baseKey] = true;
                app_log_error('rate_limit', 'Rate limit file not writable; fail-closed for ' . $baseKey, ['file' => $file]);
            }
            return false;
        }
        if (!flock($fp, LOCK_EX)) { fclose($fp); return false; }
        $raw = stream_get_contents($fp);
        $data = $raw ? json_decode($raw, true) : [];
        if (!is_array($data)) $data = [];
        foreach ($data as $k => $v) {
            if (is_array($v) && isset($v['t']) && $now - (int)$v['t'] > $window) unset($data[$k]);
        }
        $data[$idHex] = $data[$idHex] ?? ['c' => 0, 't' => $now];
        if ($now - $data[$idHex]['t'] > $window) { $data[$idHex] = ['c' => 0, 't' => $now]; }
        $data[$idHex]['c'] = ((int)($data[$idHex]['c'] ?? 0)) + 1;
        if ($data[$idHex]['c'] > $max) { flock($fp, LOCK_UN); fclose($fp); return false; }
        ftruncate($fp, 0); rewind($fp); fwrite($fp, json_encode($data)); flock($fp, LOCK_UN); fclose($fp);
        return true;
    }
}
require_once $appRoot . DIRECTORY_SEPARATOR . 'includes' . DIRECTORY_SEPARATOR . 'email_config.php';

/** Require valid CSRF for state-changing API. Exits with 403 JSON if invalid. */
function api_require_csrf(): void {
    require_once __DIR__ . '/includes/session_config.php';
    if (session_status() === PHP_SESSION_NONE) {
        session_start();
    }
    require_once __DIR__ . '/includes/csrf.php';
    if (!csrf_validate()) {
        http_response_code(403);
        echo json_encode(['error' => 'Invalid request. Please refresh the page and try again.']);
        exit;
    }
}

/**
 * Resolve portal user ID from request. Portal auth is separate from admin panel (admin.php uses config + PHP session).
 * Accepts Bearer token (Authorization header) or bsafe_auth cookie (same-origin) for OWASP-safe session handling.
 * Returns null if token invalid, expired, or user is on hold (blocked).
 */
function api_get_user_id(string $authSecret): ?string {
    global $store;

    return bsafe_portal_user_id_from_request($store, $authSecret);
}

// Handle signup BEFORE bootstrap so users who sign up with admin email are created first.
// Bootstrap then sees they exist and does NOT grant admin (avoids privilege escalation).
require_once __DIR__ . '/includes/site_lockdown.php';
if ($method === 'POST' && $path === '/api/auth/signup/request-code') {
    api_require_csrf();
    if ($authSecret === '') {
        http_response_code(503);
        echo json_encode(['error' => 'Auth not configured.']);
        exit;
    }
    // Private-beta lockdown: when the admin has enabled "Require sign-in to
    // access site", new self-service signups are refused entirely. Admins can
    // still create users from the admin UI / CLI. We audit the attempt so the
    // operator can see what addresses tried to register while the site was
    // closed.
    if (!bsafe_signups_allowed($store)) {
        $emailRaw = '';
        try {
            $bodyPeek = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
            $emailRaw = substr((string) ($bodyPeek['email'] ?? ''), 0, 200);
        } catch (Throwable $e) { /* ignore */ }
        bsafe_lockdown_audit('auth.signup.refused_lockdown', [
            'email' => $emailRaw,
            'endpoint' => 'request-code',
        ], $store);
        http_response_code(403);
        echo json_encode([
            'error' => 'This site is not open to public signups. Contact the administrator for an invitation.',
            'code' => 'signups_disabled',
        ]);
        exit;
    }
    require_once __DIR__ . '/includes/validation.php';
    try {
        $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
        $email = validation_email($body['email'] ?? null);
        $password = (string) ($body['password'] ?? '');
        $fullName = cleanText($body['fullName'] ?? null, 256);
        $agreementAccepted = !empty($body['agreementAccepted']);
        $agreementVersion = cleanText($body['agreementVersion'] ?? null, 32) ?: 'UA-2026-02-19';
        if ($email === null || !$agreementAccepted) {
            http_response_code(400);
            echo json_encode(['error' => 'Invalid email or agreement not accepted.']);
            exit;
        }
        if (blocklist_is_email_blocked($dataDir, $email) !== null) {
            http_response_code(403);
            echo json_encode(['error' => 'Access denied.', 'unauthorized' => true]);
            exit;
        }
        $pwRules = $cfg['password_rules'] ?? null;
        $pwCheck = validation_password($password, $pwRules);
        if (!$pwCheck['ok']) {
            http_response_code(400);
            echo json_encode(['error' => $pwCheck['error']]);
            exit;
        }
        [$signupIpWindow, $signupIpMax] = rate_limit_config($store, 'signup_ip');
        if (!rate_limit('signup_ip', $dataDir, $signupIpWindow, $signupIpMax)) {
            http_response_code(429);
            echo json_encode(['error' => 'Too many requests. Please wait 1 minute.']);
            exit;
        }
        [$signupEmailWindow, $signupEmailMax] = rate_limit_config($store, 'signup_email');
        if (!rate_limit_by_id('signup_email', $email, $dataDir, $signupEmailWindow, $signupEmailMax)) {
            http_response_code(429);
            echo json_encode(['error' => 'Please wait 1 minute before requesting another code.']);
            exit;
        }
        if ($store->findUserByEmail($email)) {
            echo json_encode(['status' => 'ok', 'signup_ticket' => bin2hex(random_bytes(24))]);
            exit;
        }
        $emailCfg = get_email_cfg($store, $cfg);
        $smtpHost = trim((string) ($emailCfg['smtp_host'] ?? ''));
        $smtpUser = trim((string) ($emailCfg['smtp_user'] ?? ''));
        $smtpFrom = trim((string) ($emailCfg['smtp_from'] ?? ''));
        if ($smtpHost === '' || $smtpUser === '' || $smtpFrom === '') {
            $detail = 'SMTP not configured. Host=' . ($smtpHost ?: '(empty)') . ' User=' . ($smtpUser ?: '(empty)') . ' From=' . ($smtpFrom ?: '(empty)');
            error_log('[BSAFE signup] ' . $detail);
            if (function_exists('app_log_error')) {
                app_log_error('signup_request_code', $detail, []);
            }
            http_response_code(503);
            echo json_encode(['error' => 'Could not send verification code. Please try again or contact support.']);
            exit;
        }
        $pwHash = auth_hash_password($password);
        $ticket = bin2hex(random_bytes(24));
        $expiresEpoch = time() + 900;
        $now = isoUtc();
        $store->insertSignupPending($ticket, $email, $pwHash, $fullName, $expiresEpoch, $now, $agreementVersion);
        $ecId = 'ec-' . auth_generate_license_key();
        $code = str_pad((string) (random_int(0, 999999)), 6, '0', STR_PAD_LEFT);
        $codeHash = auth_hash_password($code);
        $store->insertEmailChallenge($ecId, $ticket, 'signup', $email, '', $codeHash, time() + 900, $now);
        bsafe_send_email($email, 'signup', $code, $emailCfg);
        echo json_encode(['status' => 'ok', 'signup_ticket' => $ticket]);
    } catch (Throwable $e) {
        error_log('[BSAFE signup] request-code failed: ' . $e->getMessage() . ' in ' . $e->getFile() . ':' . $e->getLine());
        if (function_exists('app_log_error')) {
            app_log_error('signup_request_code', $e->getMessage(), ['file' => $e->getFile(), 'line' => $e->getLine(), 'class' => get_class($e), 'trace' => $e->getTraceAsString()]);
        }
        http_response_code(500);
        echo json_encode(['error' => 'Could not send verification code. Please try again or contact support.']);
    }
    exit;
}

if ($method === 'POST' && $path === '/api/auth/signup/verify-code') {
    api_require_csrf();
    if ($authSecret === '') {
        http_response_code(503);
        echo json_encode(['error' => 'Auth not configured.']);
        exit;
    }
    if (!bsafe_signups_allowed($store)) {
        bsafe_lockdown_audit('auth.signup.refused_lockdown', [
            'endpoint' => 'verify-code',
        ], $store);
        http_response_code(403);
        echo json_encode([
            'error' => 'This site is not open to public signups. Contact the administrator for an invitation.',
            'code' => 'signups_disabled',
        ]);
        exit;
    }
    $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
    $signupTicket = trim((string) ($body['signupTicket'] ?? ''));
    $code = trim((string) ($body['code'] ?? ''));
    if ($signupTicket === '' || !preg_match('/^\d{6}$/', $code)) {
        http_response_code(400);
        echo json_encode(['error' => 'Missing signupTicket or invalid 6-digit code.']);
        exit;
    }
    if (!rate_limit('signup_ticket_' . substr(hash('sha256', $signupTicket), 0, 16), $dataDir, 900, 5)) {
        http_response_code(429);
        echo json_encode(['error' => 'Too many attempts. Request a new signup code.']);
        exit;
    }
    $ch = $store->getEmailChallenge($signupTicket, 'signup');
    $codeHash = (string) ($ch['code_hash'] ?? $ch['codeHash'] ?? '');
    if (!$ch || $codeHash === '' || !auth_verify_password($code, $codeHash)) {
        http_response_code(401);
        echo json_encode(['error' => 'Signup code invalid or expired.']);
        exit;
    }
    $pending = $store->getSignupPending($signupTicket);
    if (!$pending || ($pending['expires_epoch'] ?? 0) < time()) {
        http_response_code(400);
        echo json_encode(['error' => 'Signup ticket not found or expired.']);
        exit;
    }
    $uid = 'usr-' . auth_generate_license_key();
    $now = isoUtc();
    $store->createUserFromSignup($uid, array_merge($pending, ['ticket' => $signupTicket]), $now);
    $store->consumeEmailChallenge($signupTicket, 'signup');
    $pendingEmail = (string) ($pending['email'] ?? '');
    $ip = $_SERVER['REMOTE_ADDR'] ?? '?';
    $store->addActivityLog('account_created', $ip, '/api/auth/signup/verify-code', json_encode(['email' => $pendingEmail, 'userId' => $uid]), $now);
    $store->addAuditEvent('auth.login.success', json_encode(array_merge(
        ['email' => $pendingEmail, 'userId' => $uid, 'method' => 'signup'],
        ['ip' => $ip, 'ua' => $_SERVER['HTTP_USER_AGENT'] ?? '']
    )), $now);
    if (session_status() === PHP_SESSION_ACTIVE) {
        @session_regenerate_id(true);
    }
    $token = bsafe_session_jwt_sign($authSecret, $uid, $pendingEmail);
    bsafe_auth_set_cookie($token, false);
    echo json_encode(['status' => 'ok', 'token' => $token]);
    exit;
}

// Bootstrap default admin on every entry point (index, api, admin) so form /login works on fresh installs.
require_once __DIR__ . '/includes/bootstrap_admin.php';
bsafe_bootstrap_site_secrets($store, $cfg);
bsafe_bootstrap_default_admin($store, $dataDir);

if (!defined('LICENSE_KEY_RE')) define('LICENSE_KEY_RE', '/^BSAFE-[A-Fa-f0-9]{8}-[A-Fa-f0-9]{8}-[A-Fa-f0-9]{8}-[A-Fa-f0-9]{8}$/');
if (!defined('UPDATE_API_VERSION')) define('UPDATE_API_VERSION', '2026-02-20');

/** Rate limit: max 10 create-checkout attempts per IP per 60 seconds. Returns true if allowed, false if limited. */
function rate_limit_checkout(string $dataDir): bool {
    return rate_limit('checkout', $dataDir, 60, 10);
}

/** Check for unsanitized/dangerous URLs in GET/POST; reject and rate limit if found. */
function check_unsafe_urls(string $dataDir, object $store): void {
    require_once __DIR__ . '/includes/activity.php';
    $strings = [];
    $collect = function ($x) use (&$strings) {
        if (is_string($x)) $strings[] = $x;
    };
    foreach (array_merge($_GET ?? [], $_POST ?? []) as $v) {
        if (is_string($v)) $strings[] = $v;
        elseif (is_array($v)) array_walk_recursive($v, $collect);
    }
    $unsafe = '/^(javascript|data|vbscript|file|blob):/i';
    foreach ($strings as $s) {
        $t = trim((string) $s);
        if (strlen($t) >= 10 && (preg_match($unsafe, $t) || preg_match('/^\s*javascript\s*:/i', $t))) {
            $reqPath = (string) (parse_url($_SERVER['REQUEST_URI'] ?? '/', PHP_URL_PATH) ?: '/');
            $ip = $_SERVER['REMOTE_ADDR'] ?? '?';
            [$window, $max] = rate_limit_config($store, 'unsafe_url');
            $allowed = rate_limit('unsafe_url', $dataDir, $window, $max);
            activity_record($store, 'attack', $ip, $reqPath, [
                'status' => $allowed ? 400 : 429,
                'reason' => 'unsafe_url',
                'sample' => substr($t, 0, 200),
            ]);
            try {
                $now = function_exists('isoUtc') ? isoUtc() : gmdate('Y-m-d\TH:i:s\Z');
                $store->addAuditEvent('attack.unsafe_url', json_encode([
                    'ip' => $ip,
                    'path' => $reqPath,
                    'sample' => substr($t, 0, 200),
                    'rate_limited' => !$allowed,
                ]), $now);
            } catch (Throwable $e) {
            }
            if (!$allowed) {
                http_response_code(429);
                echo json_encode(['error' => 'Too many requests. Try again later.']);
                exit;
            }
            http_response_code(400);
            echo json_encode(['error' => 'Invalid or unsanitized URL in request.']);
            exit;
        }
    }
}

require_once __DIR__ . '/includes/billing.php';
require_once __DIR__ . '/includes/email_canonical.php';

require_once $appRoot . DIRECTORY_SEPARATOR . 'includes' . DIRECTORY_SEPARATOR . 'email_config.php';
if (!defined('CHECK_CONTRACT')) define('CHECK_CONTRACT', 'updates.check.v1');
if (!defined('REPORT_CONTRACT')) define('REPORT_CONTRACT', 'updates.report.v1');
if (!defined('MAX_MACHINE_ID')) define('MAX_MACHINE_ID', 128);
if (!defined('MAX_MACHINE_NAME')) define('MAX_MACHINE_NAME', 128);

$UNLIMITED_MACHINES_PHP = 999999;
$plans = [
    ['id' => 'home', 'name' => 'Home', 'description' => 'Small setup. Full features.', 'minMachines' => 1, 'maxMachines' => 10, 'maxRepoBytes' => 5 * 1024**4, 'canRemoteCommand' => true, 'canBareMetal' => true, 'canDelta' => true, 'canEncryption' => true, 'priceCents' => 799, 'priceCentsPerpetual' => 48000],
    ['id' => 'small_business', 'name' => 'Small Business', 'description' => 'Higher seat limits for growing teams.', 'minMachines' => 11, 'maxMachines' => 100, 'maxRepoBytes' => 100 * 1024**4, 'canRemoteCommand' => true, 'canBareMetal' => true, 'canDelta' => true, 'canEncryption' => true, 'priceCents' => 699, 'priceCentsPerpetual' => 42000],
    ['id' => 'enterprise', 'name' => 'Enterprise', 'description' => 'High volume. Full features.', 'minMachines' => 101, 'maxMachines' => $UNLIMITED_MACHINES_PHP, 'maxRepoBytes' => 500 * 1024**4, 'canRemoteCommand' => true, 'canBareMetal' => true, 'canDelta' => true, 'canEncryption' => true, 'priceCents' => 599, 'priceCentsPerpetual' => 36000],
    ['id' => 'trial', 'name' => 'Trial', 'description' => '7 day full evaluation, 100 GB cap, one per email.', 'minMachines' => 1, 'maxMachines' => 1, 'maxRepoBytes' => 100 * 1024**3, 'canRemoteCommand' => true, 'canBareMetal' => true, 'canDelta' => true, 'canEncryption' => true, 'priceCents' => 0],
    // Audit W13.D: 30-day enterprise evaluation SKU. Sales-issued only via
    // POST /api/admin/issue-enterprise-eval; never available through the
    // self-service /api/store/checkout-trial flow. No GB cap, single
    // machine, full features, expires after 30 days. The store catalog
    // hides this row (priceCents/priceCentsPerpetual = null) so it does
    // not surface in the public pricing page; the agent enforces it the
    // same way as any other licensed plan.
    ['id' => 'enterprise_eval', 'name' => 'Enterprise Evaluation', 'description' => '30-day enterprise evaluation. Sales-issued only. No storage cap, single machine, full features.', 'minMachines' => 1, 'maxMachines' => 1, 'maxRepoBytes' => 1024 * 1024**4, 'canRemoteCommand' => true, 'canBareMetal' => true, 'canDelta' => true, 'canEncryption' => true, 'priceCents' => null, 'priceCentsPerpetual' => null, 'salesIssuedOnly' => true],
    ['id' => 'not_for_profit', 'name' => 'Nonprofit', 'description' => 'Verified nonprofits: 50% off Small Business per-seat rates. Apply on the Nonprofit signup page.', 'minMachines' => 1, 'maxMachines' => 20, 'maxRepoBytes' => 150 * 1024**4, 'canRemoteCommand' => true, 'canBareMetal' => true, 'canDelta' => true, 'canEncryption' => true, 'priceCents' => null, 'priceCentsPerpetual' => null],
    ['id' => 'reseller', 'name' => 'Reseller', 'description' => 'Volume licensing for partners. Apply for reseller pricing.', 'minMachines' => 1, 'maxMachines' => $UNLIMITED_MACHINES_PHP, 'maxRepoBytes' => 500 * 1024**4, 'canRemoteCommand' => true, 'canBareMetal' => true, 'canDelta' => true, 'canEncryption' => true, 'priceCents' => null, 'priceCentsPerpetual' => null],
];

// Merge Admin > Products pricing overrides (description, subscription, outright)
$productPricingRaw = $store->getSiteSetting('product_pricing') ?: '';
if ($productPricingRaw !== '') {
    $productPricing = json_decode($productPricingRaw, true);
    if (is_array($productPricing)) {
        foreach ($plans as &$p) {
            $id = $p['id'] ?? '';
            if (isset($productPricing[$id]) && is_array($productPricing[$id])) {
                $ov = $productPricing[$id];
                if (isset($ov['description'])) $p['description'] = (string) $ov['description'];
                if (isset($ov['priceCents']) && is_numeric($ov['priceCents'])) $p['priceCents'] = (int) $ov['priceCents'];
                if (isset($ov['priceCentsPerpetual']) && is_numeric($ov['priceCentsPerpetual'])) $p['priceCentsPerpetual'] = (int) $ov['priceCentsPerpetual'];
            }
        }
        unset($p);
    }
}

if ($method === 'GET' && $path === '/api/plans') {
    $plansToReturn = $plans;
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if ($userId) {
        $userType = $store->getUserType($userId);
        if ($userType === 'nonprofit') {
            $npUnit = nonprofit_unit_prices_from_small_business($plansToReturn);
            if ($npUnit !== null) {
                $plansToReturn = array_map(function ($p) use ($npUnit) {
                    $out = $p;
                    $id = $p['id'] ?? '';
                    if ($id === 'trial' || $id === 'reseller') {
                        return $out;
                    }
                    if ($npUnit['priceCents'] !== null) {
                        $out['priceCents'] = $npUnit['priceCents'];
                    }
                    if ($npUnit['priceCentsPerpetual'] !== null) {
                        $out['priceCentsPerpetual'] = $npUnit['priceCentsPerpetual'];
                    }
                    return $out;
                }, $plansToReturn);
            }
        } elseif ($userType === 'reseller') {
            require_once __DIR__ . '/includes/reseller.php';
            $overview = $store->getAccountOverview($userId);
            $email = trim(strtolower((string) ($overview['profile']['email'] ?? '')));
            $resellerAccount = $email !== '' ? reseller_find_by_email($dataDir, $email) : null;
            if ($resellerAccount) {
                $plansToReturn = array_map(function ($p) use ($resellerAccount) {
                    $out = $p;
                    $listSub = isset($p['priceCents']) ? (int) $p['priceCents'] : null;
                    $listPerm = isset($p['priceCentsPerpetual']) ? (int) $p['priceCentsPerpetual'] : null;
                    $resSub = reseller_get_price_for_plan($resellerAccount, $p['id'] ?? '', $listSub);
                    $resPerm = reseller_get_price_for_plan($resellerAccount, $p['id'] ?? '', $listPerm);
                    if ($resSub !== null) $out['priceCents'] = $resSub;
                    if ($resPerm !== null) $out['priceCentsPerpetual'] = $resPerm;
                    return $out;
                }, $plansToReturn);
            }
        }
    }
    // Audit W13.D: salesIssuedOnly plans (e.g. enterprise_eval) are
    // excluded from the public catalog. They are issued via admin-only
    // endpoints and are valid as agent licenses, but never offered to
    // self-service buyers. They also don't appear in the store/page nav.
    $plansToReturn = array_values(array_filter($plansToReturn, function ($p) {
        return empty($p['salesIssuedOnly']);
    }));
    $out = [
        'offerSubscriptions' => $store->getSiteSetting('store_offer_subscriptions') === '1',
        'plans' => array_map(function ($p) {
            return [
                'id' => $p['id'],
                'name' => $p['name'],
                'description' => $p['description'],
                'priceCents' => array_key_exists('priceCents', $p) && $p['priceCents'] !== null ? (int) $p['priceCents'] : null,
                'priceCentsPerpetual' => array_key_exists('priceCentsPerpetual', $p) && $p['priceCentsPerpetual'] !== null ? (int) $p['priceCentsPerpetual'] : null,
                'policy' => [
                    'minMachines' => $p['minMachines'] ?? 1,
                    'maxMachines' => $p['maxMachines'],
                    'maxRepoBytes' => $p['maxRepoBytes'],
                    'canRemoteCommand' => $p['canRemoteCommand'],
                    'canBareMetal' => $p['canBareMetal'],
                    'canDelta' => $p['canDelta'],
                    'canEncryption' => $p['canEncryption'],
                ],
            ];
        }, $plansToReturn),
    ];
    while (ob_get_level()) ob_end_clean();
    echo json_encode($out);
    exit;
}

function findPlan(array $plans, string $id): ?array {
    foreach ($plans as $p) {
        if ($p['id'] === $id) return $p;
    }
    return null;
}

/** Verified nonprofits pay half of Small Business list prices per seat, for any paid tier (seat/repo limits still follow the chosen plan). */
function nonprofit_unit_prices_from_small_business(array $plans): ?array {
    $sb = findPlan($plans, 'small_business');
    if (!$sb) {
        return null;
    }
    $sub = isset($sb['priceCents']) ? (int) $sb['priceCents'] : 0;
    $perm = isset($sb['priceCentsPerpetual']) ? (int) $sb['priceCentsPerpetual'] : 0;
    if ($sub <= 0 && $perm <= 0) {
        return null;
    }
    return [
        'priceCents' => $sub > 0 ? (int) round($sub * 0.5) : null,
        'priceCentsPerpetual' => $perm > 0 ? (int) round($perm * 0.5) : null,
    ];
}

function apply_nonprofit_pricing_from_small_business(?int &$priceCents, ?int &$priceCentsPerpetual, string $planId, array $plans, string $userType): void {
    if ($userType !== 'nonprofit') {
        return;
    }
    if ($planId === 'trial' || $planId === 'reseller') {
        return;
    }
    $np = nonprofit_unit_prices_from_small_business($plans);
    if ($np === null) {
        return;
    }
    if ($np['priceCents'] !== null) {
        $priceCents = $np['priceCents'];
    }
    if ($np['priceCentsPerpetual'] !== null) {
        $priceCentsPerpetual = $np['priceCentsPerpetual'];
    }
}

/**
 * W2.3: Recompute the price BSAFE expects to receive for a given user, plan,
 * seat count and purchase type, applying nonprofit and reseller overrides
 * just like the create-checkout path. Used to reconcile actual amounts
 * reported by Stripe / PayPal against the catalog so a tampered checkout
 * (e.g. someone replacing the priceId in the redirect) cannot mint a
 * license at the wrong price.
 *
 * Returns the expected total in cents, or null if the plan has no usable
 * price for that purchase type.
 */
function bsafe_compute_expected_amount_cents(
    LicensingStorageInterface $store,
    array $plans,
    array $plan,
    string $userId,
    int $seats,
    string $purchaseType,
    string $dataDir
): ?int {
    $planId = (string) ($plan['id'] ?? '');
    $userType = $store->getUserType($userId);
    $priceCents = isset($plan['priceCents']) && $plan['priceCents'] !== null ? (int) $plan['priceCents'] : null;
    $priceCentsPerpetual = isset($plan['priceCentsPerpetual']) && $plan['priceCentsPerpetual'] !== null
        ? (int) $plan['priceCentsPerpetual']
        : null;
    apply_nonprofit_pricing_from_small_business($priceCents, $priceCentsPerpetual, $planId, $plans, $userType);
    if ($userType === 'reseller') {
        require_once __DIR__ . '/includes/reseller.php';
        $overview = $store->getAccountOverview($userId);
        $email = trim(strtolower((string) ($overview['profile']['email'] ?? '')));
        $resellerAccount = $email !== '' ? reseller_find_by_email($dataDir, $email) : null;
        if ($resellerAccount) {
            $priceCents = reseller_get_price_for_plan($resellerAccount, $planId, $priceCents) ?? $priceCents;
            $priceCentsPerpetual = reseller_get_price_for_plan($resellerAccount, $planId, $priceCentsPerpetual) ?? $priceCentsPerpetual;
        }
    }
    $unitCents = ($purchaseType === 'perpetual' && $priceCentsPerpetual !== null && $priceCentsPerpetual > 0)
        ? $priceCentsPerpetual
        : $priceCents;
    if ($unitCents === null || $unitCents < 0) {
        return null;
    }
    $seats = max(1, $seats);
    return (int) $unitCents * $seats;
}

/**
 * W2.3: Compare an externally-reported payment amount (Stripe amount_total,
 * PayPal capture, etc.) to the catalog-computed expected amount. Returns
 * true on match, false on mismatch. On mismatch the caller MUST refuse to
 * create the license; this helper logs and raises an admin alert so the
 * discrepancy is visible. A tolerance of 100 cents ($1) is allowed for
 * provider-side rounding edge cases (Stripe never tacks on tax for our
 * checkouts so anything larger means tampering or a catalog drift bug).
 */
function bsafe_reconcile_payment_amount(
    LicensingStorageInterface $store,
    string $provider,
    string $providerPaymentId,
    string $userId,
    string $planId,
    int $seats,
    string $purchaseType,
    int $actualAmountCents,
    ?int $expectedAmountCents
): bool {
    if ($expectedAmountCents === null) {
        // Catalog cannot compute an expected price (free plan, missing
        // catalog entry). Refuse to charge an arbitrary amount.
        $detail = json_encode([
            'reason' => 'catalog_price_unavailable',
            'provider' => $provider,
            'providerPaymentId' => substr($providerPaymentId, 0, 64),
            'userId' => substr($userId, 0, 12) . '...',
            'planId' => $planId,
            'seats' => $seats,
            'purchaseType' => $purchaseType,
            'actualCents' => $actualAmountCents,
        ]);
        error_log('[BSAFE payment reconcile] catalog price unavailable: ' . $detail);
        try {
            $store->createAlert('alt-' . bin2hex(random_bytes(16)), null, 'site',
                'payment_amount_mismatch', 'error',
                'Payment amount could not be reconciled',
                'Catalog has no price for plan ' . $planId . ' / ' . $purchaseType . '. License NOT created.',
                $detail, isoUtc(), null);
        } catch (Throwable $e) {
            error_log('[BSAFE payment reconcile alert] ' . $e->getMessage());
        }
        return false;
    }
    $tolerance = 100; // 1 dollar
    $diff = abs($actualAmountCents - $expectedAmountCents);
    if ($diff <= $tolerance) {
        return true;
    }
    $detail = json_encode([
        'reason' => 'amount_mismatch',
        'provider' => $provider,
        'providerPaymentId' => substr($providerPaymentId, 0, 64),
        'userId' => substr($userId, 0, 12) . '...',
        'planId' => $planId,
        'seats' => $seats,
        'purchaseType' => $purchaseType,
        'actualCents' => $actualAmountCents,
        'expectedCents' => $expectedAmountCents,
        'diffCents' => $diff,
    ]);
    error_log('[BSAFE payment reconcile] mismatch: ' . $detail);
    try {
        $store->createAlert('alt-' . bin2hex(random_bytes(16)), null, 'site',
            'payment_amount_mismatch', 'error',
            'Payment amount mismatch',
            'Provider charged ' . $actualAmountCents . ' cents but catalog expected ' . $expectedAmountCents . ' cents for plan ' . $planId . ' / ' . $purchaseType . ' x ' . $seats . ' seats. License NOT created. Investigate the checkout for tampering or refund the customer.',
            $detail, isoUtc(), null);
    } catch (Throwable $e) {
        error_log('[BSAFE payment reconcile alert] ' . $e->getMessage());
    }
    return false;
}

function isLicenseExpired(array $lic): bool {
    $exp = $lic['expiresAt'] ?? '';
    if ($exp === '') return false;
    return strtotime($exp) <= time();
}

function getLicenseMessages(array $lic): array {
    $exp = $lic['expiresAt'] ?? '';
    if ($exp === '') return [];
    $expTs = strtotime($exp);
    if ($expTs <= time()) return [];
    $daysLeft = (int) ceil(($expTs - time()) / 86400);
    if ($daysLeft > 30) return [];
    $dateStr = date('M j, Y', $expTs);
    $msg = $daysLeft <= 1
        ? "Your license expires tomorrow ({$dateStr}). Please renew to continue."
        : "Your license expires in {$daysLeft} days ({$dateStr}). Please renew to continue.";
    return [['code' => 'renewal_due_soon', 'message' => $msg]];
}

function parseSemver(?string $v): ?array {
    if ($v === null || $v === '') return null;
    if (preg_match('/^(\d+)\.(\d+)\.(\d+)(?:[-+].*)?$/', trim($v), $m)) {
        return [(int)$m[1], (int)$m[2], (int)$m[3]];
    }
    return null;
}

function cmpSemver(?string $a, ?string $b): int {
    $pa = parseSemver($a);
    $pb = parseSemver($b);
    if (!$pa || !$pb) return 0;
    for ($i = 0; $i < 3; $i++) {
        if ($pa[$i] < $pb[$i]) return -1;
        if ($pa[$i] > $pb[$i]) return 1;
    }
    return 0;
}

function createEntitlementToken(string $privateKeyPem, string $issuer, string $audience, string $licenseId, string $licenseKey, array $plan, string $machineId, string $licenseExpiresAt = ''): string {
    $iat = time();
    $exp = $iat + 24 * 3600;
    // Cap the entitlement token at the license expiry. Without this cap, a
    // trial refreshed at hour 167 of a 168 hour window would issue a token
    // good for another 24 hours past trial expiry. By clamping exp to
    // licenseExpiresAt (when present) the trial actually stops at the
    // advertised time, even if the agent never calls refresh again.
    if ($licenseExpiresAt !== '') {
        $licExpTs = strtotime($licenseExpiresAt);
        if ($licExpTs !== false && $licExpTs > $iat && $licExpTs < $exp) {
            $exp = $licExpTs;
        }
    }
    // jti is a server-generated unique id for this entitlement token. Agents
    // accept and ignore unknown claims, so this is backwards compatible with
    // existing deployed agents. Adding jti now lets a future server-side
    // revocation list reject specific issued tokens (e.g. on machine takedown)
    // without rotating the RSA signing key.
    $payload = [
        'sub' => $licenseId,
        'machineId' => $machineId,
        'licenseKey' => $licenseKey,
        'planId' => $plan['id'],
        'planName' => $plan['name'],
        'policy' => [
            'maxMachines' => $plan['maxMachines'],
            'maxRepoBytes' => $plan['maxRepoBytes'],
            'canRemoteCommand' => $plan['canRemoteCommand'],
            'canBareMetal' => $plan['canBareMetal'],
            'canDelta' => $plan['canDelta'],
            'canEncryption' => $plan['canEncryption'],
        ],
        'iss' => $issuer,
        'aud' => $audience,
        'iat' => $iat,
        'exp' => $exp,
        'jti' => bin2hex(random_bytes(16)),
    ];
    // Carry the original license expiry so the agent can display
    // "Trial expires in N days" even after the JWT exp has been clamped to
    // a much shorter window. Empty string when license has no expiry.
    if ($licenseExpiresAt !== '') {
        $payload['licenseExpiresAt'] = $licenseExpiresAt;
    }
    return bsafe_jwt_rs256_sign($payload, $privateKeyPem);
}

// Reject requests with unsanitized URLs in query or body; rate limit the IP
check_unsafe_urls($dataDir, $store);

// ----- Portal auth API (users table + JWT). Separate from admin panel: admin.php uses config + PHP session only. -----
$auth_audit = function (string $eventType, array $detail) use ($store): void {
    try {
        $ip = $_SERVER['REMOTE_ADDR'] ?? '?';
        $ua = substr(trim($_SERVER['HTTP_USER_AGENT'] ?? ''), 0, 300);
        $store->addAuditEvent($eventType, json_encode(array_merge($detail, ['ip' => $ip, 'ua' => $ua])), isoUtc());
    } catch (Throwable $e) { /* no-op */ }
};
if ($method === 'POST' && $path === '/api/auth/login') {
    api_require_csrf();
    if ($authSecret === '' || $authSecret === null) {
        http_response_code(503);
        echo json_encode(['error' => 'Auth not configured.', 'code' => 'auth_not_configured']);
        exit;
    }
    require_once __DIR__ . '/includes/validation.php';
    $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
    $email = validation_email($body['email'] ?? null);
    $password = (string) ($body['password'] ?? '');
    $requestedRedirect = validation_redirect_path(isset($body['redirect']) ? trim((string) $body['redirect']) : null);
    if ($email === null || $password === '' || strlen($password) > 256) {
        if ($email !== null) {
            $auth_audit('auth.login.rejected', ['email' => $email, 'reason' => 'invalid_password_empty_or_too_long']);
        } else {
            $auth_audit('auth.login.rejected', ['reason' => 'invalid_email_format']);
        }
        http_response_code(401);
        echo json_encode(['error' => 'Invalid credentials.', 'code' => 'invalid_credentials']);
        exit;
    }
    if (blocklist_is_email_blocked($dataDir, $email) !== null) {
        activity_record($store, 'attack', $_SERVER['REMOTE_ADDR'] ?? '?', $path, [
            'status' => 403,
            'reason' => 'blocklist_email',
            'email' => $email,
        ]);
        $auth_audit('auth.login.failed', ['email' => $email, 'reason' => 'blocklist_email']);
        http_response_code(403);
        echo json_encode(['error' => 'Access denied.', 'unauthorized' => true, 'code' => 'access_denied_blocklist']);
        exit;
    }
    $user = $store->findUserByEmail($email);
    $pwHash = $user['password_hash'] ?? $user['passwordHash'] ?? '';
    if (!$user || !is_string($pwHash) || $pwHash === '' || !auth_verify_password($password, $pwHash)) {
        // Only count failed attempts; block and alert after N failures per IP or per account
        [$loginIpWindow, $loginIpMax] = rate_limit_config($store, 'login_ip');
        if (!rate_limit('login_ip', $dataDir, $loginIpWindow, $loginIpMax)) {
            activity_record($store, 'attack', $_SERVER['REMOTE_ADDR'] ?? '?', $path, ['status' => 429, 'reason' => 'rate_limit_ip']);
            $auth_audit('auth.login.failed', ['email' => $email, 'reason' => 'rate_limit_ip']);
            http_response_code(429);
            echo json_encode(['error' => 'Too many failed attempts from your IP. Try again later.', 'code' => 'rate_limit_ip']);
            exit;
        }
        [$loginEmailWindow, $loginEmailMax] = rate_limit_config($store, 'login_email');
        if (!rate_limit_by_id('login_email', $email, $dataDir, $loginEmailWindow, $loginEmailMax)) {
            activity_record($store, 'attack', $_SERVER['REMOTE_ADDR'] ?? '?', $path, ['status' => 429, 'reason' => 'rate_limit_email']);
            $auth_audit('auth.login.failed', ['email' => $email, 'reason' => 'rate_limit_email']);
            http_response_code(429);
            echo json_encode(['error' => 'Too many login attempts for this account. Try again tomorrow.', 'code' => 'rate_limit_email']);
            exit;
        }
        activity_record($store, 'error', $_SERVER['REMOTE_ADDR'] ?? '?', $path, ['reason' => 'invalid_credentials', 'status' => 401, 'email' => $email]);
        $auth_audit('auth.login.failed', ['email' => $email, 'reason' => 'invalid_credentials']);
        http_response_code(401);
        echo json_encode(['error' => 'Invalid credentials.', 'code' => 'invalid_credentials']);
        exit;
    }
    // account_status check; auth_verify_password is constant-time (hash_equals)
    if (($user['account_status'] ?? 'active') !== 'active') {
        activity_record($store, 'attack', $_SERVER['REMOTE_ADDR'] ?? '?', $path, ['status' => 403, 'reason' => 'account_on_hold']);
        $auth_audit('auth.login.failed', ['email' => $email, 'userId' => (string)($user['id'] ?? ''), 'reason' => 'account_on_hold']);
        http_response_code(403);
        echo json_encode(['error' => 'Account is on hold. Contact support.', 'code' => 'account_on_hold']);
        exit;
    }
    $userId = (string) ($user['id'] ?? '');
    $userEmail = (string) ($user['email'] ?? $email);
    if (method_exists($store, 'getUserMustChangePassword') && $store->getUserMustChangePassword($userId)) {
        $auth_audit('auth.login.must_change_password', ['email' => $userEmail, 'userId' => $userId]);
        echo json_encode(['must_change_password' => true, 'message' => bsafe_login_must_change_password_message()]);
        exit;
    }
    require_once __DIR__ . '/includes/mfa_login.php';
    try {
        $mfaMethod = bsafe_mfa_method_for_user($store, $userId);
        if ($mfaMethod !== 'none') {
            $auth_audit('auth.login.mfa_required', ['email' => $userEmail, 'userId' => $userId, 'method' => $mfaMethod]);
            // Begin the challenge and bind it to the session (ticket never in the URL).
            // For the authenticator method no email is sent; the app generates the code.
            $begin = bsafe_mfa_begin_challenge($store, $cfg, $userId, $userEmail, $requestedRedirect);
            if (!$begin['ok']) {
                if (function_exists('app_log_error')) {
                    app_log_error('login_mfa_send', (string) ($begin['error'] ?? ''), ['email' => $userEmail, 'path' => $path]);
                }
                http_response_code(503);
                echo json_encode(['error' => 'Could not send verification code. Please try again or contact support.']);
                exit;
            }
            $mfaPayload = ['mfa_required' => true, 'mfa_method' => $begin['method']];
            if ($requestedRedirect !== null) {
                $mfaPayload['allowed_redirect'] = $requestedRedirect;
            }
            echo json_encode($mfaPayload);
            exit;
        }
    } catch (Throwable $e) {
        if (function_exists('app_log_error')) {
            app_log_error('login_mfa_exception', $e->getMessage(), ['email' => $userEmail, 'userId' => $userId, 'path' => $path]);
        } else {
            error_log('[BSAFE] login MFA exception: ' . $e->getMessage());
        }
        http_response_code(500);
        echo json_encode(['error' => 'Could not complete sign-in. Please try again or contact support.']);
        exit;
    }
    $auth_audit('auth.login.success', ['email' => $userEmail, 'userId' => $userId, 'method' => 'password']);
    if (session_status() === PHP_SESSION_ACTIVE) {
        // Defense against session fixation: any PHP session id that existed
        // before authentication (CSRF bootstrap, admin launch token, etc.) is
        // rotated to a fresh id so a pre-set sessid attack cannot inherit the
        // newly elevated session.
        @session_regenerate_id(true);
    }
    $token = bsafe_session_jwt_sign($authSecret, $userId, $userEmail);
    bsafe_auth_set_cookie($token, false);
    $loginPayload = ['token' => $token];
    if ($requestedRedirect !== null) {
        $loginPayload['allowed_redirect'] = $requestedRedirect;
    }
    echo json_encode($loginPayload);
    exit;
}

if ($method === 'POST' && $path === '/api/auth/mfa/verify') {
    api_require_csrf();
    require_once __DIR__ . '/includes/validation.php';
    require_once __DIR__ . '/includes/mfa_pending.php';
    require_once __DIR__ . '/includes/mfa_login.php';
    $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
    // The ticket is bound to the session at login time and is never trusted
    // from client input (avoids URL/Referer/log leakage). Fall back to a
    // client-supplied ticket only for legacy API clients with no session-bound one.
    $pendingMfa = bsafe_mfa_pending_get();
    $pendingMethod = is_array($pendingMfa) ? (($pendingMfa['method'] ?? 'email') === 'totp' ? 'totp' : 'email') : 'email';
    $mfaTicket = is_array($pendingMfa) ? (string) ($pendingMfa['ticket'] ?? '') : '';
    if ($mfaTicket === '') {
        $mfaTicket = trim((string) ($body['mfaTicket'] ?? ''));
    }
    $code = trim((string) ($body['code'] ?? ''));
    $redirectCandidate = isset($body['redirect']) && trim((string) $body['redirect']) !== ''
        ? trim((string) $body['redirect'])
        : (is_array($pendingMfa) ? ($pendingMfa['redirect'] ?? null) : null);
    $requestedRedirect = validation_redirect_path($redirectCandidate);

    // Authenticator (TOTP) challenge: verified locally against the user's secret
    // (or a one-time backup code). There is no emailed challenge row; the user id
    // is taken from the session-bound pending state, never from client input.
    if ($pendingMethod === 'totp') {
        $totpUserId = is_array($pendingMfa) ? (string) ($pendingMfa['user_id'] ?? '') : '';
        $totpEmail = is_array($pendingMfa) ? (string) ($pendingMfa['email'] ?? '') : '';
        $totpCode = trim((string) ($body['code'] ?? ''));
        if ($totpUserId === '') {
            http_response_code(400);
            echo json_encode(['error' => 'Your sign-in session expired. Sign in again.', 'code' => 'mfa_session_expired']);
            exit;
        }
        // TOTP codes are reusable across tickets, so rate-limit per user, not per ticket.
        if (!rate_limit('mfa_totp_' . substr(hash('sha256', $totpUserId), 0, 16), $dataDir, 900, 10)) {
            activity_record($store, 'attack', $_SERVER['REMOTE_ADDR'] ?? '?', $path, ['status' => 429, 'reason' => 'mfa_totp_rate_limit']);
            $auth_audit('auth.login.failed', ['userId' => $totpUserId, 'reason' => 'mfa_totp_rate_limit']);
            http_response_code(429);
            echo json_encode(['error' => 'Too many attempts. Wait a bit and try your authenticator again.']);
            exit;
        }
        if (!bsafe_mfa_verify_totp_code($store, $cfg, $totpUserId, $totpCode)) {
            activity_record($store, 'attack', $_SERVER['REMOTE_ADDR'] ?? '?', $path, ['status' => 401, 'reason' => 'mfa_invalid_totp']);
            $auth_audit('auth.login.failed', ['email' => $totpEmail, 'userId' => $totpUserId, 'reason' => 'mfa_invalid_totp']);
            http_response_code(401);
            echo json_encode(['error' => 'MFA verification failed: invalid code.']);
            exit;
        }
        $user = $store->findUserById($totpUserId);
        if (!$user || ($user['account_status'] ?? 'active') !== 'active') {
            activity_record($store, 'attack', $_SERVER['REMOTE_ADDR'] ?? '?', $path, ['status' => 403, 'reason' => 'mfa_account_on_hold']);
            $auth_audit('auth.login.failed', ['email' => $totpEmail, 'userId' => $totpUserId, 'reason' => 'mfa_account_on_hold']);
            http_response_code(403);
            echo json_encode(['error' => 'Account is on hold. Contact support.']);
            exit;
        }
        bsafe_mfa_pending_clear();
        $auth_audit('auth.login.success', ['email' => $totpEmail, 'userId' => $totpUserId, 'method' => 'totp']);
        if (session_status() === PHP_SESSION_ACTIVE) {
            @session_regenerate_id(true);
        }
        $token = bsafe_session_jwt_sign($authSecret, $totpUserId, $totpEmail);
        bsafe_auth_set_cookie($token, false);
        $totpPayload = ['status' => 'ok', 'token' => $token];
        if ($requestedRedirect !== null) {
            $totpPayload['allowed_redirect'] = $requestedRedirect;
        }
        echo json_encode($totpPayload);
        exit;
    }

    if ($mfaTicket === '') {
        http_response_code(400);
        echo json_encode(['error' => 'Your sign-in session expired. Sign in again to get a new code.', 'code' => 'mfa_session_expired']);
        exit;
    }
    if (!preg_match('/^\d{6}$/', $code)) {
        http_response_code(400);
        echo json_encode(['error' => 'Enter the 6-digit code from your email.']);
        exit;
    }
    if (!rate_limit('mfa_ticket_' . substr(hash('sha256', $mfaTicket), 0, 16), $dataDir, 900, 5)) {
        activity_record($store, 'attack', $_SERVER['REMOTE_ADDR'] ?? '?', $path, ['status' => 429, 'reason' => 'mfa_rate_limit']);
        $auth_audit('auth.login.failed', ['reason' => 'mfa_rate_limit']);
        http_response_code(429);
        echo json_encode(['error' => 'Too many MFA attempts. Request a new code.']);
        exit;
    }
    $ch = $store->getEmailChallenge($mfaTicket, 'login_mfa');
    if (!$ch) {
        activity_record($store, 'attack', $_SERVER['REMOTE_ADDR'] ?? '?', $path, ['status' => 401, 'reason' => 'mfa_invalid_ticket']);
        $auth_audit('auth.login.failed', ['reason' => 'mfa_invalid_ticket']);
        http_response_code(401);
        echo json_encode(['error' => 'MFA verification failed: invalid or expired ticket.']);
        exit;
    }
    $codeHash = (string) ($ch['code_hash'] ?? $ch['codeHash'] ?? '');
    $resultEmail = (string) ($ch['email'] ?? '');
    $resultUserId = (string) ($ch['user_id'] ?? '');
    if ($codeHash === '' || !auth_verify_password($code, $codeHash)) {
        activity_record($store, 'attack', $_SERVER['REMOTE_ADDR'] ?? '?', $path, ['status' => 401, 'reason' => 'mfa_invalid_code']);
        $auth_audit('auth.login.failed', ['email' => $resultEmail, 'userId' => $resultUserId, 'reason' => 'mfa_invalid_code']);
        http_response_code(401);
        echo json_encode(['error' => 'MFA verification failed: invalid code.']);
        exit;
    }
    if (($ch['expires_epoch'] ?? 0) < time()) {
        activity_record($store, 'attack', $_SERVER['REMOTE_ADDR'] ?? '?', $path, ['status' => 401, 'reason' => 'mfa_expired']);
        $auth_audit('auth.login.failed', ['email' => $resultEmail, 'userId' => $resultUserId, 'reason' => 'mfa_expired']);
        http_response_code(401);
        echo json_encode(['error' => 'MFA verification failed: code expired.']);
        exit;
    }
    $user = $store->findUserById($resultUserId);
    if (!$user || ($user['account_status'] ?? 'active') !== 'active') {
        activity_record($store, 'attack', $_SERVER['REMOTE_ADDR'] ?? '?', $path, ['status' => 403, 'reason' => 'mfa_account_on_hold']);
        $auth_audit('auth.login.failed', ['email' => $resultEmail, 'userId' => $resultUserId, 'reason' => 'mfa_account_on_hold']);
        http_response_code(403);
        echo json_encode(['error' => 'Account is on hold. Contact support.']);
        exit;
    }
    $store->consumeEmailChallenge($mfaTicket, 'login_mfa');
    bsafe_mfa_pending_clear();
    $auth_audit('auth.login.success', ['email' => $resultEmail, 'userId' => $resultUserId, 'method' => 'mfa']);
    if (session_status() === PHP_SESSION_ACTIVE) {
        @session_regenerate_id(true);
    }
    $token = bsafe_session_jwt_sign($authSecret, $resultUserId, $resultEmail);
    bsafe_auth_set_cookie($token, false);
    $mfaPayload = ['status' => 'ok', 'token' => $token];
    if ($requestedRedirect !== null) {
        $mfaPayload['allowed_redirect'] = $requestedRedirect;
    }
    echo json_encode($mfaPayload);
    exit;
}

if ($method === 'POST' && $path === '/api/auth/mfa/toggle') {
    api_require_csrf();
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Invalid or expired token.']);
        exit;
    }
    $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
    $enabled = !empty($body['enabled']);
    $user = $store->findUserById($userId);
    $hasLocalPw = $user && bsafe_user_has_local_password_auth($user);
    $curMfa = method_exists($store, 'getUserMfa') ? $store->getUserMfa($userId) : ['totp_enabled' => false];
    $totpActive = !empty($curMfa['totp_enabled']);
    // A password is required to weaken MFA: turning it off, or switching away
    // from an active authenticator app to email codes (single primary method).
    if ((!$enabled || $totpActive) && $hasLocalPw) {
        $password = (string) ($body['password'] ?? '');
        $pwHash = (string) ($user['password_hash'] ?? $user['passwordHash'] ?? '');
        if ($password === '' || $pwHash === '' || !auth_verify_password($password, $pwHash)) {
            http_response_code(401);
            echo json_encode(['error' => 'Password required to change your MFA method.']);
            exit;
        }
    }
    $store->setUserMfaEnabled($userId, $enabled, isoUtc());
    if ($totpActive && method_exists($store, 'disableUserTotp')) {
        $store->disableUserTotp($userId, isoUtc());
    }
    echo json_encode(['status' => 'ok', 'mfa_email_enabled' => $enabled, 'totp_enabled' => false]);
    exit;
}

// Authenticator app (TOTP) enrollment: begin -> confirm. The not-yet-confirmed
// secret lives only in the PHP session until the user proves possession with a
// valid code, at which point it is stored encrypted at rest.
if ($method === 'POST' && $path === '/api/auth/totp/setup/begin') {
    api_require_csrf();
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Invalid or expired token.']);
        exit;
    }
    $user = $store->findUserById($userId);
    if (!$user) {
        http_response_code(401);
        echo json_encode(['error' => 'Invalid or expired token.']);
        exit;
    }
    require_once __DIR__ . '/includes/totp.php';
    require_once __DIR__ . '/includes/qr.php';
    $secret = totp_generate_secret();
    $issuer = trim(str_replace(':', ' ', (string) ($store->getSiteSetting('site_name') ?: ($cfg['site_name'] ?? 'BSAFE'))));
    if ($issuer === '') {
        $issuer = 'BSAFE';
    }
    $account = (string) ($user['email'] ?? '');
    $uri = totp_build_uri($issuer, $account, $secret);
    $_SESSION['bsafe_totp_setup'] = ['secret' => $secret, 'user_id' => $userId, 'exp' => time() + 900];
    $qr = null;
    try {
        $qr = qr_svg($uri, 5, 4);
    } catch (Throwable $e) {
        $qr = null;
    }
    echo json_encode([
        'status'       => 'ok',
        'secret'       => totp_format_secret($secret),
        'secret_plain' => $secret,
        'otpauth_uri'  => $uri,
        'issuer'       => $issuer,
        'account'      => $account,
        'qr_svg'       => $qr,
    ]);
    exit;
}

if ($method === 'POST' && $path === '/api/auth/totp/setup/confirm') {
    api_require_csrf();
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Invalid or expired token.']);
        exit;
    }
    require_once __DIR__ . '/includes/totp.php';
    require_once __DIR__ . '/includes/secret_store.php';
    $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
    $code = trim((string) ($body['code'] ?? ''));
    $setup = $_SESSION['bsafe_totp_setup'] ?? null;
    if (!is_array($setup) || ($setup['user_id'] ?? '') !== $userId || (int) ($setup['exp'] ?? 0) < time() || empty($setup['secret'])) {
        http_response_code(400);
        echo json_encode(['error' => 'Setup expired. Start the authenticator setup again.', 'code' => 'totp_setup_expired']);
        exit;
    }
    if (!rate_limit('totp_setup_' . substr(hash('sha256', $userId), 0, 16), $dataDir, 900, 10)) {
        http_response_code(429);
        echo json_encode(['error' => 'Too many attempts. Wait a bit and try again.']);
        exit;
    }
    $secret = (string) $setup['secret'];
    if (!totp_verify($secret, $code)) {
        http_response_code(401);
        echo json_encode(['error' => 'That code did not match. Check your authenticator app and try again.']);
        exit;
    }
    $plainCodes = totp_generate_backup_codes(10);
    $hashes = array_map(static function ($c) {
        return auth_hash_password(totp_normalize_backup_code($c));
    }, $plainCodes);
    $secretEnc = secret_store_encrypt_value($secret, $store, $cfg);
    $store->setUserTotp($userId, $secretEnc, true, $hashes, isoUtc());
    unset($_SESSION['bsafe_totp_setup']);
    if (method_exists($store, 'addAuditEvent')) {
        try {
            $store->addAuditEvent('account.mfa.totp_enabled', json_encode(['userId' => $userId, 'ip' => $_SERVER['REMOTE_ADDR'] ?? '?']), isoUtc());
        } catch (Throwable $e) { /* no-op */ }
    }
    echo json_encode(['status' => 'ok', 'backup_codes' => $plainCodes]);
    exit;
}

if ($method === 'POST' && $path === '/api/auth/totp/disable') {
    api_require_csrf();
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Invalid or expired token.']);
        exit;
    }
    $user = $store->findUserById($userId);
    if (!$user) {
        http_response_code(401);
        echo json_encode(['error' => 'Invalid or expired token.']);
        exit;
    }
    $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
    if (bsafe_user_has_local_password_auth($user)) {
        $password = (string) ($body['password'] ?? '');
        $pwHash = (string) ($user['password_hash'] ?? $user['passwordHash'] ?? '');
        if ($password === '' || $pwHash === '' || !auth_verify_password($password, $pwHash)) {
            http_response_code(401);
            echo json_encode(['error' => 'Password required to turn off the authenticator app.']);
            exit;
        }
    }
    if (method_exists($store, 'disableUserTotp')) {
        $store->disableUserTotp($userId, isoUtc());
    }
    if (method_exists($store, 'addAuditEvent')) {
        try {
            $store->addAuditEvent('account.mfa.totp_disabled', json_encode(['userId' => $userId, 'ip' => $_SERVER['REMOTE_ADDR'] ?? '?']), isoUtc());
        } catch (Throwable $e) { /* no-op */ }
    }
    echo json_encode(['status' => 'ok', 'totp_enabled' => false]);
    exit;
}

// Regenerate one-time backup codes (invalidates the previous set).
if ($method === 'POST' && $path === '/api/auth/totp/backup-codes') {
    api_require_csrf();
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Invalid or expired token.']);
        exit;
    }
    $user = $store->findUserById($userId);
    if (!$user) {
        http_response_code(401);
        echo json_encode(['error' => 'Invalid or expired token.']);
        exit;
    }
    $mfa = method_exists($store, 'getUserMfa') ? $store->getUserMfa($userId) : ['totp_enabled' => false];
    if (empty($mfa['totp_enabled'])) {
        http_response_code(400);
        echo json_encode(['error' => 'Authenticator app is not enabled.']);
        exit;
    }
    $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
    if (bsafe_user_has_local_password_auth($user)) {
        $password = (string) ($body['password'] ?? '');
        $pwHash = (string) ($user['password_hash'] ?? $user['passwordHash'] ?? '');
        if ($password === '' || $pwHash === '' || !auth_verify_password($password, $pwHash)) {
            http_response_code(401);
            echo json_encode(['error' => 'Password required to regenerate backup codes.']);
            exit;
        }
    }
    require_once __DIR__ . '/includes/totp.php';
    $plainCodes = totp_generate_backup_codes(10);
    $hashes = array_map(static function ($c) {
        return auth_hash_password(totp_normalize_backup_code($c));
    }, $plainCodes);
    $store->setUserTotpBackupCodes($userId, $hashes, isoUtc());
    echo json_encode(['status' => 'ok', 'backup_codes' => $plainCodes]);
    exit;
}

if ($method === 'POST' && $path === '/api/auth/logout') {
    api_require_csrf();
    bsafe_admin_clear_session();
    bsafe_auth_clear_cookie();
    echo json_encode(['status' => 'ok']);
    exit;
}

if ($method === 'POST' && $path === '/api/auth/reset-password/request') {
    api_require_csrf();
    require_once __DIR__ . '/includes/validation.php';
    $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
    $email = validation_email($body['email'] ?? null);
    if ($email === null) {
        http_response_code(400);
        echo json_encode(['error' => 'Valid email required.']);
        exit;
    }
    if (blocklist_is_email_blocked($dataDir, $email) !== null) {
        http_response_code(403);
        echo json_encode(['error' => 'Access denied.', 'unauthorized' => true]);
        exit;
    }
    [$pwResetIpWindow, $pwResetIpMax] = rate_limit_config($store, 'pw_reset_ip');
    if (!rate_limit('pw_reset_ip', $dataDir, $pwResetIpWindow, $pwResetIpMax)) {
        http_response_code(429);
        echo json_encode(['error' => 'Too many password reset requests from this IP. Try again later.']);
        exit;
    }
    [$pwResetWindow, $pwResetMax] = rate_limit_config($store, 'pw_reset_email');
    if (!rate_limit_by_id('pw_reset_email', $email, $dataDir, $pwResetWindow, $pwResetMax)) {
        http_response_code(429);
        echo json_encode(['error' => 'Too many password reset requests. Try again tomorrow.']);
        exit;
    }
    // Account-enumeration defense: always issue a reset ticket and always do the
    // password-hash work so the response shape and timing are independent of
    // whether the email exists. The challenge is only persisted (and the email
    // only sent) for real users; verify will fail for synthetic tickets.
    $user = $store->findUserByEmail($email);
    $ticket = bin2hex(random_bytes(24));
    $code = str_pad((string) (random_int(0, 999999)), 6, '0', STR_PAD_LEFT);
    $codeHash = auth_hash_password($code);
    if ($user) {
        $ecId = 'ec-' . auth_generate_license_key();
        $store->insertEmailChallenge($ecId, $ticket, 'password_reset', $email, (string) ($user['id'] ?? ''), $codeHash, time() + 900, isoUtc());
        bsafe_send_email($email, 'password_reset', $code, get_email_cfg($store, $cfg));
    }
    echo json_encode(['status' => 'ok', 'reset_ticket' => $ticket]);
    exit;
}

if ($method === 'POST' && $path === '/api/auth/reset-password/verify') {
    api_require_csrf();
    $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
    $resetTicket = trim((string) ($body['resetTicket'] ?? ''));
    $code = trim((string) ($body['code'] ?? ''));
    $newPassword = (string) ($body['newPassword'] ?? '');
    if ($resetTicket !== '' && !rate_limit('pw_reset_ticket_' . substr(hash('sha256', $resetTicket), 0, 16), $dataDir, 900, 5)) {
        http_response_code(429);
        echo json_encode(['error' => 'Too many attempts for this reset. Try requesting a new code.']);
        exit;
    }
    if ($resetTicket === '' || !preg_match('/^\d{6}$/', $code)) {
        http_response_code(400);
        echo json_encode(['error' => 'Missing resetTicket or invalid 6-digit code.']);
        exit;
    }
    require_once __DIR__ . '/includes/validation.php';
    $pwRules = $cfg['password_rules'] ?? null;
    $pwCheck = validation_password($newPassword, $pwRules);
    if (!$pwCheck['ok']) {
        http_response_code(400);
        echo json_encode(['error' => $pwCheck['error']]);
        exit;
    }
    $ch = $store->getEmailChallenge($resetTicket, 'password_reset');
    if (!$ch) {
        http_response_code(401);
        echo json_encode(['error' => 'Reset code invalid or expired.']);
        exit;
    }
    $codeHash = (string) ($ch['code_hash'] ?? $ch['codeHash'] ?? '');
    if ($codeHash === '' || !auth_verify_password($code, $codeHash)) {
        http_response_code(401);
        echo json_encode(['error' => 'Reset code invalid or expired.']);
        exit;
    }
    if (($ch['expires_epoch'] ?? 0) < time()) {
        http_response_code(401);
        echo json_encode(['error' => 'Reset code expired.']);
        exit;
    }
    $resultUserId = (string) ($ch['user_id'] ?? '');
    $store->updateUserPassword($resultUserId, auth_hash_password($newPassword));
    $store->consumeEmailChallenge($resetTicket, 'password_reset');
    if (method_exists($store, 'setUserMustChangePassword')) {
        $store->setUserMustChangePassword($resultUserId, false, isoUtc());
    }
    // Audit W7.6: if the bootstrap admin reset their password via email,
    // the on-disk credentials file is now stale and must be removed.
    bsafe_cleanup_initial_admin_credentials_file($store, $resultUserId, $dataDir);
    // Invalidate every previously-issued portal session token for this user so
    // a stolen cookie cannot survive a password reset.
    bsafe_session_jwt_revoke_user($store, $resultUserId);
    echo json_encode(['status' => 'ok']);
    exit;
}

// GET /api/account/me: current user id, email, admin role, and current admin launch path.
if ($method === 'GET' && $path === '/api/account/me') {
    $token = null;
    $h = $_SERVER['HTTP_AUTHORIZATION'] ?? '';
    if (preg_match('/^\s*Bearer\s+(.+)$/', $h, $m)) {
        $token = trim($m[1]);
    }
    if ($token === null && $authSecret !== '') {
        $raw = bsafe_auth_read_cookie_token();
        $token = $raw !== '' ? $raw : null;
    }
    $payload = $token !== null && $authSecret !== '' ? bsafe_session_jwt_verify_full($authSecret, $token) : null;
    if (!$payload || !isset($payload['sub'])) {
        http_response_code(401);
        echo json_encode(['error' => 'Not signed in.', 'unauthorized' => true]);
        exit;
    }
    $userId = (string) $payload['sub'];
    $user = $store->findUserById($userId);
    if (!$user || strtolower((string) ($user['account_status'] ?? 'active')) === 'hold') {
        bsafe_auth_clear_cookie();
        http_response_code(401);
        echo json_encode(['error' => 'Account blocked. Contact support to restore access.', 'unauthorized' => true]);
        exit;
    }
    $isAdmin = $store->isAdmin($userId);
    if (!$isAdmin) {
        bsafe_admin_clear_session();
    }
    $unreadAlerts = $store->countUnreadAlerts($userId, $isAdmin);
    $profile = $store->getAccountOverview($userId);
    $profileData = is_array($profile) && isset($profile['profile']) ? $profile['profile'] : [];
    echo json_encode([
        'userId' => $userId,
        'email' => (string) ($payload['email'] ?? ''),
        'admin' => $isAdmin,
        'isAdmin' => $isAdmin,
        'timezone' => (string) ($profileData['timezone'] ?? 'UTC'),
        'dateLocale' => (string) ($profileData['date_locale'] ?? ''),
        'unreadAlerts' => $unreadAlerts,
    ]);
    exit;
}

// BSAFE Manager connection keys (Bearer bsm_… for API; manage under My Account)
if ($method === 'GET' && $path === '/api/account/manager-tokens') {
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Invalid or expired token.', 'unauthorized' => true]);
        exit;
    }
    $list = $store->listManagerConnectionTokens($userId);
    echo json_encode(['status' => 'ok', 'tokens' => $list]);
    exit;
}

if ($method === 'POST' && $path === '/api/account/manager-tokens') {
    api_require_csrf();
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Invalid or expired token.', 'unauthorized' => true]);
        exit;
    }
    [$mtW, $mtMax] = rate_limit_config($store, 'manager_token_create');
    if (!rate_limit_by_id('manager_token_create', $userId, $dataDir, $mtW, $mtMax)) {
        http_response_code(429);
        echo json_encode(['error' => 'Too many connection keys created. Try again later or revoke an existing key.']);
        exit;
    }
    $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
    $label = cleanText($body['label'] ?? null, 120) ?: 'BSAFE Manager';
    try {
        $row = $store->createManagerConnectionToken($userId, $label, isoUtc(), $authSecret);
        echo json_encode(['status' => 'ok', 'id' => $row['id'], 'token' => $row['plainToken'], 'appId' => $row['appPublicId']]);
    } catch (RuntimeException $e) {
        http_response_code(400);
        echo json_encode(['error' => $e->getMessage()]);
    }
    exit;
}

if ($method === 'DELETE' && preg_match('#^/api/account/manager-tokens/([^/]+)$#', $path, $mgrTokM)) {
    api_require_csrf();
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Invalid or expired token.', 'unauthorized' => true]);
        exit;
    }
    $tid = $mgrTokM[1];
    if (!$store->deleteManagerConnectionToken($userId, $tid)) {
        http_response_code(404);
        echo json_encode(['error' => 'Connection key not found.']);
        exit;
    }
    echo json_encode(['status' => 'ok']);
    exit;
}

if ($method === 'PATCH' && preg_match('#^/api/account/manager-tokens/([^/]+)$#', $path, $mgrPatchM)) {
    $authHdrPatch = (string) ($_SERVER['HTTP_AUTHORIZATION'] ?? '');
    if (!preg_match('/^\s*Bearer\s+\S+/i', $authHdrPatch)) {
        api_require_csrf();
    }
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Invalid or expired token.', 'unauthorized' => true]);
        exit;
    }
    $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
    $label = cleanText($body['label'] ?? null, 120) ?: 'BSAFE Manager';
    $tid = $mgrPatchM[1];
    if (!$store->updateManagerConnectionTokenLabel($userId, $tid, $label)) {
        http_response_code(404);
        echo json_encode(['error' => 'Connection key not found.']);
        exit;
    }
    echo json_encode(['status' => 'ok']);
    exit;
}

if ($method === 'POST' && $path === '/api/admin/launch') {
    api_require_csrf();
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId || !$store->isAdmin($userId)) {
        http_response_code(404);
        echo json_encode(['error' => 'Not found.']);
        exit;
    }
    $launchPath = bsafe_admin_touch_session($store, $userId);
    $store->addAuditEvent('admin.session_launch', json_encode([
        'userId' => $userId,
        'ip' => $_SERVER['REMOTE_ADDR'] ?? '?',
        'path' => $path,
        'source' => 'api',
    ]), gmdate('Y-m-d\TH:i:s\Z'));
    echo json_encode(['status' => 'ok', 'launchPath' => $launchPath]);
    exit;
}

// GET /api/alerts
if ($method === 'GET' && preg_match('#^/api/alerts$#', $path)) {
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Invalid or expired token.', 'unauthorized' => true]);
        exit;
    }
    $isAdmin = $store->isAdmin($userId);
    $limit = min(100, max(1, (int) ($_GET['limit'] ?? 50)));
    $offset = max(0, (int) ($_GET['offset'] ?? 0));
    $alerts = $store->listAlertsForUser($userId, $isAdmin, $limit, $offset);
    $unreadAlerts = $store->countUnreadAlerts($userId, $isAdmin);
    echo json_encode(['status' => 'ok', 'alerts' => $alerts, 'unreadAlerts' => $unreadAlerts]);
    exit;
}

// POST /api/alerts/read-all (must be before :id/read)
if ($method === 'POST' && preg_match('#^/api/alerts/read-all$#', $path)) {
    api_require_csrf();
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Invalid or expired token.', 'unauthorized' => true]);
        exit;
    }
    $isAdmin = $store->isAdmin($userId);
    $count = $store->markAllAlertsRead($userId, $isAdmin);
    echo json_encode(['status' => 'ok', 'marked' => $count]);
    exit;
}

// POST /api/alerts/:id/read
if ($method === 'POST' && preg_match('#^/api/alerts/([^/]+)/read$#', $path, $m)) {
    api_require_csrf();
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Invalid or expired token.', 'unauthorized' => true]);
        exit;
    }
    $alertId = $m[1];
    $isAdmin = $store->isAdmin($userId);
    $ok = $store->markAlertRead($alertId, $userId, $isAdmin);
    if (!$ok) {
        http_response_code(404);
        echo json_encode(['error' => 'Alert not found or access denied.']);
        exit;
    }
    echo json_encode(['status' => 'ok']);
    exit;
}

// Reseller info for logged-in user (if user email matches a reseller account)
if ($method === 'GET' && $path === '/api/reseller/me') {
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Invalid or expired token.', 'unauthorized' => true]);
        exit;
    }
    $user = $store->findUserById($userId);
    $email = $user['email'] ?? '';
    if ($email === '') {
        http_response_code(404);
        echo json_encode(['error' => 'User not found.']);
        exit;
    }
    require_once __DIR__ . '/includes/reseller.php';
    $acct = reseller_find_by_email($dataDir, $email);
    if (!$acct) {
        http_response_code(404);
        echo json_encode(['error' => 'Not a reseller account.']);
        exit;
    }
    $listPriceHome = 799;
    $listPriceSb = 699;
    foreach ($plans as $p) {
        if (($p['id'] ?? '') === 'home') $listPriceHome = (int) ($p['priceCents'] ?? 799);
        if (($p['id'] ?? '') === 'small_business') $listPriceSb = (int) ($p['priceCents'] ?? 699);
    }
    $priceCents = isset($acct['priceCentsOverride']) ? (int) $acct['priceCentsOverride'] : null;
    $discountPercent = null;
    $discountTier = 'custom';
    if ($priceCents !== null && $listPriceHome > 0) {
        $discountPercent = (int) round((1 - $priceCents / $listPriceHome) * 100);
        if ($discountPercent >= 40) $discountTier = 'strategic';
        elseif ($discountPercent >= 30) $discountTier = 'partner';
        else $discountTier = 'standard';
    }
    $prices = [];
    foreach ($plans as $p) {
        $pid = $p['id'] ?? '';
        $listCents = isset($p['priceCents']) && $p['priceCents'] > 0 ? (int) $p['priceCents'] : null;
        if ($listCents !== null) {
            $resellerPrice = reseller_get_price_for_plan($acct, $pid, $listCents);
            if ($resellerPrice !== null) $prices[$pid] = $resellerPrice;
        }
    }
    $base = $GLOBALS['basePath'] ?? '';
    echo json_encode([
        'isReseller' => true,
        'email' => $acct['email'] ?? '',
        'companyName' => $acct['companyName'] ?? '',
        'priceCentsOverride' => $priceCents,
        'priceOverrides' => $acct['priceOverrides'] ?? null,
        'prices' => $prices ?: null,
        'discountPercent' => $discountPercent,
        'discountTier' => $discountTier,
        'listPriceHome' => $listPriceHome,
        'listPriceSb' => $listPriceSb,
        'resellerPrice' => $priceCents,
        'faqUrl' => $base . '/reseller-faq',
    ]);
    exit;
}

// Account API (require auth)
if ($method === 'GET' && $path === '/api/account/overview') {
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Invalid or expired token.', 'unauthorized' => true]);
        exit;
    }
    $overview = $store->getAccountOverview($userId);
    if (!$overview) {
        http_response_code(404);
        echo json_encode(['error' => 'User not found.']);
        exit;
    }
    $now = time();
    $nowIso = gmdate('Y-m-d\TH:i:s\Z');
    foreach ($overview['licenses'] ?? [] as $i => $lic) {
        $plan = findPlan($plans, $lic['planId'] ?? '');
        $overview['licenses'][$i]['planName'] = $plan ? $plan['name'] : ($lic['planId'] ?? '');
        $overview['licenses'][$i]['licenseType'] = empty($lic['expiresAt']) ? 'perpetual' : 'subscription';
        if (!empty($lic['expiresAt']) && ($lic['status'] ?? '') === 'active') {
            $expMs = strtotime($lic['expiresAt']);
            $daysLeft = (int) ceil(($expMs - $now) / 86400);
            if ($daysLeft <= 30 && $daysLeft > 0 && !$store->hasRecentRenewalAlert($userId, $lic['id'] ?? '', 24)) {
                $dateStr = date('M j, Y', $expMs);
                $title = $daysLeft <= 1 ? 'License expires tomorrow' : "License expires in {$daysLeft} days";
                $message = $daysLeft <= 1
                    ? "Your license expires tomorrow ({$dateStr}). Please renew to continue."
                    : "Your license expires in {$daysLeft} days ({$dateStr}). Please renew to continue.";
                try {
                    $store->createAlert('alt-' . bin2hex(random_bytes(16)), $userId, 'user', 'renewal_near', 'warning', $title, $message,
                        json_encode(['licenseId' => $lic['id'], 'licenseKey' => $lic['licenseKey'] ?? '', 'expiresAt' => $lic['expiresAt'], 'daysLeft' => $daysLeft]), $nowIso, null);
                } catch (Throwable $e) { /* ignore */ }
            }
        }
    }
    echo json_encode($overview);
    exit;
}

if ($method === 'POST' && $path === '/api/account/profile') {
    api_require_csrf();
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Invalid or expired token.']);
        exit;
    }
    $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
    $fullName = cleanText($body['fullName'] ?? null, 120);
    $companyName = cleanText($body['companyName'] ?? null, 120);
    $timezone = cleanText($body['timezone'] ?? null, 64) ?: 'UTC';
    $dateLocale = cleanText($body['dateLocale'] ?? null, 16) ?: '';
    $now = isoUtc();
    $store->upsertUserProfile($userId, $fullName, $companyName, $now);
    $store->setUserProfilePreferences($userId, $timezone, $dateLocale, $now);
    echo json_encode(['status' => 'ok']);
    exit;
}

if ($method === 'POST' && $path === '/api/account/billing-portal') {
    api_require_csrf();
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Sign in required.', 'unauthorized' => true]);
        exit;
    }
    $customerId = $store->getUserStripeCustomerId($userId);
    if ($customerId === null || $customerId === '') {
        http_response_code(404);
        echo json_encode(['error' => 'No Stripe billing profile on file. Complete a card subscription checkout first; then you can manage or cancel it here.']);
        exit;
    }
    require_once __DIR__ . '/includes/billing.php';
    $billingCfg = get_billing_cfg($store, $cfg);
    if (empty($billingCfg['stripe_secret_key'])) {
        http_response_code(503);
        echo json_encode(['error' => 'Card billing is not configured on this site.']);
        exit;
    }
    $scriptDir = dirname($_SERVER['SCRIPT_NAME'] ?? '');
    $basePath = ($scriptDir !== '/' && $scriptDir !== '\\' && $scriptDir !== '.') ? rtrim($scriptDir, '/\\') : '';
    $pathPrefix = ($basePath !== '') ? '/' . trim($basePath, '/') : '';
    $baseUrl = billing_checkout_origin_for_redirects($billingCfg, $cfg);
    if ($baseUrl === '') {
        http_response_code(500);
        echo json_encode(['error' => 'Site URL not configured.']);
        exit;
    }
    $returnUrl = rtrim($baseUrl, '/') . $pathPrefix . '/account';
    try {
        $url = stripe_create_billing_portal_session($billingCfg, $customerId, $returnUrl);
        echo json_encode(['url' => $url]);
    } catch (Throwable $e) {
        error_log('[BSAFE billing-portal] ' . $e->getMessage());
        http_response_code(502);
        echo json_encode(['error' => 'Could not open the billing portal. In Stripe Dashboard, enable the Customer portal (Settings) and allow customers to cancel subscriptions.']);
    }
    exit;
}

if ($method === 'POST' && $path === '/api/account/password') {
    api_require_csrf();
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Invalid or expired token.']);
        exit;
    }
    [$acctPwWindow, $acctPwMax] = rate_limit_config($store, 'account_pw_change');
    if (!rate_limit_by_id('account_pw_change', $userId, $dataDir, $acctPwWindow, $acctPwMax)) {
        http_response_code(429);
        echo json_encode(['error' => 'Too many password change attempts. Try again later.']);
        exit;
    }
    $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
    $currentPassword = (string) ($body['currentPassword'] ?? '');
    $newPassword = (string) ($body['newPassword'] ?? '');
    $user = $store->findUserById($userId);
    if (!$user) {
        http_response_code(404);
        echo json_encode(['error' => 'User not found.']);
        exit;
    }
    if (!bsafe_user_has_local_password_auth($user)) {
        http_response_code(400);
        echo json_encode(['error' => 'This account uses Google, Microsoft, or another external sign-in. Portal password change is not available. Use Forgot password only if you want to add a BSAFE password, or manage your password with your sign-in provider.']);
        exit;
    }
    if ($currentPassword === '' || !auth_verify_password($currentPassword, $user['password_hash'] ?? $user['passwordHash'] ?? '')) {
        http_response_code(403);
        echo json_encode(['error' => 'Current password is incorrect.']);
        exit;
    }
    require_once __DIR__ . '/includes/validation.php';
    $pwRules = $cfg['password_rules'] ?? null;
    $pwCheck = validation_password($newPassword, $pwRules);
    if (!$pwCheck['ok']) {
        http_response_code(400);
        echo json_encode(['error' => $pwCheck['error']]);
        exit;
    }
    $store->updateUserPassword($userId, auth_hash_password($newPassword));
    if (method_exists($store, 'setUserMustChangePassword')) {
        // Audit W7.6: clear the must-change flag the bootstrap path set, so
        // the auto-cleanup hook below sees a "settled" account state.
        $store->setUserMustChangePassword($userId, false, isoUtc());
    }
    // Audit W7.6: in-app password change also retires the bootstrap file.
    bsafe_cleanup_initial_admin_credentials_file($store, $userId, $dataDir);
    bsafe_session_jwt_revoke_user($store, $userId);
    // Issue a fresh cookie so the current browser session does not get
    // immediately logged out by its own change.
    $userRow = $store->findUserById($userId);
    $emailFresh = (string) ($userRow['email'] ?? '');
    if ($emailFresh !== '') {
        $newToken = bsafe_session_jwt_sign($authSecret, $userId, $emailFresh);
        bsafe_auth_set_cookie($newToken, false);
    }
    echo json_encode(['status' => 'ok']);
    exit;
}

// Audit W7.7: GDPR / "right to data portability" + Australian Privacy
// Principle 12 ("right of access"). Returns the authenticated user's
// profile, licenses, machines, identities, and payment history as a
// single downloadable JSON document. No password re-prompt because we
// never expose secrets, only the user's own data behind their existing
// session, and the caller is already CSRF-protected by being a GET on
// the same origin (browser will not cross-origin GET this without
// credentials).
if ($method === 'GET' && $path === '/api/account/export') {
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Authentication required.', 'unauthorized' => true]);
        exit;
    }
    $overview = $store->getAccountOverview($userId);
    if (!$overview) {
        http_response_code(404);
        echo json_encode(['error' => 'Account not found.']);
        exit;
    }
    $payments = [];
    if (method_exists($store, 'listPayments')) {
        try {
            foreach ($store->listPayments([]) as $p) {
                if (($p['userId'] ?? '') === $userId) {
                    // Strip server-internal cents-vs-dollars duplication and
                    // metadata_json blob if present; keep the same shape the
                    // user already sees in the portal.
                    $payments[] = $p;
                }
            }
        } catch (Throwable $e) {
            error_log('[BSAFE account/export] listPayments: ' . $e->getMessage());
        }
    }
    $alerts = [];
    if (method_exists($store, 'listAlertsForUser')) {
        try {
            $alerts = $store->listAlertsForUser($userId);
        } catch (Throwable $e) { /* non-fatal */ }
    }
    $bundle = [
        'exportedAt' => isoUtc(),
        'exportFormatVersion' => 1,
        'userId' => $userId,
        'profile' => $overview['profile'] ?? null,
        'licenses' => $overview['licenses'] ?? [],
        'machines' => $overview['machines'] ?? [],
        'identities' => $overview['identities'] ?? [],
        'payments' => $payments,
        'alerts' => $alerts,
        'note' => 'This file contains the personal data BSAFE holds for your account. '
                  . 'It does not contain your password, your license signing keys, or other operator-only secrets.',
    ];
    $email = (string) ($overview['profile']['email'] ?? 'account');
    $safeEmail = preg_replace('/[^A-Za-z0-9._@-]+/', '_', $email);
    $filename = 'bsafe-account-export-' . $safeEmail . '-' . gmdate('Ymd-His') . '.json';
    header('Content-Type: application/json; charset=utf-8');
    header('Content-Disposition: attachment; filename="' . $filename . '"');
    header('Cache-Control: private, no-store');
    echo json_encode($bundle, JSON_PRETTY_PRINT | JSON_UNESCAPED_SLASHES | JSON_UNESCAPED_UNICODE);
    try {
        $store->addActivityLog('account_export', $_SERVER['REMOTE_ADDR'] ?? '?', '/api/account/export',
            json_encode(['userId' => $userId, 'email' => $email, 'licenses' => count($overview['licenses'] ?? []), 'payments' => count($payments)]),
            isoUtc());
    } catch (Throwable $e) { /* logging best-effort */ }
    exit;
}

if ($method === 'POST' && $path === '/api/account/delete') {
    api_require_csrf();
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Invalid or expired token.', 'unauthorized' => true]);
        exit;
    }
    $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
    $password = (string) ($body['password'] ?? '');
    $confirmEmail = strtolower(trim((string) ($body['confirmEmail'] ?? '')));
    $user = $store->findUserById($userId);
    if (!$user) {
        http_response_code(404);
        echo json_encode(['error' => 'User not found.']);
        exit;
    }
    if (bsafe_user_has_local_password_auth($user)) {
        if ($password === '') {
            http_response_code(400);
            echo json_encode(['error' => 'Password is required to confirm account deletion.']);
            exit;
        }
        $hash = (string) ($user['password_hash'] ?? $user['passwordHash'] ?? '');
        if (!auth_verify_password($password, $hash)) {
            http_response_code(400);
            echo json_encode(['error' => 'Incorrect password.']);
            exit;
        }
    } else {
        $acctEmail = strtolower(trim((string) ($user['email'] ?? '')));
        if ($confirmEmail === '' || $acctEmail === '' || !hash_equals($acctEmail, $confirmEmail)) {
            http_response_code(400);
            echo json_encode(['error' => 'Enter your full account email address exactly to confirm deletion.']);
            exit;
        }
    }
    $adminIds = $store->listAdminUserIds();
    if (in_array($userId, $adminIds, true) && count($adminIds) <= 1) {
        http_response_code(400);
        echo json_encode(['error' => 'Cannot delete the last admin account.']);
        exit;
    }
    $email = (string) ($user['email'] ?? '');
    $ip = $_SERVER['REMOTE_ADDR'] ?? '?';
    $now = isoUtc();
    $store->addActivityLog('account_deleted', $ip, '/api/account/delete', json_encode(['email' => $email, 'userId' => $userId, 'source' => 'self']), $now);
    $store->revokeAdmin($userId);
    $store->deleteUserCascade($userId);
    bsafe_auth_clear_cookie();
    echo json_encode(['status' => 'ok']);
    exit;
}

if ($method === 'POST' && $path === '/api/support/send') {
    api_require_csrf();
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Invalid or expired token.', 'unauthorized' => true]);
        exit;
    }
    if (!rate_limit('support_ip', $dataDir, 60, 10)) {
        http_response_code(429);
        echo json_encode(['error' => 'Too many requests. Try again later.']);
        exit;
    }
    if (!rate_limit_by_id('support_user', $userId, $dataDir, 3600, 5)) {
        http_response_code(429);
        echo json_encode(['error' => 'Too many messages. Try again in an hour.']);
        exit;
    }
    require_once $appRoot . '/includes/branding.php';
    $supportEmail = $store->getSiteSetting('support_email') ?: ($BRANDING['supportEmail'] ?? '');
    if (!$supportEmail) {
        http_response_code(503);
        echo json_encode(['error' => 'Support is not configured. Contact the site administrator.']);
        exit;
    }
    $fileAttachments = [];
    $contentType = (string) ($_SERVER['CONTENT_TYPE'] ?? '');
    if (stripos($contentType, 'multipart/form-data') !== false) {
        require_once $appRoot . '/includes/support_attachment.php';
        $subject = cleanText($_POST['subject'] ?? null, 200);
        $msgBody = cleanText($_POST['body'] ?? null, 4000);
        $uploadResult = bsafe_support_process_upload(isset($_FILES['attachment']) && is_array($_FILES['attachment']) ? $_FILES['attachment'] : null);
        if (!$uploadResult['ok']) {
            http_response_code(400);
            echo json_encode(['error' => $uploadResult['error']]);
            exit;
        }
        if (($uploadResult['filename'] ?? '') !== '' && ($uploadResult['content'] ?? '') !== '') {
            $fileAttachments[] = [
                'filename' => $uploadResult['filename'],
                'content' => $uploadResult['content'],
                'content_type' => $uploadResult['mime'],
            ];
        }
    } else {
        $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
        $subject = cleanText($body['subject'] ?? null, 200);
        $msgBody = cleanText($body['body'] ?? null, 4000);
    }
    if (!$subject || !$msgBody) {
        http_response_code(400);
        echo json_encode(['error' => 'Subject and message are required.']);
        exit;
    }
    $overview = $store->getAccountOverview($userId);
    $fromEmail = (string) ($overview['profile']['email'] ?? '');
    $fromName = trim(implode(' / ', array_filter([$overview['profile']['full_name'] ?? '', $overview['profile']['company_name'] ?? ''])));
    $sent = bsafe_send_support_message($supportEmail, $subject, $msgBody, $fromEmail, $fromName, get_email_cfg($store, $cfg), $fileAttachments);
    if (!$sent) {
        http_response_code(500);
        echo json_encode(['error' => 'Failed to send message. Try again later.']);
        exit;
    }
    $ip = $_SERVER['REMOTE_ADDR'] ?? '?';
    $logDetail = [
        'userId' => $userId,
        'subjectLen' => strlen($subject),
        'attachment' => $fileAttachments !== [] ? [
            'filename' => $fileAttachments[0]['filename'],
            'mime' => $fileAttachments[0]['content_type'],
            'bytes' => strlen($fileAttachments[0]['content']),
        ] : null,
    ];
    try {
        $store->addActivityLog('support_message', $ip, '/api/support/send', json_encode($logDetail), isoUtc());
    } catch (Throwable $e) { /* no-op */ }
    echo json_encode(['status' => 'ok']);
    exit;
}

if ($method === 'POST' && $path === '/api/licenses/revoke') {
    $authHdr = (string) ($_SERVER['HTTP_AUTHORIZATION'] ?? '');
    if (!preg_match('/^\s*Bearer\s+\S+/i', $authHdr)) {
        api_require_csrf();
    }
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Invalid or expired token.']);
        exit;
    }
    $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
    $licenseKey = cleanText($body['licenseKey'] ?? null, 64);
    $machineId = cleanText($body['machineId'] ?? null, MAX_MACHINE_ID);
    if (!preg_match(LICENSE_KEY_RE, $licenseKey) || $machineId === '') {
        http_response_code(400);
        echo json_encode(['error' => 'Invalid licenseKey or machineId.']);
        exit;
    }
    $lic = $store->getLicenseByKey($licenseKey);
    $licUserId = (string) ($lic['userId'] ?? $lic['user_id'] ?? '');
    if (!$lic || $licUserId !== $userId) {
        http_response_code(404);
        echo json_encode(['error' => 'License not found or not yours.']);
        exit;
    }
    $store->deleteActivation((string) ($lic['id'] ?? ''), $machineId);
    echo json_encode(['status' => 'ok']);
    exit;
}

// POST /api/reseller/apply - reseller application (no auth)
if ($method === 'POST' && $path === '/api/reseller/apply') {
    [$resellerWindow, $resellerMax] = rate_limit_config($store, 'reseller_apply');
    if (!rate_limit('reseller_apply', $dataDir, $resellerWindow, $resellerMax)) {
        http_response_code(429);
        echo json_encode(['error' => 'Too many applications. Try again later.']);
        exit;
    }
    $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
    if (isset($body['website_url']) && trim((string) $body['website_url']) !== '') {
        http_response_code(400);
        echo json_encode(['error' => 'Invalid submission. Please try again.']);
        exit;
    }
    require_once __DIR__ . '/includes/validation.php';
    $company = trim((string) ($body['company'] ?? ''));
    $contactName = trim((string) ($body['contactName'] ?? ''));
    $email = validation_email($body['email'] ?? null);
    $country = trim((string) ($body['country'] ?? ''));
    if ($company === '' || $contactName === '' || $email === null || $country === '') {
        http_response_code(400);
        echo json_encode(['error' => 'Company, contact name, email, and country are required.']);
        exit;
    }
    $application = [
        'id' => 'res-' . bin2hex(random_bytes(8)),
        'company' => $company,
        'contactName' => $contactName,
        'email' => $email,
        'phone' => isset($body['phone']) && $body['phone'] !== '' ? trim((string) $body['phone']) : null,
        'website' => isset($body['website']) && $body['website'] !== '' ? trim((string) $body['website']) : null,
        'country' => $country,
        'expectedVolume' => $body['expectedVolume'] ?? null,
        'salesChannels' => $body['salesChannels'] ?? null,
        'integration' => $body['integration'] ?? null,
        'taxId' => isset($body['taxId']) && $body['taxId'] !== '' ? trim((string) $body['taxId']) : null,
        'notes' => isset($body['notes']) && $body['notes'] !== '' ? trim((string) $body['notes']) : null,
        'createdAt' => gmdate('Y-m-d\TH:i:s\Z'),
        'ip' => $_SERVER['REMOTE_ADDR'] ?? null,
    ];
    $resellerPath = $dataDir . DIRECTORY_SEPARATOR . 'reseller_applications.json';
    if (!is_dir($dataDir)) {
        @mkdir($dataDir, 0755, true);
    }
    if (!is_file($resellerPath)) {
        file_put_contents($resellerPath, '[]', LOCK_EX);
    }
    $fp = @fopen($resellerPath, 'r+');
    if (!$fp || !flock($fp, LOCK_EX)) {
        if ($fp) fclose($fp);
        error_log('[BSAFE reseller] Failed to lock applications file');
        http_response_code(500);
        echo json_encode(['error' => 'Failed to save application. Please try again.']);
        exit;
    }
    $existing = [];
    $raw = stream_get_contents($fp);
    if ($raw !== false && $raw !== '') {
        $decoded = json_decode($raw, true);
        if (is_array($decoded)) {
            $existing = $decoded;
        }
    }
    $cutoff = gmdate('Y-m-d\TH:i:s\Z', time() - 30 * 86400);
    foreach ($existing as $a) {
        if (strcasecmp((string) ($a['email'] ?? ''), $email) === 0 && ((string) ($a['createdAt'] ?? '')) > $cutoff) {
            flock($fp, LOCK_UN);
            fclose($fp);
            http_response_code(400);
            echo json_encode(['error' => 'An application from this email was already submitted recently. We will contact you.']);
            exit;
        }
    }
    $existing[] = $application;
    ftruncate($fp, 0);
    rewind($fp);
    if (fwrite($fp, json_encode($existing, JSON_PRETTY_PRINT | JSON_UNESCAPED_SLASHES)) === false) {
        flock($fp, LOCK_UN);
        fclose($fp);
        http_response_code(500);
        echo json_encode(['error' => 'Failed to save application. Please try again.']);
        exit;
    }
    flock($fp, LOCK_UN);
    fclose($fp);
    echo json_encode(['status' => 'ok', 'id' => $application['id']]);
    exit;
}

// POST /api/nonprofit/apply - nonprofit application (no auth)
if ($method === 'POST' && $path === '/api/nonprofit/apply') {
    [$npWindow, $npMax] = rate_limit_config($store, 'nonprofit_apply');
    if (!rate_limit('nonprofit_apply', $dataDir, $npWindow, $npMax)) {
        http_response_code(429);
        echo json_encode(['error' => 'Too many applications. Try again later.']);
        exit;
    }
    $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
    if (isset($body['website_url']) && trim((string) $body['website_url']) !== '') {
        http_response_code(400);
        echo json_encode(['error' => 'Invalid submission. Please try again.']);
        exit;
    }
    require_once __DIR__ . '/includes/validation.php';
    $orgName = trim((string) ($body['orgName'] ?? ''));
    $contactName = trim((string) ($body['contactName'] ?? ''));
    $email = validation_email($body['email'] ?? null);
    $country = trim((string) ($body['country'] ?? ''));
    if ($orgName === '' || $contactName === '' || $email === null || $country === '') {
        http_response_code(400);
        echo json_encode(['error' => 'Organization name, contact name, email, and country are required.']);
        exit;
    }
    $application = [
        'id' => 'np-' . bin2hex(random_bytes(8)),
        'orgName' => $orgName,
        'contactName' => $contactName,
        'email' => $email,
        'phone' => isset($body['phone']) && $body['phone'] !== '' ? trim((string) $body['phone']) : null,
        'website' => isset($body['website']) && $body['website'] !== '' ? trim((string) $body['website']) : null,
        'country' => $country,
        'taxId' => isset($body['taxId']) && $body['taxId'] !== '' ? trim((string) $body['taxId']) : null,
        'notes' => isset($body['notes']) && $body['notes'] !== '' ? trim((string) $body['notes']) : null,
        'createdAt' => gmdate('Y-m-d\TH:i:s\Z'),
        'ip' => $_SERVER['REMOTE_ADDR'] ?? null,
    ];
    $npPath = $dataDir . DIRECTORY_SEPARATOR . 'nonprofit_applications.json';
    if (!is_dir($dataDir)) {
        @mkdir($dataDir, 0755, true);
    }
    if (!is_file($npPath)) {
        file_put_contents($npPath, '[]', LOCK_EX);
    }
    $fp = @fopen($npPath, 'r+');
    if (!$fp || !flock($fp, LOCK_EX)) {
        if ($fp) fclose($fp);
        error_log('[BSAFE nonprofit] Failed to lock applications file');
        http_response_code(500);
        echo json_encode(['error' => 'Failed to save application. Please try again.']);
        exit;
    }
    $existing = [];
    $raw = stream_get_contents($fp);
    if ($raw !== false && $raw !== '') {
        $decoded = json_decode($raw, true);
        if (is_array($decoded)) {
            $existing = $decoded;
        }
    }
    $cutoff = gmdate('Y-m-d\TH:i:s\Z', time() - 30 * 86400);
    foreach ($existing as $a) {
        if (strcasecmp((string) ($a['email'] ?? ''), $email) === 0 && ((string) ($a['createdAt'] ?? '')) > $cutoff) {
            flock($fp, LOCK_UN);
            fclose($fp);
            http_response_code(400);
            echo json_encode(['error' => 'An application from this email was already submitted recently. We will contact you.']);
            exit;
        }
    }
    $existing[] = $application;
    ftruncate($fp, 0);
    rewind($fp);
    if (fwrite($fp, json_encode($existing, JSON_PRETTY_PRINT | JSON_UNESCAPED_SLASHES)) === false) {
        flock($fp, LOCK_UN);
        fclose($fp);
        http_response_code(500);
        echo json_encode(['error' => 'Failed to save application. Please try again.']);
        exit;
    }
    flock($fp, LOCK_UN);
    fclose($fp);
    echo json_encode(['status' => 'ok', 'id' => $application['id']]);
    exit;
}

// POST /api/reseller/purchase - reseller API (X-Api-Key auth)
if ($method === 'POST' && $path === '/api/reseller/purchase') {
    if (!rate_limit('reseller_purchase', $dataDir, 60, 30)) {
        http_response_code(429);
        echo json_encode(['error' => 'Too many requests. Try again later.']);
        exit;
    }
    require_once __DIR__ . '/includes/reseller.php';
    $apiKey = trim($_SERVER['HTTP_X_API_KEY'] ?? '');
    if ($apiKey === '' && function_exists('apache_request_headers')) {
        $h = apache_request_headers();
        $apiKey = trim($h['X-Api-Key'] ?? $h['x-api-key'] ?? '');
    }
    $resellerAccount = reseller_find_by_api_key($dataDir, $apiKey);
    if (!$resellerAccount) {
        http_response_code(401);
        echo json_encode(['error' => 'Invalid or missing API key. Use X-Api-Key header.']);
        exit;
    }
    if (!rate_limit_by_id('reseller_purchase_reseller', ($resellerAccount['id'] ?? '') . ($resellerAccount['apiKeyHash'] ?? ''), $dataDir, 60, 60)) {
        http_response_code(429);
        echo json_encode(['error' => 'Rate limit exceeded. Try again later.']);
        exit;
    }
    $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
    $planId = cleanText($body['planId'] ?? 'reseller', 32);
    $seats = max(1, min(5000, (int) ($body['seats'] ?? 1)));
    $endCustomerEmail = isset($body['email']) && $body['email'] !== '' ? strtolower(trim((string) $body['email'])) : null;
    $idempotencyKeyRaw = isset($body['idempotencyKey']) ? trim((string) $body['idempotencyKey']) : null;
    $idempotencyKey = ($idempotencyKeyRaw !== '' && preg_match('/^[a-zA-Z0-9_-]{1,64}$/', $idempotencyKeyRaw)) ? $idempotencyKeyRaw : null;
    $plan = findPlan($plans, $planId);
    if (!$plan) {
        http_response_code(400);
        echo json_encode(['error' => 'Invalid planId.']);
        exit;
    }
    if ($plan['id'] !== 'reseller') {
        http_response_code(400);
        echo json_encode(['error' => 'Reseller API only supports planId reseller.']);
        exit;
    }
    require_once __DIR__ . '/includes/validation.php';
    $userId = null;
    $endCustomerEmailValid = validation_email($endCustomerEmail);
    if ($endCustomerEmailValid !== null) {
        $user = $store->findUserByEmail($endCustomerEmailValid);
        if (!$user) {
            $uid = 'usr-' . auth_generate_license_key();
            $hash = auth_hash_password(bin2hex(random_bytes(24)));
            $now = isoUtc();
            $store->createUser($uid, $endCustomerEmailValid, $hash, $now, '', '');
            $userId = $uid;
            $ip = $_SERVER['REMOTE_ADDR'] ?? '?';
            $store->addActivityLog('account_created', $ip, '/api/reseller/purchase', json_encode(['email' => $endCustomerEmailValid, 'userId' => $uid, 'source' => 'reseller_api']), $now);
        } else {
            $userId = (string) ($user['id'] ?? '');
        }
    }
    if ($userId === null) {
        $resellerUser = $store->findUserByEmail($resellerAccount['email'] ?? '');
        if (!$resellerUser) {
            http_response_code(500);
            echo json_encode(['error' => 'Reseller user not found. Contact support.']);
            exit;
        }
        $userId = (string) ($resellerUser['id'] ?? '');
    }
    $licenseId = 'lic-' . auth_generate_license_key();
    $licenseKey = auth_generate_license_key();
    $now = isoUtc();
    $providerPaymentId = $idempotencyKey
        ? 'reseller-' . ($resellerAccount['id'] ?? '') . '-idem-' . $idempotencyKey
        : 'reseller-' . ($resellerAccount['id'] ?? '') . '-' . $licenseId;
    $out = $store->createLicenseAndPaymentIfNew([
        'paymentProvider' => 'reseller_api',
        'paymentProviderId' => $providerPaymentId,
        'userId' => $userId,
        'planId' => $plan['id'],
        'seatLimit' => $seats,
        'amountCents' => 0,
        'currency' => 'usd',
        'now' => $now,
        'newId' => $licenseId,
        'newLicenseKey' => $licenseKey,
        'newPaymentId' => 'pay-' . auth_generate_license_key(),
        'returnExistingLicenseKey' => true,
    ]);
    try {
        $store->addAuditEvent('reseller.purchase', json_encode([
            'resellerId' => $resellerAccount['id'] ?? '',
            'resellerEmail' => $resellerAccount['email'] ?? '',
            'licenseId' => $out['created'] ? $licenseId : null,
            'licenseKey' => $out['licenseKey'] ?? null,
            'seats' => $seats,
            'endCustomerEmail' => $endCustomerEmail,
            'created' => $out['created'],
        ]), $now);
    } catch (Throwable $e) {
        error_log('BSAFE audit: ' . $e->getMessage());
    }
    if ($out['created']) {
        // Reseller volume is credited only when an actual settled payment is observed
        // (Stripe checkout.session.completed / PayPal capture). The API purchase path
        // creates licenses with amountCents = 0, so it does NOT count toward
        // RESELLER_TIER_TARGETS. Comping or wholesale activity must go through
        // a real payment or a separately audited admin action.
        echo json_encode(['status' => 'ok', 'licenseKey' => $out['licenseKey'], 'planId' => $plan['id'], 'seatLimit' => $seats]);
    } else {
        echo json_encode([
            'status' => 'ok',
            'licenseKey' => $out['licenseKey'] ?? null,
            'planId' => $plan['id'],
            'seatLimit' => $seats,
            'duplicate' => true,
        ]);
    }
    exit;
}

// GET /api/store/billing - whether card (Stripe) and PayPal are configured (for store page UI)
if ($method === 'GET' && $path === '/api/store/billing') {
    $billingCfg = get_billing_cfg($store, $cfg);
    echo json_encode([
        'hasCard' => !empty($billingCfg['stripe_secret_key']),
        'hasPaypal' => !empty($billingCfg['paypal_client_id']) && !empty($billingCfg['paypal_client_secret']),
        'siteUrl' => rtrim($billingCfg['site_url'], '/'),
        'offerSubscriptions' => $store->getSiteSetting('store_offer_subscriptions') === '1',
    ]);
    exit;
}

// Store: create-upgrade-checkout (upgrade plan or convert subscription to perpetual)
if ($method === 'POST' && $path === '/api/store/create-upgrade-checkout') {
    api_require_csrf();
    if (!rate_limit_checkout($dataDir)) {
        http_response_code(429);
        echo json_encode(['error' => 'Too many checkout attempts. Try again in a minute.', 'code' => 'rate_limit_checkout']);
        exit;
    }
    $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
    $licenseId = cleanText($body['licenseId'] ?? null, 64);
    $newPlanId = cleanText($body['newPlanId'] ?? null, 32);
    $newType = strtolower(trim((string) ($body['newType'] ?? 'perpetual')));
    if ($newType !== 'subscription') $newType = 'perpetual';
    $paymentMethod = strtolower(trim((string) ($body['paymentMethod'] ?? 'card')));
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Sign in to upgrade.', 'code' => 'sign_in_required', 'unauthorized' => true]);
        exit;
    }
    $lic = $licenseId !== '' ? $store->getLicenseById($licenseId) : null;
    if (!$lic) {
        http_response_code(404);
        echo json_encode(['error' => 'License not found.']);
        exit;
    }
    $ownerId = $store->getLicenseOwner($licenseId);
    if ($ownerId !== $userId) {
        http_response_code(403);
        echo json_encode(['error' => 'Not allowed for this license.']);
        exit;
    }
    $currentExpires = trim((string) ($lic['expiresAt'] ?? ''));
    if ($currentExpires === '' && $newType === 'subscription') {
        http_response_code(400);
        echo json_encode(['error' => 'Cannot change perpetual license to subscription. Once paid for permanent, it cannot be taken away.']);
        exit;
    }
    $plan = findPlan($plans, $newPlanId);
    if (!$plan) {
        http_response_code(400);
        echo json_encode(['error' => 'Invalid plan.']);
        exit;
    }
    $seats = max(1, min(5000, (int) ($body['seats'] ?? ($lic['seatLimit'] ?? 1))));
    $priceCents = isset($plan['priceCents']) && $plan['priceCents'] !== null ? (int) $plan['priceCents'] : null;
    $priceCentsPerpetual = isset($plan['priceCentsPerpetual']) && $plan['priceCentsPerpetual'] !== null ? (int) $plan['priceCentsPerpetual'] : null;
    $catalogSubCents = $priceCents;
    $catalogPermCents = $priceCentsPerpetual;
    $userType = $store->getUserType($userId);
    if ($newPlanId === 'not_for_profit' && $userType !== 'nonprofit') {
        http_response_code(403);
        echo json_encode(['error' => 'Apply for nonprofit status first, then purchase this plan.']);
        exit;
    }
    apply_nonprofit_pricing_from_small_business($priceCents, $priceCentsPerpetual, $newPlanId, $plans, $userType);
    if ($userType === 'reseller') {
        require_once __DIR__ . '/includes/reseller.php';
        $overview = $store->getAccountOverview($userId);
        $email = trim(strtolower((string) ($overview['profile']['email'] ?? '')));
        $resellerAccount = $email !== '' ? reseller_find_by_email($dataDir, $email) : null;
        if ($resellerAccount) {
            $priceCents = reseller_get_price_for_plan($resellerAccount, $newPlanId, $priceCents) ?? $priceCents;
            $priceCentsPerpetual = reseller_get_price_for_plan($resellerAccount, $newPlanId, $priceCentsPerpetual) ?? $priceCentsPerpetual;
        }
    }
    $effectivePriceCents = ($newType === 'perpetual' && $priceCentsPerpetual !== null && $priceCentsPerpetual > 0) ? $priceCentsPerpetual : $priceCents;
    if ($effectivePriceCents === null || $effectivePriceCents <= 0) {
        http_response_code(400);
        echo json_encode(['error' => 'This plan has no upgrade price. Contact support.']);
        exit;
    }
    $activationCount = $store->countActivationsForLicense($licenseId);
    if ($seats < $activationCount) {
        http_response_code(400);
        echo json_encode(['error' => 'Cannot reduce to ' . $seats . ' seats: license has ' . $activationCount . ' active machine(s). Revoke activations first.']);
        exit;
    }
    require_once __DIR__ . '/includes/billing.php';
    $billingCfg = get_billing_cfg($store, $cfg);
    $scriptDir = dirname($_SERVER['SCRIPT_NAME'] ?? '');
    $basePath = ($scriptDir !== '/' && $scriptDir !== '\\' && $scriptDir !== '.') ? rtrim($scriptDir, '/\\') : '';
    $pathPrefix = ($basePath !== '') ? trim($basePath, '/') . '/' : '';
    $baseUrl = billing_checkout_origin_for_redirects($billingCfg, $cfg);
    if ($baseUrl === '') {
        http_response_code(500);
        echo json_encode(['error' => 'Site URL not configured.']);
        exit;
    }
    $planName = $plan['name'] ?? $newPlanId;
    $upgradeLabel = $newType === 'perpetual' ? 'Convert to perpetual' : 'Upgrade plan';
    $successUrl = $baseUrl . '/' . $pathPrefix . 'store/success';
    $cancelUrl = $baseUrl . '/' . $pathPrefix . 'account';
    $paypalReturnUrl = $baseUrl . '/' . $pathPrefix . 'api/store/paypal/return';
    $overview = $store->getAccountOverview($userId);
    $customerEmail = trim(strtolower((string) ($overview['profile']['email'] ?? '')));
    $extraMetadata = ['licenseId' => $licenseId, 'upgradeType' => 'upgrade'];
    if ($paymentMethod === 'card' && !empty($billingCfg['stripe_secret_key'])) {
        try {
            $stripePriceId = stripe_resolve_price_id_for_checkout($billingCfg, $newPlanId, $newType, $effectivePriceCents, $catalogSubCents, $catalogPermCents);
            $checkoutUrl = stripe_create_checkout_session($billingCfg, $userId, $newPlanId, $planName . ' - ' . $upgradeLabel, $seats, $effectivePriceCents, $successUrl, $cancelUrl, $customerEmail, $newType, $extraMetadata, null, null, $stripePriceId);
            echo json_encode(['checkoutUrl' => $checkoutUrl]);
        } catch (Throwable $e) {
            error_log('[BSAFE upgrade-checkout Stripe] ' . $e->getMessage());
            http_response_code(500);
            echo json_encode(['error' => 'Payment setup failed. Please try again.']);
        }
        exit;
    }
    if ($newType === 'subscription' && $paymentMethod === 'paypal') {
        http_response_code(400);
        echo json_encode(['error' => 'PayPal is only available for perpetual purchases. Use a card for subscription billing.']);
        exit;
    }
    if ($paymentMethod === 'paypal' && !empty($billingCfg['paypal_client_id']) && !empty($billingCfg['paypal_client_secret'])) {
        try {
            $out = paypal_create_order($billingCfg, $userId, $newPlanId, $planName . ' - ' . $upgradeLabel, $seats, $effectivePriceCents, $paypalReturnUrl, $cancelUrl, $newType, [$licenseId, 'upgrade'], null, null);
            echo json_encode(['checkoutUrl' => $out['checkoutUrl']]);
        } catch (Throwable $e) {
            error_log('[BSAFE upgrade-checkout PayPal] ' . $e->getMessage());
            http_response_code(500);
            echo json_encode(['error' => 'PayPal failed. Please try again.']);
        }
        exit;
    }
    http_response_code(400);
    echo json_encode(['error' => 'Configure Stripe or PayPal in Admin > Billing.']);
    exit;
}

// Store: create-checkout (free/trial/not_for_profit direct; paid plans via Stripe or PayPal)
if ($method === 'POST' && $path === '/api/store/create-checkout') {
    api_require_csrf();
    if (!rate_limit_checkout($dataDir)) {
        http_response_code(429);
        echo json_encode(['error' => 'Too many checkout attempts. Try again in a minute.', 'code' => 'rate_limit_checkout']);
        exit;
    }
    $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
    $planId = cleanText($body['planId'] ?? null, 32);
    $seats = max(1, min(5000, (int) ($body['seats'] ?? 1)));
    $paymentMethod = strtolower(trim((string) ($body['paymentMethod'] ?? 'card')));
    $storeOffersSubscriptions = $store->getSiteSetting('store_offer_subscriptions') === '1';
    if (!$storeOffersSubscriptions) {
        $purchaseType = 'perpetual';
    } else {
        $purchaseType = strtolower(trim((string) ($body['purchaseType'] ?? 'subscription')));
        if ($purchaseType !== 'perpetual') {
            $purchaseType = 'subscription';
        }
    }
    $plan = findPlan($plans, $planId);
    if (!$plan) {
        http_response_code(400);
        echo json_encode(['error' => 'Invalid plan.', 'code' => 'invalid_plan']);
        exit;
    }
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Sign in to purchase.', 'code' => 'sign_in_required', 'unauthorized' => true]);
        exit;
    }
    $priceCents = isset($plan['priceCents']) && $plan['priceCents'] !== null ? (int) $plan['priceCents'] : null;
    $priceCentsPerpetual = isset($plan['priceCentsPerpetual']) && $plan['priceCentsPerpetual'] !== null ? (int) $plan['priceCentsPerpetual'] : null;
    $catalogSubCents = $priceCents;
    $catalogPermCents = $priceCentsPerpetual;
    $userType = $store->getUserType($userId);
    if ($planId === 'not_for_profit' && $userType !== 'nonprofit') {
        http_response_code(403);
        echo json_encode(['error' => 'Apply for nonprofit status first, then purchase this plan.', 'code' => 'nonprofit_required']);
        exit;
    }
    apply_nonprofit_pricing_from_small_business($priceCents, $priceCentsPerpetual, $planId, $plans, $userType);
    if ($userType === 'reseller') {
        require_once __DIR__ . '/includes/reseller.php';
        $overview = $store->getAccountOverview($userId);
        $email = trim(strtolower((string) ($overview['profile']['email'] ?? '')));
        $resellerAccount = $email !== '' ? reseller_find_by_email($dataDir, $email) : null;
        if ($resellerAccount) {
            $priceCents = reseller_get_price_for_plan($resellerAccount, $planId, $priceCents) ?? $priceCents;
            $priceCentsPerpetual = reseller_get_price_for_plan($resellerAccount, $planId, $priceCentsPerpetual) ?? $priceCentsPerpetual;
        }
    }
    if (!$storeOffersSubscriptions) {
        $hasPerm = $priceCentsPerpetual !== null && $priceCentsPerpetual > 0;
        $hasSubOnly = ($priceCents !== null && $priceCents > 0) && !$hasPerm;
        if ($hasSubOnly) {
            http_response_code(400);
            echo json_encode([
                'error' => 'The store is set to one-time purchase only, but this plan has no outright price. Set an outright (perpetual) price in Admin > Products, or enable subscriptions on the public store.',
                'code' => 'perpetual_price_required',
            ]);
            exit;
        }
    }
    $effectivePriceCents = ($purchaseType === 'perpetual' && $priceCentsPerpetual !== null && $priceCentsPerpetual > 0) ? $priceCentsPerpetual : $priceCents;

    // Paid plan: Stripe or PayPal checkout (USD only)
    if ($effectivePriceCents !== null && $effectivePriceCents > 0) {
        require_once __DIR__ . '/includes/billing.php';
        $billingCfg = get_billing_cfg($store, $cfg);
        $scriptDir = dirname($_SERVER['SCRIPT_NAME'] ?? '');
        $basePath = ($scriptDir !== '/' && $scriptDir !== '\\' && $scriptDir !== '.') ? rtrim($scriptDir, '/\\') : '';
        $pathPrefix = ($basePath !== '') ? trim($basePath, '/') . '/' : '';
        $baseUrl = billing_checkout_origin_for_redirects($billingCfg, $cfg);
        if ($baseUrl === '') {
            http_response_code(500);
            echo json_encode(['error' => 'Site URL not configured. Set it in Admin > Billing.', 'code' => 'billing_site_url_missing']);
            exit;
        }
        $planName = $plan['name'] ?? $planId;
        $successUrl = $baseUrl . '/' . $pathPrefix . 'store/success';
        $cancelUrl = $baseUrl . '/' . $pathPrefix . 'store';
        $paypalReturnUrl = $baseUrl . '/' . $pathPrefix . 'api/store/paypal/return';
        if ($paymentMethod === 'card' && !empty($billingCfg['stripe_secret_key'])) {
            try {
                $overview = $store->getAccountOverview($userId);
                $customerEmail = trim(strtolower((string) ($overview['profile']['email'] ?? '')));
                $stripePriceId = stripe_resolve_price_id_for_checkout($billingCfg, $planId, $purchaseType, $effectivePriceCents, $catalogSubCents, $catalogPermCents);
                $checkoutUrl = stripe_create_checkout_session($billingCfg, $userId, $planId, $planName, $seats, $effectivePriceCents, $successUrl, $cancelUrl, $customerEmail, $purchaseType, [], null, null, $stripePriceId);
                echo json_encode(['checkoutUrl' => $checkoutUrl]);
            } catch (Throwable $e) {
                error_log('[BSAFE create-checkout Stripe] ' . $e->getMessage());
                $errMsg = substr(preg_replace('/\s+/', ' ', $e->getMessage()), 0, 200);
                activity_record($store, 'error', $_SERVER['REMOTE_ADDR'] ?? '?', $path, [
                    'reason' => 'checkout_stripe_failed',
                    'planId' => $planId,
                    'userId' => substr($userId, 0, 12) . '...',
                    'message' => $errMsg,
                ]);
                http_response_code(500);
                $msg = 'Payment setup failed. Please try again or use another payment method.';
                if (billing_expose_payment_errors_to_client($cfg)) {
                    $msg = 'Payment setup failed: ' . $e->getMessage();
                } elseif (stripos($e->getMessage(), 'curl') !== false || stripos($e->getMessage(), 'allow_url_fopen') !== false || stripos($e->getMessage(), 'HTTP request failed') !== false) {
                    $msg = 'Payment setup failed. Your server needs the PHP curl extension (or allow_url_fopen) to reach Stripe. Ask your host to enable the curl extension in PHP.';
                } elseif (stripos($e->getMessage(), 'issuer') !== false || stripos($e->getMessage(), 'certificate') !== false || stripos($e->getMessage(), 'SSL') !== false || stripos($e->getMessage(), 'errno 77') !== false) {
                    $msg = 'Payment setup failed. SSL certificate verification failed. Set billing_cafile in config.php to the path of a CA bundle (download from https://curl.se/ca/cacert.pem), or set billing_ssl_verify to false for dev only.';
                }
                echo json_encode(['error' => $msg, 'code' => 'payment_stripe_failed']);
            }
            exit;
        }
        if ($paymentMethod === 'paypal' && !empty($billingCfg['paypal_client_id']) && !empty($billingCfg['paypal_client_secret'])) {
            if ($purchaseType === 'subscription') {
                http_response_code(400);
                echo json_encode(['error' => 'Recurring subscriptions use Stripe (card). PayPal checkout is for one-time perpetual purchases only. Choose Card or buy a perpetual license.', 'code' => 'paypal_subscription_not_supported']);
                exit;
            }
            try {
                $out = paypal_create_order($billingCfg, $userId, $planId, $planName, $seats, $effectivePriceCents, $paypalReturnUrl, $cancelUrl, $purchaseType, [], null, null);
                echo json_encode(['checkoutUrl' => $out['checkoutUrl']]);
            } catch (Throwable $e) {
                error_log('[BSAFE create-checkout PayPal] ' . $e->getMessage());
                $errMsg = substr(preg_replace('/\s+/', ' ', $e->getMessage()), 0, 200);
                activity_record($store, 'error', $_SERVER['REMOTE_ADDR'] ?? '?', $path, [
                    'reason' => 'checkout_paypal_failed',
                    'planId' => $planId,
                    'userId' => substr($userId, 0, 12) . '...',
                    'message' => $errMsg,
                ]);
                http_response_code(500);
                $msg = 'PayPal failed. Please try again or use another payment method.';
                if (billing_expose_payment_errors_to_client($cfg)) {
                    $msg = 'PayPal failed: ' . $e->getMessage();
                } elseif (stripos($e->getMessage(), 'curl') !== false || stripos($e->getMessage(), 'allow_url_fopen') !== false || stripos($e->getMessage(), 'HTTP request failed') !== false) {
                    $msg = 'PayPal failed. Your server needs the PHP curl extension (or allow_url_fopen) to reach PayPal. Ask your host to enable the curl extension in PHP.';
                } elseif (stripos($e->getMessage(), 'issuer') !== false || stripos($e->getMessage(), 'certificate') !== false || stripos($e->getMessage(), 'SSL') !== false || stripos($e->getMessage(), 'errno 77') !== false) {
                    $msg = 'PayPal failed. SSL certificate verification failed. Set billing_cafile in config.php to the path of a CA bundle (download from https://curl.se/ca/cacert.pem), or set billing_ssl_verify to false for dev only.';
                }
                echo json_encode(['error' => $msg, 'code' => 'payment_paypal_failed']);
            }
            exit;
        }
        if ($paymentMethod === 'card') {
            http_response_code(400);
            echo json_encode(['error' => 'Card payments not configured. Set Stripe secret key in Admin > Billing.', 'code' => 'billing_stripe_not_configured']);
            exit;
        }
        if ($paymentMethod === 'paypal') {
            http_response_code(400);
            echo json_encode(['error' => 'PayPal not configured. Set PayPal credentials in Admin > Billing.', 'code' => 'billing_paypal_not_configured']);
            exit;
        }
        http_response_code(400);
        echo json_encode(['error' => 'Choose card or PayPal.', 'code' => 'invalid_payment_method']);
        exit;
    }
    $hasListPrice = (isset($plan['priceCents']) && $plan['priceCents'] !== null && (int) $plan['priceCents'] > 0)
        || (isset($plan['priceCentsPerpetual']) && $plan['priceCentsPerpetual'] !== null && (int) $plan['priceCentsPerpetual'] > 0);
    if ($hasListPrice && ($effectivePriceCents === null || $effectivePriceCents <= 0)) {
        http_response_code(400);
        echo json_encode(['error' => 'This plan requires payment. Try another purchase type or contact support.']);
        exit;
    }
    if ($planId === 'not_for_profit' && ($effectivePriceCents === null || $effectivePriceCents <= 0)) {
        http_response_code(400);
        echo json_encode(['error' => 'Nonprofit pricing unavailable. Contact support.']);
        exit;
    }
    $overview = $store->getAccountOverview($userId);
    $email = trim(strtolower($overview['profile']['email'] ?? ''));

    if ($planId === 'trial') {
        if ($email === '') {
            http_response_code(400);
            echo json_encode(['error' => 'Account email is required for trial.']);
            exit;
        }
        // Audit W7.4: cap "one trial per email" by canonical mailbox, not
        // raw text, so user@gmail.com / u.s.e.r@gmail.com / user+1@gmail.com
        // all collapse to the same trial slot. We still pass the canonical
        // form to the store layer (which uses it as the trial_used_emails
        // PRIMARY KEY) so a second sign-up under a tag variant collides at
        // the DB layer too.
        $emailCanonical = bsafe_canonical_email_for_cap($email);
        if ($emailCanonical === '') $emailCanonical = $email;
        $licenseKey = auth_generate_license_key();
        $licId = 'lic-' . bin2hex(random_bytes(16));
        $now = isoUtc();
        $expiresAt = gmdate('Y-m-d\TH:i:s\Z', time() + 7 * 24 * 60 * 60);
        try {
            $claim = $store->claimTrialIfFirst($userId, $emailCanonical, $licId, $licenseKey, $expiresAt, $now);
        } catch (Throwable $e) {
            error_log('[BSAFE trial issuance] ' . $e->getMessage());
            http_response_code(500);
            echo json_encode(['error' => 'Trial issuance failed. Please try again.', 'code' => 'trial_issuance_failed']);
            exit;
        }
        if (!($claim['claimed'] ?? false)) {
            $reason = $claim['reason'] ?? 'trial_already_used';
            http_response_code(409);
            $msg = $reason === 'user_already_has_trial'
                ? 'This account already has a trial license.'
                : 'One trial per email address. You have already used a trial with this email.';
            echo json_encode(['error' => $msg, 'code' => $reason]);
            exit;
        }
        echo json_encode(['status' => 'ok', 'licenseKey' => $licenseKey, 'expiresAt' => $expiresAt]);
        exit;
    }

    if ($planId === 'enterprise' || $planId === 'reseller') {
        http_response_code(400);
        echo json_encode(['error' => 'Contact us for pricing for this plan.']);
        exit;
    }
    // Audit W13.D: enterprise_eval is sales-issued only. The /api/plans
    // catalog already filters it out, but a hand-crafted POST should also
    // be refused with a clear "contact sales" message instead of a generic 400.
    if ($planId === 'enterprise_eval' || !empty($plan['salesIssuedOnly'])) {
        http_response_code(400);
        echo json_encode([
            'error' => 'Enterprise evaluations are issued by sales. Contact sales@bsafesoft.com to request a 30-day evaluation key.',
            'code' => 'sales_issued_only',
        ]);
        exit;
    }

    $existing = array_filter($overview['licenses'] ?? [], function ($lic) use ($planId) {
        return ($lic['planId'] ?? '') === $planId;
    });
    if (count($existing) > 0) {
        http_response_code(409);
        echo json_encode(['error' => 'You already have a license for this plan.']);
        exit;
    }
    $licenseKey = auth_generate_license_key();
    $licId = 'lic-' . bin2hex(random_bytes(16));
    $now = isoUtc();
    $store->insertLicense($licId, $licenseKey, $userId, $planId, $seats, $now, '');
    echo json_encode(['status' => 'ok', 'licenseKey' => $licenseKey]);
    exit;
}

// Complete Stripe session: create license when signed-in purchaser lands on success page (fallback when webhook not configured).
// SECURITY: Must match portal user to Checkout Session metadata.userId; never return license keys in this HTTP response.
//
// This endpoint used to emit `{"created":false,"error":"..."}` with HTTP 200
// in several "still pending / not your session" branches. That made it look
// like a successful response with confusing payload, and it dumped raw JSON
// on anyone who pasted the URL into a browser. We now set proper status
// codes AND go through bsafe_api_error for browser navigations so a stale
// /api/store/complete-session?session_id=... bookmark renders a friendly
// page rather than JSON. The success page polls this endpoint via fetch()
// (Accept: */*) so it still gets JSON, untouched.
if ($method === 'GET' && $path === '/api/store/complete-session') {
    if (bsafe_request_prefers_html()) {
        // Direct browser hit (link click, bookmark) - no point dumping API
        // diagnostics; just send them home. The actual success page renders
        // with /store/success and posts to this endpoint via JS.
        $base = $GLOBALS['basePath'] ?? '';
        $home = $base ? rtrim($base, '/') . '/' : '/';
        bsafe_standalone_page('Checkout', 'Checkout has finished. Open your account to view your licenses.', $home, 'Go to account', $base, 200);
        exit;
    }
    header('Content-Type: application/json; charset=utf-8');
    $sessionId = trim((string) ($_GET['session_id'] ?? ''));
    if ($sessionId === '') {
        http_response_code(400);
        echo json_encode(['created' => false, 'error' => 'Missing session_id', 'code' => 'missing_session_id']);
        exit;
    }
    if ($authSecret === '' || $authSecret === null) {
        http_response_code(503);
        echo json_encode(['created' => false, 'error' => 'Auth not configured.']);
        exit;
    }
    $portalUserId = api_get_user_id($authSecret);
    if ($portalUserId === null || $portalUserId === '') {
        http_response_code(401);
        echo json_encode(['created' => false, 'error' => 'Sign in with the account you used for checkout, then reload this page.', 'unauthorized' => true, 'code' => 'sign_in_required']);
        exit;
    }
    require_once __DIR__ . '/includes/billing.php';
    $billingCfg = get_billing_cfg($store, $cfg);
    if (empty($billingCfg['stripe_secret_key'])) {
        http_response_code(503);
        echo json_encode(['created' => false, 'error' => 'Stripe not configured', 'code' => 'stripe_not_configured']);
        exit;
    }
    try {
        $session = stripe_retrieve_session($billingCfg, $sessionId);
    } catch (Throwable $e) {
        error_log('[BSAFE complete-session] ' . $e->getMessage());
        http_response_code(502);
        echo json_encode(['created' => false, 'error' => 'Could not retrieve session', 'code' => 'session_lookup_failed']);
        exit;
    }
    $paymentStatus = $session['payment_status'] ?? $session['status'] ?? '';
    $sessMode = $session['mode'] ?? '';
    $sessSub = is_string($session['subscription'] ?? null) ? $session['subscription'] : '';
    if ($sessMode !== 'subscription' || $sessSub === '') {
        if ($paymentStatus !== 'paid' && $paymentStatus !== 'complete') {
            // Pending/incomplete checkout: 202 Accepted is the closest match
            // (request known, work not yet done). The success page treats
            // any non-2xx as "show pending" and polls again.
            http_response_code(202);
            echo json_encode(['created' => false, 'error' => 'Payment not complete', 'code' => 'payment_pending']);
            exit;
        }
    }
    $userId = (string) ($session['metadata']['userId'] ?? '');
    $planId = $session['metadata']['planId'] ?? '';
    $seatsRaw = $session['metadata']['seats'] ?? '1';
    $purchaseType = ($session['metadata']['purchaseType'] ?? '') === 'perpetual' ? 'perpetual' : 'subscription';
    $upgradeLicId = trim((string) ($session['metadata']['licenseId'] ?? ''));
    $isUpgrade = ($session['metadata']['upgradeType'] ?? '') === 'upgrade' && $upgradeLicId !== '';
    $seats = max(1, min(5000, (int) $seatsRaw));
    $plan = findPlan($plans, $planId);
    if ($userId === '' || !$plan) {
        http_response_code(400);
        echo json_encode(['created' => false, 'error' => 'Invalid session metadata', 'code' => 'invalid_session_metadata']);
        exit;
    }
    if ($userId !== $portalUserId) {
        $ip = $_SERVER['REMOTE_ADDR'] ?? '?';
        activity_record($store, 'attack', $ip, $path, [
            'status' => 403,
            'reason' => 'complete_session_user_mismatch',
            'portalUserId' => substr($portalUserId, 0, 12) . '...',
            'sessionUserId' => substr($userId, 0, 12) . '...',
        ]);
        http_response_code(403);
        echo json_encode(['created' => false, 'error' => 'This checkout belongs to another account. Sign in with the purchaser account.', 'code' => 'checkout_user_mismatch']);
        exit;
    }
    $amountCents = (int) ($session['amount_total'] ?? 0);
    $currency = strtolower($session['currency'] ?? 'usd');
    if ($currency !== 'usd') {
        http_response_code(400);
        echo json_encode(['created' => false, 'error' => 'Checkout currency must be USD.', 'code' => 'currency_not_usd']);
        exit;
    }
    $addr = $session['customer_details']['address'] ?? $session['customer_details'] ?? [];
    $metadata = [];
    if (!empty($addr['country'])) $metadata['country'] = strtoupper((string) $addr['country']);
    if (!empty($addr['state'])) $metadata['region'] = (string) $addr['state'];
    $sessionIdStored = $session['id'] ?? $sessionId;
    $createParams = [
        'paymentProvider' => 'stripe',
        'paymentProviderId' => $sessionIdStored,
        'userId' => $userId,
        'planId' => $plan['id'],
        'seatLimit' => $seats,
        'amountCents' => $amountCents,
        'currency' => $currency,
        'now' => isoUtc(),
        'newId' => 'lic-' . bin2hex(random_bytes(16)),
        'newLicenseKey' => auth_generate_license_key(),
        'newPaymentId' => 'pay-' . bin2hex(random_bytes(16)),
        'metadata' => $metadata,
        'purchaseType' => $purchaseType,
    ];
    if ($isUpgrade) {
        $createParams['upgradeLicenseId'] = $upgradeLicId;
        unset($createParams['newId'], $createParams['newLicenseKey']);
    }
    if (($session['mode'] ?? '') === 'subscription') {
        try {
            $sx = stripe_checkout_session_subscription_license_params($session, $billingCfg);
            if ($sx['stripeSubscriptionId'] !== '') {
                $createParams['subscriptionExpiresAt'] = $sx['subscriptionExpiresAt'];
                $createParams['stripeCustomerId'] = $sx['stripeCustomerId'];
                $createParams['stripeSubscriptionId'] = $sx['stripeSubscriptionId'];
                $createParams['subscriptionStatus'] = $sx['subscriptionStatus'];
                $createParams['subscriptionCancelAtPeriodEnd'] = $sx['subscriptionCancelAtPeriodEnd'];
            }
        } catch (Throwable $e) {
            error_log('[BSAFE complete-session] subscription enrich: ' . $e->getMessage());
        }
    }
    // W2.3: reconcile the amount Stripe says it charged against the catalog
    // BEFORE we mint a license. A tampered checkout (priceId swapped at the
    // edge, manipulated metadata) would otherwise hand out a paid license at
    // an attacker-chosen price.
    $expectedCents = bsafe_compute_expected_amount_cents($store, $plans, $plan, $userId, $seats, $purchaseType, $dataDir);
    if (!bsafe_reconcile_payment_amount($store, 'stripe', $sessionIdStored, $userId, $plan['id'], $seats, $purchaseType, $amountCents, $expectedCents)) {
        http_response_code(409);
        echo json_encode(['created' => false, 'error' => 'Payment amount could not be reconciled with the catalog. Support has been notified.', 'code' => 'payment_amount_mismatch']);
        exit;
    }
    $out = $store->createLicenseAndPaymentIfNew($createParams);
    if ($out['created'] && $amountCents > 0 && $store->getUserType($userId) === 'reseller') {
        require_once __DIR__ . '/includes/reseller.php';
        $overview = $store->getAccountOverview($userId);
        $email = trim(strtolower((string) ($overview['profile']['email'] ?? '')));
        $resellerAccount = $email !== '' ? reseller_find_by_email($dataDir, $email) : null;
        if ($resellerAccount) {
            reseller_add_sale($dataDir, $resellerAccount['id'] ?? '', $amountCents);
        }
    }
    $resp = ['created' => (bool) ($out['created'] ?? false)];
    if ($isUpgrade) {
        $resp['upgrade'] = true;
    }
    echo json_encode($resp);
    exit;
}

// Stripe webhook (create license on checkout.session.completed)
if ($method === 'POST' && $path === '/api/store/webhook') {
    $billingCfg = get_billing_cfg($store, $cfg);
    $webhookSecret = $billingCfg['stripe_webhook_secret'] ?? '';
    $webhookIp = $_SERVER['REMOTE_ADDR'] ?? '?';
    if ($webhookSecret === '') {
        activity_record($store, 'error', $webhookIp, $path, ['reason' => 'stripe_webhook_not_configured']);
        try {
            $store->createAlert('alt-' . bin2hex(random_bytes(16)), null, 'site', 'stripe_webhook_failed', 'error',
                'Stripe webhook failed', 'Webhook received but not configured. Set the webhook signing secret in Admin > Billing. Licenses are created via the success page fallback until fixed.',
                json_encode(['reason' => 'webhook_secret_missing']), isoUtc(), null);
        } catch (Throwable $e) {
            error_log('BSAFE webhook alert: ' . $e->getMessage());
        }
        http_response_code(400);
        echo json_encode(['error' => 'Stripe webhook not configured.']);
        exit;
    }
    $rawBody = file_get_contents('php://input') ?: '';
    $sigHeader = $_SERVER['HTTP_STRIPE_SIGNATURE'] ?? '';
    try {
        require_once __DIR__ . '/includes/billing.php';
        $event = stripe_verify_webhook($rawBody, $sigHeader, $webhookSecret);
    } catch (Throwable $e) {
        $errMsg = substr(preg_replace('/\s+/', ' ', $e->getMessage()), 0, 200);
        activity_record($store, 'error', $webhookIp, $path, ['reason' => 'stripe_webhook_verify_failed', 'message' => $errMsg]);
        try {
            $store->createAlert('alt-' . bin2hex(random_bytes(16)), null, 'site', 'stripe_webhook_failed', 'error',
                'Stripe webhook failed', 'Signature verification failed. Check that the webhook secret in Admin > Billing matches the signing secret in Stripe Dashboard.',
                json_encode(['reason' => 'signature_failed', 'message' => $errMsg]), isoUtc(), null);
        } catch (Throwable $a) {
            error_log('BSAFE webhook alert: ' . $a->getMessage());
        }
        error_log('[BSAFE Stripe webhook] ' . $e->getMessage());
        http_response_code(400);
        echo json_encode(['error' => 'Webhook verification failed.']);
        exit;
    }
    // Idempotency on event.id: Stripe will retry webhooks until they get a 2xx.
    // If the same event arrives twice, we acknowledge but skip side effects.
    //
    // W2.4: previously the catch-all on markStripeEventProcessedIfNew swallowed
    // the exception and let processing continue, which could double-issue a
    // license if the storage backend was momentarily unavailable. We now fail
    // the webhook with HTTP 500 so Stripe retries the event later, and we
    // raise an admin alert so the issue is visible.
    $eventId = (string) ($event['id'] ?? '');
    $eventType = (string) ($event['type'] ?? '');
    if ($eventId !== '' && method_exists($store, 'markStripeEventProcessedIfNew')) {
        try {
            if (!$store->markStripeEventProcessedIfNew($eventId, $eventType, isoUtc())) {
                echo json_encode(['received' => true, 'duplicate' => true]);
                exit;
            }
        } catch (Throwable $e) {
            $errMsg = substr(preg_replace('/\s+/', ' ', $e->getMessage()), 0, 200);
            error_log('[BSAFE Stripe webhook] event idempotency check failed (returning 500 for Stripe retry): ' . $errMsg);
            try {
                $store->createAlert('alt-' . bin2hex(random_bytes(16)), null, 'site',
                    'stripe_webhook_failed', 'error',
                    'Stripe webhook idempotency check failed',
                    'Could not record processed event id ' . substr($eventId, 0, 32) . '. Returning 500 so Stripe retries; license NOT created in this attempt to avoid duplicates.',
                    json_encode(['eventId' => $eventId, 'eventType' => $eventType, 'message' => $errMsg]),
                    isoUtc(), null);
            } catch (Throwable $a) {
                error_log('[BSAFE Stripe webhook alert] ' . $a->getMessage());
            }
            http_response_code(500);
            echo json_encode(['error' => 'Idempotency check failed; please retry.', 'code' => 'idempotency_check_failed']);
            exit;
        }
    }
    if (($event['type'] ?? '') === 'checkout.session.completed') {
        $session = $event['data']['object'] ?? [];
        $userId = $session['metadata']['userId'] ?? '';
        $planId = $session['metadata']['planId'] ?? '';
        $seatsRaw = $session['metadata']['seats'] ?? '1';
        $purchaseType = ($session['metadata']['purchaseType'] ?? '') === 'perpetual' ? 'perpetual' : 'subscription';
        $upgradeLicId = trim((string) ($session['metadata']['licenseId'] ?? ''));
        $isUpgrade = ($session['metadata']['upgradeType'] ?? '') === 'upgrade' && $upgradeLicId !== '';
        $seats = max(1, min(5000, (int) $seatsRaw));
        $plan = findPlan($plans, $planId);
        if ($userId !== '' && $plan) {
            $amountCents = (int) ($session['amount_total'] ?? 0);
            $currency = strtolower($session['currency'] ?? 'usd');
            $sessionId = $session['id'] ?? '';
            if ($currency !== 'usd') {
                error_log('[BSAFE Stripe webhook] checkout.session.completed skipped: currency=' . $currency . ' session=' . substr($sessionId, 0, 24));
            } else {
                $addr = $session['customer_details']['address'] ?? [];
                $metadata = [];
                if (!empty($addr['country'])) $metadata['country'] = strtoupper((string) $addr['country']);
                if (!empty($addr['state'])) $metadata['region'] = (string) $addr['state'];
                $createParams = [
                    'paymentProvider' => 'stripe',
                    'paymentProviderId' => $sessionId,
                    'userId' => $userId,
                    'planId' => $plan['id'],
                    'seatLimit' => $seats,
                    'amountCents' => $amountCents,
                    'currency' => $currency,
                    'now' => isoUtc(),
                    'newId' => 'lic-' . bin2hex(random_bytes(16)),
                    'newLicenseKey' => auth_generate_license_key(),
                    'newPaymentId' => 'pay-' . bin2hex(random_bytes(16)),
                    'metadata' => $metadata,
                    'purchaseType' => $purchaseType,
                ];
                if ($isUpgrade) {
                    $createParams['upgradeLicenseId'] = $upgradeLicId;
                    unset($createParams['newId'], $createParams['newLicenseKey']);
                }
                if (($session['mode'] ?? '') === 'subscription') {
                    try {
                        $sx = stripe_checkout_session_subscription_license_params($session, $billingCfg);
                        if ($sx['stripeSubscriptionId'] !== '') {
                            $createParams['subscriptionExpiresAt'] = $sx['subscriptionExpiresAt'];
                            $createParams['stripeCustomerId'] = $sx['stripeCustomerId'];
                            $createParams['stripeSubscriptionId'] = $sx['stripeSubscriptionId'];
                            $createParams['subscriptionStatus'] = $sx['subscriptionStatus'];
                            $createParams['subscriptionCancelAtPeriodEnd'] = $sx['subscriptionCancelAtPeriodEnd'];
                        }
                    } catch (Throwable $e) {
                        error_log('[BSAFE Stripe webhook] subscription enrich: ' . $e->getMessage());
                    }
                }
                // W2.3: reconcile actual amount against catalog. If it
                // doesn't match, do not create the license. Acknowledge the
                // webhook with 200 (a retry won't fix a bad price) and rely
                // on the admin alert for triage.
                $expectedCents = bsafe_compute_expected_amount_cents($store, $plans, $plan, $userId, $seats, $purchaseType, $dataDir);
                if (!bsafe_reconcile_payment_amount($store, 'stripe', $sessionId, $userId, $plan['id'], $seats, $purchaseType, $amountCents, $expectedCents)) {
                    echo json_encode(['received' => true, 'created' => false, 'reason' => 'amount_mismatch']);
                    exit;
                }
                try {
                    $out = $store->createLicenseAndPaymentIfNew($createParams);
                    if ($out['created'] && $amountCents > 0 && $store->getUserType($userId) === 'reseller') {
                        require_once __DIR__ . '/includes/reseller.php';
                        $overview = $store->getAccountOverview($userId);
                        $email = trim(strtolower((string) ($overview['profile']['email'] ?? '')));
                        $resellerAccount = $email !== '' ? reseller_find_by_email($dataDir, $email) : null;
                        if ($resellerAccount) {
                            reseller_add_sale($dataDir, $resellerAccount['id'] ?? '', $amountCents);
                        }
                    }
                } catch (Throwable $e) {
                    $errMsg = substr(preg_replace('/\s+/', ' ', $e->getMessage()), 0, 200);
                    activity_record($store, 'error', $webhookIp, $path, ['reason' => 'stripe_webhook_license_failed', 'userId' => substr($userId, 0, 12) . '...', 'sessionId' => substr($sessionId, 0, 20) . '...', 'message' => $errMsg]);
                    try {
                        $store->createAlert('alt-' . bin2hex(random_bytes(16)), $userId, 'site', 'stripe_webhook_failed', 'error',
                            'Stripe webhook failed', 'License creation failed for checkout. Check logs and fix the issue. Stripe will retry.',
                            json_encode(['reason' => 'license_creation_failed', 'userId' => $userId, 'sessionId' => $sessionId, 'message' => $errMsg]), isoUtc(), null);
                    } catch (Throwable $a) {
                        error_log('BSAFE webhook alert: ' . $a->getMessage());
                    }
                    error_log('[BSAFE Stripe webhook] License creation failed: ' . $e->getMessage());
                    http_response_code(500);
                    echo json_encode(['error' => 'License creation failed.']);
                    exit;
                }
            }
        }
    }
    if (($event['type'] ?? '') === 'invoice.paid') {
        $inv = $event['data']['object'] ?? [];
        $subRef = $inv['subscription'] ?? '';
        $subId = is_string($subRef) ? $subRef : '';
        if ($subId !== '') {
            $invoiceId = (string) ($inv['id'] ?? '');
            $amount = (int) ($inv['amount_paid'] ?? 0);
            $currency = strtolower((string) ($inv['currency'] ?? 'usd'));
            try {
                $sub = stripe_retrieve_subscription($billingCfg, $subId);
                $pe = (int) ($sub['current_period_end'] ?? 0);
                if ($pe > 0 && $invoiceId !== '') {
                    $store->applyStripeSubscriptionInvoicePaid($invoiceId, $subId, $amount, $currency, gmdate('Y-m-d\TH:i:s\Z', $pe), isoUtc());
                }
            } catch (Throwable $e) {
                error_log('[BSAFE Stripe webhook] invoice.paid: ' . $e->getMessage());
            }
        }
    }
    if (($event['type'] ?? '') === 'customer.subscription.updated' || ($event['type'] ?? '') === 'customer.subscription.deleted') {
        $sub = $event['data']['object'] ?? [];
        $subId = (string) ($sub['id'] ?? '');
        if ($subId !== '') {
            $licId = $store->findLicenseIdByStripeSubscriptionId($subId);
            if ($licId !== null && $licId !== '') {
                $pe = (int) ($sub['current_period_end'] ?? 0);
                $expiresAt = $pe > 0 ? gmdate('Y-m-d\TH:i:s\Z', $pe) : '';
                $patch = [
                    'subscriptionStatus' => (string) ($sub['status'] ?? ''),
                    'subscriptionCancelAtPeriodEnd' => !empty($sub['cancel_at_period_end']),
                ];
                if ($expiresAt !== '') {
                    $patch['expiresAt'] = $expiresAt;
                }
                if (($event['type'] ?? '') === 'customer.subscription.deleted') {
                    $patch['licenseStatus'] = 'expired';
                    $patch['subscriptionStatus'] = 'canceled';
                }
                $store->patchLicenseStripeBilling($licId, $patch, isoUtc());
            }
        }
    }
    if (($event['type'] ?? '') === 'charge.refunded' || ($event['type'] ?? '') === 'charge.dispute.created') {
        $obj = $event['data']['object'] ?? [];
        // Stripe charge object carries payment_intent + (for hosted checkout) the
        // checkout session is reachable via metadata.checkout_session. Either id
        // can land in our payments.provider_payment_id depending on flow; try both.
        $candidates = [];
        if (!empty($obj['payment_intent'])) $candidates[] = (string) $obj['payment_intent'];
        if (!empty($obj['id'])) $candidates[] = (string) $obj['id'];
        if (!empty($obj['charge'])) $candidates[] = (string) $obj['charge'];
        if (!empty($obj['metadata']['checkout_session'])) $candidates[] = (string) $obj['metadata']['checkout_session'];
        $foundLic = null;
        foreach ($candidates as $cand) {
            try {
                $foundLic = $store->findLicenseByStripePaymentId($cand);
            } catch (Throwable $e) {
                $foundLic = null;
            }
            if ($foundLic) break;
        }
        $isDispute = ($event['type'] ?? '') === 'charge.dispute.created';
        $reason = $isDispute ? 'dispute' : 'refund';
        $alertSeverity = $isDispute ? 'critical' : 'warning';
        if ($foundLic && !empty($foundLic['id'])) {
            try {
                $store->markLicenseRefunded((string) $foundLic['id'], $reason, isoUtc());
                $store->addAuditEvent('billing.license_revoked', json_encode([
                    'reason' => $reason,
                    'licenseId' => $foundLic['id'],
                    'userId' => $foundLic['userId'] ?? '',
                    'stripeEventId' => $eventId,
                    'amountRefunded' => (int) ($obj['amount_refunded'] ?? 0),
                ]), isoUtc());
            } catch (Throwable $e) {
                error_log('[BSAFE Stripe webhook] revoke license: ' . $e->getMessage());
            }
            try {
                $store->createAlert('alt-' . bin2hex(random_bytes(16)),
                    isset($foundLic['userId']) ? (string) $foundLic['userId'] : null,
                    'site', 'billing_revoke', $alertSeverity,
                    'License revoked: ' . $reason,
                    'A ' . $reason . ' was processed for license ' . substr((string) ($foundLic['licenseKey'] ?? ''), 0, 8) . '...; status set to refunded.',
                    json_encode(['licenseId' => $foundLic['id'], 'eventType' => $event['type']]),
                    isoUtc(), null);
            } catch (Throwable $e) {
                error_log('[BSAFE Stripe webhook] alert: ' . $e->getMessage());
            }
        } else {
            try {
                $store->createAlert('alt-' . bin2hex(random_bytes(16)), null, 'site',
                    'billing_revoke_unmatched', $alertSeverity,
                    ucfirst($reason) . ' received but license not matched',
                    'Stripe ' . $event['type'] . ' arrived for ids ' . implode(',', $candidates) . ' but no payment row matched. Investigate manually.',
                    json_encode(['candidates' => $candidates, 'eventId' => $eventId]),
                    isoUtc(), null);
            } catch (Throwable $e) {
                error_log('[BSAFE Stripe webhook] alert: ' . $e->getMessage());
            }
        }
    }
    if (($event['type'] ?? '') === 'invoice.payment_failed') {
        $invoice = $event['data']['object'] ?? [];
        $customerDetails = $invoice['customer_details'] ?? [];
        $customerEmail = $invoice['customer_email'] ?? $customerDetails['email'] ?? '';
        $user = $customerEmail ? $store->findUserByEmail($customerEmail) : null;
        if ($user && isset($user['id'])) {
            try {
                $lastErr = $invoice['last_finalization_error'] ?? [];
                $errMsg = is_array($lastErr) ? ($lastErr['message'] ?? 'Please update your payment method.') : 'Please update your payment method.';
                $detail = json_encode(['invoiceId' => $invoice['id'] ?? '', 'amount' => $invoice['amount_due'] ?? 0]);
                $store->createAlert('alt-' . bin2hex(random_bytes(16)), $user['id'], 'user', 'payment_failed', 'error',
                    'Payment failed', 'A payment attempt failed. ' . $errMsg, $detail, isoUtc(), null);
            } catch (Throwable $e) {
                error_log('BSAFE alert create failed: ' . $e->getMessage());
            }
        }
    }
    echo json_encode(['received' => true]);
    exit;
}

// PayPal return: GET with token=ORDER_ID, capture order and show success/failure HTML
if ($method === 'GET' && $path === '/api/store/paypal/return') {
    $orderId = trim((string) ($_GET['token'] ?? ''));
    $basePath = ($scriptDir = dirname($_SERVER['SCRIPT_NAME'] ?? '')) !== '/' && $scriptDir !== '.' ? rtrim($scriptDir, '/\\') : '';
    $storeLink = $basePath . '/store';
    $accountLink = $basePath . '/account';
    $baseLink = ($basePath !== '') ? $basePath . '/' : '/';
    $paypalCssVer = (string) (@filemtime(__DIR__ . DIRECTORY_SEPARATOR . 'public' . DIRECTORY_SEPARATOR . 'css' . DIRECTORY_SEPARATOR . 'style.css') ?: time());
    $paypalCssHref = htmlspecialchars($baseLink . 'css/style.css?v=' . $paypalCssVer, ENT_QUOTES, 'UTF-8');
    $billingCfg = get_billing_cfg($store, $cfg);
    if ($orderId === '' || empty($billingCfg['paypal_client_id']) || empty($billingCfg['paypal_client_secret'])) {
        header('Content-Type: text/html; charset=utf-8');
        echo '<!DOCTYPE html><html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>Checkout</title><link rel="stylesheet" href="' . $paypalCssHref . '"></head><body><div class="wrap"><div class="card"><h3>Checkout</h3><p>Missing order or PayPal not configured.</p><p><a href="' . htmlspecialchars($storeLink) . '">Return to store</a></p></div></div></body></html>';
        exit;
    }
    require_once __DIR__ . '/includes/billing.php';
    try {
        $capture = paypal_capture_order($billingCfg, $orderId);
    } catch (Throwable $e) {
        error_log('[BSAFE PayPal capture] ' . $e->getMessage());
        header('Content-Type: text/html; charset=utf-8');
        $msg = 'PayPal checkout failed. Please try again or use another payment method.';
        if (billing_expose_payment_errors_to_client($cfg)) {
            $msg = 'PayPal checkout failed: ' . $e->getMessage();
        } elseif (stripos($e->getMessage(), 'curl') !== false || stripos($e->getMessage(), 'allow_url_fopen') !== false || stripos($e->getMessage(), 'HTTP request failed') !== false) {
            $msg = 'PayPal failed. Your server needs the PHP curl extension (or allow_url_fopen) to reach PayPal. Ask your host to enable the curl extension in PHP.';
        } elseif (stripos($e->getMessage(), 'issuer') !== false || stripos($e->getMessage(), 'certificate') !== false || stripos($e->getMessage(), 'SSL') !== false || stripos($e->getMessage(), 'errno 77') !== false) {
            $msg = 'PayPal failed. SSL certificate verification failed. Set billing_cafile in config.php to the path of a CA bundle (download from https://curl.se/ca/cacert.pem), or set billing_ssl_verify to false for dev only.';
        }
        echo '<!DOCTYPE html><html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>PayPal failed</title><link rel="stylesheet" href="' . $paypalCssHref . '"></head><body><div class="wrap"><div class="card"><h3>PayPal checkout failed</h3><p>' . htmlspecialchars($msg) . '</p><p><a href="' . htmlspecialchars($storeLink) . '">Return to store</a></p></div></div></body></html>';
        exit;
    }
    $status = strtoupper($capture['status'] ?? '');
    if ($status !== 'COMPLETED') {
        header('Content-Type: text/html; charset=utf-8');
        echo '<!DOCTYPE html><html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>PayPal</title><link rel="stylesheet" href="' . $paypalCssHref . '"></head><body><div class="wrap"><div class="card"><h3>Payment not completed</h3><p><a href="' . htmlspecialchars($storeLink) . '">Return to store</a></p></div></div></body></html>';
        exit;
    }
    $unit = $capture['purchase_units'][0] ?? [];
    $customId = $unit['custom_id'] ?? '';
    $parts = explode('|', $customId);
    if (count($parts) < 3) {
        header('Content-Type: text/html; charset=utf-8');
        echo '<!DOCTYPE html><html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>Checkout</title><link rel="stylesheet" href="' . $paypalCssHref . '"></head><body><div class="wrap"><div class="card"><h3>Invalid checkout data</h3><p><a href="' . htmlspecialchars($storeLink) . '">Return to store</a></p></div></div></body></html>';
        exit;
    }
    $userId = $parts[0] ?? '';
    $planId = $parts[1] ?? '';
    $seatsRaw = $parts[2] ?? '1';
    $purchaseType = (isset($parts[3]) && $parts[3] === 'perpetual') ? 'perpetual' : 'subscription';
    $upgradeLicId = trim((string) ($parts[4] ?? ''));
    $isUpgrade = (isset($parts[5]) && $parts[5] === 'upgrade') && $upgradeLicId !== '';
    $plan = findPlan($plans, $planId);
    $seats = max(1, min(5000, (int) $seatsRaw));
    if (!$plan) {
        header('Content-Type: text/html; charset=utf-8');
        echo '<!DOCTYPE html><html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>Checkout</title><link rel="stylesheet" href="' . $paypalCssHref . '"></head><body><div class="wrap"><div class="card"><h3>Plan not found</h3><p><a href="' . htmlspecialchars($storeLink) . '">Return to store</a></p></div></div></body></html>';
        exit;
    }
    $captures = $unit['payments']['captures'] ?? [];
    $firstCapture = $captures[0] ?? [];
    // PayPal returns money as a JSON string ("12.34"). Avoid float math entirely;
    // floats round badly at certain inputs ($179.95 etc) and a 1c discrepancy
    // could let an attacker pay slightly less than the listed price. Parse the
    // dotted-decimal string by hand into an integer cent count.
    $amountStr = (string) ($firstCapture['amount']['value'] ?? $unit['amount']['value'] ?? '0');
    $amountStr = trim($amountStr);
    $amountCents = 0;
    if (preg_match('/^(-?)(\d+)(?:\.(\d{1,2}))?$/', $amountStr, $am)) {
        $whole = (int) $am[2];
        $frac = isset($am[3]) ? str_pad($am[3], 2, '0') : '00';
        $amountCents = $whole * 100 + (int) $frac;
        if ($am[1] === '-') $amountCents = -$amountCents;
    } elseif (function_exists('bcmul') && is_numeric($amountStr)) {
        $amountCents = (int) bcmul($amountStr, '100', 0);
    } else {
        $amountCents = (int) round(((float) $amountStr) * 100);
    }
    $currency = strtolower($firstCapture['amount']['currency_code'] ?? $unit['amount']['currency_code'] ?? 'usd');
    if ($currency !== 'usd') {
        header('Content-Type: text/html; charset=utf-8');
        echo '<!DOCTYPE html><html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>PayPal</title><link rel="stylesheet" href="' . $paypalCssHref . '"></head><body><div class="wrap"><div class="card"><h3>Unsupported currency</h3><p>Checkout is USD only.</p><p><a href="' . htmlspecialchars($storeLink) . '">Return to store</a></p></div></div></body></html>';
        exit;
    }
    $priceCents = isset($plan['priceCents']) && $plan['priceCents'] !== null ? (int) $plan['priceCents'] : null;
    $priceCentsPerpetual = isset($plan['priceCentsPerpetual']) && $plan['priceCentsPerpetual'] !== null ? (int) $plan['priceCentsPerpetual'] : null;
    $userType = $store->getUserType($userId);
    apply_nonprofit_pricing_from_small_business($priceCents, $priceCentsPerpetual, $planId, $plans, $userType);
    if ($userType === 'reseller') {
        require_once __DIR__ . '/includes/reseller.php';
        $overview = $store->getAccountOverview($userId);
        $email = trim(strtolower((string) ($overview['profile']['email'] ?? '')));
        $resellerAccount = $email !== '' ? reseller_find_by_email($dataDir, $email) : null;
        if ($resellerAccount) {
            $priceCents = reseller_get_price_for_plan($resellerAccount, $planId, $priceCents) ?? $priceCents;
            $priceCentsPerpetual = reseller_get_price_for_plan($resellerAccount, $planId, $priceCentsPerpetual) ?? $priceCentsPerpetual;
        }
    }
    $effectivePriceCents = ($purchaseType === 'perpetual' && $priceCentsPerpetual !== null && $priceCentsPerpetual > 0) ? $priceCentsPerpetual : $priceCents;
    if ($effectivePriceCents === null || $effectivePriceCents <= 0) {
        header('Content-Type: text/html; charset=utf-8');
        echo '<!DOCTYPE html><html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>PayPal</title><link rel="stylesheet" href="' . $paypalCssHref . '"></head><body><div class="wrap"><div class="card"><h3>Invalid order</h3><p>Could not verify pricing for this order.</p><p><a href="' . htmlspecialchars($storeLink) . '">Return to store</a></p></div></div></body></html>';
        exit;
    }
    $expectedCents = $effectivePriceCents * $seats;
    if ($amountCents !== $expectedCents) {
        header('Content-Type: text/html; charset=utf-8');
        echo '<!DOCTYPE html><html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>PayPal</title><link rel="stylesheet" href="' . $paypalCssHref . '"></head><body><div class="wrap"><div class="card"><h3>Payment amount mismatch</h3><p>The payment amount does not match the expected price. Please contact support.</p><p><a href="' . htmlspecialchars($storeLink) . '">Return to store</a></p></div></div></body></html>';
        exit;
    }
    $captureId = $firstCapture['id'] ?? $orderId;
    $payerAddr = $capture['payer']['address'] ?? $unit['shipping']['address'] ?? [];
    $paypalMetadata = [];
    if (!empty($payerAddr['country_code'])) $paypalMetadata['country'] = strtoupper((string) $payerAddr['country_code']);
    if (!empty($payerAddr['admin_area_1'])) $paypalMetadata['region'] = (string) $payerAddr['admin_area_1'];
    $createParams = [
        'paymentProvider' => 'paypal',
        'paymentProviderId' => $captureId,
        'userId' => $userId,
        'planId' => $plan['id'],
        'seatLimit' => $seats,
        'amountCents' => $amountCents,
        'currency' => $currency,
        'now' => isoUtc(),
        'newId' => 'lic-' . bin2hex(random_bytes(16)),
        'newLicenseKey' => auth_generate_license_key(),
        'newPaymentId' => 'pay-' . bin2hex(random_bytes(16)),
        'metadata' => $paypalMetadata,
        'purchaseType' => $purchaseType,
    ];
    if ($isUpgrade) {
        $createParams['upgradeLicenseId'] = $upgradeLicId;
        unset($createParams['newId'], $createParams['newLicenseKey']);
    }
    $out = $store->createLicenseAndPaymentIfNew($createParams);
    $created = $out['created'] ?? false;
    if ($created && $amountCents > 0 && $store->getUserType($userId) === 'reseller') {
        require_once __DIR__ . '/includes/reseller.php';
        $overview = $store->getAccountOverview($userId);
        $email = trim(strtolower((string) ($overview['profile']['email'] ?? '')));
        $resellerAccount = $email !== '' ? reseller_find_by_email($dataDir, $email) : null;
        if ($resellerAccount) {
            reseller_add_sale($dataDir, $resellerAccount['id'] ?? '', $amountCents);
        }
    }
    header('Content-Type: text/html; charset=utf-8');
    $imgSrc = htmlspecialchars($baseLink . 'images/banner-main.png');
    echo '<!DOCTYPE html><html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>Payment successful</title><link rel="stylesheet" href="' . $paypalCssHref . '"></head><body class="success-page"><div class="success-brand"><a href="' . htmlspecialchars($baseLink) . '"><img src="' . $imgSrc . '" alt="BSAFE"></a></div><div class="success-card"><div class="success-icon" aria-hidden="true">&#10003;</div><h3>Payment successful</h3><p class="success-lead">' . ($created ? 'Your license has been created.' : 'Payment already processed.') . '</p><div class="success-actions"><a href="' . htmlspecialchars($accountLink) . '" class="btn btn-green">View your account</a><a href="' . htmlspecialchars($storeLink) . '" class="btn btn-outline">Back to store</a></div></div></body></html>';
    exit;
}

// Router (/api/plans handled above with minimal bootstrap)
if ($method === 'GET' && $path === '/api/licenses/public-key') {
    if ($privateKeyPem === '') {
        http_response_code(503);
        echo json_encode(['error' => 'OpenSSL is required for license operations. Enable the openssl extension in php.ini.']);
        exit;
    }
    $privRes = openssl_pkey_get_private($privateKeyPem);
    if ($privRes === false) {
        http_response_code(500);
        echo json_encode(['error' => 'Could not load private key.']);
        exit;
    }
    $details = openssl_pkey_get_details($privRes);
    if (is_resource($privRes)) {
        openssl_free_key($privRes);
    }
    $pubPem = $details['key'] ?? null;
    if (!$pubPem) {
        http_response_code(500);
        echo json_encode(['error' => 'Could not export public key.']);
        exit;
    }
    $pubPem = preg_replace('/-----BEGIN PUBLIC KEY-----|-----END PUBLIC KEY-----|\s/', '', $pubPem);
    $der = base64_decode($pubPem, true);
    if ($der === false) {
        http_response_code(500);
        echo json_encode(['error' => 'Could not export public key.']);
        exit;
    }
    echo json_encode([
        'status' => 'ok',
        'issuer' => $issuer,
        'audience' => $audience,
        'publicKeyDerBase64' => base64_encode($der),
    ]);
    exit;
}

if ($method === 'POST' && $path === '/api/licenses/activate') {
    $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
    $licenseKey = cleanText($body['licenseKey'] ?? null, 64);
    $machineId = cleanText($body['machineId'] ?? null, MAX_MACHINE_ID);
    $machineName = cleanText($body['machineName'] ?? null, MAX_MACHINE_NAME) ?: $machineId;
    if (!preg_match(LICENSE_KEY_RE, $licenseKey) || $machineId === '' || $machineName === '') {
        http_response_code(400);
        echo json_encode(['error' => 'Invalid activation payload.']);
        exit;
    }
    [$actIpWin, $actIpMax] = rate_limit_config($store, 'lic_activate_ip');
    if (!rate_limit('lic_activate_ip', $dataDir, $actIpWin, $actIpMax)) {
        http_response_code(429);
        echo json_encode(['error' => 'Too many activation attempts from this IP. Try again later.']);
        exit;
    }
    [$actKeyWin, $actKeyMax] = rate_limit_config($store, 'lic_activate_key');
    if (!rate_limit_by_id('lic_activate_key', $licenseKey, $dataDir, $actKeyWin, $actKeyMax)) {
        http_response_code(429);
        echo json_encode(['error' => 'Too many activation attempts for this license. Try again later.']);
        exit;
    }
    $lic = $store->getLicenseByKey($licenseKey);
    if (!$lic) {
        http_response_code(404);
        echo json_encode(['error' => 'License not found.']);
        exit;
    }
    if (($lic['status'] ?? '') !== 'active') {
        http_response_code(403);
        echo json_encode(['error' => 'License is not active.', 'code' => 'license_inactive']);
        exit;
    }
    if (isLicenseExpired($lic)) {
        http_response_code(403);
        echo json_encode(['error' => 'License has expired.', 'code' => 'license_expired', 'expiresAt' => (string)($lic['expiresAt'] ?? '')]);
        exit;
    }
    $licId = (string) ($lic['id'] ?? '');
    $seatLimit = (int) ($lic['seatLimit'] ?? $lic['seat_limit'] ?? 0);
    $now = isoUtc();
    $act = $store->touchActivationWithSeatLimit($licId, $machineId, $machineName, $seatLimit, $now);
    if (!($act['ok'] ?? false) && ($act['seatLimitHit'] ?? false)) {
        http_response_code(409);
        echo json_encode(['error' => 'Seat limit reached.']);
        exit;
    }
    $ownerId = $store->getLicenseOwner($licId);
    if ($ownerId !== null && $ownerId !== '') {
        $miId = 'mi-' . bin2hex(random_bytes(16));
        $store->upsertMachineInventory($miId, (string) $ownerId, $licId, $machineId, $machineName, $now);
    }
    $plan = findPlan($plans, $lic['planId'] ?? '');
    if (!$plan) {
        http_response_code(500);
        echo json_encode(['error' => 'Unknown plan.']);
        exit;
    }
    if ($privateKeyPem === '') {
        http_response_code(503);
        echo json_encode(['error' => 'OpenSSL is required for license operations. Enable the openssl extension in php.ini.']);
        exit;
    }
    $token = createEntitlementToken($privateKeyPem, $issuer, $audience, $licId, $licenseKey, $plan, $machineId, (string)($lic['expiresAt'] ?? ''));
    $messages = getLicenseMessages($lic);
    $payload = ['status' => 'ok', 'entitlementToken' => $token, 'messages' => $messages];
    if (!empty($lic['expiresAt'])) $payload['renewalDate'] = $lic['expiresAt'];
    $checkH = (int)($store->getSiteSetting('check_interval_hours') ?: ($cfg['check_interval_hours'] ?? 24));
    if ($checkH < 1) $checkH = 24;
    if ($checkH > 168) $checkH = 168;
    $payload['checkIntervalHours'] = $checkH;
    $payload['nextCheckAt'] = gmdate('Y-m-d\TH:i:s\Z', time() + $checkH * 3600);
    echo json_encode($payload);
    exit;
}

if ($method === 'POST' && $path === '/api/licenses/refresh') {
    $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
    $licenseKey = cleanText($body['licenseKey'] ?? null, 64);
    $machineId = cleanText($body['machineId'] ?? null, MAX_MACHINE_ID);
    if (!preg_match(LICENSE_KEY_RE, $licenseKey) || $machineId === '') {
        http_response_code(400);
        echo json_encode(['error' => 'Invalid refresh payload.']);
        exit;
    }
    [$rfIpWin, $rfIpMax] = rate_limit_config($store, 'lic_refresh_ip');
    if (!rate_limit('lic_refresh_ip', $dataDir, $rfIpWin, $rfIpMax)) {
        http_response_code(429);
        echo json_encode(['error' => 'Too many refresh attempts from this IP. Try again later.']);
        exit;
    }
    [$rfKeyWin, $rfKeyMax] = rate_limit_config($store, 'lic_refresh_key');
    if (!rate_limit_by_id('lic_refresh_key', $licenseKey, $dataDir, $rfKeyWin, $rfKeyMax)) {
        http_response_code(429);
        echo json_encode(['error' => 'Too many refresh attempts for this license. Try again later.']);
        exit;
    }
    $lic = $store->getLicenseByKey($licenseKey);
    if (!$lic) {
        http_response_code(404);
        echo json_encode(['error' => 'License not found.']);
        exit;
    }
    if (($lic['status'] ?? '') !== 'active') {
        http_response_code(403);
        echo json_encode(['error' => 'License is not active.', 'code' => 'license_inactive']);
        exit;
    }
    if (isLicenseExpired($lic)) {
        http_response_code(403);
        echo json_encode(['error' => 'License has expired.', 'code' => 'license_expired', 'expiresAt' => (string)($lic['expiresAt'] ?? '')]);
        exit;
    }
    $licId = (string) ($lic['id'] ?? '');
    if (!$store->hasActivation($licId, $machineId)) {
        http_response_code(404);
        echo json_encode(['error' => 'Activation not found for machine.', 'code' => 'activation_revoked']);
        exit;
    }
    $existing = $store->getActivation($licId, $machineId);
    $machineName = (string) ($existing['machineName'] ?? $machineId);
    $now = isoUtc();
    $store->touchActivation($licId, $machineId, $machineName, $now);
    $plan = findPlan($plans, $lic['planId'] ?? '');
    if (!$plan) {
        http_response_code(500);
        echo json_encode(['error' => 'Unknown plan.']);
        exit;
    }
    if ($privateKeyPem === '') {
        http_response_code(503);
        echo json_encode(['error' => 'OpenSSL is required for license operations. Enable the openssl extension in php.ini.']);
        exit;
    }
    $token = createEntitlementToken($privateKeyPem, $issuer, $audience, $licId, $licenseKey, $plan, $machineId, (string)($lic['expiresAt'] ?? ''));
    $messages = getLicenseMessages($lic);
    $payload = ['status' => 'ok', 'entitlementToken' => $token, 'messages' => $messages];
    if (!empty($lic['expiresAt'])) $payload['renewalDate'] = $lic['expiresAt'];
    $checkH = (int)($store->getSiteSetting('check_interval_hours') ?: ($cfg['check_interval_hours'] ?? 24));
    if ($checkH < 1) $checkH = 24;
    if ($checkH > 168) $checkH = 168;
    $payload['checkIntervalHours'] = $checkH;
    $payload['nextCheckAt'] = gmdate('Y-m-d\TH:i:s\Z', time() + $checkH * 3600);
    echo json_encode($payload);
    exit;
}

/**
 * Mint a short-lived HMAC-signed download token bound to (licenseKey, machineId,
 * version, productType, ext). The token is embedded into the downloadUrl returned
 * by /api/updates/check; /api/updates/download verifies it. This prevents
 * unauthenticated harvesting of release binaries.
 */
function bsafe_mint_download_token(string $authSecret, string $licenseKey, string $machineId, string $version, string $productType, string $ext, int $ttlSec = 900): string {
    $payload = [
        'lk' => substr(hash('sha256', $licenseKey), 0, 32),
        'm' => substr(hash('sha256', $machineId), 0, 32),
        'v' => $version,
        'pt' => $productType,
        'ext' => $ext,
        'exp' => time() + max(60, min(86400, $ttlSec)),
    ];
    $body = bsafe_base64url_encode(json_encode($payload, JSON_UNESCAPED_SLASHES));
    $sig = bsafe_base64url_encode(hash_hmac('sha256', $body, $authSecret, true));
    return $body . '.' . $sig;
}

function bsafe_verify_download_token(string $authSecret, string $token, string $version, string $productType, string $ext): ?array {
    if ($token === '' || strpos($token, '.') === false) return null;
    [$body, $sig] = explode('.', $token, 2);
    $expected = bsafe_base64url_encode(hash_hmac('sha256', $body, $authSecret, true));
    if (!hash_equals($expected, $sig)) return null;
    $json = bsafe_base64url_decode($body);
    $data = json_decode($json, true);
    if (!is_array($data)) return null;
    if (!isset($data['exp']) || (int) $data['exp'] < time()) return null;
    if (($data['v'] ?? '') !== $version) return null;
    if (($data['pt'] ?? '') !== $productType) return null;
    if (($data['ext'] ?? '') !== $ext) return null;
    return $data;
}

if ($method === 'POST' && $path === '/api/updates/check') {
    $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
    $licenseKey = cleanText($body['licenseKey'] ?? null, 64);
    $machineId = cleanText($body['machineId'] ?? null, MAX_MACHINE_ID);
    $channel = strtolower(cleanText($body['channel'] ?? null, 32) ?: 'stable');
    $productType = strtolower(cleanText($body['productType'] ?? null, 32) ?: 'agent');
    $currentVersion = cleanText($body['currentVersion'] ?? null, 64);
    $managed = !empty($body['managed']);
    if ($machineId === '') {
        http_response_code(400);
        echo json_encode([
            'apiVersion' => UPDATE_API_VERSION,
            'contract' => CHECK_CONTRACT,
            'status' => 'error',
            'errorCode' => 'error.update.invalid_payload',
            'message' => 'machineId is required.',
        ]);
        exit;
    }
    $lic = null;
    if (preg_match(LICENSE_KEY_RE, $licenseKey)) {
        $lic = $store->getLicenseByKey($licenseKey);
        if ($lic && ($lic['status'] ?? '') !== 'active') $lic = null;
        if ($lic && isLicenseExpired($lic)) $lic = null;
        if ($lic && !$store->hasActivation((string)($lic['id'] ?? ''), $machineId)) $lic = null;
    }
    $licensed = $lic !== null;
    // Do not expose published release URLs, version, or checksums without a valid activated license (same machine).
    $release = $licensed ? $store->getPublishedRelease($channel, $productType) : null;
    $mode = $store->getSiteSetting('update_mode') ?: 'standalone';
    $policy = [
        'mode' => $managed ? 'managed' : $mode,
        'scheduleUtc' => $store->getSiteSetting('update_schedule_utc') ?: '',
        'allowUserTrigger' => ($store->getSiteSetting('update_allow_user_trigger') ?: '1') === '1',
        'forceAfterHours' => (int)($store->getSiteSetting('update_force_after_hours') ?: '0') ?: 0,
        'managedJoinKeyRequired' => (bool)$store->getSiteSetting('managed_join_key'),
    ];
    $updateAvailable = false;
    $version = '';
    $downloadUrl = '';
    $sha256 = '';
    $notes = '';
    $releaseData = null;
    if ($licensed && $release) {
        $minOk = empty($release['minVersion']) || cmpSemver($currentVersion, $release['minVersion']) >= 0;
        $updateAvailable = $minOk && cmpSemver($currentVersion, $release['version']) < 0;
        $version = $release['version'] ?? '';
        $downloadUrl = $release['downloadUrl'] ?? '';
        $sha256 = $release['sha256'] ?? '';
        $notes = $release['notes'] ?? '';
        // If the published downloadUrl points back at our own /api/updates/download
        // endpoint, append a short-lived token bound to this license/machine/version
        // so the install binary is not retrievable by anyone with just a version
        // string. External CDN URLs are returned verbatim.
        if ($updateAvailable && $version !== '' && $downloadUrl !== '' && strpos($downloadUrl, '/api/updates/download/') !== false) {
            $extGuess = pathinfo(parse_url($downloadUrl, PHP_URL_PATH) ?? '', PATHINFO_EXTENSION) ?: 'exe';
            $extGuess = strtolower($extGuess);
            $tok = bsafe_mint_download_token($authSecret, $licenseKey, $machineId, $version, $productType, $extGuess);
            $sep = strpos($downloadUrl, '?') === false ? '?' : '&';
            $downloadUrl .= $sep . 'token=' . rawurlencode($tok);
        }
        $releaseData = [
            'version' => $release['version'],
            'downloadUrl' => $downloadUrl,
            'sha256' => $release['sha256'],
            'notes' => $release['notes'],
            'minVersion' => $release['minVersion'] ?? '',
            'rolloutPercent' => (int)($release['rolloutPercent'] ?? 100),
        ];
    }
    echo json_encode([
        'apiVersion' => UPDATE_API_VERSION,
        'contract' => CHECK_CONTRACT,
        'status' => 'ok',
        'errorCode' => 'ok',
        'message' => '',
        'data' => [
            'updateAvailable' => $updateAvailable,
            'channel' => $channel,
            'policy' => $policy,
            'release' => $releaseData,
        ],
        'updateAvailable' => $updateAvailable,
        'channel' => $channel,
        'policy' => $policy,
        'release' => $releaseData,
        'version' => $version,
        'downloadUrl' => $downloadUrl,
        'sha256' => $sha256,
        'notes' => $notes,
        'mode' => $policy['mode'] ?? '',
        'scheduleUtc' => $policy['scheduleUtc'] ?? '',
    ]);
    exit;
}

if ($method === 'GET' && preg_match('#^/api/updates/download/([^/]+)$#', $path, $m)) {
    require_once __DIR__ . '/includes/validation.php';
    // For all browser-side error branches in this handler we point the user
    // at /downloads and frame the situation as "stale link" rather than
    // "access denied". A user who clicked a forwarded email or a search
    // result did not do anything wrong; the link itself is no longer valid.
    $base = $GLOBALS['basePath'] ?? '';
    $downloadsUrl = ($base !== '' ? rtrim($base, '/') : '') . '/downloads';
    $linkOpts = [
        'title' => 'Download link no longer valid',
        'action_url' => $downloadsUrl,
        'action_label' => 'View downloads',
    ];
    $version = validation_version($m[1] ?? null);
    if ($version === null) {
        bsafe_api_error(
            400,
            'Invalid version.',
            'invalid_version',
            [],
            $linkOpts + ['html_message' => 'This download link does not refer to a valid version. Browse the downloads page to grab the current release.']
        );
    }
    $productType = validation_product_type($_GET['productType'] ?? null);
    $ext = validation_ext($_GET['ext'] ?? null);
    // Require a short-lived signed download token issued by /api/updates/check
    // for the same license + machine + version + productType + ext. Anonymous
    // downloads are still allowed for clients that explicitly opted in by
    // setting site_setting `updates_anonymous_download = 1` (escape hatch for
    // mirror / CDN reseed scenarios), but the default is closed.
    $allowAnon = ($store->getSiteSetting('updates_anonymous_download') ?: '0') === '1';
    $token = trim((string) ($_GET['token'] ?? ''));
    if (!$allowAnon) {
        if ($token === '' || $authSecret === '' || bsafe_verify_download_token($authSecret, $token, $version, $productType, $ext) === null) {
            // Browser hit on a stale or token-less download URL: phrase this
            // as "link expired" with a button to /downloads, not the scary
            // "Access denied" the generic 403 page would show. The agent /
            // manager updater is fetch-based and continues to receive the
            // machine-readable JSON below.
            bsafe_api_error(
                403,
                'Download token required. Call /api/updates/check first.',
                'download_token_required',
                [],
                $linkOpts + ['html_message' => 'This download link has expired or is missing its security token. Open the downloads page for the current release, or use Check for Updates inside BSAFE.']
            );
        }
    }
    $prefix = ['agent' => 'BSAFE_Installer', 'manager' => 'BSAFE_Manager', 'rescue' => 'BSAFE_Rescue', 'other' => 'BSAFE_Other'][$productType] ?? 'BSAFE_Installer';
    $releasesDir = $dataDir . DIRECTORY_SEPARATOR . 'releases';
    $filePath = $releasesDir . DIRECTORY_SEPARATOR . $version . DIRECTORY_SEPARATOR . $prefix . '_' . $version . '.' . $ext;
    if (!is_file($filePath)) {
        $filePath = $releasesDir . DIRECTORY_SEPARATOR . $prefix . '_' . $version . '.' . $ext;
    }
    $missingOpts = $linkOpts + [
        'title' => 'This release is no longer available',
        'html_message' => 'The file behind this download link is no longer hosted here. Please visit the downloads page for the current release.',
    ];
    if (!is_file($filePath)) {
        bsafe_api_error(404, 'Release file not found.', 'release_not_found', [], $missingOpts);
    }
    $realData = realpath($dataDir);
    $realFile = realpath($filePath);
    if ($realData === false || $realFile === false || !validation_path_under($realFile, $realData)) {
        bsafe_api_error(404, 'Release file not found.', 'release_not_found', [], $missingOpts);
    }
    activity_record($store, 'download', $_SERVER['REMOTE_ADDR'] ?? '?', $path, ['version' => $version, 'productType' => $productType]);
    header('Content-Type: application/octet-stream');
    header('Content-Disposition: attachment; filename="' . $prefix . '_' . $version . '.' . $ext . '"');
    readfile($filePath);
    exit;
}

if ($method === 'POST' && $path === '/api/updates/report') {
    $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
    $licenseKey = cleanText($body['licenseKey'] ?? null, 64);
    $machineId = cleanText($body['machineId'] ?? null, MAX_MACHINE_ID);
    if ($machineId === '') {
        http_response_code(400);
        echo json_encode([
            'apiVersion' => UPDATE_API_VERSION,
            'contract' => REPORT_CONTRACT,
            'status' => 'error',
            'errorCode' => 'error.update.machine_id_required',
            'message' => 'machineId is required.',
        ]);
        exit;
    }
    if (!preg_match(LICENSE_KEY_RE, $licenseKey)) {
        http_response_code(401);
        echo json_encode([
            'apiVersion' => UPDATE_API_VERSION,
            'contract' => REPORT_CONTRACT,
            'status' => 'error',
            'errorCode' => 'error.license.required',
            'message' => 'licenseKey is required.',
        ]);
        exit;
    }
    $lic = $store->getLicenseByKey($licenseKey);
    if (!$lic) {
        http_response_code(404);
        echo json_encode([
            'apiVersion' => UPDATE_API_VERSION,
            'contract' => REPORT_CONTRACT,
            'status' => 'error',
            'errorCode' => 'error.license.not_found',
            'message' => 'License not found.',
        ]);
        exit;
    }
    if (($lic['status'] ?? '') !== 'active' || isLicenseExpired($lic)) {
        http_response_code(403);
        echo json_encode([
            'apiVersion' => UPDATE_API_VERSION,
            'contract' => REPORT_CONTRACT,
            'status' => 'error',
            'errorCode' => 'error.license.inactive',
            'message' => 'License is not active.',
        ]);
        exit;
    }
    if (!$store->hasActivation((string)($lic['id'] ?? ''), $machineId)) {
        http_response_code(404);
        echo json_encode([
            'apiVersion' => UPDATE_API_VERSION,
            'contract' => REPORT_CONTRACT,
            'status' => 'error',
            'errorCode' => 'error.license.activation_not_found',
            'message' => 'Activation not found for machine.',
        ]);
        exit;
    }
    // Light per-machine ingest cap so a single noisy agent cannot fill the table.
    if (!rate_limit_by_id('upd_report_machine', (string) ($lic['id'] ?? '') . '|' . $machineId, $dataDir, 60, 60)) {
        http_response_code(429);
        echo json_encode([
            'apiVersion' => UPDATE_API_VERSION,
            'contract' => REPORT_CONTRACT,
            'status' => 'error',
            'errorCode' => 'error.rate_limited',
            'message' => 'Too many update reports.',
        ]);
        exit;
    }
    $licenseId = (string) ($lic['id'] ?? '');
    $now = isoUtc();
    $eventId = 'upd-' . bin2hex(random_bytes(16));
    $store->addUpdateEvent([
        'id' => $eventId,
        'licenseId' => $licenseId,
        'machineId' => $machineId,
        'eventType' => cleanText($body['eventType'] ?? null, 64) ?: 'unknown',
        'status' => cleanText($body['status'] ?? null, 32),
        'fromVersion' => cleanText($body['fromVersion'] ?? null, 64),
        'toVersion' => cleanText($body['toVersion'] ?? null, 64),
        'correlationId' => cleanText($body['correlationId'] ?? null, 128),
        'errorCode' => cleanText($body['errorCode'] ?? null, 64),
        'errorMessage' => cleanText($body['errorMessage'] ?? null, 600),
        'detailJson' => substr(json_encode($body['detail'] ?? []), 0, 10240),
        'createdAt' => $now,
    ]);
    echo json_encode([
        'apiVersion' => UPDATE_API_VERSION,
        'contract' => REPORT_CONTRACT,
        'status' => 'ok',
        'errorCode' => 'ok',
        'message' => '',
        'data' => ['accepted' => true, 'eventId' => $eventId],
    ]);
    exit;
}

if (preg_match('#^/api/admin/#', $path) && $path !== '/api/admin/launch') {
    $adminUserId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$adminUserId || !$store->isAdmin($adminUserId)) {
        http_response_code(404);
        echo json_encode(['error' => 'Not found.']);
        exit;
    }
    if (!bsafe_admin_has_active_session($store, $adminUserId)) {
        http_response_code(401);
        echo json_encode([
            'error' => 'Admin session expired. Refresh the page or open Admin again from the menu.',
            'unauthorized' => true,
            'adminSessionExpired' => true,
        ]);
        exit;
    }
}

// Admin price calculator (require JWT + active admin session)
if ($method === 'GET' && preg_match('#^/api/admin/price-calculator$#', $path)) {
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId || !$store->isAdmin($userId)) {
        http_response_code($userId ? 403 : 401);
        echo json_encode(['error' => $userId ? 'Admin access required.' : 'Authentication required.', 'unauthorized' => !$userId]);
        exit;
    }
    $listCents = isset($_GET['listCents']) ? (int) $_GET['listCents'] : null;
    $discountPercent = isset($_GET['discountPercent']) ? (int) $_GET['discountPercent'] : null;
    $priceCents = isset($_GET['priceCents']) ? (int) $_GET['priceCents'] : null;
    if ($listCents === null || $listCents < 0) {
        http_response_code(400);
        echo json_encode(['error' => 'listCents is required (list price in cents).']);
        exit;
    }
    if ($discountPercent !== null && $priceCents !== null) {
        http_response_code(400);
        echo json_encode(['error' => 'Provide either discountPercent or priceCents, not both.']);
        exit;
    }
    if ($discountPercent !== null) {
        if ($discountPercent < 0 || $discountPercent > 100) {
            http_response_code(400);
            echo json_encode(['error' => 'discountPercent must be 0 to 100.']);
            exit;
        }
        $computed = (int) round($listCents * (1 - $discountPercent / 100));
        echo json_encode(['listCents' => $listCents, 'discountPercent' => $discountPercent, 'priceCents' => $computed]);
        exit;
    }
    if ($priceCents !== null) {
        if ($priceCents < 0 || $listCents === 0) {
            http_response_code(400);
            echo json_encode(['error' => 'Invalid priceCents or listCents.']);
            exit;
        }
        $pct = (int) round((1 - $priceCents / $listCents) * 100);
        echo json_encode(['listCents' => $listCents, 'priceCents' => $priceCents, 'discountPercent' => $pct]);
        exit;
    }
    http_response_code(400);
    echo json_encode(['error' => 'Provide discountPercent or priceCents.']);
    exit;
}

// POST /api/admin/email/test-smtp
if ($method === 'POST' && $path === '/api/admin/email/test-smtp') {
    api_require_csrf();
    require_once __DIR__ . '/includes/email.php';
    $host = trim((string) ($_POST['smtp_host'] ?? ''));
    $port = max(1, min(65535, (int) ($_POST['smtp_port'] ?? 587)));
    $encryption = (string) ($_POST['smtp_encryption'] ?? 'starttls');
    if (!in_array($encryption, ['starttls', 'ssl', 'none'], true)) $encryption = 'starttls';
    $user = trim((string) ($_POST['smtp_user'] ?? ''));
    $pass = (string) ($_POST['smtp_pass'] ?? '');
    if ($pass === '' && $user !== '') {
        $pass = (string) ($store->getSiteSetting('smtp_pass') ?? '');
    }
    $from = trim((string) ($_POST['smtp_from'] ?? ''));
    $emailCfg = array_merge($cfg ?? [], ['smtp_encryption' => $encryption, 'smtp_ssl_verify' => false]);
    $result = bsafe_smtp_test_connection($host, $port, $encryption, $user, $pass, $from, $emailCfg);
    echo json_encode($result);
    exit;
}

// POST /api/admin/email/send-test-email
if ($method === 'POST' && $path === '/api/admin/email/send-test-email') {
    api_require_csrf();
    require_once __DIR__ . '/includes/validation.php';
    require_once __DIR__ . '/includes/email.php';
    require_once __DIR__ . '/includes/email_config.php';
    $testTo = validation_email($_POST['smtp_test_to'] ?? null);
    if ($testTo === null) {
        echo json_encode(['ok' => false, 'message' => 'Enter a valid email in "Test email to". Use a different address than From.']);
        exit;
    }
    $emailCfg = get_email_cfg($store, $cfg ?? []);
    $host = substr(trim((string) ($_POST['smtp_host'] ?? '')), 0, 255);
    $port = max(1, min(65535, (int) ($_POST['smtp_port'] ?? 587)));
    $encryption = (string) ($_POST['smtp_encryption'] ?? 'starttls');
    if (!in_array($encryption, ['starttls', 'ssl', 'none'], true)) $encryption = 'starttls';
    $user = substr(trim((string) ($_POST['smtp_user'] ?? '')), 0, 255);
    $passFromForm = (string) ($_POST['smtp_pass'] ?? '');
    $from = substr(trim((string) ($_POST['smtp_from'] ?? '')), 0, 255);
    if ($host !== '') $emailCfg['smtp_host'] = $host;
    if ($port > 0) $emailCfg['smtp_port'] = $port;
    $emailCfg['smtp_encryption'] = $encryption;
    if ($user !== '') $emailCfg['smtp_user'] = $user;
    if ($passFromForm !== '') $emailCfg['smtp_pass'] = $passFromForm;
    if ($from !== '') $emailCfg['smtp_from'] = $from;

    if (trim((string) ($emailCfg['smtp_host'] ?? '')) === '' || trim((string) ($emailCfg['smtp_user'] ?? '')) === '' || trim((string) ($emailCfg['smtp_from'] ?? '')) === '') {
        echo json_encode(['ok' => false, 'message' => 'Fill in SMTP host, username, and From address.']);
        exit;
    }
    if (($emailCfg['smtp_pass'] ?? '') === '') {
        echo json_encode(['ok' => false, 'message' => 'Enter SMTP password and send test again.']);
        exit;
    }
    if ($passFromForm !== '') {
        $now = isoUtc();
        $store->upsertSiteSetting('smtp_host', $host, $now);
        $store->upsertSiteSetting('smtp_port', (string) $port, $now);
        $store->upsertSiteSetting('smtp_encryption', $encryption, $now);
        $store->upsertSiteSetting('smtp_user', $user, $now);
        $store->upsertSiteSetting('smtp_pass', $passFromForm, $now);
        $store->upsertSiteSetting('smtp_from', $from, $now);
    }
    try {
        bsafe_send_email($testTo, 'signup', '123456', $emailCfg);
        echo json_encode(['ok' => true, 'message' => 'Test email sent to ' . $testTo . '.']);
    } catch (Throwable $e) {
        error_log('[BSAFE] /api/admin/email/send-test-email failed: ' . $e->getMessage());
        echo json_encode(['ok' => false, 'message' => $e->getMessage()]);
    }
    exit;
}

// Admin plans pricing (require JWT + admin role)
if ($method === 'GET' && preg_match('#^/api/admin/plans-pricing$#', $path)) {
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId || !$store->isAdmin($userId)) {
        http_response_code($userId ? 403 : 401);
        echo json_encode(['error' => $userId ? 'Admin access required.' : 'Authentication required.', 'unauthorized' => !$userId]);
        exit;
    }
    $plansWithPrice = array_filter($plans, fn ($p) => isset($p['priceCents']) && $p['priceCents'] > 0);
    $out = array_map(fn ($p) => ['id' => $p['id'], 'name' => $p['name'], 'priceCents' => (int) $p['priceCents']], $plansWithPrice);
    echo json_encode(['plans' => array_values($out)]);
    exit;
}

// GET /api/admin/releases
if ($method === 'GET' && $path === '/api/admin/releases') {
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId || !$store->isAdmin($userId)) {
        http_response_code($userId ? 403 : 401);
        echo json_encode(['error' => $userId ? 'Admin access required.' : 'Authentication required.', 'unauthorized' => !$userId]);
        exit;
    }
    echo json_encode(['releases' => $store->listAllReleases()]);
    exit;
}

// POST /api/admin/releases
if ($method === 'POST' && $path === '/api/admin/releases') {
    api_require_csrf();
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId || !$store->isAdmin($userId)) {
        http_response_code($userId ? 403 : 401);
        echo json_encode(['error' => $userId ? 'Admin access required.' : 'Authentication required.', 'unauthorized' => !$userId]);
        exit;
    }
    require_once __DIR__ . '/includes/validation.php';
    $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
    $version = trim((string) ($body['version'] ?? ''));
    $channel = trim((string) ($body['channel'] ?? 'stable')) ?: 'stable';
    $productType = validation_product_type($body['productType'] ?? null);
    $downloadUrl = trim((string) ($body['downloadUrl'] ?? ''));
    $sha256 = trim((string) ($body['sha256'] ?? ''));
    $notes = trim((string) ($body['notes'] ?? ''));
    $published = !empty($body['published']);
    if ($version === '' || !preg_match('/^[\d.]+$/', $version) || strlen($version) > 32) {
        http_response_code(400);
        echo json_encode(['error' => 'Invalid version (digits and dots only).']);
        exit;
    }
    if ($downloadUrl === '') {
        $baseUrl = (bsafe_request_is_https() ? 'https' : 'http') . '://' . ($_SERVER['HTTP_HOST'] ?? 'localhost');
        $downloadUrl = rtrim($baseUrl, '/') . '/api/updates/download/' . $version;
    } else {
        $dlLower = strtolower($downloadUrl);
        if (strpos($dlLower, 'javascript:') === 0 || strpos($dlLower, 'data:') === 0 || strpos($dlLower, 'vbscript:') === 0) {
            http_response_code(400);
            echo json_encode(['error' => 'Download URL must be http/https or a relative path.']);
            exit;
        }
        if (!preg_match('#^(https?://|/)#', $downloadUrl)) {
            http_response_code(400);
            echo json_encode(['error' => 'Download URL must start with http://, https://, or /.']);
            exit;
        }
    }
    if ($sha256 !== '') {
        require_once __DIR__ . '/includes/downloads_helper.php';
        $shaNorm = downloads_normalize_sha256($sha256);
        if ($shaNorm !== '') {
            $sha256 = $shaNorm;
        }
    }
    $now = isoUtc();
    $id = 'rel-' . preg_replace('/[^a-z0-9.]/i', '-', $version) . '-' . preg_replace('/[^a-z0-9]/i', '-', $channel) . '-' . $productType;
    try {
        $store->upsertRelease($id, $version, $channel, $downloadUrl, $sha256, substr($notes, 0, 4096), $now, $published, $productType);
        if ($published) {
            $store->setReleasePublished($version, $channel, $productType, true);
        }
        echo json_encode(['ok' => true, 'id' => $id, 'version' => $version, 'published' => $published]);
    } catch (Throwable $e) {
        error_log('[BSAFE] POST /api/admin/releases failed: ' . $e->getMessage());
        http_response_code(500);
        echo json_encode(['error' => 'Failed to save release.']);
    }
    exit;
}

// POST /api/admin/releases/publish
if ($method === 'POST' && $path === '/api/admin/releases/publish') {
    api_require_csrf();
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId || !$store->isAdmin($userId)) {
        http_response_code($userId ? 403 : 401);
        echo json_encode(['error' => $userId ? 'Admin access required.' : 'Authentication required.', 'unauthorized' => !$userId]);
        exit;
    }
    require_once __DIR__ . '/includes/validation.php';
    $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
    $version = trim((string) ($body['version'] ?? ''));
    $channel = trim((string) ($body['channel'] ?? 'stable')) ?: 'stable';
    $productType = validation_product_type($body['productType'] ?? null);
    $published = array_key_exists('published', $body) ? !empty($body['published']) : true;
    if ($version === '' || !preg_match('/^[\d.]+$/', $version) || strlen($version) > 32) {
        http_response_code(400);
        echo json_encode(['error' => 'Invalid version.']);
        exit;
    }
    try {
        $store->setReleasePublished($version, $channel, $productType, $published);
        echo json_encode(['ok' => true, 'version' => $version, 'published' => $published]);
    } catch (Throwable $e) {
        error_log('[BSAFE] POST /api/admin/releases/publish failed: ' . $e->getMessage());
        http_response_code(500);
        echo json_encode(['error' => 'Failed to update release.']);
    }
    exit;
}

// GET /api/admin/update-policy
if ($method === 'GET' && $path === '/api/admin/update-policy') {
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId || !$store->isAdmin($userId)) {
        http_response_code($userId ? 403 : 401);
        echo json_encode(['error' => $userId ? 'Admin access required.' : 'Authentication required.', 'unauthorized' => !$userId]);
        exit;
    }
    echo json_encode([
        'mode' => $store->getSiteSetting('update_mode') ?: 'standalone',
        'scheduleUtc' => $store->getSiteSetting('update_schedule_utc') ?: '',
        'allowUserTrigger' => ($store->getSiteSetting('update_allow_user_trigger') ?: '1') === '1',
        'forceAfterHours' => (int) ($store->getSiteSetting('update_force_after_hours') ?: '0'),
        'managedJoinKeyRequired' => ($store->getSiteSetting('managed_join_key') ?: '0') === '1',
    ]);
    exit;
}

// POST /api/admin/update-policy
if ($method === 'POST' && $path === '/api/admin/update-policy') {
    api_require_csrf();
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId || !$store->isAdmin($userId)) {
        http_response_code($userId ? 403 : 401);
        echo json_encode(['error' => $userId ? 'Admin access required.' : 'Authentication required.', 'unauthorized' => !$userId]);
        exit;
    }
    $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
    $now = isoUtc();
    if (array_key_exists('mode', $body)) {
        $mode = trim((string) $body['mode']);
        if (!in_array($mode, ['standalone', 'managed'], true)) {
            http_response_code(400);
            echo json_encode(['error' => 'mode must be standalone or managed.']);
            exit;
        }
        $store->upsertSiteSetting('update_mode', $mode, $now);
    }
    if (array_key_exists('scheduleUtc', $body)) {
        $store->upsertSiteSetting('update_schedule_utc', trim((string) $body['scheduleUtc']), $now);
    }
    if (array_key_exists('allowUserTrigger', $body)) {
        $store->upsertSiteSetting('update_allow_user_trigger', !empty($body['allowUserTrigger']) ? '1' : '0', $now);
    }
    if (array_key_exists('forceAfterHours', $body)) {
        $hrs = max(0, min(8760, (int) $body['forceAfterHours']));
        $store->upsertSiteSetting('update_force_after_hours', (string) $hrs, $now);
    }
    if (array_key_exists('managedJoinKeyRequired', $body)) {
        $store->upsertSiteSetting('managed_join_key', !empty($body['managedJoinKeyRequired']) ? '1' : '0', $now);
    }
    echo json_encode(['ok' => true]);
    exit;
}

// GET /api/admin/update-events
if ($method === 'GET' && $path === '/api/admin/update-events') {
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId || !$store->isAdmin($userId)) {
        http_response_code($userId ? 403 : 401);
        echo json_encode(['error' => $userId ? 'Admin access required.' : 'Authentication required.', 'unauthorized' => !$userId]);
        exit;
    }
    $limit = isset($_GET['limit']) ? (int) $_GET['limit'] : 100;
    $offset = isset($_GET['offset']) ? (int) $_GET['offset'] : 0;
    echo json_encode(['events' => $store->listUpdateEvents($limit, $offset)]);
    exit;
}

// Admin reseller applications (require JWT + admin role)
if ($method === 'GET' && preg_match('#^/api/admin/reseller-applications$#', $path)) {
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Authentication required.', 'unauthorized' => true]);
        exit;
    }
    if (!$store->isAdmin($userId)) {
        http_response_code(403);
        echo json_encode(['error' => 'Admin access required.']);
        exit;
    }
    $resellerPath = $dataDir . DIRECTORY_SEPARATOR . 'reseller_applications.json';
    $applications = [];
    if (is_file($resellerPath)) {
        $raw = @file_get_contents($resellerPath);
        if ($raw !== false) {
            $decoded = json_decode($raw, true);
            if (is_array($decoded)) {
                $applications = $decoded;
            }
        }
    }
    echo json_encode(['applications' => $applications]);
    exit;
}

// Admin reseller accounts list (require JWT + admin role)
if ($method === 'GET' && preg_match('#^/api/admin/reseller-accounts$#', $path)) {
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId || !$store->isAdmin($userId)) {
        http_response_code($userId ? 403 : 401);
        echo json_encode(['error' => $userId ? 'Admin access required.' : 'Authentication required.', 'unauthorized' => !$userId]);
        exit;
    }
    require_once __DIR__ . '/includes/reseller.php';
    $accounts = reseller_list_accounts($dataDir);
    echo json_encode(['accounts' => $accounts]);
    exit;
}

// Admin reseller accounts PATCH (require JWT + admin role)
if ($method === 'PATCH' && preg_match('#^/api/admin/reseller-accounts/([^/]+)$#', $path, $m)) {
    api_require_csrf();
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId || !$store->isAdmin($userId)) {
        http_response_code($userId ? 403 : 401);
        echo json_encode(['error' => $userId ? 'Admin access required.' : 'Authentication required.', 'unauthorized' => !$userId]);
        exit;
    }
    $accountId = $m[1];
    $body = json_decode((string) file_get_contents('php://input'), true) ?: [];
    require_once __DIR__ . '/includes/reseller.php';
    $opts = [];
    if (array_key_exists('priceCentsOverride', $body)) {
        $opts['priceCentsOverride'] = $body['priceCentsOverride'] === null ? null : (int) $body['priceCentsOverride'];
    }
    if (array_key_exists('priceOverrides', $body)) {
        $opts['priceOverrides'] = $body['priceOverrides'];
    }
    if (empty($opts)) {
        http_response_code(400);
        echo json_encode(['error' => 'Provide priceCentsOverride or priceOverrides.']);
        exit;
    }
    $result = reseller_update_pricing($dataDir, $accountId, $opts);
    if (isset($result['error'])) {
        http_response_code(400);
        echo json_encode(['error' => $result['error']]);
        exit;
    }
    echo json_encode(['status' => 'ok', 'account' => $result['account']]);
    exit;
}

// Admin analytics (require JWT + admin role)
if ($method === 'GET' && preg_match('#^/api/admin/analytics$#', $path)) {
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Authentication required.', 'unauthorized' => true]);
        exit;
    }
    if (!$store->isAdmin($userId)) {
        http_response_code(403);
        echo json_encode(['error' => 'Admin access required.']);
        exit;
    }
    $hoursBack = max(1, min(168, (int)($_GET['hours'] ?? 24)));
    $chartData = $store->getActivitySummaryByPeriod($hoursBack);
    $summary = $store->getActivitySummary($hoursBack);
    $recentErrors = $store->listActivityLog(['eventType' => 'error', 'limit' => 15, 'offset' => 0]);
    $recentAttacks = $store->listActivityLog(['eventType' => 'attack', 'limit' => 10, 'offset' => 0]);
    $recentErrors = $recentErrors['rows'] ?? [];
    $recentAttacks = $recentAttacks['rows'] ?? [];
    echo json_encode([
        'status' => 'ok',
        'chartData' => $chartData,
        'summary' => $summary,
        'recentErrors' => $recentErrors,
        'recentAttacks' => $recentAttacks,
        'hoursBack' => $hoursBack,
    ]);
    exit;
}

if ($method === 'GET' && preg_match('#^/api/admin/activity$#', $path)) {
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Authentication required.', 'unauthorized' => true]);
        exit;
    }
    if (!$store->isAdmin($userId)) {
        http_response_code(403);
        echo json_encode(['error' => 'Admin access required.']);
        exit;
    }
    $hoursBack = max(1, min(168, (int)($_GET['hours'] ?? 24)));
    $limit = max(1, min(500, (int)($_GET['limit'] ?? 100)));
    $offset = max(0, (int)($_GET['offset'] ?? 0));
    $rawEventType = isset($_GET['eventType']) && $_GET['eventType'] !== '' ? (string) $_GET['eventType'] : null;
    $eventType = in_array($rawEventType, ['download', 'attack', 'error', 'account_created', 'account_deleted'], true) ? $rawEventType : null;
    $q = isset($_GET['q']) && $_GET['q'] !== '' ? substr(trim((string) $_GET['q']), 0, 200) : null;
    $opts = ['limit' => $limit, 'offset' => $offset];
    if ($eventType) $opts['eventType'] = $eventType;
    if ($q) $opts['q'] = $q;
    $result = $store->listActivityLog($opts);
    $rows = $result['rows'] ?? [];
    $total = $result['total'] ?? count($rows);
    $summary = $store->getActivitySummary($hoursBack);
    $notifyEmails = $store->getSiteSetting('log_notify_emails') ?: '';
    $notifyAttacks = $store->getSiteSetting('log_notify_attacks_per_hour') ?: '50';
    $notifyErrors = $store->getSiteSetting('log_notify_errors_per_hour') ?: '10';
    echo json_encode([
        'status' => 'ok',
        'summary' => $summary,
        'events' => $rows,
        'total' => $total,
        'limit' => $limit,
        'offset' => $offset,
        'hoursBack' => $hoursBack,
        'notifyEmails' => $notifyEmails,
        'notifyAttacks' => $notifyAttacks,
        'notifyErrors' => $notifyErrors,
    ]);
    exit;
}

if ($method === 'DELETE' && preg_match('#^/api/admin/activity/(\d+)$#', $path, $m)) {
    api_require_csrf();
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Authentication required.', 'unauthorized' => true]);
        exit;
    }
    if (!$store->isAdmin($userId)) {
        http_response_code(403);
        echo json_encode(['error' => 'Admin access required.']);
        exit;
    }
    $id = (int) $m[1];
    $deleted = $store->deleteActivityLogById($id);
    if (!$deleted) {
        http_response_code(404);
        echo json_encode(['error' => 'Event not found.']);
        exit;
    }
    $store->addAuditEvent('admin.activity_delete', json_encode(['userId' => $userId, 'eventId' => $id]), gmdate('Y-m-d\TH:i:s\Z'));
    echo json_encode(['status' => 'ok', 'deleted' => true]);
    exit;
}

// POST /api/admin/activity/clear-all (must be before reset-summary)
if ($method === 'POST' && preg_match('#^/api/admin/activity/clear-all$#', $path)) {
    api_require_csrf();
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Authentication required.', 'unauthorized' => true]);
        exit;
    }
    if (!$store->isAdmin($userId)) {
        http_response_code(403);
        echo json_encode(['error' => 'Admin access required.']);
        exit;
    }
    $count = $store->clearAllActivityLog();
    $store->addAuditEvent('admin.activity_clear_all', json_encode(['userId' => $userId, 'deleted' => $count]), gmdate('Y-m-d\TH:i:s\Z'));
    echo json_encode(['status' => 'ok', 'deleted' => $count]);
    exit;
}

if ($method === 'POST' && preg_match('#^/api/admin/activity/reset-summary$#', $path)) {
    api_require_csrf();
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Authentication required.', 'unauthorized' => true]);
        exit;
    }
    if (!$store->isAdmin($userId)) {
        http_response_code(403);
        echo json_encode(['error' => 'Admin access required.']);
        exit;
    }
    $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
    $hoursBack = max(1, min(168, (int)($body['hoursBack'] ?? 24)));
    $count = $store->resetActivitySummary($hoursBack);
    $store->addAuditEvent('admin.activity_reset_summary', json_encode(['userId' => $userId, 'hoursBack' => $hoursBack, 'cleared' => $count]), gmdate('Y-m-d\TH:i:s\Z'));
    echo json_encode(['status' => 'ok', 'cleared' => $count]);
    exit;
}

if ($method === 'POST' && preg_match('#^/api/admin/unblock-rate-limit$#', $path)) {
    api_require_csrf();
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Authentication required.', 'unauthorized' => true]);
        exit;
    }
    if (!$store->isAdmin($userId)) {
        http_response_code(403);
        echo json_encode(['error' => 'Admin access required.']);
        exit;
    }
    $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
    $type = strtolower(trim((string) ($body['type'] ?? '')));
    $value = trim((string) ($body['value'] ?? ''));
    if ($type === '' || $value === '') {
        http_response_code(400);
        echo json_encode(['error' => 'Type and value are required.']);
        exit;
    }
    require_once __DIR__ . '/includes/validation.php';
    require_once __DIR__ . '/includes/rate_limit_unblock.php';
    $count = 0;
    $emailValid = validation_email($value);
    if ($type === 'email' && $emailValid !== null) {
        $count = rate_limit_unblock_by_email($dataDir, $store, $emailValid);
    } elseif ($type === 'ip' && strlen($value) <= 45 && !preg_match('/[\s\r\n]/', $value)) {
        $count = rate_limit_unblock_by_ip($dataDir, $value);
    } else {
        http_response_code(400);
        echo json_encode(['error' => $type === 'ip' ? 'Invalid IP address.' : 'Valid email required.']);
        exit;
    }
    echo json_encode(['status' => 'ok', 'unblocked' => $count]);
    exit;
}

// Audit W13.D: POST /api/admin/issue-enterprise-eval
//
// Sales-only path to mint a 30-day enterprise evaluation license bound to a
// specific portal user (looked up by email). The trial-once-per-email cap
// does NOT apply: this is a sales-issued evaluation and the constraint is
// "one open enterprise_eval per user_id" instead. The endpoint is admin-only
// (CSRF + session + isAdmin), audited, and the response contains the license
// key once. Subsequent reads use the standard /api/account flow.
//
// Request:  POST /api/admin/issue-enterprise-eval
//           { "email": "...", "days": 30, "notes": "..." (optional) }
// Success:  201 { "status": "ok", "licenseKey": "...", "licenseId": "...",
//                 "expiresAt": "...", "userId": "..." }
// Errors:   400 invalid input, 403 not admin, 404 user not found,
//           409 user already has an enterprise_eval license.
if ($method === 'POST' && $path === '/api/admin/issue-enterprise-eval') {
    api_require_csrf();
    $adminUserId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$adminUserId) {
        http_response_code(401);
        echo json_encode(['error' => 'Authentication required.', 'unauthorized' => true]);
        exit;
    }
    if (!$store->isAdmin($adminUserId)) {
        http_response_code(403);
        echo json_encode(['error' => 'Admin access required.']);
        exit;
    }
    $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
    $email = trim(strtolower((string) ($body['email'] ?? '')));
    $days = (int) ($body['days'] ?? 30);
    if ($days < 1 || $days > 90) {
        http_response_code(400);
        echo json_encode(['error' => 'days must be between 1 and 90.']);
        exit;
    }
    if ($email === '' || !filter_var($email, FILTER_VALIDATE_EMAIL)) {
        http_response_code(400);
        echo json_encode(['error' => 'A valid email is required.']);
        exit;
    }
    $targetUser = $store->findUserByEmail($email);
    if (!$targetUser) {
        http_response_code(404);
        echo json_encode(['error' => 'No portal user has that email. The customer must register first.']);
        exit;
    }
    $targetUserId = (string) ($targetUser['id'] ?? '');
    if ($targetUserId === '') {
        http_response_code(500);
        echo json_encode(['error' => 'User record missing id; ask support.']);
        exit;
    }
    $overview = $store->getAccountOverview($targetUserId);
    foreach (($overview['licenses'] ?? []) as $lic) {
        if (($lic['planId'] ?? '') === 'enterprise_eval') {
            $expiresAt = (string) ($lic['expiresAt'] ?? '');
            $stillOpen = $expiresAt === '' || strtotime($expiresAt) > time();
            if ($stillOpen) {
                http_response_code(409);
                echo json_encode([
                    'error' => 'User already has an active enterprise_eval license. Revoke it first or extend the existing one.',
                    'code' => 'enterprise_eval_already_active',
                    'licenseId' => $lic['id'] ?? null,
                ]);
                exit;
            }
        }
    }
    $licenseKey = auth_generate_license_key();
    $licId = 'lic-' . bin2hex(random_bytes(16));
    $now = isoUtc();
    $expiresAt = gmdate('Y-m-d\TH:i:s\Z', time() + $days * 24 * 60 * 60);
    $store->insertLicense($licId, $licenseKey, $targetUserId, 'enterprise_eval', 1, $now, $expiresAt);
    $store->addAuditEvent('license.enterprise_eval_issued', json_encode([
        'licenseId' => $licId,
        'targetUserId' => $targetUserId,
        'targetEmail' => $email,
        'days' => $days,
        'expiresAt' => $expiresAt,
        'issuedByAdminId' => $adminUserId,
        'notes' => substr((string) ($body['notes'] ?? ''), 0, 500),
    ]), $now);
    http_response_code(201);
    echo json_encode([
        'status' => 'ok',
        'licenseKey' => $licenseKey,
        'licenseId' => $licId,
        'expiresAt' => $expiresAt,
        'userId' => $targetUserId,
        'planId' => 'enterprise_eval',
        'days' => $days,
    ]);
    exit;
}

// Audit W14.B: POST /api/legal/request-dpa
//
// Authenticated, signed-in customers click "Request signed DPA" on
// /legal/dpa. The request is rate-limited (1 per user per 24h) so a hostile
// account cannot spam the legal inbox, persisted as an audit event so
// admins see it in Admin -> Audit, and assigned a stable requestId we can
// quote back at the customer.
//
// Why an audit event and not a separate table: the audit log is the one
// thing operators are already trained to read daily, and we already export
// it for SIEM ingest in W9. Adding a new table for ten requests a year
// would be over-engineering. The 'legal.dpa_requested' event_type is the
// stable filter key.
//
// Request:  POST /api/legal/request-dpa
//           { "entity": "...", "contact": "...", "jurisdiction": "...",
//             "notes": "..." }   (entity + contact required)
// Success:  201 { "status": "ok", "requestId": "dpa-..." }
// Errors:   400 missing entity/contact, 401 not signed in,
//           429 already requested in last 24h.
if ($method === 'POST' && $path === '/api/legal/request-dpa') {
    api_require_csrf();
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Please sign in to request a countersigned DPA.', 'unauthorized' => true]);
        exit;
    }
    $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
    $entity = trim((string) ($body['entity'] ?? ''));
    $contact = trim((string) ($body['contact'] ?? ''));
    $jurisdiction = trim((string) ($body['jurisdiction'] ?? ''));
    $notes = trim((string) ($body['notes'] ?? ''));
    if ($entity === '' || $contact === '') {
        http_response_code(400);
        echo json_encode(['error' => 'Registered entity name and authorised signatory are both required.']);
        exit;
    }
    // 100/200/100/2000 are friendly-to-DB caps that match the form's maxlength.
    if (strlen($entity) > 200 || strlen($contact) > 200 || strlen($jurisdiction) > 100 || strlen($notes) > 2000) {
        http_response_code(400);
        echo json_encode(['error' => 'One of the fields is too long.']);
        exit;
    }
    if (!rate_limit_by_id('dpa_request', $userId, $dataDir, 24 * 3600, 1)) {
        http_response_code(429);
        echo json_encode([
            'error' => 'A DPA request from your account is already pending. We will reply within 5 business days; if you need a different scope, email legal@bsafesoft.com.',
            'code' => 'dpa_request_pending',
        ]);
        exit;
    }
    $overview = $store->getAccountOverview($userId);
    $userEmail = (string) ($overview['user']['email'] ?? '');
    $requestId = 'dpa-' . bin2hex(random_bytes(8));
    $now = isoUtc();
    $store->addAuditEvent('legal.dpa_requested', json_encode([
        'requestId' => $requestId,
        'userId' => $userId,
        'userEmail' => $userEmail,
        'entity' => $entity,
        'contact' => $contact,
        'jurisdiction' => $jurisdiction,
        'notes' => $notes,
        'requestedAt' => $now,
    ]), $now);
    http_response_code(201);
    echo json_encode([
        'status' => 'ok',
        'requestId' => $requestId,
    ]);
    exit;
}

// PATCH /api/admin/licenses/:id/seats
if ($method === 'PATCH' && preg_match('#^/api/admin/licenses/([^/]+)/seats$#', $path, $m)) {
    api_require_csrf();
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Authentication required.', 'unauthorized' => true]);
        exit;
    }
    if (!$store->isAdmin($userId)) {
        http_response_code(403);
        echo json_encode(['error' => 'Admin access required.']);
        exit;
    }
    $licenseId = $m[1];
    $body = json_decode(file_get_contents('php://input') ?: '{}', true) ?? [];
    $seats = max(1, min(5000, (int) ($body['seats'] ?? 0)));
    if ($seats < 1) {
        http_response_code(400);
        echo json_encode(['error' => 'Seats must be 1 or more.']);
        exit;
    }
    $lic = $store->getLicenseById($licenseId);
    if (!$lic) {
        http_response_code(404);
        echo json_encode(['error' => 'License not found.']);
        exit;
    }
    $activationCount = $store->countActivationsForLicense($licenseId);
    if ($seats < $activationCount) {
        http_response_code(400);
        echo json_encode(['error' => 'Cannot reduce seats below ' . $activationCount . ' active machine(s). Revoke activations first.']);
        exit;
    }
    $store->updateLicenseSeats($licenseId, $seats);
    $store->addAuditEvent('license.seats_updated', json_encode(['licenseId' => $licenseId, 'seats' => $seats, 'userId' => $userId, 'source' => 'api']), gmdate('Y-m-d\TH:i:s\Z'));
    echo json_encode(['status' => 'ok', 'licenseId' => $licenseId, 'seats' => $seats]);
    exit;
}

// POST /api/admin/logs/clear-oops
if ($method === 'POST' && preg_match('#^/api/admin/logs/clear-oops$#', $path)) {
    api_require_csrf();
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Authentication required.', 'unauthorized' => true]);
        exit;
    }
    if (!$store->isAdmin($userId)) {
        http_response_code(403);
        echo json_encode(['error' => 'Admin access required.']);
        exit;
    }
    $oopsFile = $dataDir . DIRECTORY_SEPARATOR . 'oops-dump.log';
    $cleared = false;
    if (is_file($oopsFile) && is_writable($oopsFile)) {
        $cleared = (file_put_contents($oopsFile, '') !== false);
    }
    $store->addAuditEvent('admin.logs_clear_oops', json_encode(['userId' => $userId, 'cleared' => $cleared]), gmdate('Y-m-d\TH:i:s\Z'));
    echo json_encode(['status' => 'ok', 'cleared' => $cleared]);
    exit;
}

// POST /api/admin/logs/clear-app-errors
if ($method === 'POST' && preg_match('#^/api/admin/logs/clear-app-errors$#', $path)) {
    api_require_csrf();
    $userId = $authSecret ? api_get_user_id($authSecret) : null;
    if (!$userId) {
        http_response_code(401);
        echo json_encode(['error' => 'Authentication required.', 'unauthorized' => true]);
        exit;
    }
    if (!$store->isAdmin($userId)) {
        http_response_code(403);
        echo json_encode(['error' => 'Admin access required.']);
        exit;
    }
    $appFile = $dataDir . DIRECTORY_SEPARATOR . 'app-errors.log';
    $cleared = false;
    if (is_file($appFile) && is_writable($appFile)) {
        $cleared = (file_put_contents($appFile, '') !== false);
    }
    $store->addAuditEvent('admin.logs_clear_app_errors', json_encode(['userId' => $userId, 'cleared' => $cleared]), gmdate('Y-m-d\TH:i:s\Z'));
    echo json_encode(['status' => 'ok', 'cleared' => $cleared]);
    exit;
}

/**
 * Audit W7.5: cron endpoints used to read the secret from `?token=` on GET,
 * which leaks it into Apache/Nginx access logs, browser history if anyone
 * ever opens the URL by accident, the Referer header on any link followed
 * from a redirect, and any monitoring system that captures URLs.
 *
 * The new contract is "POST with X-BSAFE-Cron-Token header". GET ?token=
 * is still accepted for one release so existing crontabs do not break, but
 * we log a deprecation warning every hit. Operators should switch their
 * cron entry to:
 *
 *   curl -fsS -X POST -H "X-BSAFE-Cron-Token: $TOKEN" \
 *        https://example.com/api/cron/license-expiry
 *
 * The function returns true when authenticated, otherwise it has already
 * sent a 403 response and the caller should `exit;`.
 */
function bsafe_cron_authenticate(object $store, array $cfg, string $endpointName, string $method): bool
{
    $cronToken = getenv('BSAFE_CRON_TOKEN') ?: (bsafe_resolve_admin_secret($store) ?? $cfg['admin_secret'] ?? '');
    if ($cronToken === '') {
        http_response_code(403);
        echo json_encode(['error' => 'Cron token not configured. Set BSAFE_CRON_TOKEN env var or admin_secret in Admin > Site.']);
        return false;
    }
    $headerToken = trim((string) ($_SERVER['HTTP_X_BSAFE_CRON_TOKEN'] ?? ''));
    $queryToken = trim((string) ($_GET['token'] ?? ''));
    $provided = $headerToken !== '' ? $headerToken : $queryToken;
    if ($provided === '' || !hash_equals($cronToken, $provided)) {
        http_response_code(403);
        echo json_encode(['error' => 'Invalid or missing token. Send via X-BSAFE-Cron-Token header on POST.']);
        return false;
    }
    if ($headerToken === '' && $queryToken !== '') {
        error_log('[BSAFE cron] DEPRECATION: ' . $endpointName . ' authenticated via ?token= query string. '
                  . 'Switch crontab to POST with X-BSAFE-Cron-Token header so the secret stops appearing in access logs.');
    }
    if ($method === 'GET') {
        error_log('[BSAFE cron] DEPRECATION: ' . $endpointName . ' called with GET. '
                  . 'Switch crontab to POST so the request method matches the side-effecting nature of the endpoint.');
    }
    return true;
}

if (($method === 'GET' || $method === 'POST') && preg_match('#^/api/cron/activity-alerts$#', $path)) {
    require_once $appRoot . DIRECTORY_SEPARATOR . 'includes' . DIRECTORY_SEPARATOR . 'admin_resolve.php';
    if (!bsafe_cron_authenticate($store, $cfg, 'cron/activity-alerts', $method)) {
        exit;
    }
    $nowIso = gmdate('Y-m-d\TH:i:s\Z');
    try {
        $notifyEmails = array_filter(array_map('trim', explode(',', $store->getSiteSetting('log_notify_emails') ?: '')));
        $attacksThreshold = max(1, min(10000, (int) ($store->getSiteSetting('log_notify_attacks_per_hour') ?: 50)));
        $errorsThreshold = max(1, min(1000, (int) ($store->getSiteSetting('log_notify_errors_per_hour') ?: 10)));
        $lastSent = (int) ($store->getSiteSetting('last_log_alert_sent') ?: 0);
        $nowEpoch = time();
        $sent = 0;
        if (count($notifyEmails) > 0 && $nowEpoch - $lastSent >= 3600) {
            $summary = $store->getActivitySummary(1);
            $attacks = (int) ($summary['attacks'] ?? 0);
            $errors = (int) ($summary['errors'] ?? 0);
            if ($attacks >= $attacksThreshold || $errors >= $errorsThreshold) {
                $period = gmdate('Y-m-d\TH', $nowEpoch - 3600) . ' to ' . gmdate('Y-m-d\TH', $nowEpoch);
                $emailCfg = get_email_cfg($store, $cfg);
                require_once __DIR__ . '/includes/validation.php';
                foreach ($notifyEmails as $to) {
                    if (validation_email($to) !== null) {
                        if (bsafe_send_activity_alert($to, array_merge($summary, ['period' => $period]), $emailCfg)) {
                            $sent++;
                        }
                    }
                }
                if ($sent > 0) {
                    $store->upsertSiteSetting('last_log_alert_sent', (string) $nowEpoch, isoUtc());
                }
            }
        }
        $store->upsertSiteSetting('last_cron_activity_alerts', $nowIso, $nowIso);
        echo json_encode(['status' => 'ok', 'alerts_sent' => $sent]);
    } catch (Throwable $e) {
        error_log('[BSAFE cron/activity-alerts] ' . $e->getMessage() . ' in ' . $e->getFile() . ':' . $e->getLine());
        app_log_error('cron/activity-alerts', $e->getMessage(), ['file' => $e->getFile(), 'line' => $e->getLine()]);
        $store->upsertSiteSetting('last_cron_activity_alerts', $nowIso . ' (error)', $nowIso);
        http_response_code(500);
        echo json_encode(['error' => 'Cron failed. Check server logs.']);
    }
    exit;
}

// POST (preferred) or GET /api/cron/license-expiry - send expiry reminder emails. Run daily.
if (($method === 'GET' || $method === 'POST') && preg_match('#^/api/cron/license-expiry$#', $path)) {
    require_once $appRoot . DIRECTORY_SEPARATOR . 'includes' . DIRECTORY_SEPARATOR . 'validation.php';
    require_once $appRoot . DIRECTORY_SEPARATOR . 'includes' . DIRECTORY_SEPARATOR . 'admin_resolve.php';
    if (!bsafe_cron_authenticate($store, $cfg, 'cron/license-expiry', $method)) {
        exit;
    }
    require_once $appRoot . DIRECTORY_SEPARATOR . 'includes' . DIRECTORY_SEPARATOR . 'email_config.php';
    require_once $appRoot . DIRECTORY_SEPARATOR . 'includes' . DIRECTORY_SEPARATOR . 'email.php';
    $nowIso = gmdate('Y-m-d\TH:i:s\Z');
    try {
        $emailCfg = get_email_cfg($store, $cfg);
        $now = time();
        $sent = 0;
        $licenses = $store->listLicenses();
        $usersById = [];
        foreach ($store->listUsers() as $u) {
            $usersById[$u['id'] ?? ''] = $u;
        }
        foreach ($licenses as $lic) {
            $expAt = trim((string) ($lic['expires_at'] ?? $lic['expiresAt'] ?? ''));
            if ($expAt === '' || ($lic['status'] ?? '') !== 'active') continue;
            $licId = $lic['id'] ?? $store->getLicenseIdByKey($lic['license_key'] ?? $lic['licenseKey'] ?? '') ?? '';
            if ($licId === '') continue;
            $userId = $lic['user_id'] ?? $lic['userId'] ?? '';
            $user = $usersById[$userId] ?? $store->findUserById($userId);
            $email = $user['email'] ?? '';
            if ($email === '' || validation_email($email) === null) continue;
            $expTs = strtotime($expAt);
            $daysLeft = (int) ceil(($expTs - $now) / 86400);
            $plan = findPlan($plans, $lic['plan_id'] ?? $lic['planId'] ?? '');
            $planName = $plan ? $plan['name'] : ($lic['plan_id'] ?? $lic['planId'] ?? 'License');
            $licenseKey = $lic['license_key'] ?? $lic['licenseKey'] ?? '';
            $reminderType = null;
            if ($daysLeft >= 6 && $daysLeft <= 8 && !$store->hasRenewalReminderSent($licId, '7d')) {
                $reminderType = '7d';
            } elseif ($daysLeft >= 2 && $daysLeft <= 4 && !$store->hasRenewalReminderSent($licId, '3d')) {
                $reminderType = '3d';
            } elseif ($daysLeft === 1 && !$store->hasRenewalReminderSent($licId, '1d')) {
                $reminderType = '1d';
            } elseif ($daysLeft <= 0 && !$store->hasRenewalReminderSent($licId, 'expired')) {
                $reminderType = 'expired';
            }
            if ($reminderType !== null && bsafe_send_license_expiry_email($email, $licenseKey, $planName, $expAt, $daysLeft, $reminderType, $emailCfg)) {
                $store->recordRenewalReminderSent($licId, $reminderType, $nowIso);
                $sent++;
            }
        }
        $store->upsertSiteSetting('last_cron_license_expiry', $nowIso, $nowIso);
        echo json_encode(['status' => 'ok', 'emails_sent' => $sent]);
    } catch (Throwable $e) {
        error_log('[BSAFE cron/license-expiry] ' . $e->getMessage() . ' in ' . $e->getFile() . ':' . $e->getLine());
        app_log_error('cron/license-expiry', $e->getMessage(), ['file' => $e->getFile(), 'line' => $e->getLine()]);
        $store->upsertSiteSetting('last_cron_license_expiry', $nowIso . ' (error)', $nowIso);
        http_response_code(500);
        echo json_encode(['error' => 'Cron failed. Check server logs.']);
    }
    exit;
}

// POST (preferred) or GET /api/cron/refresh-rates - probe Frankfurter after 15:00 UTC every 5 min. Run every 5 min.
if (($method === 'GET' || $method === 'POST') && preg_match('#^/api/cron/refresh-rates$#', $path)) {
    require_once $appRoot . DIRECTORY_SEPARATOR . 'includes' . DIRECTORY_SEPARATOR . 'admin_resolve.php';
    if (!bsafe_cron_authenticate($store, $cfg, 'cron/refresh-rates', $method)) {
        exit;
    }
    require_once $appRoot . DIRECTORY_SEPARATOR . 'includes' . DIRECTORY_SEPARATOR . 'locale_detect.php';
    $cachePath = sys_get_temp_dir() . DIRECTORY_SEPARATOR . 'bsafe_locale_rates.json';
    if (!locale_should_probe_frankfurter($cachePath)) {
        echo json_encode(['status' => 'ok', 'skipped' => true, 'message' => 'Already have today\'s rates or before refresh window.']);
        exit;
    }
    $rates = locale_get_live_usd_rates($cachePath);
    if ($rates !== null) {
        echo json_encode(['status' => 'ok', 'currencies' => count($rates)]);
    } else {
        http_response_code(502);
        echo json_encode(['error' => 'Frankfurter unreachable; cache unchanged.']);
    }
    exit;
}

// Bottom-of-file fall-through: any /api/* path / method combination that
// did not match a handler above. Browsers (real navigations) get a friendly
// 404 page; API clients keep the JSON 404 they expect.
bsafe_api_error(404, 'Not found.', 'not_found');

} catch (Throwable $e) {
    // Last-resort safety net. The site-wide bsafe_oops_install() exception
    // handler usually catches before we get here; this exists in case
    // something throws after we've already started writing to the buffer.
    //
    // Critical: do NOT return $e->getMessage()/getFile()/getLine() to the
    // client. That used to be useful debugging output but it leaks file
    // paths, internal class names, and config errors to anyone who can
    // trigger an exception (intentionally or otherwise). Instead we log
    // verbosely on the server and give the client a generic response.
    if (ob_get_level()) {
        @ob_end_clean();
    }
    error_log('[BSAFE api] uncaught: ' . get_class($e) . ' in ' . basename($e->getFile()) . ':' . $e->getLine());
    if (function_exists('bsafe_oops_dump')) {
        bsafe_oops_dump('api_exception', $e->getMessage(), [
            'file' => $e->getFile(),
            'line' => $e->getLine(),
            'trace' => $e->getTraceAsString(),
            'class' => get_class($e),
        ]);
    }
    if (function_exists('bsafe_api_error')) {
        bsafe_api_error(500, 'Server error.', 'server_error');
    } else {
        if (!headers_sent()) {
            http_response_code(500);
            header('Content-Type: application/json; charset=utf-8');
        }
        echo json_encode(['error' => 'Server error.']);
    }
}
