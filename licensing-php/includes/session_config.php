<?php
/**
 * Session security configuration. Include before any session_start().
 * Sets strict mode, cookies-only, custom name, and cookie params.
 */
declare(strict_types=1);

if (session_status() !== PHP_SESSION_NONE) {
    return;
}

session_name('bsafe_sid');
ini_set('session.use_strict_mode', '1');
ini_set('session.use_only_cookies', '1');
ini_set('session.cookie_httponly', '1');

$secure = !empty($_SERVER['HTTPS']) && $_SERVER['HTTPS'] !== 'off';
// SameSite=None when HTTPS so session survives return from Stripe/PayPal redirect
$samesite = $secure ? 'None' : 'Lax';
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

    $now = time();
    $ip = $_SERVER['REMOTE_ADDR'] ?? '';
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
