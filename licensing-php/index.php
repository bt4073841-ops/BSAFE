<?php
/**
 * BSAFE Licensing (PHP) - front controller.
 * Routes /api/* to api.php (JSON API). All other paths to pages (landing, docs, login, store, account, admin).
 */
declare(strict_types=1);

error_reporting(E_ALL);
ini_set('log_errors', '1');
$allowDebug = in_array($_SERVER['REMOTE_ADDR'] ?? '', ['127.0.0.1', '::1'], true) || !empty(getenv('BSAFE_DEBUG'));
if ($allowDebug && !empty($_GET['debug'])) {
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

// Site-wide error handler: uncaught exceptions and fatals go to /oops (or JSON for /api/*)
bsafe_oops_install($path, $basePath);

require_once __DIR__ . '/includes/security_headers.php';
bsafe_security_headers();

require_once __DIR__ . '/includes/session_config.php';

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

// Staging gate: if admin enabled "Require sign-in", require login for pages only (skip for /api/* so Stripe webhooks work)
// Also skip /store/success so users returning from Stripe see the success page without re-auth.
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
    // File-based maintenance: if lic-data/maintenance.on exists, show maintenance for everyone (no login). Delete or rename the file to resume.
    $maintFile = $dataDir . DIRECTORY_SEPARATOR . 'maintenance.on';
    if (is_file($maintFile)) {
        header('Content-Type: text/html; charset=utf-8');
        http_response_code(503);
        header('Retry-After: 300');
        $basePath = $basePath ?? '';
        require $appRoot . '/includes/maintenance_page.php';
        exit;
    }
    require_once $appRoot . '/includes/blocklist.php';
    $clientIp = $_SERVER['REMOTE_ADDR'] ?? '0.0.0.0';
    if (blocklist_is_ip_blocked($dataDir, $clientIp) !== null) {
        $homeUrl = $basePath ? rtrim($basePath, '/') . '/' : '/';
        bsafe_standalone_page('Access denied', 'Access denied.', $homeUrl, 'Continue', $basePath ?? '', 403);
        exit;
    }
    $useJson = ($cfg['storage'] ?? '') !== 'sqlite';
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
        $pdo = new PDO('sqlite:' . $dbPath, null, null, [PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION]);
        if ($initDb) {
            $pdo->exec(file_get_contents($schemaPath));
            $pdo->exec("INSERT OR IGNORE INTO schema_version(version, applied_at) VALUES(8, datetime('now'))");
        }
        $migActivityPath = $appRoot . '/migrations/migration_activity.sql';
        if (is_file($migActivityPath)) {
            try {
                $pdo->query("SELECT 1 FROM activity_log LIMIT 1");
            } catch (Throwable $e) {
                $pdo->exec(file_get_contents($migActivityPath));
                $pdo->exec("INSERT OR IGNORE INTO schema_version(version, applied_at) VALUES(12, datetime('now'))");
            }
        }
        $mig14Path = $appRoot . '/migrations/migration_14_user_profile_timezone.sql';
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
        $mig16Path = $appRoot . '/migrations/migration_16_must_change_password.sql';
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
        $mig17Path = $appRoot . '/migrations/migration_17_sessions.sql';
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
    $GLOBALS['bsafe_store'] = $store;
    require_once $appRoot . '/includes/session_handler.php';
    session_handler_install($store, $dataDir);
    require_once $appRoot . '/includes/session_jwt.php';
    // Block non-admin portal users and unauthenticated access to /admin: flag as attack, block user or IP
    // Admin is only accessible when an admin is logged in via the portal. No separate admin login form.
    if (stripos($path, '/admin') === 0) {
        $authSecret = bsafe_resolve_auth_secret($store);
        $portalToken = '';
        if ($authSecret !== '' && isset($_SERVER['HTTP_COOKIE'])) {
            foreach (explode(';', $_SERVER['HTTP_COOKIE']) as $c) {
                $c = trim($c);
                if (strpos($c, 'bsafe_auth=') === 0) {
                    $portalToken = trim(rawurldecode(substr($c, strlen('bsafe_auth='))));
                    break;
                }
            }
        }
        $adminAllowed = false;
        if ($portalToken !== '') {
            $payload = bsafe_session_jwt_verify_full($authSecret, $portalToken);
            if ($payload !== null && isset($payload['sub'])) {
                $userId = (string) $payload['sub'];
                if ($store->isAdmin($userId)) {
                    $adminAllowed = true;
                } else {
                    require_once $appRoot . '/includes/activity.php';
                    activity_record($store, 'attack', $_SERVER['REMOTE_ADDR'] ?? '?', $path, ['status' => 403, 'reason' => 'admin_access_attempt', 'userId' => $userId]);
                    $store->setUserAccountStatus($userId, 'hold');
                    $store->addAuditEvent('attack.admin_access_blocked', json_encode(['userId' => $userId, 'path' => $path, 'ip' => $_SERVER['REMOTE_ADDR'] ?? '?']), gmdate('Y-m-d\TH:i:s\Z'));
                    if (session_status() === PHP_SESSION_NONE) {
                        session_set_cookie_params(['lifetime' => 0, 'path' => '/', 'domain' => '', 'secure' => !empty($_SERVER['HTTPS']) && $_SERVER['HTTPS'] !== 'off', 'httponly' => true, 'samesite' => 'Lax']);
                        session_start();
                    }
                    session_destroy();
                    if (session_status() === PHP_SESSION_NONE) session_start();
                    $_SESSION = [];
                    header('Set-Cookie: bsafe_auth=; Path=/; HttpOnly; Max-Age=0' . bsafe_auth_cookie_attrs(), true);
                    header('X-Robots-Tag: noindex, nofollow');
                    $base = $basePath ?? '';
                    $homeUrl = $base ? rtrim($base, '/') . '/' : '/';
                    bsafe_standalone_page('Access denied', 'You are trying to access an area you are not allowed to view. This has been flagged as a security incident. Your account has been blocked. Contact support to restore access.', $homeUrl, 'Return to site', $base, 403);
                    exit;
                }
            }
        }
        if (!$adminAllowed) {
            require_once $appRoot . '/includes/rate_limit.php';
            require_once $appRoot . '/includes/rate_limit_unblock.php';
            require_once $appRoot . '/includes/activity.php';
            require_once $appRoot . '/includes/blocklist.php';
            $ip = $_SERVER['REMOTE_ADDR'] ?? '?';
            activity_record($store, 'attack', $ip, $path, ['status' => 403, 'reason' => 'admin_access_attempt', 'unauthenticated' => true]);
            $store->addAuditEvent('attack.admin_access_blocked', json_encode(['path' => $path, 'ip' => $ip, 'unauthenticated' => true]), gmdate('Y-m-d\TH:i:s\Z'));
            [$adminWindow, $adminMax] = rate_limit_config($store, 'admin_access_ip');
            $rateLimitExceeded = !rate_limit('admin_access_ip', $dataDir, $adminWindow, $adminMax);
            $alreadyWarned = blocklist_warning_is_ip_warned($dataDir, $ip);
            if ($rateLimitExceeded || $alreadyWarned) {
                blocklist_add_ip($dataDir, $ip, 'Admin access attempt (unauthorized)', 0);
                $permanentBlock = ($adminMax === 0);
                header('X-Robots-Tag: noindex, nofollow');
                $base = $basePath ?? '';
                $homeUrl = $base ? rtrim($base, '/') . '/' : '/';
                $msg = $permanentBlock ? 'Unauthorized access attempt. Your IP has been permanently blocked.' : 'Too many unauthorized access attempts. Your IP has been blocked.';
                bsafe_standalone_page('Access denied', $msg, $homeUrl, 'Return to site', $base, $permanentBlock ? 403 : 429);
                exit;
            }
            $resetSec = blocklist_warning_reset_seconds($store);
            blocklist_warning_add_ip($dataDir, $ip, $resetSec);
            blocklist_render_warning_page($basePath ?? '', 'forbidden admin area', time() + $resetSec);
            exit;
        }
    }
    $gateEnabled = $store->getSiteSetting('staging_gate_enabled') === '1';
    if ($gateEnabled) {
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
            if ($user && auth_verify_password($password, (string)($user['password_hash'] ?? ''))) {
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
        if ($allowDebug && !empty($_GET['debug'])) {
            throw $e;
        }
        $base = $basePath ?? '';
        $oopsUrl = $base ? $base . '/oops' : '/oops';
        header('Location: ' . $oopsUrl . '?msg=' . rawurlencode('A startup error occurred. Please try again.'), true, 302);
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
