<?php
/**
 * Short-lived server-side admin session helpers.
 * Admin is accessed via /admin directly; non-admin users see a 404.
 */
declare(strict_types=1);

if (!defined('BSAFE_ADMIN_SESSION_KEY')) {
    define('BSAFE_ADMIN_SESSION_KEY', 'bsafe_admin_ok');
}
if (!defined('BSAFE_ADMIN_ROUTE_KEY')) {
    define('BSAFE_ADMIN_ROUTE_KEY', 'bsafe_admin_route');
}
if (!defined('BSAFE_ADMIN_USER_KEY')) {
    define('BSAFE_ADMIN_USER_KEY', 'bsafe_admin_user_id');
}
if (!defined('BSAFE_ADMIN_EXPIRES_KEY')) {
    define('BSAFE_ADMIN_EXPIRES_KEY', 'bsafe_admin_expires');
}
if (!defined('BSAFE_ADMIN_LAST_ACTIVITY_KEY')) {
    define('BSAFE_ADMIN_LAST_ACTIVITY_KEY', 'bsafe_admin_last_activity');
}

function bsafe_admin_session_start(): void
{
    if (session_status() === PHP_SESSION_NONE) {
        require_once __DIR__ . '/session_config.php';
        session_start();
    }
}

function bsafe_admin_session_timeout_seconds(?object $store = null): int
{
    $minutes = 15;
    if ($store !== null && method_exists($store, 'getSiteSetting')) {
        $raw = $store->getSiteSetting('admin_session_timeout_minutes');
        if ($raw !== null && $raw !== '') {
            $parsed = (int) $raw;
            if ($parsed >= 5 && $parsed <= 120) {
                $minutes = $parsed;
            }
        }
    }

    return $minutes * 60;
}

function bsafe_admin_clear_session(): void
{
    bsafe_admin_session_start();
    unset(
        $_SESSION[BSAFE_ADMIN_SESSION_KEY],
        $_SESSION[BSAFE_ADMIN_ROUTE_KEY],
        $_SESSION[BSAFE_ADMIN_USER_KEY],
        $_SESSION[BSAFE_ADMIN_EXPIRES_KEY],
        $_SESSION[BSAFE_ADMIN_LAST_ACTIVITY_KEY]
    );
}

function bsafe_admin_touch_session(?object $store, string $userId, bool $forceRotate = false): string
{
    bsafe_admin_session_start();
    $now = time();
    $timeout = bsafe_admin_session_timeout_seconds($store);
    $existingUserId = (string) ($_SESSION[BSAFE_ADMIN_USER_KEY] ?? '');
    $existingExpiry = (int) ($_SESSION[BSAFE_ADMIN_EXPIRES_KEY] ?? 0);
    $needsNewSession = $forceRotate
        || $existingUserId !== $userId
        || $existingExpiry < $now;

    if ($needsNewSession) {
        session_regenerate_id(true);
    }

    $_SESSION[BSAFE_ADMIN_SESSION_KEY] = true;
    $_SESSION[BSAFE_ADMIN_USER_KEY] = $userId;
    $_SESSION[BSAFE_ADMIN_LAST_ACTIVITY_KEY] = $now;
    $_SESSION[BSAFE_ADMIN_EXPIRES_KEY] = $now + $timeout;

    return '/admin';
}

function bsafe_admin_has_active_session(?object $store, ?string $userId = null): bool
{
    bsafe_admin_session_start();
    $now = time();
    $ok = !empty($_SESSION[BSAFE_ADMIN_SESSION_KEY]);
    $storedUserId = (string) ($_SESSION[BSAFE_ADMIN_USER_KEY] ?? '');
    $expiresAt = (int) ($_SESSION[BSAFE_ADMIN_EXPIRES_KEY] ?? 0);

    if (!$ok || $storedUserId === '' || $expiresAt < $now) {
        bsafe_admin_clear_session();
        return false;
    }
    if ($userId !== null && $storedUserId !== $userId) {
        bsafe_admin_clear_session();
        return false;
    }

    $_SESSION[BSAFE_ADMIN_LAST_ACTIVITY_KEY] = $now;
    $_SESSION[BSAFE_ADMIN_EXPIRES_KEY] = $now + bsafe_admin_session_timeout_seconds($store);
    return true;
}

function bsafe_admin_current_route_path(?object $store, ?string $userId = null): ?string
{
    if (!bsafe_admin_has_active_session($store, $userId)) {
        return null;
    }

    return '/admin';
}
