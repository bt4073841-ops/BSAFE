<?php
/**
 * Auth helpers: JWT, session, login, signup, password reset.
 * Password format: pbkdf2$iterations$salt_b64url$dk_b64url. Used for user/admin creation and future login.
 */
declare(strict_types=1);

if (!defined('BSAFE_AUTH_LOADED')) {
    define('BSAFE_AUTH_LOADED', true);
}
if (!defined('PBKDF2_ITERATIONS')) {
    define('PBKDF2_ITERATIONS', 120000);
}
if (!defined('PBKDF2_KEYLEN')) {
    define('PBKDF2_KEYLEN', 32);
}

if (!function_exists('b64url_encode')) {
    function b64url_encode(string $data): string {
        return rtrim(strtr(base64_encode($data), '+/', '-_'), '=');
    }
}

if (!function_exists('b64url_decode')) {
    function b64url_decode(string $str): string {
        $s = $str;
        while (strlen($s) % 4 !== 0) {
            $s .= '=';
        }
        $dec = base64_decode(strtr($s, '-_', '+/'), true);
        return $dec !== false ? $dec : '';
    }
}

if (!function_exists('auth_hash_password')) {
    function auth_hash_password(string $password): string {
        $salt = random_bytes(16);
        $dk = hash_pbkdf2('sha256', $password, $salt, PBKDF2_ITERATIONS, PBKDF2_KEYLEN, true);
        return 'pbkdf2$' . PBKDF2_ITERATIONS . '$' . b64url_encode($salt) . '$' . b64url_encode($dk);
    }
}

if (!function_exists('auth_verify_password')) {
    function auth_verify_password(string $password, string $packed): bool {
        $parts = explode('$', $packed);
        if (count($parts) !== 4 || $parts[0] !== 'pbkdf2') {
            return false;
        }
        $iters = (int) $parts[1];
        if ($iters < 1000 || $iters > 10000000) {
            return false;
        }
        $salt = b64url_decode($parts[2]);
        $expected = b64url_decode($parts[3]);
        $dk = hash_pbkdf2('sha256', $password, $salt, $iters, strlen($expected), true);
        return hash_equals($expected, $dk);
    }
}

if (!function_exists('auth_generate_license_key')) {
    function auth_generate_license_key(): string {
        $h = bin2hex(random_bytes(16));
        return 'BSAFE-' . substr($h, 0, 8) . '-' . substr($h, 8, 8) . '-' . substr($h, 16, 8) . '-' . substr($h, 24, 8);
    }
}

/** True if the user may use email/password (not OAuth-placeholder-only). Missing flag defaults true for legacy rows. */
if (!function_exists('bsafe_user_has_local_password_auth')) {
    function bsafe_user_has_local_password_auth(array $user): bool {
        if (!array_key_exists('local_password_auth', $user) && !array_key_exists('localPasswordAuth', $user)) {
            return true;
        }
        $v = $user['local_password_auth'] ?? $user['localPasswordAuth'];
        if ($v === false || $v === 0 || $v === '0') {
            return false;
        }
        if (is_string($v) && strtolower(trim($v)) === 'false') {
            return false;
        }
        return true;
    }
}
