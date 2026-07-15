<?php
/**
 * BSAFE Licensing (PHP) - front controller.
 * Routes /api/* to api.php (JSON API). All other paths to pages (landing, docs, login, store, account, admin).
 */
declare(strict_types=1);

error_reporting(E_ALL);
ini_set('log_errors', '1');
// Browser-visible PHP errors (?debug=1): loopback only. BSAFE_DEBUG does not enable this (avoids leaking paths in production if mis-set).
$isLocalRequest = in_array($_SERVER['REMOTE_ADDR'] ?? '', ['127.0.0.1', '::1'], true);
$allowDebug = $isLocalRequest || !empty(getenv('BSAFE_DEBUG'));
if ($isLocalRequest && !empty($_GET['debug'])) {
    ini_set('display_errors', '1');
    ini_set('display_startup_errors', '1');
    register_shutdown_function(function () {
        $e = error_get_last();
        if ($e !== null && in_array($e['type'], [E_ERROR, E_PARSE, E_CORE_ERROR, E_COMPILE_ERROR], true)) {
            echo '<pre style="background:#fdd;padding:1rem;margin:1rem;">Fatal: ' . htmlspecialchars($e['message']) . ' in ' . htmlspecialchars($e['file']) . ' on line ' . $e['line'] . '</pre>';
        }
    });
} else {
    ini_set('display_errors', '0');
}

// Resolve path: strip query string and optional base path (subdirectory install)
$requestUri = $_SERVER['REQUEST_URI'] ?? '/';
$path = parse_url($requestUri, PHP_URL_PATH) ?: '/';
$path = '/' . trim($path, '/');
$scriptName = $_SERVER['SCRIPT_NAME'] ?? '';
$basePath = '';
if (dirname($scriptName) !== '/' && dirname($scriptName) !== '\\') {
    $basePath = rtrim(dirname($scriptName), '/\\');
    if ($basePath !== '' && strpos($path, $basePath) === 0) {
        $path = substr($path, strlen($basePath)) ?: '/';
    }
}
$path = '/' . trim($path, '/');

// Normalize /index.php/xyz to /xyz. If path starts with /index.php, we got a direct request (no rewrite).
$cameFromIndexPhp = (strpos($path, '/index.php') === 0);
if ($cameFromIndexPhp) {
    $path = substr($path, 10) ?: '/';
    $path = '/' . trim($path, '/');
}

// Use clean URLs (/store, /admin) when rewrite works. Use /index.php base only when request came directly to index.php.
if ($basePath === '' && $cameFromIndexPhp) {
    $basePath = '/index.php';
}

// Error handler (needed early for blocklist_render_warning_page in probe block)
require_once __DIR__ . '/includes/error_handler.php';

// Block common probe paths (config, db, phpmyadmin, etc.) - return 403, do not leak info
// Synced with .htaccess; defense in depth if mod_rewrite is off
$pathLower = strtolower(ltrim($path, '/'));
$probePatterns = [
    'config.php', 'config.sample.php', 'config.php.bak', 'config.php.old', 'config', '.env', '.env.local', '.env.bak', '.env.backup',
    'lic-data', 'licensing.db', 'phpmyadmin', 'pma', 'mysql', 'db', 'database', 'wp-admin', 'wp-login', '.git', '.htpasswd',
    'setup', 'install', 'installer', 'phpinfo',
];
foreach ($probePatterns as $p) {
    if ($pathLower === $p || strpos($pathLower, $p . '/') === 0) {
        $clientIp = $_SERVER['REMOTE_ADDR'] ?? '0.0.0.0';
        if (!$allowDebug) {
            error_log('[BSAFE] Probe blocked: ' . $clientIp . ' -> ' . $path);
            $appRootProbe = defined('BSAFE_PHP_ROOT') ? BSAFE_PHP_ROOT : __DIR__;
            $configFileProbe = $appRootProbe . DIRECTORY_SEPARATOR . 'config.php';
            if (is_file($configFileProbe)) {
                try {
                    $cfgProbe = require $configFileProbe;
                    $dataDirProbe = $cfgProbe['data_dir'] ?? ($appRootProbe . DIRECTORY_SEPARATOR . 'lic-data');
                    $dataDirProbe = realpath($dataDirProbe) ?: $dataDirProbe;
                    if (is_dir($dataDirProbe)) {
                        require_once $appRootProbe . DIRECTORY_SEPARATOR . 'includes' . DIRECTORY_SEPARATOR . 'blocklist.php';
                        if (blocklist_warning_is_ip_warned($dataDirProbe, $clientIp)) {
                            blocklist_add_ip($dataDirProbe, $clientIp, 'Probe: ' . $path, 0);
                        } else {
                            $resetSec = 86400;
                            blocklist_warning_add_ip($dataDirProbe, $clientIp, $resetSec);
                            blocklist_render_warning_page($basePath ?? '', 'forbidden area', time() + $resetSec);
                            return;
                        }
                    }
                } catch (Throwable $e) { /* ignore */ }
            }
        }
        header('HTTP/1.1 403 Forbidden');
        header('Content-Type: text/plain');
        echo 'Forbidden';
        return;
    }
}

// Canonical host (e.g. bsafesoft.com -> www): OAuth redirect_uri must match IdP; align with site_url www.
$appRootEarly = defined('BSAFE_PHP_ROOT') ? BSAFE_PHP_ROOT : __DIR__;
require_once $appRootEarly . DIRECTORY_SEPARATOR . 'includes' . DIRECTORY_SEPARATOR . 'canonical_host_redirect.php';
bsafe_canonical_host_redirect_from_request($appRootEarly, $requestUri);

// Site-wide error handler: uncaught exceptions and fatals go to /oops (or JSON for /api/*)
bsafe_oops_install($path, $basePath);

require_once __DIR__ . '/includes/security_headers.php';
bsafe_security_headers();

require_once __DIR__ . '/includes/session_config.php';

function bsafe_render_not_found(): void {
    $basePath = $GLOBALS['basePath'] ?? '';
    $homeUrl = $basePath ? rtrim($basePath, '/') . '/' : '/';
    bsafe_standalone_page(
        'Page not found',
        'The page you requested does not exist or has been moved.',
        $homeUrl,
        'Back to home',
        $basePath,
        404
    );
    exit;
}

function bsafe_log_admin_probe(object $store, string $path, array $authState, bool $repeated = false): void {
    require_once __DIR__ . '/includes/activity.php';
    $ip = $_SERVER['REMOTE_ADDR'] ?? '?';
    $reason = $authState['authenticated']
        ? ($authState['isAdmin'] ? 'admin_alias_mismatch' : 'admin_non_admin_probe')
        : 'admin_unauthenticated_probe';
    activity_record($store, 'attack', $ip, $path, [
        'status' => 404,
        'reason' => $reason,
        'userId' => $authState['userId'] ?? '',
        'repeated' => $repeated,
    ]);
    $store->addAuditEvent('attack.admin_route_probe', json_encode([
        'path' => $path,
        'ip' => $ip,
        'userId' => $authState['userId'] ?? '',
        'authenticated' => !empty($authState['authenticated']),
        'isAdmin' => !empty($authState['isAdmin']),
        'repeated' => $repeated,
    ]), gmdate('Y-m-d\TH:i:s\Z'));
}

// Diagnostic: ?ping=1 returns immediately (use to confirm PHP runs; remove in production if desired)
if (!empty($_GET['ping'])) {
    header('Content-Type: text/plain; charset=utf-8');
    echo 'pong';
    return;
}

// Diagnostic: ?nogate=1 skips staging gate and config/store load. Only when localhost or BSAFE_DEBUG.
$skipGate = $allowDebug && !empty($_GET['nogate']);

// Serve static assets from public/ so CSS, JS, and images load when document root is project root
$pathForStatic = preg_replace('#^/+#', '', $path);
if ($pathForStatic === 'robots.txt' || $pathForStatic === 'sitemap.xml' || $pathForStatic === '.well-known/security.txt') {
    $appRootForStatic = defined('BSAFE_PHP_ROOT') ? BSAFE_PHP_ROOT : __DIR__;
    $file = $appRootForStatic . DIRECTORY_SEPARATOR . 'public' . DIRECTORY_SEPARATOR . str_replace('/', DIRECTORY_SEPARATOR, $pathForStatic);
    if (is_file($file)) {
        $realBase = realpath($appRootForStatic . DIRECTORY_SEPARATOR . 'public');
        $realFile = realpath($file);
        if ($realBase !== false && $realFile !== false && strpos($realFile, $realBase . DIRECTORY_SEPARATOR) === 0) {
            $mime = ($pathForStatic === 'sitemap.xml') ? 'application/xml' : 'text/plain';
            header('Content-Type: ' . $mime . '; charset=utf-8');
            header('Content-Length: ' . (string) filesize($file));
            readfile($file);
            return;
        }
    }
    if ($pathForStatic === '.well-known/security.txt') {
        header('Content-Type: text/plain; charset=utf-8');
        echo "Contact: mailto:security@bsafesoft.com\nExpires: 2027-12-31T23:59:59Z\nPreferred-Languages: en\n";
        return;
    }
}
// Support both /css/ and /public/css/ so layout works when doc root or rewrite varies
$staticSubPath = preg_replace('#^public/#', '', $pathForStatic);
if (preg_match('#^(public/)?(css|images|js)/#', $pathForStatic)) {
    $appRootForStatic = defined('BSAFE_PHP_ROOT') ? BSAFE_PHP_ROOT : __DIR__;
    $file = $appRootForStatic . DIRECTORY_SEPARATOR . 'public' . DIRECTORY_SEPARATOR . str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $staticSubPath);
    if (is_file($file)) {
        $realBase = realpath($appRootForStatic . DIRECTORY_SEPARATOR . 'public');
        $realFile = realpath($file);
        if ($realBase !== false && $realFile !== false && strpos($realFile, $realBase . DIRECTORY_SEPARATOR) === 0) {
            $ext = strtolower(pathinfo($file, PATHINFO_EXTENSION));
            $mimes = ['css' => 'text/css', 'js' => 'application/javascript', 'png' => 'image/png', 'jpg' => 'image/jpeg', 'jpeg' => 'image/jpeg', 'gif' => 'image/gif', 'ico' => 'image/x-icon', 'svg' => 'image/svg+xml', 'webp' => 'image/webp', 'woff2' => 'font/woff2', 'woff' => 'font/woff'];
            $mime = $mimes[$ext] ?? 'application/octet-stream';
            header('Content-Type: ' . $mime);
            header('Content-Length: ' . (string) filesize($file));
            readfile($file);
            return;
        }
    }
}

// Recovery routes (no full gate block; work when startup is broken).
if ($path === '/recovery/admin-password') {
    require_once __DIR__ . '/includes/admin_password_reset_file.php';
    bsafe_admin_password_reset_recovery_http(__DIR__, $basePath ?? '');
    return;
}
if ($path === '/recovery/auth-check') {
    require_once __DIR__ . '/includes/portal_auth.php';
    bsafe_portal_auth_recovery_http(__DIR__, $basePath ?? '');
    return;
}
if ($path === '/recovery/startup') {
    require_once __DIR__ . '/includes/startup_helpers.php';
    bsafe_startup_recovery_http(__DIR__, $basePath ?? '');
    return;
}
if ($path === '/recovery/provision') {
    require_once __DIR__ . '/includes/startup_helpers.php';
    bsafe_provision_recovery_http(__DIR__, $basePath ?? '');
    return;
}

// Staging gate: if admin enabled "Require sign-in", require login for pages only (skip for /api/* so Stripe webhooks work)
// Also skip /store/success so users returning from Stripe see the success page without re-auth.
// OAuth under /oauth/* must run this block so $GLOBALS['bsafe_store'] exists; gateBypass below allows /oauth/* without staging_ok.
// Skip /oops so the error page can render without re-running config validation (avoids redirect loop).
$appRoot = defined('BSAFE_PHP_ROOT') ? BSAFE_PHP_ROOT : __DIR__;
$configFile = $appRoot . '/config.php';
$isStoreSuccess = (strpos($path, '/store/success') === 0 || $path === '/store/success');
$isOopsPage = (strpos($path, '/oops') === 0);
if (!$skipGate && !$isStoreSuccess && !$isOopsPage && is_file($configFile) && strpos($path, '/api/') !== 0) {
    try {
    $cfg = require $configFile;
    require_once $appRoot . '/includes/config_validate.php';
    config_validate_production($cfg, $configFile, $basePath, false);
    $adminUser = $cfg['admin_user'] ?? 'bsafesoft@gmail.com';
    if ($adminUser === 'admin') $adminUser = 'bsafesoft@gmail.com';
    $dataDir = $cfg['data_dir'] ?? ($appRoot . DIRECTORY_SEPARATOR . 'lic-data');
    $dataDir = str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $dataDir);
    if (!is_dir($dataDir)) @mkdir($dataDir, 0755, true);
    $dataDir = realpath($dataDir) ?: $dataDir;
    $GLOBALS['bsafe_data_dir'] = $dataDir;
    require_once $appRoot . '/includes/startup_helpers.php';
    $writableErr = bsafe_check_data_dir_writable($dataDir);
    if ($writableErr !== null) {
        throw new RuntimeException($writableErr);
    }
    // File-based maintenance: if lic-data/maintenance.on exists, show maintenance for everyone (no login). Delete or rename the file to resume.
    $maintFile = $dataDir . DIRECTORY_SEPARATOR . 'maintenance.on';
    require_once $appRoot . '/includes/admin_password_reset_file.php';
    $pendingAdminReset = bsafe_admin_password_reset_pending($dataDir);
    if (is_file($maintFile) && !$pendingAdminReset) {
        header('Content-Type: text/html; charset=utf-8');
        http_response_code(503);
        header('Retry-After: 300');
        $basePath = $basePath ?? '';
        require $appRoot . '/includes/maintenance_page.php';
        exit;
    }
    require_once $appRoot . '/includes/blocklist.php';
    $clientIp = $_SERVER['REMOTE_ADDR'] ?? '0.0.0.0';
    $recoveryPending = bsafe_admin_password_reset_pending($dataDir);
    if (!$recoveryPending && blocklist_is_ip_blocked($dataDir, $clientIp) !== null) {
        $homeUrl = $basePath ? rtrim($basePath, '/') . '/' : '/';
        bsafe_standalone_page('Access denied', 'Access denied.', $homeUrl, 'Continue', $basePath ?? '', 403);
        exit;
    }
    require_once $appRoot . '/includes/storage_mode.php';
    $useJson = !bsafe_storage_use_sqlite($cfg, $dataDir);
    if ($useJson) {
        require_once $appRoot . '/includes/storage_interface.php';
        require_once $appRoot . '/storage_json.php';
        $store = new JsonStore($dataDir, (int)($cfg['json_max_records_per_shard'] ?? 1000) ?: 1000);
    } else {
        require_once $appRoot . '/includes/storage_interface.php';
        require_once $appRoot . '/storage_pdo.php';
        $dbPath = $dataDir . DIRECTORY_SEPARATOR . 'licensing.db';
        $schemaPath = $appRoot . DIRECTORY_SEPARATOR . 'schema.sql';
        $initDb = !is_file($dbPath) && is_file($schemaPath);
        try {
            $pdo = new PDO('sqlite:' . $dbPath, null, null, [PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION]);
            $pdo->exec('PRAGMA journal_mode=WAL');
        } catch (PDOException $e) {
            $homeUrl = $basePath ? rtrim($basePath, '/') . '/' : '/';
            bsafe_standalone_page('Database error', 'Database unavailable. Check server configuration.', $homeUrl, 'Continue', $basePath ?? '', 500);
            exit;
        }
        if ($initDb) {
            $pdo->exec(file_get_contents($schemaPath) ?: '');
            $pdo->exec("INSERT OR IGNORE INTO schema_version(version, applied_at) VALUES(8, datetime('now'))");
        }
        require_once $appRoot . '/includes/sqlite_migrations.php';
        bsafe_sqlite_apply_pending_migrations($pdo, $appRoot);
        $store = new PdoStore($pdo);
    }
    $GLOBALS['bsafe_store'] = $store;
    require_once $appRoot . '/includes/bootstrap_admin.php';
    bsafe_bootstrap_site_secrets($store, $cfg);
    bsafe_bootstrap_default_admin($store, $dataDir);
    require_once $appRoot . '/includes/admin_password_reset_file.php';
    bsafe_process_admin_password_reset_file($store, $dataDir, $cfg['password_rules'] ?? null);
    require_once $appRoot . '/includes/session_handler.php';
    session_handler_install($store, $dataDir);
    require_once $appRoot . '/includes/session_jwt.php';
    require_once $appRoot . '/includes/portal_auth.php';
    require_once $appRoot . '/includes/admin_session.php';
    $authSecret = bsafe_resolve_auth_secret($store);
    $authState = bsafe_portal_auth_state($store, $authSecret);
    $GLOBALS['bsafe_auth_secret'] = $authSecret;
    $GLOBALS['bsafe_portal_auth'] = $authState;
    $pathNorm = '/' . trim($path, '/');

    // Rate-limit probes for suspicious admin-like paths (but not /admin itself, which is a real route).
    if ($pathNorm === '/badmin') {
        require_once $appRoot . '/includes/rate_limit.php';
        require_once $appRoot . '/includes/rate_limit_unblock.php';
        require_once $appRoot . '/includes/blocklist.php';
        $ip = $_SERVER['REMOTE_ADDR'] ?? '?';
        if (!empty($authState['authenticated'])) {
            bsafe_admin_session_start();
            $_SESSION['bsafe_admin_non_admin_probe_count'] = (int) ($_SESSION['bsafe_admin_non_admin_probe_count'] ?? 0) + 1;
            $repeated = (int) $_SESSION['bsafe_admin_non_admin_probe_count'] >= 3;
            bsafe_log_admin_probe($store, $path, $authState, $repeated);
        } else {
            [$adminWindow, $adminMax] = rate_limit_config($store, 'admin_access_ip');
            $rateLimitExceeded = false;
            if ($adminMax > 0) {
                $rateLimitExceeded = !rate_limit('admin_access_ip', $dataDir, $adminWindow, $adminMax);
            }
            if ($adminMax > 0 && $rateLimitExceeded) {
                blocklist_add_ip($dataDir, $ip, 'Admin route probing', 0);
            }
            bsafe_log_admin_probe($store, $path, $authState, $rateLimitExceeded);
        }
        bsafe_render_not_found();
    }
    $gateEnabled = $store->getSiteSetting('staging_gate_enabled') === '1';
    // /signup and /store used to be on the bypass list, which made the
    // "Require sign-in" toggle effectively useless: a public visitor could
    // still reach the signup page (and its API endpoints, since /api/* is
    // bypassed) and create an account on a private-beta install. We now
    // require the gate password for those pages too. /oauth/* must remain on
    // the bypass list so the OAuth callback can run; new-account creation
    // inside the OAuth callback is gated separately (see router.php).
    $gateBypass = $pathNorm === '/login'
        || $pathNorm === '/reset-password'
        || $pathNorm === '/oops'
        || strpos($pathNorm, '/login/') === 0
        || strpos($pathNorm, '/oauth/') === 0;
    if ($gateEnabled && !$gateBypass && empty($authState['authenticated'])) {
        require_once $appRoot . '/auth.php';
        require_once $appRoot . '/includes/blocklist.php';
        if (session_status() === PHP_SESSION_NONE) session_start();
        session_validate($store);
        $gateOk = isset($_SESSION['staging_ok']) && $_SESSION['staging_ok'] === true;
        $email = trim((string) ($_POST['gate_email'] ?? ''));
        $password = substr((string) ($_POST['gate_password'] ?? ''), 0, 256);
        if (!$gateOk && $email !== '' && $password !== '') {
            if (blocklist_is_email_blocked($dataDir, $email) !== null) {
                $homeUrl = $basePath ? rtrim($basePath, '/') . '/' : '/';
                bsafe_standalone_page('Access denied', 'Access denied.', $homeUrl, 'Continue', $basePath ?? '', 403);
                exit;
            }
            require_once $appRoot . '/includes/csrf.php';
            if (!csrf_validate()) {
                $homeUrl = $basePath ? rtrim($basePath, '/') . '/' : '/';
                bsafe_standalone_page('Invalid request', 'Invalid request. Please try again.', $homeUrl, 'Continue', $basePath ?? '', 403);
                exit;
            }
            require_once $appRoot . '/includes/validation.php';
            $emailValid = validation_email($email !== '' ? $email : null);
            $user = $emailValid !== null ? $store->findUserByEmail($emailValid) : null;
            $hashCol = '';
            if (is_array($user)) {
                if (!empty($user['password_hash'])) {
                    $hashCol = (string) $user['password_hash'];
                } elseif (!empty($user['passwordHash'])) {
                    $hashCol = (string) $user['passwordHash'];
                }
            }
            if ($user && $hashCol !== '' && auth_verify_password($password, $hashCol)) {
                $_SESSION['staging_ok'] = true;
                $safePath = validation_gate_redirect_path($path);
                header('Location: ' . $basePath . $safePath . (isset($_SERVER['QUERY_STRING']) && $_SERVER['QUERY_STRING'] !== '' ? '?' . $_SERVER['QUERY_STRING'] : ''), true, 302);
                exit;
            }
            require_once $appRoot . '/includes/rate_limit.php';
            require_once $appRoot . '/includes/rate_limit_unblock.php';
            require_once $appRoot . '/includes/activity.php';
            [$loginIpWindow, $loginIpMax] = rate_limit_config($store, 'login_ip');
            if (!rate_limit('login_ip', $dataDir, $loginIpWindow, $loginIpMax)) {
                $homeUrl = $basePath ? rtrim($basePath, '/') . '/' : '/';
                bsafe_standalone_page('Too many attempts', 'Too many failed attempts from your IP. Try again later.', $homeUrl, 'Continue', $basePath ?? '', 429);
                exit;
            }
        }
        if (!$gateOk) {
            header('Content-Type: text/html; charset=utf-8');
            http_response_code(200);
            $action = ($basePath . $path) ?: '/';
            require_once $appRoot . '/includes/csrf.php';
            $gateCsrfField = csrf_field();
            $basePath = $basePath ?? '';
            require $appRoot . '/includes/gate_page.php';
            exit;
        }
    }
    } catch (Throwable $e) {
        error_log('[BSAFE] startup: ' . $e->getMessage() . ' in ' . $e->getFile() . ':' . $e->getLine());
        if (function_exists('bsafe_oops_dump')) {
            bsafe_oops_dump('startup', $e->getMessage(), [
                'file' => $e->getFile(),
                'line' => $e->getLine(),
                'path' => $path,
            ]);
        }
        if ($isLocalRequest && !empty($_GET['debug'])) {
            throw $e;
        }
        $xhrStartup = !empty($_SERVER['HTTP_X_REQUESTED_WITH']) && strtolower($_SERVER['HTTP_X_REQUESTED_WITH']) === 'xmlhttprequest';
        $oopsMsg = 'A startup error occurred. Please try again.';
        if (stripos($e->getMessage(), 'writable') !== false || stripos($e->getMessage(), 'lock file') !== false || stripos($e->getMessage(), 'storage_json') !== false) {
            $oopsMsg = 'Startup failed: lic-data is missing or not writable by PHP. Check data_dir in config.php and folder permissions, then open /recovery/startup';
        } elseif (stripos($e->getMessage(), 'bootstrap_admin') !== false || stripos($e->getMessage(), 'Failed opening required') !== false) {
            $oopsMsg = 'Startup failed: application files may be incomplete. Re-upload the full site zip, then open /recovery/startup';
        }
        if ($xhrStartup) {
            header('Content-Type: application/json; charset=utf-8');
            http_response_code(500);
            echo json_encode(['ok' => false, 'message' => $oopsMsg]);
            exit;
        }
        $base = $basePath ?? '';
        $oopsUrl = $base ? $base . '/oops' : '/oops';
        header('Location: ' . $oopsUrl . '?msg=' . rawurlencode($oopsMsg), true, 302);
        exit;
    }
}

// Redirect *.php to clean URL (e.g. /admin.php -> /admin). Skip /index.php so we don't loop when server default is index.html.
if (preg_match('#^/(.+)\.php$#', $path) && $path !== '/index.php') {
    $clean = preg_replace('#\.php$#', '', $path);
    $query = isset($_SERVER['QUERY_STRING']) && $_SERVER['QUERY_STRING'] !== '' ? '?' . $_SERVER['QUERY_STRING'] : '';
    header('Location: ' . $basePath . $clean . $query, true, 301);
    exit;
}
if ($path === '/index.php') {
    $path = '/';
}

if (strpos($path, '/api/') === 0) {
    $GLOBALS['basePath'] = $basePath ?? '';
    require __DIR__ . '/api.php';
    return;
}

// For layout and pages (links, assets)
$GLOBALS['basePath'] = $basePath;
$GLOBALS['path'] = $path;
require __DIR__ . '/router.php';
