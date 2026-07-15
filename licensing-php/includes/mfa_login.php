<?php
/**
 * Shared multi-factor login helpers used by the JSON API, the form login, and
 * the OAuth callback so the three entry points stay consistent.
 *
 * A user has at most one primary MFA method:
 *   - 'authenticator' (TOTP app)  -> verified locally, no email sent
 *   - 'email'                     -> one-time code emailed
 *   - 'none'
 *
 * The pending challenge is always bound to the PHP session (see mfa_pending.php);
 * the ticket never travels in the URL.
 */
declare(strict_types=1);

require_once __DIR__ . '/mfa_pending.php';

if (!function_exists('bsafe_mfa_method_for_user')) {
    /** @return string 'authenticator' | 'email' | 'none' */
    function bsafe_mfa_method_for_user($store, string $userId): string {
        if (method_exists($store, 'getUserMfa')) {
            try {
                $m = $store->getUserMfa($userId);
            } catch (Throwable $e) {
                error_log('[BSAFE] bsafe_mfa_method_for_user: ' . $e->getMessage());
                return $store->getUserMfaEnabled($userId) ? 'email' : 'none';
            }
            if (!empty($m['totp_enabled'])) {
                return 'authenticator';
            }
            if (!empty($m['email_enabled'])) {
                return 'email';
            }
            return 'none';
        }
        return $store->getUserMfaEnabled($userId) ? 'email' : 'none';
    }
}

if (!function_exists('bsafe_mfa_begin_challenge')) {
    /**
     * Begin an MFA challenge after primary authentication succeeds and bind it to
     * the session. For the authenticator method no email is sent.
     *
     * @return array{ok:bool,method:string,error?:string} method is 'totp'|'email'|'none'
     */
    function bsafe_mfa_begin_challenge($store, array $cfg, string $userId, string $userEmail, ?string $redirect): array {
        $method = bsafe_mfa_method_for_user($store, $userId);
        if ($method === 'authenticator') {
            $ticket = bin2hex(random_bytes(24));
            bsafe_mfa_pending_set($ticket, $redirect, 'totp', $userId, $userEmail);
            return ['ok' => true, 'method' => 'totp'];
        }
        if ($method === 'email') {
            require_once __DIR__ . '/email.php';
            require_once __DIR__ . '/email_config.php';
            $ticket = bin2hex(random_bytes(24));
            $code = str_pad((string) random_int(0, 999999), 6, '0', STR_PAD_LEFT);
            $codeHash = auth_hash_password($code);
            $now = gmdate('Y-m-d\TH:i:s\Z');
            try {
                $emailCfg = get_email_cfg($store, $cfg);
                bsafe_send_email($userEmail, 'login_mfa', $code, $emailCfg);
            } catch (Throwable $e) {
                return ['ok' => false, 'method' => 'email', 'error' => $e->getMessage()];
            }
            try {
                $ecId = 'ec-' . auth_generate_license_key();
                $store->insertEmailChallenge($ecId, $ticket, 'login_mfa', $userEmail, $userId, $codeHash, time() + 600, $now);
            } catch (Throwable $e) {
                return ['ok' => false, 'method' => 'email', 'error' => $e->getMessage()];
            }
            bsafe_mfa_pending_set($ticket, $redirect, 'email', $userId, $userEmail);
            return ['ok' => true, 'method' => 'email'];
        }
        return ['ok' => true, 'method' => 'none'];
    }
}

if (!function_exists('bsafe_mfa_verify_totp_code')) {
    /**
     * Verify a code for a session-pending authenticator challenge. Accepts a
     * 6-digit TOTP or a one-time backup code (which is consumed on success).
     * Callers must rate-limit per user before calling this.
     */
    function bsafe_mfa_verify_totp_code($store, array $cfg, string $userId, string $code): bool {
        require_once __DIR__ . '/totp.php';
        require_once __DIR__ . '/secret_store.php';
        if (!method_exists($store, 'getUserMfa')) {
            return false;
        }
        $mfa = $store->getUserMfa($userId);
        if (empty($mfa['totp_enabled'])) {
            return false;
        }
        try {
            $secret = secret_store_decrypt_value((string) $mfa['totp_secret'], $store, $cfg);
        } catch (Throwable $e) {
            $secret = '';
        }
        if ($secret !== '' && totp_verify($secret, $code)) {
            return true;
        }
        // One-time backup / recovery codes.
        $norm = totp_normalize_backup_code($code);
        if ($norm === '') {
            return false;
        }
        $codes = $mfa['totp_backup_codes'] ?? [];
        foreach ($codes as $i => $h) {
            if (is_string($h) && $h !== '' && auth_verify_password($norm, $h)) {
                unset($codes[$i]);
                $store->setUserTotpBackupCodes($userId, array_values($codes), gmdate('Y-m-d\TH:i:s\Z'));
                return true;
            }
        }
        return false;
    }
}
