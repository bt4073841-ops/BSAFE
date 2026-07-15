<?php
/**
 * Server-bound pending MFA ticket.
 *
 * The MFA ticket is stored in the PHP session (HttpOnly cookie) instead of
 * being passed through the URL, so it never leaks via Referer headers, browser
 * history, or access logs. The MFA verify endpoint reads the ticket from here,
 * not from client-supplied input.
 */
declare(strict_types=1);

if (!function_exists('bsafe_mfa_pending_start_session')) {
    function bsafe_mfa_pending_start_session(): void {
        if (session_status() === PHP_SESSION_NONE) {
            require_once __DIR__ . '/session_config.php';
            @session_start();
        }
    }
}

if (!function_exists('bsafe_mfa_pending_set')) {
    /**
     * Bind a pending MFA challenge to the session.
     *
     * @param string      $ticket   Opaque handle. For email MFA it also keys the email_challenge row.
     * @param string|null $redirect Optional app-relative post-login redirect.
     * @param string      $method   'email' or 'totp' (authenticator app).
     * @param string      $userId   Bound user id (required for 'totp', where there is no email_challenge row).
     * @param string      $email    Bound account email.
     */
    function bsafe_mfa_pending_set(string $ticket, ?string $redirect = null, string $method = 'email', string $userId = '', string $email = ''): void {
        bsafe_mfa_pending_start_session();
        $_SESSION['bsafe_pending_mfa'] = [
            'ticket' => $ticket,
            'redirect' => ($redirect !== null && $redirect !== '') ? $redirect : null,
            'method' => ($method === 'totp') ? 'totp' : 'email',
            'user_id' => $userId,
            'email' => $email,
            'exp' => time() + 600,
        ];
    }
}

if (!function_exists('bsafe_mfa_pending_get')) {
    /** @return array{ticket:string,redirect:?string,method:string,user_id:string,email:string,exp:int}|null Null if none or expired (expired entries are cleared). */
    function bsafe_mfa_pending_get(): ?array {
        bsafe_mfa_pending_start_session();
        $p = $_SESSION['bsafe_pending_mfa'] ?? null;
        if (!is_array($p) || empty($p['ticket']) || (int) ($p['exp'] ?? 0) < time()) {
            unset($_SESSION['bsafe_pending_mfa']);
            return null;
        }
        return [
            'ticket' => (string) $p['ticket'],
            'redirect' => isset($p['redirect']) && $p['redirect'] !== null ? (string) $p['redirect'] : null,
            'method' => (($p['method'] ?? 'email') === 'totp') ? 'totp' : 'email',
            'user_id' => (string) ($p['user_id'] ?? ''),
            'email' => (string) ($p['email'] ?? ''),
            'exp' => (int) $p['exp'],
        ];
    }
}

if (!function_exists('bsafe_mfa_pending_clear')) {
    function bsafe_mfa_pending_clear(): void {
        bsafe_mfa_pending_start_session();
        unset($_SESSION['bsafe_pending_mfa']);
    }
}
