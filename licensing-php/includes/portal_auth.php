<?php
/**
 * Portal sign-in state (bsafe_auth JWT cookie). Single module for pages and API.
 */
declare(strict_types=1);

require_once __DIR__ . '/session_jwt.php';

/**
 * @return array{authenticated:bool,isAdmin:bool,userId:?string,email:string}
 */
function bsafe_portal_auth_state(object $store, string $authSecret): array
{
    $empty = ['authenticated' => false, 'isAdmin' => false, 'userId' => null, 'email' => ''];
    if ($authSecret === '') {
        return $empty;
    }

    $token = bsafe_auth_read_cookie_token();
    if ($token === '') {
        return $empty;
    }

    $payload = bsafe_session_jwt_verify_full($authSecret, $token);
    if ($payload === null || !isset($payload['sub'])) {
        return $empty;
    }

    $userId = (string) $payload['sub'];
    $user = $store->findUserById($userId);
    if (!$user || strtolower((string) ($user['account_status'] ?? 'active')) === 'hold') {
        return ['authenticated' => false, 'isAdmin' => false, 'userId' => $userId, 'email' => ''];
    }

    $email = (string) ($payload['email'] ?? ($user['email'] ?? ''));

    return [
        'authenticated' => true,
        'isAdmin' => $store->isAdmin($userId),
        'userId' => $userId,
        'email' => $email,
    ];
}

/** Diagnostic page: cookie present, JWT valid, HTTPS detection (for login troubleshooting). */
function bsafe_portal_auth_recovery_http(string $appRoot, string $basePath = ''): void
{
    header('Content-Type: text/html; charset=utf-8');
    $base = $basePath !== '' ? rtrim($basePath, '/') : '';
    echo '<!DOCTYPE html><html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>Auth check</title>';
    echo '<style>body{font-family:system-ui,sans-serif;max-width:42rem;margin:2rem auto;padding:0 1rem;line-height:1.5}code{background:#eee;padding:.1rem .35rem;border-radius:3px}ok{color:#059669}bad{color:#dc2626}pre{background:#f3f4f6;padding:.75rem;border-radius:6px;overflow:auto;font-size:.85rem}</style></head><body>';
    echo '<h1>Sign-in diagnostics</h1>';

    $configFile = rtrim(str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $appRoot), DIRECTORY_SEPARATOR) . DIRECTORY_SEPARATOR . 'config.php';
    if (!is_file($configFile)) {
        echo '<p class="bad">config.php missing.</p></body></html>';
        return;
    }
    $cfg = require $configFile;
    if (!is_array($cfg)) {
        echo '<p class="bad">config.php invalid.</p></body></html>';
        return;
    }

    require_once $appRoot . DIRECTORY_SEPARATOR . 'includes' . DIRECTORY_SEPARATOR . 'storage_mode.php';
    $dataDir = $cfg['data_dir'] ?? ($appRoot . DIRECTORY_SEPARATOR . 'lic-data');
    $dataDir = realpath(str_replace(['/', '\\'], DIRECTORY_SEPARATOR, $dataDir)) ?: $dataDir;

    $useJson = !bsafe_storage_use_sqlite($cfg, $dataDir);
    if ($useJson) {
        require_once $appRoot . DIRECTORY_SEPARATOR . 'includes' . DIRECTORY_SEPARATOR . 'storage_interface.php';
        require_once $appRoot . DIRECTORY_SEPARATOR . 'storage_json.php';
        $store = new JsonStore($dataDir, (int) ($cfg['json_max_records_per_shard'] ?? 1000) ?: 1000);
    } else {
        require_once $appRoot . DIRECTORY_SEPARATOR . 'includes' . DIRECTORY_SEPARATOR . 'storage_interface.php';
        require_once $appRoot . DIRECTORY_SEPARATOR . 'storage_pdo.php';
        $pdo = new PDO('sqlite:' . $dataDir . DIRECTORY_SEPARATOR . 'licensing.db', null, null, [PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION]);
        $store = new PdoStore($pdo);
    }
    $GLOBALS['bsafe_store'] = $store;

    $authSecret = bsafe_resolve_auth_secret($store);
    $token = bsafe_auth_read_cookie_token();
    $httpsDetected = bsafe_request_is_https();
    $secureCookie = bsafe_auth_cookie_secure();
    $cookieDomain = bsafe_auth_cookie_domain();
    $host = htmlspecialchars((string) ($_SERVER['HTTP_HOST'] ?? ''), ENT_QUOTES, 'UTF-8');

    echo '<ul>';
    echo '<li>Host: <code>' . $host . '</code></li>';
    echo '<li>HTTPS detected: <strong class="' . ($httpsDetected ? 'ok' : 'bad') . '">' . ($httpsDetected ? 'yes' : 'no') . '</strong></li>';
    echo '<li>Auth cookie Secure flag: <strong>' . ($secureCookie ? 'yes' : 'no') . '</strong> (uses site_url https when proxy headers missing)</li>';
    echo '<li>Cookie domain: <code>' . ($cookieDomain !== '' ? htmlspecialchars($cookieDomain, ENT_QUOTES, 'UTF-8') : '(host-only — recommended)') . '</code></li>';
    echo '<li>bsafe_auth cookie sent: <strong class="' . ($token !== '' ? 'ok' : 'bad') . '">' . ($token !== '' ? 'yes' : 'no') . '</strong></li>';
    echo '</ul>';

    if ($token === '') {
        echo '<p class="bad">No session cookie. Sign in at <a href="' . htmlspecialchars($base . '/login', ENT_QUOTES, 'UTF-8') . '">' . htmlspecialchars($base . '/login', ENT_QUOTES, 'UTF-8') . '</a>, then reload this page.</p>';
        echo '<p>Use the same host every time (e.g. always <code>www.bsafesoft.com</code>). Clear old cookies for bsafesoft.com and try again.</p>';
    } else {
        $state = bsafe_portal_auth_state($store, $authSecret);
        if ($state['authenticated']) {
            echo '<p class="ok"><strong>Signed in OK</strong> as ' . htmlspecialchars($state['email'], ENT_QUOTES, 'UTF-8');
            if ($state['isAdmin']) {
                echo ' (admin)';
            }
            echo '.</p>';
            echo '<p><a href="' . htmlspecialchars($base . '/account', ENT_QUOTES, 'UTF-8') . '">Open Account</a></p>';
        } else {
            echo '<p class="bad">Cookie present but not valid (wrong secret, expired, or revoked). Sign in again.</p>';
            $payload = bsafe_session_jwt_verify_full($authSecret, $token);
            if ($payload === null) {
                echo '<p>JWT verification failed. If you recently redeployed, clear cookies and sign in again.</p>';
            }
        }
    }

    echo '<p class="text-muted" style="font-size:.9rem;margin-top:2rem">site_url: <code>' . htmlspecialchars((string) ($cfg['site_url'] ?? ''), ENT_QUOTES, 'UTF-8') . '</code></p>';
    echo '</body></html>';
}
