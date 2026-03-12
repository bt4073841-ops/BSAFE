<?php
/**
 * BSAFE Licensing Admin (PHP) - CLI and web.
 * Auth: Admin panel access is portal-only. Sign in at the main site with a user that has the admin role; then /admin grants access via JWT. No separate config admin login.
 * Portal Sign in uses api.php: users table + JWT (bsafe_auth). Admin role in DB only affects portal nav; /admin access is config-only.
 * CLI: php admin.php show-plans | list-users | list-licenses | list-activations | list-admins
 *      php admin.php create-user --email x --password y
 *      php admin.php create-admin [--email x] [--password y]
 *      php admin.php create-license --email x --plan-id pro [--seats 5]
 *      php admin.php revoke-machine --license-key KEY --machine-id ID
 * Web:  Open admin.php in browser; sign in with config credentials (CSRF-protected, constant-time compare, session regenerate on login).
 */
declare(strict_types=1);

error_reporting(E_ALL);
ini_set('display_errors', '0');
ini_set('log_errors', '1');

$isCli = (php_sapi_name() === 'cli');

if (!$isCli) {
    require_once __DIR__ . '/includes/security_headers.php';
    bsafe_security_headers();
    header('X-Robots-Tag: noindex, nofollow');
}

$configFile = __DIR__ . '/config.php';
if (!is_file($configFile)) {
    if ($isCli) {
        fwrite(STDERR, "ERROR: Missing config.php. Copy config.sample.php to config.php.\n");
        exit(2);
    }
    http_response_code(500);
    echo 'Missing config.php. Copy config.sample.php to config.php and configure.';
    exit;
}

$cfg = require $configFile;
require_once __DIR__ . '/includes/config_validate.php';
$adminBasePath = $isCli ? null : rtrim(dirname($_SERVER['SCRIPT_NAME'] ?? ''), '/\\');
config_validate_production($cfg, $configFile, $adminBasePath, false);
$dataDir = $cfg['data_dir'] ?? (__DIR__ . '/lic-data');

if (!is_dir($dataDir)) {
    mkdir($dataDir, 0755, true);
}

$useJsonStorage = ($cfg['storage'] ?? '') !== 'sqlite';
$store = null;
$pdo = null;

if ($useJsonStorage) {
    require_once __DIR__ . '/includes/storage_interface.php';
    require_once __DIR__ . '/storage_json.php';
    $maxRecordsPerShard = (int)($cfg['json_max_records_per_shard'] ?? 1000);
    $store = new JsonStore($dataDir, $maxRecordsPerShard > 0 ? $maxRecordsPerShard : 1000);
} else {
    require_once __DIR__ . '/includes/storage_interface.php';
    require_once __DIR__ . '/storage_pdo.php';
    $dbPath = $dataDir . '/licensing.db';
    $schemaPath = __DIR__ . '/schema.sql';
    $initDb = !is_file($dbPath) && is_file($schemaPath);
    try {
        $pdo = new PDO('sqlite:' . $dbPath, null, null, [PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION]);
        $pdo->exec('PRAGMA journal_mode=WAL');
    } catch (PDOException $e) {
        if ($isCli) {
            fwrite(STDERR, "ERROR: Database unavailable.\n");
            exit(2);
        }
        http_response_code(500);
        echo 'Database unavailable.';
        exit;
    }
    if ($initDb) {
        $pdo->exec(file_get_contents($schemaPath));
        $pdo->exec("INSERT OR IGNORE INTO schema_version(version, applied_at) VALUES(8, datetime('now'))");
    }
    $mig9Path = __DIR__ . '/migrations/migration_9_product_type.sql';
    if (is_file($mig9Path)) {
        $hasProductType = false;
        $info = [];
        try {
            $info = $pdo->query("PRAGMA table_info(releases)")->fetchAll(PDO::FETCH_ASSOC);
            foreach ($info as $col) {
                if (($col['name'] ?? '') === 'product_type') { $hasProductType = true; break; }
            }
        } catch (Throwable $e) { /* no releases table */ }
        if (!$hasProductType && $info !== []) {
            $pdo->exec(file_get_contents($mig9Path));
            $pdo->exec("INSERT OR IGNORE INTO schema_version(version, applied_at) VALUES(9, datetime('now'))");
        }
    }
    $migActivityPath = __DIR__ . '/migrations/migration_activity.sql';
    if (is_file($migActivityPath)) {
        try {
            $pdo->query("SELECT 1 FROM activity_log LIMIT 1");
        } catch (Throwable $e) {
            $pdo->exec(file_get_contents($migActivityPath));
            $pdo->exec("INSERT OR IGNORE INTO schema_version(version, applied_at) VALUES(12, datetime('now'))");
        }
    }
    $migAlertsPath = __DIR__ . '/migrations/migration_13_alerts.sql';
    if (is_file($migAlertsPath)) {
        try {
            $pdo->query("SELECT 1 FROM alerts LIMIT 1");
        } catch (Throwable $e) {
            $pdo->exec(file_get_contents($migAlertsPath));
            $pdo->exec("INSERT OR IGNORE INTO schema_version(version, applied_at) VALUES(13, datetime('now'))");
        }
    }
    $mig14Path = __DIR__ . '/migrations/migration_14_user_profile_timezone.sql';
    if (is_file($mig14Path)) {
        try {
            $info = $pdo->query("PRAGMA table_info(user_profiles)")->fetchAll(PDO::FETCH_ASSOC);
            $hasTz = false;
            foreach ($info as $col) {
                if (($col['name'] ?? '') === 'timezone') { $hasTz = true; break; }
            }
            if (!$hasTz) {
                $pdo->exec(file_get_contents($mig14Path));
                $pdo->exec("INSERT OR IGNORE INTO schema_version(version, applied_at) VALUES(14, datetime('now'))");
            }
        } catch (Throwable $e) {
            /* user_profiles may not exist yet; skip migration */
        }
    }
    $mig15Path = __DIR__ . '/migrations/migration_15_user_type.sql';
    if (is_file($mig15Path)) {
        try {
            $info = $pdo->query("PRAGMA table_info(users)")->fetchAll(PDO::FETCH_ASSOC);
            $hasUserType = false;
            foreach ($info as $col) {
                if (($col['name'] ?? '') === 'user_type') { $hasUserType = true; break; }
            }
            if (!$hasUserType) {
                $pdo->exec(file_get_contents($mig15Path));
                $pdo->exec("INSERT OR IGNORE INTO schema_version(version, applied_at) VALUES(15, datetime('now'))");
            }
        } catch (Throwable $e) {
            /* users table may not exist yet; skip migration */
        }
    }
    $mig16Path = __DIR__ . '/migrations/migration_16_must_change_password.sql';
    if (is_file($mig16Path)) {
        try {
            $info = $pdo->query("PRAGMA table_info(user_profiles)")->fetchAll(PDO::FETCH_ASSOC);
            $hasMustChange = false;
            foreach ($info as $col) {
                if (($col['name'] ?? '') === 'must_change_password') { $hasMustChange = true; break; }
            }
            if (!$hasMustChange) {
                $pdo->exec(file_get_contents($mig16Path));
                $pdo->exec("INSERT OR IGNORE INTO schema_version(version, applied_at) VALUES(16, datetime('now'))");
            }
        } catch (Throwable $e) {
            /* user_profiles may not exist yet; skip migration */
        }
    }
    $mig17Path = __DIR__ . '/migrations/migration_17_sessions.sql';
    if (is_file($mig17Path)) {
        try {
            $pdo->query("SELECT 1 FROM sessions LIMIT 1");
        } catch (Throwable $e) {
            $pdo->exec(file_get_contents($mig17Path));
            $pdo->exec("INSERT OR IGNORE INTO schema_version(version, applied_at) VALUES(17, datetime('now'))");
        }
    }
    $store = new PdoStore($pdo);
}

require_once __DIR__ . '/includes/session_handler.php';
session_handler_install($store, $dataDir);
require_once __DIR__ . '/auth.php';
require_once __DIR__ . '/includes/session_jwt.php';
require_once __DIR__ . '/includes/admin_resolve.php';
require_once __DIR__ . '/includes/validation.php';

$adminSecret = bsafe_resolve_admin_secret($store) ?? $cfg['admin_secret'] ?? getenv('BSAFE_ADMIN_SECRET');
$plans = [
    ['id' => 'trial', 'name' => 'Trial'],
    ['id' => 'home', 'name' => 'Home'],
    ['id' => 'small_business', 'name' => 'Small Business'],
    ['id' => 'enterprise', 'name' => 'Enterprise'],
    ['id' => 'reseller', 'name' => 'Reseller'],
    ['id' => 'not_for_profit', 'name' => 'Nonprofit'],
];

if (!defined('BSAFE_ADMIN_SESSION_KEY')) {
    define('BSAFE_ADMIN_SESSION_KEY', 'bsafe_admin_ok');
}

function iso_utc(): string {
    return gmdate('Y-m-d\TH:i:s\Z');
}

function require_admin_secret(string $adminSecret, bool $isCli): void {
    if ($adminSecret !== '' && $adminSecret !== null) {
        return;
    }
    if ($isCli) {
        fwrite(STDERR, "ERROR: Set admin_secret in Admin > Site. Run the web admin once to generate it.\n");
        exit(2);
    }
    http_response_code(403);
    echo 'Admin secret not configured.';
    exit;
}

function require_admin_auth_web(object $store): void {
    if (session_status() === PHP_SESSION_NONE) {
        session_set_cookie_params([
            'lifetime' => 0,
            'path' => '/',
            'domain' => '',
            'secure' => !empty($_SERVER['HTTPS']) && $_SERVER['HTTPS'] !== 'off',
            'httponly' => true,
            'samesite' => 'Lax',
        ]);
        session_start();
    }
    $sessionOk = isset($_SESSION[BSAFE_ADMIN_SESSION_KEY]) && $_SESSION[BSAFE_ADMIN_SESSION_KEY] === true;
    if ($sessionOk) {
        return;
    }
    header('Content-Type: text/html; charset=utf-8');
    http_response_code(403);
    $base = rtrim(dirname($_SERVER['SCRIPT_NAME'] ?? ''), '/');
    if ($base === '' || $base === '.') {
        $base = '';
    }
    $loginUrl = $base ? $base . '/login?redirect=' . rawurlencode($base ? $base . '/admin' : '/admin') : '/login?redirect=' . rawurlencode('/admin');
    $n = function_exists('bsafe_csp_nonce_attr') ? bsafe_csp_nonce_attr() : '';
    echo '<!DOCTYPE html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>Admin access - BSAFE</title>';
    echo '<style' . $n . '>body{font-family:system-ui,sans-serif;margin:0;padding:2rem;background:#1a1b26;color:#c0caf5;min-height:100vh;display:flex;align-items:center;justify-content:center;}';
    echo '.box{background:#24283b;border:1px solid #3b4261;border-radius:8px;padding:2rem;max-width:360px;width:100%;}';
    echo 'h1{color:#7aa2f7;margin:0 0 1rem;font-size:1.25rem;}';
    echo 'p{color:#a9b1d6;margin:0 0 1rem;}';
    echo 'a{color:#7aa2f7;}';
    echo '</style></head><body><div class="box"><h1>Admin access</h1>';
    echo '<p>Sign in to the portal with an admin account, then open Admin again.</p>';
    echo '<p><a href="' . htmlspecialchars($loginUrl) . '">Sign in</a></p></div></body></html>';
    exit;
}

// ---------- CLI ----------
if ($isCli) {
    require_once __DIR__ . '/includes/admin_cli.php';
    exit(2);
}

// ---------- Web ----------
if (isset($_GET['action']) && $_GET['action'] === 'admin-logout') {
    if (session_status() === PHP_SESSION_NONE) {
        session_start();
    }
    $_SESSION = [];
    if (ini_get('session.use_cookies')) {
        $p = session_get_cookie_params();
        setcookie(session_name(), '', [
            'expires' => time() - 3600,
            'path' => $p['path'] ?? '/',
            'domain' => $p['domain'] ?? '',
            'secure' => !empty($p['secure']),
            'httponly' => !empty($p['httponly']),
            'samesite' => $p['samesite'] ?? 'Lax',
        ]);
    }
    session_destroy();
    $base = rtrim(dirname($_SERVER['SCRIPT_NAME'] ?? ''), '/');
    if ($base === '' || $base === '.') $base = '';
    header('Location: ' . ($base ? $base . '/admin' : '/admin'));
    exit;
}

// If no admin session yet but portal JWT cookie is present and user is admin, grant admin session (no second login).
if (session_status() === PHP_SESSION_NONE) {
    session_set_cookie_params(['lifetime' => 0, 'path' => '/', 'domain' => '', 'secure' => !empty($_SERVER['HTTPS']) && $_SERVER['HTTPS'] !== 'off', 'httponly' => true, 'samesite' => 'Lax']);
    session_start();
}
$authSecret = bsafe_resolve_auth_secret($store);
if ($authSecret !== '' && (!isset($_SESSION[BSAFE_ADMIN_SESSION_KEY]) || $_SESSION[BSAFE_ADMIN_SESSION_KEY] !== true)) {
    $portalToken = $_COOKIE['bsafe_auth'] ?? '';
    if ($portalToken !== '') {
        $portalToken = rawurldecode($portalToken);
        $payload = bsafe_session_jwt_verify_full($authSecret, $portalToken);
        if ($payload !== null && isset($payload['sub'])) {
            $userId = (string) $payload['sub'];
            if ($store->isAdmin($userId)) {
                $_SESSION[BSAFE_ADMIN_SESSION_KEY] = true;
            }
        }
    }
}
require_admin_auth_web($store);

if (isset($_GET['action']) && $_GET['action'] === 'download-oops-dump') {
    $oopsFile = $dataDir . DIRECTORY_SEPARATOR . 'oops-dump.log';
    if (is_file($oopsFile) && is_readable($oopsFile)) {
        header('Content-Type: text/plain; charset=utf-8');
        header('Content-Disposition: attachment; filename="oops-dump.log"');
        header('Content-Length: ' . (string) filesize($oopsFile));
        readfile($oopsFile);
        exit;
    }
}
if (isset($_GET['action']) && $_GET['action'] === 'download-app-errors') {
    $appFile = $dataDir . DIRECTORY_SEPARATOR . 'app-errors.log';
    if (is_file($appFile) && is_readable($appFile)) {
        header('Content-Type: text/plain; charset=utf-8');
        header('Content-Disposition: attachment; filename="app-errors.log"');
        header('Content-Length: ' . (string) filesize($appFile));
        readfile($appFile);
        exit;
    }
}

$webBasePath = rtrim(dirname($_SERVER['SCRIPT_NAME'] ?? ''), '/');
if ($webBasePath === '' || $webBasePath === '.') {
    $webBasePath = '';
}
$adminBaseUrl = ($GLOBALS['basePath'] ?? $webBasePath) ? (($GLOBALS['basePath'] ?? $webBasePath) . '/admin') : '/admin';
$validAdminSections = ['licenses', 'users', 'site', 'email', 'logs', 'resellers', 'intrusion', 'products', 'analytics'];
$sectionAliases = ['licences' => 'licenses', 'licencing' => 'licenses', 'admins' => 'users'];
$path = $GLOBALS['path'] ?? '/';
$pathSegments = array_values(array_filter(explode('/', trim($path, '/')), fn ($s) => $s !== ''));
$pathSection = isset($pathSegments[1]) ? $pathSegments[1] : '';
if ($pathSection === 'admins') {
    header('Location: ' . $adminBaseUrl . '/users', true, 301);
    exit;
}
if (in_array($pathSection, ['releases', 'billing', 'sales'], true)) {
    header('Location: ' . $adminBaseUrl . '/products?sub=' . $pathSection, true, 302);
    exit;
}
$rawSection = $pathSection !== '' ? $pathSection : ($_GET['section'] ?? '');
$adminSection = $sectionAliases[$rawSection] ?? (in_array($rawSection, $validAdminSections, true) ? $rawSection : 'products');
if ($pathSection === '' && $rawSection === '') {
    header('Location: ' . $adminBaseUrl . '/products', true, 302);
    exit;
}
if ($pathSection === '' && $rawSection !== '' && isset($_GET['section'])) {
    if (in_array($rawSection, ['releases', 'billing', 'sales'], true)) {
        header('Location: ' . $adminBaseUrl . '/products?sub=' . rawurlencode($rawSection), true, 301);
    } else {
        header('Location: ' . $adminBaseUrl . '/' . rawurlencode($adminSection), true, 301);
    }
    exit;
}
$message = '';
if (isset($_SESSION['admin_message'])) {
    $message = (string) $_SESSION['admin_message'];
    unset($_SESSION['admin_message']);
}
$action = $_POST['action'] ?? $_GET['action'] ?? '';

require_once __DIR__ . '/includes/admin_handlers.php';

try {
    $licenses = $store->listLicenses();
    $users = $store->listUsers();
    $releases = $store->listReleases();
    $allReleases = $store->listAllReleases();
    $currentPublished = $store->getPublishedRelease('stable');
} catch (Throwable $e) {
    $licenses = [];
    $users = [];
    $releases = [];
    $allReleases = [];
    $currentPublished = null;
    $message = 'Error loading data: ' . htmlspecialchars($e->getMessage());
    error_log('BSAFE Admin licenses error: ' . $e->getMessage() . ' in ' . $e->getFile() . ':' . $e->getLine());
}
$licenses = $licenses ?? [];
$users = $users ?? [];
$releases = $releases ?? [];
$allReleases = $allReleases ?? [];
$currentPublishedVersion = $currentPublished ? ($currentPublished['version'] ?? '') : '';

$adminUserIds = [];
try {
    $adminUserIds = $store->listAdminUserIds();
} catch (Throwable $e) {
    $adminUserIds = [];
}
$adminUsers = [];
foreach ($adminUserIds as $aid) {
    $u = $store->findUserById($aid);
    if ($u) {
        $adminUsers[] = ['id' => $aid, 'email' => $u['email'] ?? '', 'created_at' => $u['created_at'] ?? ''];
    } else {
        $adminUsers[] = ['id' => $aid, 'email' => '(unknown)', 'created_at' => ''];
    }
}

$selectedUserId = trim((string) ($_GET['user'] ?? ''));
$selectedUser = null;
if ($selectedUserId !== '' && $adminSection === 'users') {
    $selectedUser = $store->findUserById($selectedUserId);
    if ($selectedUser) {
        $overview = $store->getAccountOverview($selectedUserId);
        $selectedUser['profile'] = $overview['profile'] ?? ['email' => $selectedUser['email'] ?? '', 'full_name' => '', 'company_name' => ''];
        $selectedUser['licenses'] = $overview['licenses'] ?? [];
    }
}

$intrusionBlockedList = [];
$intrusionManualBlocks = [];
$intrusionWarnedList = [];
$authLog = [];
if ($adminSection === 'intrusion') {
    require_once __DIR__ . '/includes/rate_limit_unblock.php';
    require_once __DIR__ . '/includes/blocklist.php';
    $intrusionBlockedList = rate_limit_list_blocked($dataDir, $store);
    $intrusionManualBlocks = blocklist_list_active($dataDir);
    $intrusionWarnedList = blocklist_warning_list_active($dataDir);
    try {
        $raw = $store->listAuditEvents('auth.', 200);
        foreach ($raw as $r) {
            $detail = [];
            if (!empty($r['detail'])) {
                $decoded = json_decode($r['detail'], true);
                $detail = is_array($decoded) ? $decoded : [];
            }
            $authLog[] = [
                'id' => $r['id'] ?? null,
                'createdAt' => $r['createdAt'] ?? '',
                'eventType' => $r['eventType'] ?? '',
                'email' => $detail['email'] ?? '',
                'userId' => $detail['userId'] ?? '',
                'ip' => $detail['ip'] ?? '',
                'ua' => $detail['ua'] ?? '',
                'reason' => $detail['reason'] ?? '',
                'method' => $detail['method'] ?? '',
            ];
        }
    } catch (Throwable $e) {
        $authLog = [];
    }
}

$adminSubTabsMap = [
    'licenses' => ['list' => 'Licenses list', 'check-interval' => 'Check interval', 'create-license' => 'Create license'],
    'users' => ['list' => 'Users list', 'create-user' => 'Create user', 'create-admin' => 'Create admin', 'create-reseller' => 'Create reseller', 'create-nonprofit' => 'Create nonprofit', 'user-detail' => 'User detail'],
    'site' => ['admin-secret' => 'Admin secret', 'auth-secret' => 'Auth secret', 'site-settings' => 'Site settings', 'site-access' => 'Site access', 'maintenance-alert' => 'Post alert'],
    'email' => ['smtp' => 'SMTP', 'templates' => 'Templates', 'alerts' => 'Alerts'],
    'logs' => ['summary' => 'Activity summary', 'event-log' => 'Event log', 'oops-dump' => 'Oops dump', 'app-errors' => 'Application errors'],
    'intrusion' => ['auth-log' => 'Auth log', 'blocked-list' => 'Blocked list', 'clear-rate-limit' => 'Clear rate limit', 'rate-limits' => 'Rate limit timeouts'],
    'resellers' => ['calculator' => 'Price calculator', 'applications' => 'Reseller applications', 'nonprofit-apps' => 'Nonprofit applications', 'accounts' => 'Reseller accounts'],
    'products' => ['releases' => 'Releases', 'billing' => 'Billing', 'sales' => 'Sales', 'pricing' => 'Products and pricing'],
    'analytics' => ['overview' => 'Overview'],
];
$adminSubTabs = $adminSubTabsMap[$adminSection] ?? [];
$adminSubRaw = isset($_GET['sub']) ? trim((string) $_GET['sub']) : '';
if (!empty($adminSubTabs)) {
    if (array_key_exists($adminSubRaw, $adminSubTabs)) {
        $adminSub = $adminSubRaw;
    } else {
        if ($adminSection === 'users' && $selectedUser) {
            $adminSub = 'user-detail';
        } elseif ($adminSection === 'resellers' && isset($_GET['edit']) && trim((string) $_GET['edit']) !== '') {
            $adminSub = 'accounts';
        } else {
            $adminSub = array_key_first($adminSubTabs);
        }
    }
} else {
    $adminSub = '';
}

$basePath = $GLOBALS['basePath'] ?? $webBasePath;
$adminAction = $adminBaseUrl . '/' . $adminSection;

$pageTitle = 'BSAFE - Admin';
$activeNav = 'admin';
ob_start();
require __DIR__ . '/includes/admin_views.php';
$bodyHtml = ob_get_clean();
$scriptHtml = ($adminSection === 'analytics') ? '<script src="' . htmlspecialchars(($basePath ?? '') . '/js/analytics.js', ENT_QUOTES, 'UTF-8') . '"></script>' : '';
$robotsMeta = 'noindex, nofollow';
header('Content-Type: text/html; charset=utf-8');
header('X-Content-Type-Options: nosniff');
try {
    require __DIR__ . '/includes/layout.php';
} catch (Throwable $e) {
    error_log('BSAFE Admin layout error: ' . $e->getMessage() . ' in ' . $e->getFile() . ':' . $e->getLine());
    echo '<!DOCTYPE html><html><head><meta charset="utf-8"><title>Admin Error</title></head><body style="font-family:system-ui;padding:2rem;background:#1a1b26;color:#c0caf5;"><h1>Error</h1><p>' . htmlspecialchars($e->getMessage()) . '</p><p><a href="' . htmlspecialchars($adminBaseUrl ?? '/admin') . '">Back to Admin</a></p></body></html>';
}
