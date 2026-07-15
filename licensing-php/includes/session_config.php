<?php
/**
 * Session security configuration. Include before any session_start().
 * Sets strict mode, cookies-only, custom name, and cookie params.
 */
declare(strict_types=1);

require_once __DIR__ . '/request_https.php';

function bsafe_session_timeout_minutes(?object $store): int
{
    $timeoutMinutes = 60;
    if ($store !== null && method_exists($store, 'getSiteSetting')) {
        $v = $store->getSiteSetting('session_timeout_minutes');
        if ($v !== null && $v !== '') {
            $n = (int) $v;
            if ($n >= 1 && $n <= 1440) {
                $timeoutMinutes = $n;
            }
        }
    }
    return $timeoutMinutes;
}

function bsafe_session_timeout_seconds(?object $store): int
{
    return bsafe_session_timeout_minutes($store) * 60;
}

if (session_status() !== PHP_SESSION_NONE) {
    return;
}

session_name('bsafe_sid');
ini_set('session.use_strict_mode', '1');
ini_set('session.use_only_cookies', '1');
ini_set('session.cookie_httponly', '1');

$secure = bsafe_request_is_https();
if (!$secure) {
    $appRootCfg = defined('BSAFE_PHP_ROOT') ? BSAFE_PHP_ROOT : dirname(__DIR__);
    $cfgFileSc = $appRootCfg . DIRECTORY_SEPARATOR . 'config.php';
    if (is_file($cfgFileSc)) {
        $cfgSc = require $cfgFileSc;
        if (is_array($cfgSc) && stripos(trim((string) ($cfgSc['site_url'] ?? '')), 'https://') === 0) {
            $secure = true;
        }
    }
}
$samesite = 'Lax';
ini_set('session.cookie_samesite', $samesite);
session_set_cookie_params([
    'lifetime' => 0,
    'path' => '/',
    'domain' => '',
    'secure' => $secure,
    'httponly' => true,
    'samesite' => $samesite,
]);

/**
 * Validate session: timeout, IP binding, user-agent binding.
 * Call after session_start(). Invalid sessions are destroyed.
 *
 * @param object|null $store Storage interface for getSiteSetting (null = use default timeout 60)
 */
function session_validate(?object $store): void
{
    $timeoutMinutes = bsafe_session_timeout_minutes($store);

    $now = time();
    $ip = bsafe_client_ip();
    $ua = $_SERVER['HTTP_USER_AGENT'] ?? '';

    if (!isset($_SESSION['_ip']) || !isset($_SESSION['_ua']) || !isset($_SESSION['last_activity'])) {
        $_SESSION['_ip'] = $ip;
        $_SESSION['_ua'] = $ua;
        $_SESSION['last_activity'] = $now;
        return;
    }

    $expired = ($now - (int) $_SESSION['last_activity']) > ($timeoutMinutes * 60);
    $ipMismatch = !hash_equals((string) $_SESSION['_ip'], $ip);
    $uaMismatch = !hash_equals((string) $_SESSION['_ua'], $ua);

    if ($expired || $ipMismatch || $uaMismatch) {
        session_unset();
        session_destroy();
        return;
    }

    $_SESSION['last_activity'] = $now;
}
