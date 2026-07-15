<?php
/**
 * BSAFE Licensing Admin (PHP) - CLI and web.
 * Auth: Admin panel access is portal-only. Sign in at the main site with a user that has the admin role; then the short-lived admin session grants access via a per-session route alias.
 * Portal sign in uses api.php: users table + JWT (bsafe_auth). Admin role in DB only affects portal nav; the real admin UI is reached through a session-bound alias.
 * CLI: php admin.php show-plans | list-users | list-licenses | list-activations | list-admins | list-oauth-orphans
 *      php admin.php show-site-url | set-site-url --url https://www.example.com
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
    require_once __DIR__ . '/includes/error_handler.php';
    $base = rtrim(dirname($_SERVER['SCRIPT_NAME'] ?? ''), '/\\');
    if ($base === '.') $base = '';
    bsafe_standalone_page(
        'Service unavailable',
        'The site is not yet configured. Please try again later.',
        ($base !== '' ? $base : '') . '/',
        'Go home',
        $base,
        503
    );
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

require_once __DIR__ . '/includes/storage_mode.php';
$useJsonStorage = !bsafe_storage_use_sqlite($cfg, $dataDir);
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
        error_log('[BSAFE admin] DB unavailable: ' . $e->getMessage());
        require_once __DIR__ . '/includes/error_handler.php';
        $base = rtrim(dirname($_SERVER['SCRIPT_NAME'] ?? ''), '/\\');
        if ($base === '.') $base = '';
        bsafe_standalone_page(
            'Service unavailable',
            'The database is temporarily unavailable. Please try again shortly.',
            ($base !== '' ? $base : '') . '/',
            'Go home',
            $base,
            503
        );
        exit;
    }
    if ($initDb) {
        $pdo->exec(file_get_contents($schemaPath));
        $pdo->exec("INSERT OR IGNORE INTO schema_version(version, applied_at) VALUES(8, datetime('now'))");
    }
    require_once __DIR__ . '/includes/sqlite_migrations.php';
    bsafe_sqlite_apply_pending_migrations($pdo, __DIR__);
    $store = new PdoStore($pdo);
}

$GLOBALS['bsafe_admin_pdo'] = $pdo;

require_once __DIR__ . '/includes/session_handler.php';
session_handler_install($store, $dataDir);
require_once __DIR__ . '/includes/bootstrap_admin.php';
bsafe_bootstrap_site_secrets($store, $cfg);
bsafe_bootstrap_default_admin($store, $dataDir);
require_once __DIR__ . '/includes/admin_password_reset_file.php';
bsafe_process_admin_password_reset_file($store, $dataDir, $cfg['password_rules'] ?? null);
require_once __DIR__ . '/auth.php';
require_once __DIR__ . '/includes/session_jwt.php';
require_once __DIR__ . '/includes/admin_session.php';
require_once __DIR__ . '/includes/admin_resolve.php';
require_once __DIR__ . '/includes/validation.php';

$adminSecret = bsafe_resolve_admin_secret($store) ?? $cfg['admin_secret'] ?? (getenv('BSAFE_ADMIN_SECRET') ?: null);
$plans = [
    ['id' => 'trial', 'name' => 'Trial'],
    ['id' => 'home', 'name' => 'Home'],
    ['id' => 'small_business', 'name' => 'Small Business'],
    ['id' => 'enterprise', 'name' => 'Enterprise'],
    ['id' => 'reseller', 'name' => 'Reseller'],
    ['id' => 'not_for_profit', 'name' => 'Nonprofit'],
];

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
    require_once __DIR__ . '/includes/error_handler.php';
    $base = rtrim(dirname($_SERVER['SCRIPT_NAME'] ?? ''), '/\\');
    if ($base === '.') $base = '';
    bsafe_standalone_page(
        'Not available',
        'Admin tools are not available right now.',
        ($base !== '' ? $base : '') . '/',
        'Go home',
        $base,
        403
    );
    exit;
}

function bsafe_admin_web_base_path(): string {
    $webBasePath = rtrim(dirname($_SERVER['SCRIPT_NAME'] ?? ''), '/\\');
    if ($webBasePath === '' || $webBasePath === '.') {
        $webBasePath = '';
    }
    return $GLOBALS['basePath'] ?? $webBasePath;
}

function bsafe_admin_redirect_portal_login(string $basePath): void {
    $adminTarget = ($basePath !== '' ? $basePath : '') . '/admin';
    $loginUrl = ($basePath !== '' ? $basePath : '') . '/login?redirect=' . rawurlencode($adminTarget) . '&reason=session_expired';
    header('Location: ' . $loginUrl, true, 302);
    exit;
}

function bsafe_admin_emit_session_reconnect_page(string $basePath): void {
    require_once __DIR__ . '/includes/csrf.php';
    csrf_ensure_token();
    $csrf = htmlspecialchars(csrf_token(), ENT_QUOTES, 'UTF-8');
    $baseJson = json_encode($basePath, JSON_HEX_TAG | JSON_HEX_AMP | JSON_HEX_APOS | JSON_HEX_QUOT);
    $nonce = function_exists('bsafe_csp_nonce_attr') ? bsafe_csp_nonce_attr() : '';
    while (ob_get_level()) {
        ob_end_clean();
    }
    header('Content-Type: text/html; charset=utf-8');
    http_response_code(200);
    $loginFallback = htmlspecialchars(
        ($basePath !== '' ? $basePath : '') . '/login?redirect=' . rawurlencode(($basePath !== '' ? $basePath : '') . '/admin') . '&reason=session_expired',
        ENT_QUOTES,
        'UTF-8'
    );
    echo '<!DOCTYPE html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>Restoring admin session</title>';
    echo '<meta name="csrf-token" content="' . $csrf . '">';
    echo '</head><body style="font-family:system-ui,sans-serif;padding:2rem;background:#0b0f19;color:#e2e8f0">';
    echo '<p>Restoring your admin session&hellip;</p>';
    echo '<noscript><p>JavaScript is required. <a href="' . $loginFallback . '">Sign in</a></p></noscript>';
    echo '<script' . $nonce . '>';
    echo '(function(){var base=' . $baseJson . ';var tok=document.querySelector(\'meta[name="csrf-token"]\');var h={"Content-Type":"application/json"};if(tok&&tok.content)h["X-CSRF-Token"]=tok.content;fetch((base||"")+"/api/admin/launch",{method:"POST",credentials:"same-origin",headers:h,body:"{}"}).then(function(r){return r.json().then(function(d){return{r:r,d:d};});}).then(function(x){if(x.r.ok&&x.d&&x.d.launchPath){window.location.reload();return;}window.location.href=(base||"")+"/login?redirect="+encodeURIComponent((base||"")+"/admin")+"&reason=session_expired";}).catch(function(){window.location.href=(base||"")+"/login?redirect="+encodeURIComponent((base||"")+"/admin")+"&reason=session_expired";});})();';
    echo '</script></body></html>';
    exit;
}

function require_admin_auth_web(object $store): void {
    if (session_status() === PHP_SESSION_NONE) {
        // bsafe_request_is_https() handles forwarded proxy headers (X-Forwarded-Proto)
        // when the operator has opted in, so HTTPS-terminating reverse proxies still
        // get the Secure flag set on the admin session cookie.
        require_once __DIR__ . '/includes/request_https.php';
        session_set_cookie_params([
            'lifetime' => 0,
            'path' => '/',
            'domain' => '',
            'secure' => bsafe_request_is_https(),
            'httponly' => true,
            'samesite' => 'Lax',
        ]);
        session_start();
    }
    if (bsafe_admin_has_active_session($store)) {
        return;
    }
    $basePath = bsafe_admin_web_base_path();
    $authSecret = bsafe_resolve_auth_secret($store);
    $portalUserId = bsafe_portal_user_id_from_request($store, $authSecret);

    $isXhr = !empty($_SERVER['HTTP_X_REQUESTED_WITH']) && strtolower($_SERVER['HTTP_X_REQUESTED_WITH']) === 'xmlhttprequest';
    $isAjax = $isXhr || ($_SERVER['REQUEST_METHOD'] === 'POST' && (
        stripos($_SERVER['HTTP_ACCEPT'] ?? '', 'application/json') !== false
        || stripos($_SERVER['CONTENT_TYPE'] ?? '', 'multipart/form-data') !== false
    ));

    if ($portalUserId !== null && $portalUserId !== '' && $store->isAdmin($portalUserId)) {
        if ($isAjax) {
            header('Content-Type: application/json; charset=utf-8');
            http_response_code(401);
            echo json_encode([
                'ok' => false,
                'error' => 'Admin session expired. Refresh the page or open Admin again from the menu.',
                'unauthorized' => true,
                'adminSessionExpired' => true,
            ]);
            exit;
        }
        bsafe_admin_emit_session_reconnect_page($basePath);
    }

    if ($isAjax) {
        header('Content-Type: application/json; charset=utf-8');
        if ($portalUserId === null || $portalUserId === '') {
            http_response_code(401);
            echo json_encode(['ok' => false, 'error' => 'Authentication required.', 'unauthorized' => true]);
        } else {
            http_response_code(404);
            echo json_encode(['ok' => false, 'error' => 'not_found']);
        }
        exit;
    }

    if ($portalUserId === null || $portalUserId === '') {
        bsafe_admin_redirect_portal_login($basePath);
    }

    if (function_exists('bsafe_render_not_found')) {
        bsafe_render_not_found();
    }
    require_once __DIR__ . '/includes/error_handler.php';
    bsafe_standalone_page(
        'Not found',
        'The page you were looking for could not be found.',
        ($basePath !== '' ? $basePath : '') . '/',
        'Go home',
        $basePath,
        404
    );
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
    bsafe_admin_clear_session();
    $base = rtrim(dirname($_SERVER['SCRIPT_NAME'] ?? ''), '/');
    if ($base === '' || $base === '.') $base = '';
    header('Location: ' . ($base ? $base . '/account' : '/account'));
    exit;
}

require_admin_auth_web($store);
$GLOBALS['bsafe_store'] = $store;
$GLOBALS['bsafe_data_dir'] = realpath($dataDir) ?: $dataDir;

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
$adminBaseUrl = (($GLOBALS['basePath'] ?? $webBasePath) ?: '') . '/admin';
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
// Prefer POST body for actions so a stray ?ajax_action= on the URL cannot override real form posts (e.g. Publish release).
$action = ($_SERVER['REQUEST_METHOD'] === 'POST' && isset($_POST['action']))
    ? (string) $_POST['action']
    : (string) ($_GET['ajax_action'] ?? $_GET['action'] ?? '');

require_once __DIR__ . '/includes/admin_handlers.php';

// If we reach here on a POST XHR, no handler matched. Return JSON instead of rendering the page.
if ($_SERVER['REQUEST_METHOD'] === 'POST'
    && !empty($_SERVER['HTTP_X_REQUESTED_WITH'])
    && strtolower($_SERVER['HTTP_X_REQUESTED_WITH']) === 'xmlhttprequest') {
    $debugInfo = 'action=' . ($action ?: '(empty)')
        . ', POST_keys=' . implode(',', array_keys($_POST ?: []))
        . ', FILES_keys=' . implode(',', array_keys($_FILES ?: []))
        . ', content_length=' . ($_SERVER['CONTENT_LENGTH'] ?? '?')
        . ', content_type=' . substr(($_SERVER['CONTENT_TYPE'] ?? '?'), 0, 80);
    error_log('[BSAFE] Admin POST XHR fell through handlers: ' . $debugInfo);
    header('Content-Type: application/json; charset=utf-8');
    $fallbackMsg = $action !== '' ? ('Unhandled action: ' . $action) : 'Upload not processed. This usually means the file exceeded server limits (post_max_size or upload_max_filesize in php.ini). Current post_max_size: ' . (ini_get('post_max_size') ?: '?') . ', upload_max_filesize: ' . (ini_get('upload_max_filesize') ?: '?') . '.';
    echo json_encode(['ok' => false, 'message' => $fallbackMsg, 'redirect' => $adminBaseUrl . '/products?sub=releases']);
    exit;
}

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
    $message = 'Error loading data. Check server logs for details.';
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
        try {
            $overview = $store->getAccountOverview($selectedUserId);
            $selectedUser['profile'] = $overview['profile'] ?? ['email' => $selectedUser['email'] ?? '', 'full_name' => '', 'company_name' => ''];
            $selectedUser['licenses'] = $overview['licenses'] ?? [];
        } catch (Throwable $e) {
            error_log('[BSAFE] admin user overview: ' . $e->getMessage());
            $selectedUser['profile'] = ['email' => $selectedUser['email'] ?? '', 'full_name' => '', 'company_name' => ''];
            $selectedUser['licenses'] = [];
        }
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
        $raw = $store->listSecurityAuditEvents(300);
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
                'path' => $detail['path'] ?? '',
                'sample' => isset($detail['sample']) ? substr((string) $detail['sample'], 0, 300) : '',
                'rate_limited' => $detail['rate_limited'] ?? '',
                'authenticated' => $detail['authenticated'] ?? '',
            ];
        }
    } catch (Throwable $e) {
        $authLog = [];
    }
}

$adminCronStatus = [];
if ($adminSection === 'logs') {
    foreach (['last_cron_activity_alerts', 'last_cron_license_expiry', 'last_cron_refresh_rates'] as $ck) {
        $adminCronStatus[$ck] = (string) ($store->getSiteSetting($ck) ?: '');
    }
}

$adminSubTabsMap = [
    'licenses' => ['list' => 'Licences', 'check-interval' => 'Check interval', 'create-license' => 'Create license', 'enterprise-eval' => 'Enterprise eval'],
    'users' => ['list' => 'Users list', 'create-user' => 'Create user', 'create-admin' => 'Create admin', 'create-reseller' => 'Create reseller', 'create-nonprofit' => 'Create nonprofit', 'user-detail' => 'User detail'],
    'site' => ['admin-secret' => 'Admin secret', 'auth-secret' => 'Auth secret', 'site-settings' => 'Site settings', 'social-login' => 'Social login (Google / Microsoft)', 'secrets-backup' => 'Offline secrets backup', 'site-archive' => 'Full site backup (ZIP)', 'site-access' => 'Site access', 'maintenance-alert' => 'Post alert'],
    'email' => ['smtp' => 'SMTP', 'templates' => 'Templates', 'alerts' => 'Alerts'],
    'logs' => ['summary' => 'Activity summary', 'event-log' => 'Event log', 'oops-dump' => 'Oops dump', 'app-errors' => 'Application errors'],
    'intrusion' => ['auth-log' => 'Security audit', 'blocked-list' => 'Blocked list', 'clear-rate-limit' => 'Clear rate limit', 'rate-limits' => 'Rate limit timeouts'],
    'resellers' => ['calculator' => 'Price calculator', 'applications' => 'Reseller applications', 'nonprofit-apps' => 'Nonprofit applications', 'accounts' => 'Reseller accounts'],
    'products' => ['releases' => 'Releases', 'billing' => 'Billing', 'sales' => 'Sales', 'pricing' => 'Products and pricing'],
    'analytics' => ['overview' => 'Activity overview'],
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

require_once __DIR__ . '/includes/billing.php';

$pageTitle = 'BSAFE - Admin';
$activeNav = 'admin';
ob_start();
require __DIR__ . '/includes/admin_views.php';
$bodyHtml = ob_get_clean();
$analyticsJsVer = (string) (@filemtime(__DIR__ . DIRECTORY_SEPARATOR . 'public' . DIRECTORY_SEPARATOR . 'js' . DIRECTORY_SEPARATOR . 'analytics.js') ?: time());
$scriptHtml = ($adminSection === 'analytics') ? '<script src="' . htmlspecialchars(($basePath ?? '') . '/js/analytics.js?v=' . rawurlencode($analyticsJsVer), ENT_QUOTES, 'UTF-8') . '"></script>' : '';
$robotsMeta = 'noindex, nofollow';
header('Content-Type: text/html; charset=utf-8');
header('X-Content-Type-Options: nosniff');
try {
    require __DIR__ . '/includes/layout.php';
} catch (Throwable $e) {
    error_log('BSAFE Admin layout error: ' . $e->getMessage() . ' in ' . $e->getFile() . ':' . $e->getLine());
    echo '<!DOCTYPE html><html><head><meta charset="utf-8"><title>Admin Error</title></head><body style="font-family:system-ui;padding:2rem;background:#1a1b26;color:#c0caf5;"><h1>Error</h1><p>An unexpected error occurred. Check server logs for details.</p><p><a href="' . htmlspecialchars($adminBaseUrl ?? '/') . '">Back to Admin</a></p></body></html>';
}
