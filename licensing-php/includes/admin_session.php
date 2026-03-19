<?php
/**
 * Short-lived server-side admin session helpers with per-session route aliases.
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
if (!defined('BSAFE_ADMIN_ALIAS_LENGTH')) {
    define('BSAFE_ADMIN_ALIAS_LENGTH', 24);
}

function bsafe_admin_session_start(): void
{
    if (session_status() === PHP_SESSION_NONE) {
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

function bsafe_admin_generate_route_alias(): string
{
    return rtrim(strtr(base64_encode(random_bytes(18)), '+/', '-_'), '=');
}

function bsafe_admin_route_path(string $alias, string $suffix = ''): string
{
    $path = '/' . rawurlencode($alias);
    $suffix = trim($suffix, '/');
    if ($suffix !== '') {
        $path .= '/' . $suffix;
    }

    return $path;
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
    $existingAlias = (string) ($_SESSION[BSAFE_ADMIN_ROUTE_KEY] ?? '');
    $existingUserId = (string) ($_SESSION[BSAFE_ADMIN_USER_KEY] ?? '');
    $existingExpiry = (int) ($_SESSION[BSAFE_ADMIN_EXPIRES_KEY] ?? 0);
    $needsNewAlias = $forceRotate
        || $existingAlias === ''
        || $existingUserId !== $userId
        || $existingExpiry < $now;

    if ($needsNewAlias) {
        session_regenerate_id(true);
        $existingAlias = bsafe_admin_generate_route_alias();
        $_SESSION[BSAFE_ADMIN_ROUTE_KEY] = $existingAlias;
    }

    $_SESSION[BSAFE_ADMIN_SESSION_KEY] = true;
    $_SESSION[BSAFE_ADMIN_USER_KEY] = $userId;
    $_SESSION[BSAFE_ADMIN_LAST_ACTIVITY_KEY] = $now;
    $_SESSION[BSAFE_ADMIN_EXPIRES_KEY] = $now + $timeout;

    return bsafe_admin_route_path($existingAlias);
}

function bsafe_admin_has_active_session(?object $store, ?string $userId = null): bool
{
    bsafe_admin_session_start();
    $now = time();
    $ok = !empty($_SESSION[BSAFE_ADMIN_SESSION_KEY]);
    $alias = (string) ($_SESSION[BSAFE_ADMIN_ROUTE_KEY] ?? '');
    $storedUserId = (string) ($_SESSION[BSAFE_ADMIN_USER_KEY] ?? '');
    $expiresAt = (int) ($_SESSION[BSAFE_ADMIN_EXPIRES_KEY] ?? 0);

    if (!$ok || $alias === '' || $storedUserId === '' || $expiresAt < $now) {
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

    return bsafe_admin_route_path((string) $_SESSION[BSAFE_ADMIN_ROUTE_KEY]);
}

function bsafe_admin_matches_alias_path(string $path, ?object $store, ?string $userId = null): ?array
{
    $len = BSAFE_ADMIN_ALIAS_LENGTH;
    if (!preg_match('#^/([A-Za-z0-9\-_]{' . $len . '})(?:/(.*))?$#', $path, $m)) {
        return null;
    }
    $rawSuffix = trim((string) ($m[2] ?? ''), '/');
    $suffixParts = $rawSuffix !== '' ? explode('/', $rawSuffix) : [];
    $safeParts = [];
    foreach ($suffixParts as $part) {
        $part = trim($part);
        if ($part === '' || $part === '.' || $part === '..') continue;
        if (!preg_match('/^[A-Za-z0-9_\-]+$/', $part)) continue;
        $safeParts[] = $part;
    }
    $suffix = implode('/', $safeParts);
    $base = ['matched' => true, 'suffix' => $suffix];

    if (!bsafe_admin_has_active_session($store, $userId)) {
        return $base + ['valid' => false];
    }

    $expected = (string) ($_SESSION[BSAFE_ADMIN_ROUTE_KEY] ?? '');
    $actual = (string) ($m[1] ?? '');
    if ($expected === '' || !hash_equals($expected, $actual)) {
        return $base + ['valid' => false];
    }

    return $base + [
        'valid' => true,
        'internalPath' => $suffix === '' ? '/admin' : '/admin/' . $suffix,
        'routePath' => bsafe_admin_route_path($expected),
    ];
}
