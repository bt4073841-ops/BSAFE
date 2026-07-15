<?php
/**
 * Session JWT HS256 (createAuthToken / verifyAuthToken).
 * Payload: sub (userId), email, exp. Uses bsafe_base64url_* from jwt.php.
 */
declare(strict_types=1);

require_once __DIR__ . '/../jwt.php';
require_once __DIR__ . '/request_https.php';

/**
 * Resolve auth secret from site_settings only. Auto-generates and saves if missing.
 */
function bsafe_resolve_auth_secret(object $store): string {
    $secret = $store->getSiteSetting('auth_secret') ?: '';
    if ($secret === '') {
        $secret = base64_encode(random_bytes(32));
        $store->upsertSiteSetting('auth_secret', $secret, gmdate('Y-m-d\TH:i:s\Z'));
    }
    return $secret;
}

/** @deprecated Prefer bsafe_auth_set_cookie() */
function bsafe_auth_cookie_attrs(): string
{
    $secure = bsafe_auth_cookie_secure();
    return $secure ? '; Secure; SameSite=Lax' : '; SameSite=Lax';
}

/** Whether the auth cookie must be Secure (HTTPS or production site_url). */
function bsafe_auth_cookie_secure(): bool
{
    if (bsafe_request_is_https()) {
        return true;
    }
    $appRoot = defined('BSAFE_PHP_ROOT') ? BSAFE_PHP_ROOT : dirname(__DIR__);
    $cfgFile = $appRoot . DIRECTORY_SEPARATOR . 'config.php';
    if (!is_file($cfgFile)) {
        return false;
    }
    $cfg = require $cfgFile;
    if (!is_array($cfg)) {
        return false;
    }
    return stripos(trim((string) ($cfg['site_url'] ?? '')), 'https://') === 0;
}

/** Read bsafe_auth cookie from the current request. */
function bsafe_auth_read_cookie_token(): string
{
    if (!isset($_SERVER['HTTP_COOKIE'])) {
        return '';
    }
    foreach (explode(';', (string) $_SERVER['HTTP_COOKIE']) as $cookiePart) {
        $cookiePart = trim($cookiePart);
        if (strpos($cookiePart, 'bsafe_auth=') === 0) {
            return trim(rawurldecode(substr($cookiePart, strlen('bsafe_auth='))));
        }
    }
    return '';
}

/**
 * Cookie Domain attribute. Host-only (empty) is most reliable on shared hosting.
 * Set auth_cookie_domain in config.php (e.g. .bsafesoft.com) only if you need apex+www sharing.
 */
function bsafe_auth_cookie_domain(): string
{
    static $cached = null;
    if ($cached !== null) {
        return $cached;
    }
    $cached = '';
    $appRoot = defined('BSAFE_PHP_ROOT') ? BSAFE_PHP_ROOT : dirname(__DIR__);
    $cfgFile = $appRoot . DIRECTORY_SEPARATOR . 'config.php';
    if (!is_file($cfgFile)) {
        return $cached;
    }
    $cfg = require $cfgFile;
    if (!is_array($cfg)) {
        return $cached;
    }
    $explicit = trim((string) ($cfg['auth_cookie_domain'] ?? ''));
    if ($explicit !== '') {
        $cached = $explicit;
    }
    return $cached;
}

/**
 * Set or clear the portal auth cookie. Same-site logins use SameSite=Lax (more reliable
 * in browsers than None). OAuth / payment return paths pass $crossSiteReturn=true.
 */
function bsafe_auth_set_cookie(string $token, bool $crossSiteReturn = false): void {
    $secure = bsafe_auth_cookie_secure();
    $sameSite = ($secure && $crossSiteReturn) ? 'None' : 'Lax';
    $domain = bsafe_auth_cookie_domain();
    $opts = [
        'expires' => $token === '' ? time() - 3600 : 0,
        'path' => '/',
        'secure' => $secure,
        'httponly' => true,
        'samesite' => $sameSite,
    ];
    if ($domain !== '') {
        $opts['domain'] = $domain;
    }
    if (PHP_VERSION_ID >= 70300) {
        setcookie('bsafe_auth', $token, $opts);
        return;
    }
    $suffix = $secure ? '; Secure' : '';
    $suffix .= '; SameSite=' . $sameSite;
    $domain = bsafe_auth_cookie_domain();
    $domainAttr = $domain !== '' ? '; Domain=' . $domain : '';
    if ($token === '') {
        header('Set-Cookie: bsafe_auth=; Path=/; HttpOnly; Max-Age=0' . $domainAttr . $suffix, false);
    } else {
        header('Set-Cookie: bsafe_auth=' . rawurlencode($token) . '; Path=/; HttpOnly' . $domainAttr . $suffix, false);
    }
}

function bsafe_auth_clear_cookie(): void {
    bsafe_auth_set_cookie('', false);
}

/**
 * Issuer/audience for portal session JWTs. They are private to this server
 * (the agent and manager use a separate RSA-signed entitlement JWT), so the
 * exact strings only matter for cross-cutting validation of the cookie.
 */
const BSAFE_PORTAL_JWT_ISS = 'BSAFE_Portal';
const BSAFE_PORTAL_JWT_AUD = 'BSAFE_Portal_Browser';

function bsafe_session_jwt_sign(string $authSecret, string $userId, string $email): string {
    $now = time();
    $exp = $now + 12 * 3600;
    $header = ['alg' => 'HS256', 'typ' => 'JWT'];
    $payload = [
        'sub' => $userId,
        'email' => $email,
        'iat' => $now,
        'exp' => $exp,
        'iss' => BSAFE_PORTAL_JWT_ISS,
        'aud' => BSAFE_PORTAL_JWT_AUD,
        'jti' => bin2hex(random_bytes(12)),
    ];
    $h = bsafe_base64url_encode(json_encode($header));
    $p = bsafe_base64url_encode(json_encode($payload));
    $signInput = $h . '.' . $p;
    $sig = hash_hmac('sha256', $signInput, $authSecret, true);
    return $signInput . '.' . bsafe_base64url_encode($sig);
}

function bsafe_session_jwt_verify(string $authSecret, string $token): ?string {
    $dec = bsafe_session_jwt_verify_full($authSecret, $token);
    return $dec ? ($dec['sub'] ?? null) : null;
}

function bsafe_session_jwt_verify_full(string $authSecret, string $token): ?array {
    if ($token === '') return null;
    $parts = explode('.', $token);
    if (count($parts) !== 3) return null;
    $payloadJson = bsafe_base64url_decode($parts[1]);
    $payload = json_decode($payloadJson, true);
    if (!is_array($payload) || !isset($payload['exp']) || $payload['exp'] < time()) return null;
    $signInput = $parts[0] . '.' . $parts[1];
    $expectedSig = bsafe_base64url_encode(hash_hmac('sha256', $signInput, $authSecret, true));
    if (!hash_equals($expectedSig, $parts[2])) return null;
    // iss/aud are optional for backwards compatibility with cookies issued before
    // the claims were added. New tokens always carry them; if present they MUST
    // match this server. Old tokens without iss/aud are still accepted until
    // their exp expires (max 12h) so we do not log everyone out at upgrade.
    if (isset($payload['iss']) && $payload['iss'] !== BSAFE_PORTAL_JWT_ISS) return null;
    if (isset($payload['aud']) && $payload['aud'] !== BSAFE_PORTAL_JWT_AUD) return null;
    // Per-user revocation: when an admin revokes a user (or the user changes
    // password), we record a server-side cutoff timestamp. Tokens issued before
    // that time are rejected even if they have not naturally expired.
    $sub = (string) ($payload['sub'] ?? '');
    $iat = (int) ($payload['iat'] ?? 0);
    if ($sub !== '' && $iat > 0 && isset($GLOBALS['bsafe_store']) && is_object($GLOBALS['bsafe_store'])) {
        $store = $GLOBALS['bsafe_store'];
        if (method_exists($store, 'getSiteSetting')) {
            try {
                $cutoff = (int) ($store->getSiteSetting('user_token_cutoff_' . $sub) ?: 0);
                if ($cutoff > 0 && $iat <= $cutoff) {
                    return null;
                }
                $globalCutoff = (int) ($store->getSiteSetting('all_tokens_cutoff') ?: 0);
                if ($globalCutoff > 0 && $iat <= $globalCutoff) {
                    return null;
                }
            } catch (Throwable $e) {
                // Audit W7.1: previously this caught and fell through, treating
                // a database error as "no revocation on file" and accepting the
                // token. That made a transient DB outage equivalent to an
                // attacker successfully bypassing user-level revocation.
                // Auth checks must fail closed: if we cannot determine whether
                // the token has been revoked, we refuse it. The user gets a
                // login prompt; an admin who explicitly revoked them stays
                // revoked. The trade-off is brief mass-logout during a real
                // DB outage, which is the correct failure mode.
                error_log('[bsafe_session_jwt] revocation lookup failed for sub=' . $sub
                          . ': ' . $e->getMessage() . ' - rejecting token (fail-closed)');
                return null;
            }
        }
    }
    return $payload;
}

/** Revoke all currently-issued portal JWTs for one user (record an iat cutoff). */
function bsafe_session_jwt_revoke_user(object $store, string $userId): void {
    if ($userId === '' || !method_exists($store, 'upsertSiteSetting')) return;
    $store->upsertSiteSetting('user_token_cutoff_' . $userId, (string) time(), gmdate('Y-m-d\TH:i:s\Z'));
}

/**
 * Portal user id from Authorization Bearer, bsafe_auth cookie, or manager bearer token.
 * Matches api_get_user_id rules (active user, not on hold).
 */
function bsafe_portal_user_id_from_request(object $store, string $authSecret): ?string {
    $token = null;
    $h = $_SERVER['HTTP_AUTHORIZATION'] ?? '';
    if (preg_match('/^\s*Bearer\s+(.+)$/', $h, $m)) {
        $token = trim($m[1]);
    }
    if ($token === null && $authSecret !== '') {
        $token = bsafe_auth_read_cookie_token();
        if ($token === '') {
            $token = null;
        }
    }
    $userId = $token !== null && $token !== '' ? bsafe_session_jwt_verify($authSecret, $token) : null;
    if (($userId === null || $userId === '') && $token !== null && $token !== '' && strpos($token, 'bsm_') === 0) {
        $mgrApp = trim((string) ($_SERVER['HTTP_X_BSAFE_MANAGER_APP_ID'] ?? ''));
        $userId = $store->resolveManagerBearerToken($token, $authSecret, $mgrApp !== '' ? $mgrApp : null);
    }
    if ($userId === null || $userId === '') {
        return null;
    }
    $user = $store->findUserById($userId);
    if (!$user || strtolower((string) ($user['account_status'] ?? 'active')) === 'hold') {
        return null;
    }
    return $userId;
}
