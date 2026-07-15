<?php
/**
 * Whether the current request is HTTPS (direct or behind a reverse proxy).
 * Used for Secure + SameSite=None session/auth cookies so OAuth and payment returns work.
 */
declare(strict_types=1);

if (!function_exists('bsafe_request_is_https')) {
    function bsafe_request_is_https(): bool
    {
        if (!empty($_SERVER['HTTPS']) && $_SERVER['HTTPS'] !== 'off') {
            return true;
        }
        $xfp = strtolower(trim((string) ($_SERVER['HTTP_X_FORWARDED_PROTO'] ?? '')));
        if ($xfp === 'https') {
            return true;
        }
        $xfssl = strtolower(trim((string) ($_SERVER['HTTP_X_FORWARDED_SSL'] ?? '')));
        if ($xfssl === 'on') {
            return true;
        }
        $scheme = strtolower(trim((string) ($_SERVER['REQUEST_SCHEME'] ?? '')));
        if ($scheme === 'https') {
            return true;
        }
        $port = (int) ($_SERVER['SERVER_PORT'] ?? 0);
        if ($port === 443) {
            return true;
        }
        $cfVisitor = trim((string) ($_SERVER['HTTP_CF_VISITOR'] ?? ''));
        if ($cfVisitor !== '' && stripos($cfVisitor, '"scheme":"https"') !== false) {
            return true;
        }

        return false;
    }
}

/**
 * Client IP for session binding. Prefer Cloudflare's header when present (set by the edge, not spoofable from the browser).
 * Plain REMOTE_ADDR alone can differ between requests behind some proxies (OAuth GET start vs IdP POST callback).
 */
if (!function_exists('bsafe_client_ip')) {
    function bsafe_client_ip(): string
    {
        $cf = trim((string) ($_SERVER['HTTP_CF_CONNECTING_IP'] ?? ''));
        if ($cf !== '' && filter_var($cf, FILTER_VALIDATE_IP)) {
            return $cf;
        }

        return trim((string) ($_SERVER['REMOTE_ADDR'] ?? ''));
    }
}
