<?php
/**
 * Site lockdown helpers.
 *
 * "Full lockdown" mode is implicitly on whenever the admin has enabled
 * staging_gate_enabled (the "Require sign-in to access site" toggle in
 * Admin > Site). While the site is in lockdown:
 *
 *   - new accounts can NOT be created via /api/auth/signup/* (email + code)
 *   - new accounts can NOT be created via OAuth callbacks (/oauth/*) -
 *     existing users with a linked identity can still OAuth-login
 *   - the /signup page itself is gated (handled in index.php gate bypass list)
 *
 * Existing accounts can still log in via /login, /oauth/*, and /reset-password.
 * Admins can still create users from the admin UI / CLI.
 *
 * The previous behaviour was that the gate only protected pages and
 * explicitly skipped /signup, /api/*, /oauth/*, and /store. That meant a
 * private-beta site could still be signed up to by anyone who guessed (or
 * was indexed by a search engine to) the URL. We tightened it after a
 * real visitor created an account on a not-yet-public install.
 */
declare(strict_types=1);

if (!defined('BSAFE_SITE_LOCKDOWN_LOADED')) {
    define('BSAFE_SITE_LOCKDOWN_LOADED', true);
}

if (!function_exists('bsafe_lockdown_enabled')) {
    function bsafe_lockdown_enabled(?object $store = null): bool {
        $store = $store ?? ($GLOBALS['bsafe_store'] ?? null);
        if (!$store || !method_exists($store, 'getSiteSetting')) {
            return false;
        }
        try {
            return (string) $store->getSiteSetting('staging_gate_enabled') === '1';
        } catch (Throwable $e) {
            error_log('bsafe_lockdown_enabled: ' . $e->getMessage());
            return false;
        }
    }
}

if (!function_exists('bsafe_signups_allowed')) {
    function bsafe_signups_allowed(?object $store = null): bool {
        if (bsafe_lockdown_enabled($store)) {
            return false;
        }
        $store = $store ?? ($GLOBALS['bsafe_store'] ?? null);
        if ($store && method_exists($store, 'getSiteSetting')) {
            try {
                $explicit = (string) $store->getSiteSetting('signups_disabled');
                if ($explicit === '1') {
                    return false;
                }
            } catch (Throwable $e) { /* ignore */ }
        }
        return true;
    }
}

if (!function_exists('bsafe_lockdown_audit')) {
    function bsafe_lockdown_audit(string $kind, array $payload, ?object $store = null): void {
        $store = $store ?? ($GLOBALS['bsafe_store'] ?? null);
        if (!$store || !method_exists($store, 'addAuditEvent')) {
            return;
        }
        try {
            $now = gmdate('Y-m-d\TH:i:s\Z');
            $payload = array_merge([
                'ip' => $_SERVER['REMOTE_ADDR'] ?? '?',
                'ua' => substr((string) ($_SERVER['HTTP_USER_AGENT'] ?? ''), 0, 200),
                'path' => $_SERVER['REQUEST_URI'] ?? '?',
            ], $payload);
            $store->addAuditEvent($kind, json_encode($payload), $now);
        } catch (Throwable $e) {
            error_log('bsafe_lockdown_audit: ' . $e->getMessage());
        }
    }
}
